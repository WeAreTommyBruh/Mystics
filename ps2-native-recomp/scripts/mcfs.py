#!/usr/bin/env python3
"""Read and write the files of a PS2 memory card image, and the two usual one-save export files.

A library first (scripts/mcformat.py has the card layout and the ECC; this file adds files and folders on top), with a small
command line for looking at things:

  python scripts/mcfs.py ls card.ps2                    the folders of a card and their files
  python scripts/mcfs.py ls save.psu | save.max         the files of a one-save export
  python scripts/mcfs.py get card.ps2 FOLDER out/       copy one folder of a card out as plain files (out/FOLDER/...)

Formats:
  .ps2  the whole 8 MB card, raw pages with their ECC (what PCSX2, this runner and uLaunchELF's card dumps use)
  .psu  one save folder, as uLaunchELF and EMS Memory Adapter write it: a directory entry for the folder, its "." and ".."
        entries, then for each file a 512-byte entry followed by the data padded to 1024 bytes
  .max  one save folder, as Action Replay MAX writes it: a header ("Ps2PowerSave"), then the files packed with LZARI. Read only.

Where each rule comes from (public documentation and permissive sources only; no GPL code was read or used):
  [mymc]   mymc by Ross Ridge, public domain: ps2mc.py (FAT, allocation, directories), ps2mc_dir.py (directory entries),
           ps2save.py (the .psu and .max layouts), lzari.py. https://github.com/ps2dev/mymc
  [lzari]  LZARI.C by Haruhiko Okumura (1989), public domain, the compressor Action Replay MAX uses.
The card rules (FAT bits, directory entry layout, "." holding the entry count) are the ones mcformat.py's checker enforces.
"""

import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcformat as mf  # noqa: E402

DF_FILE = 0x0010
MODE_FILE = mf.DF_READ | mf.DF_WRITE | mf.DF_EXECUTE | DF_FILE | mf.DF_0400 | mf.DF_EXISTS  # 0x8417
MODE_DIR = mf.MODE_DOT                                                                        # 0x8427
DIRENT = struct.Struct("<HHL8sLL8sL28x448s")  # [mymc] ps2mc_dir.py _dirent_fmt (mcformat.dirent packs the same)


class Entry:
    """One directory entry. created/modified are the 8 raw date bytes ([mymc] tod format)."""

    def __init__(self, mode=0, length=0, created=bytes(8), cluster=0, parent_entry=0, modified=bytes(8), attr=0, name=b""):
        self.mode, self.length, self.created, self.cluster = mode, length, created, cluster
        self.parent_entry, self.modified, self.attr, self.name = parent_entry, modified, attr, name

    @classmethod
    def unpack(cls, raw):
        mode, _, length, created, cluster, parent_entry, modified, attr, name = DIRENT.unpack(raw[:512])
        return cls(mode, length, created, cluster, parent_entry, modified, attr, name.split(b"\0")[0])

    def pack(self):
        return DIRENT.pack(self.mode, 0, self.length, self.created, self.cluster, self.parent_entry, self.modified, self.attr,
                           self.name)

    @property
    def exists(self):
        return bool(self.mode & mf.DF_EXISTS)

    @property
    def is_dir(self):
        return bool(self.mode & mf.DF_DIR)

    @property
    def text(self):
        return self.name.decode("ascii", "replace")


def now_tod():
    """The time now as directory entry bytes, on the console's clock (Japan time, UTC+9, [mcformat] tod)."""
    return mf.tod(time.gmtime(time.time() + 9 * 3600))


class SaveFolder:
    """One save folder in memory: its name, its own entry's dates, and its files in card order as (Entry, bytes)."""

    def __init__(self, name, files=(), created=None, modified=None, mode=MODE_DIR):
        self.name = name
        self.files = list(files)
        self.created = created or now_tod()
        self.modified = modified or self.created
        self.mode = mode

    def file(self, name):
        for entry, data in self.files:
            if entry.text == name:
                return data
        return None

    def put(self, name, data):
        """Replaces the bytes of the file `name` (keeping its place and dates) or adds it at the end."""
        for i, (entry, _) in enumerate(self.files):
            if entry.text == name:
                entry.length = len(data)
                self.files[i] = (entry, bytes(data))
                return
        stamp = now_tod()
        self.files.append((Entry(MODE_FILE, len(data), stamp, 0, 0, stamp, 0, name.encode("ascii")), bytes(data)))


# ---------------------------------------------------------------------------------------------------------------------
# The card
class CardError(Exception):
    pass


class Card:
    """A whole .ps2 card in memory. Changes are made to the pages in memory; save() writes the file."""

    def __init__(self, raw):
        if len(raw) != mf.CARD_BYTES:
            raise CardError("a card file is %d bytes (16384 pages of 528); this one is %d" % (mf.CARD_BYTES, len(raw)))
        self.raw = bytearray(raw)
        sb = self.page(0)
        if sb[:len(mf.MAGIC)] != mf.MAGIC:
            raise CardError("the card is not formatted (page 0 is not a superblock)")
        (self.page_len, self.ppc, self.ppb) = struct.unpack_from("<HHH", sb, 0x28)
        (self.clusters, self.alloc_offset, self.alloc_end, self.root_cluster) = struct.unpack_from("<LLLL", sb, 0x30)
        if self.page_len != mf.PAGE_SIZE or self.ppc != mf.PAGES_PER_CLUSTER:
            raise CardError("only 8 MB cards with 512-byte pages are handled")
        self.ifc = [c for c in struct.unpack_from("<32L", sb, 0x50) if c]
        self.fat_clusters = []
        for c in self.ifc:
            self.fat_clusters += [x for x in mf.read_u32s(self.cluster(c)) if x != 0xFFFFFFFF]
        self.fat = []
        for c in self.fat_clusters:
            self.fat += mf.read_u32s(self.cluster(c))
        self.fat_dirty = set()

    @classmethod
    def load(cls, path):
        with open(path, "rb") as f:
            return cls(f.read())

    @classmethod
    def blank(cls):
        return cls(mf.make_card(time.gmtime(time.time() + 9 * 3600)))

    # pages and clusters (cluster numbers here are absolute; FAT entries and directory entries count from alloc_offset)
    def page(self, n):
        at = n * mf.RAW_PAGE
        return bytes(self.raw[at:at + mf.PAGE_SIZE])

    def put_page(self, n, data):
        at = n * mf.RAW_PAGE
        self.raw[at:at + mf.PAGE_SIZE] = data
        self.raw[at + mf.PAGE_SIZE:at + mf.RAW_PAGE] = mf.ecc_page(data)

    def cluster(self, n):
        return b"".join(self.page(n * self.ppc + i) for i in range(self.ppc))

    def put_cluster(self, n, data):
        data = bytes(data) + bytes(mf.CLUSTER_SIZE - len(data))
        for i in range(self.ppc):
            self.put_page(n * self.ppc + i, data[i * mf.PAGE_SIZE:(i + 1) * mf.PAGE_SIZE])

    # the allocation table
    def chain(self, first):
        out, seen, c = [], set(), first
        while True:
            if c in seen or c >= len(self.fat):
                raise CardError("a broken cluster chain at %d" % c)
            seen.add(c)
            out.append(c)
            n = self.fat[c]
            if not n & mf.FAT_ALLOCATED_BIT:
                raise CardError("a chain runs through the free cluster %d" % c)
            if n == mf.FAT_CHAIN_END:
                return out
            c = n & 0x7FFFFFFF

    def set_fat(self, index, value):
        self.fat[index] = value
        self.fat_dirty.add(index // mf.ENTRIES_PER_CLUSTER)

    def allocate(self, count):
        free = [i for i in range(self.alloc_end) if not self.fat[i] & mf.FAT_ALLOCATED_BIT][:count]
        if len(free) < count:
            raise CardError("the card is full (%d more clusters of 1 KB needed)" % (count - len(free)))
        return free

    def write_chain(self, clusters):
        for a, b in zip(clusters, clusters[1:]):
            self.set_fat(a, b | mf.FAT_ALLOCATED_BIT)
        self.set_fat(clusters[-1], mf.FAT_CHAIN_END)

    def free_chain(self, first):
        for c in self.chain(first):
            self.set_fat(c, mf.FAT_FREE)

    def flush_fat(self):
        for n in sorted(self.fat_dirty):
            words = self.fat[n * mf.ENTRIES_PER_CLUSTER:(n + 1) * mf.ENTRIES_PER_CLUSTER]
            self.put_cluster(self.fat_clusters[n], struct.pack("<%dL" % len(words), *words))
        self.fat_dirty.clear()

    # file contents
    def read_chain(self, first, length):
        if length == 0:
            return b""
        return b"".join(self.cluster(self.alloc_offset + c) for c in self.chain(first))[:length]

    def write_data(self, data):
        """Puts `data` into newly allocated clusters; returns the first (relative) cluster, or 0 for empty data."""
        count = -(-len(data) // mf.CLUSTER_SIZE)
        if count == 0:
            return 0
        clusters = self.allocate(count)
        self.write_chain(clusters)
        for i, c in enumerate(clusters):
            self.put_cluster(self.alloc_offset + c, data[i * mf.CLUSTER_SIZE:(i + 1) * mf.CLUSTER_SIZE])
        return clusters[0]

    def overwrite_data(self, first, data):
        """Writes `data` over an existing chain of the same cluster count."""
        for i, c in enumerate(self.chain(first)):
            self.put_cluster(self.alloc_offset + c, data[i * mf.CLUSTER_SIZE:(i + 1) * mf.CLUSTER_SIZE])

    # directories: a list of Entry. The root's count is in its "." entry; a folder's "." holds 0 and its count is the length of
    # the folder's entry in the root ([mymc] dir_open; what a console writes, mcformat.py checks the same way)
    def read_dir(self, first, count=None):
        if count is None:
            count = Entry.unpack(self.read_chain(first, 512)).length
        raw = self.read_chain(first, count * 512)
        return [Entry.unpack(raw[i * 512:(i + 1) * 512]) for i in range(count)]

    def write_dir(self, first, entries):
        """Writes the entries back, growing the directory's chain when they no longer fit."""
        entries[0].length = len(entries)
        raw = b"".join(e.pack() for e in entries)
        chain = self.chain(first)
        need = -(-len(raw) // mf.CLUSTER_SIZE)
        if need > len(chain):
            more = self.allocate(need - len(chain))
            self.write_chain(chain + more)
            chain += more
        for i, c in enumerate(chain):
            self.put_cluster(self.alloc_offset + c, raw[i * mf.CLUSTER_SIZE:(i + 1) * mf.CLUSTER_SIZE])

    def root(self):
        return self.read_dir(0)

    def folders(self):
        return [e for e in self.root()[2:] if e.exists and e.is_dir]

    def find_folder(self, name):
        for i, e in enumerate(self.root()):
            if i >= 2 and e.exists and e.is_dir and e.text == name:
                return i, e
        return None, None

    def read_folder(self, name):
        _, folder = self.find_folder(name)
        if folder is None:
            return None
        files = []
        for e in self.read_dir(folder.cluster, folder.length)[2:]:
            if e.exists and not e.is_dir:
                files.append((e, self.read_chain(e.cluster, e.length)))
        return SaveFolder(name, files, folder.created, folder.modified, folder.mode)

    def delete_folder(self, name):
        index, folder = self.find_folder(name)
        if folder is None:
            return False
        for e in self.read_dir(folder.cluster, folder.length)[2:]:
            if e.exists and e.length and not e.is_dir:
                self.free_chain(e.cluster)
        self.free_chain(folder.cluster)
        root = self.root()
        root[index].mode &= ~mf.DF_EXISTS
        self.write_dir(0, root)
        self.flush_fat()
        return True

    def write_folder(self, save):
        """Puts a whole save folder on the card, replacing a folder of the same name."""
        self.delete_folder(save.name)
        root = self.root()
        slot = next((i for i in range(2, len(root)) if not root[i].exists), len(root))
        # the folder's own clusters: ".", "..", then one entry per file
        files = []
        for entry, data in save.files:
            first = self.write_data(data)
            files.append(Entry(entry.mode or MODE_FILE, len(data), entry.created, first, 0, entry.modified, entry.attr, entry.name))
        dir_clusters = self.allocate(-(-(2 + len(files)) * 512 // mf.CLUSTER_SIZE))
        self.write_chain(dir_clusters)
        # as the console writes a save folder: "." with no count and the folder's place in the root, ".." a plain folder entry
        dot = Entry(MODE_DIR, 0, save.created, 0, slot, save.modified, 0, b".")
        dotdot = Entry(MODE_DIR, 0, save.created, 0, 0, save.modified, 0, b"..")
        raw = b"".join(e.pack() for e in [dot, dotdot] + files)
        for i, c in enumerate(dir_clusters):
            self.put_cluster(self.alloc_offset + c, raw[i * mf.CLUSTER_SIZE:(i + 1) * mf.CLUSTER_SIZE])
        folder = Entry(save.mode or MODE_DIR, 2 + len(files), save.created, dir_clusters[0], 0, save.modified, 0, save.name.encode("ascii"))
        if slot == len(root):
            root.append(folder)
        else:
            root[slot] = folder
        self.write_dir(0, root)
        self.flush_fat()

    def replace_file(self, folder_name, file_name, data):
        """Overwrites one file in place when its size is the same (what a game's own save does); else rewrites the folder."""
        _, folder = self.find_folder(folder_name)
        if folder is None:
            raise CardError("there is no folder %s on the card" % folder_name)
        for e in self.read_dir(folder.cluster, folder.length)[2:]:
            if e.exists and e.text == file_name and e.length == len(data) and e.length:
                self.overwrite_data(e.cluster, data)
                return
        save = self.read_folder(folder_name)
        save.put(file_name, data)
        self.write_folder(save)

    def save(self, path):
        write_file(path, bytes(self.raw))


# ---------------------------------------------------------------------------------------------------------------------
# .psu
def read_psu(raw):
    """[mymc] ps2save.py load_ems: the folder entry, ".", "..", then each file's entry and data rounded up to 1024 bytes."""
    if len(raw) < 512 * 3:
        raise CardError("too short for a .psu file")
    head = Entry.unpack(raw[:512])
    if not head.is_dir:
        raise CardError("a .psu file starts with a folder entry; this one does not")
    at, files = 512 * 3, []
    for _ in range(head.length - 2):
        e = Entry.unpack(raw[at:at + 512])
        at += 512
        if e.is_dir:
            raise CardError("a .psu file with a folder inside a folder is not handled")
        files.append((e, raw[at:at + e.length]))
        at += -(-e.length // mf.CLUSTER_SIZE) * mf.CLUSTER_SIZE
        if at > len(raw) + mf.CLUSTER_SIZE:
            raise CardError("the .psu file is cut short")
    return SaveFolder(head.text, files, head.created, head.modified, head.mode)


def write_psu(save):
    """[mymc] ps2save.py save_ems."""
    out = [Entry(save.mode or MODE_DIR, 2 + len(save.files), save.created, 0, 0, save.modified, 0, save.name.encode("ascii")).pack(),
           Entry(MODE_DIR, 0, save.created, 0, 0, save.modified, 0, b".").pack(),
           Entry(mf.MODE_DOTDOT, 0, save.created, 0, 0, save.modified, 0, b"..").pack()]
    for entry, data in save.files:
        out.append(Entry(entry.mode or MODE_FILE, len(data), entry.created, 0, 0, entry.modified, entry.attr, entry.name).pack())
        out.append(data + bytes(-len(data) % mf.CLUSTER_SIZE))
    return b"".join(out)


# ---------------------------------------------------------------------------------------------------------------------
# .max (Action Replay MAX). [mymc] ps2save.py load_max_drive: a 0x5C-byte header "<12sL32s32sLLL" = magic "Ps2PowerSave",
# CRC, folder name, icon file name, compressed length (counting the 4-byte length that follows the header), file count,
# uncompressed length; then LZARI data. Unpacked, each file is a 4-byte length and a 32-byte name, its data, and padding so the
# next one starts 8 bytes before a 16-byte boundary.
MAX_HEADER = struct.Struct("<12sL32s32sLLL")


class _BitReader:
    def __init__(self, data):
        self.data, self.at, self.mask, self.byte = data, 0, 0, 0

    def bit(self):
        if not self.mask:
            self.byte = self.data[self.at] if self.at < len(self.data) else 0
            self.at += 1
            self.mask = 0x80
        b = 1 if self.byte & self.mask else 0
        self.mask >>= 1
        return b


def lzari_decode(data, size):
    """[lzari] Decode() with N=4096, F=60, THRESHOLD=2, the window first filled with spaces."""
    N, F, THRESHOLD, M = 4096, 60, 2, 15
    Q1, Q2, Q3, Q4 = 1 << M, 2 << M, 3 << M, 4 << M
    MAX_CUM = Q1 - 1
    N_CHAR = 256 - THRESHOLD + F
    char_to_sym, sym_to_char = [0] * N_CHAR, [0] * (N_CHAR + 1)
    sym_freq, sym_cum, pos_cum = [0] * (N_CHAR + 1), [0] * (N_CHAR + 1), [0] * (N + 1)
    for sym in range(N_CHAR, 0, -1):
        ch = sym - 1
        char_to_sym[ch], sym_to_char[sym], sym_freq[sym] = sym, ch, 1
        sym_cum[sym - 1] = sym_cum[sym] + sym_freq[sym]
    for i in range(N, 0, -1):
        pos_cum[i - 1] = pos_cum[i] + 10000 // (i + 200)

    def update(sym):
        if sym_cum[0] >= MAX_CUM:
            c = 0
            for i in range(N_CHAR, 0, -1):
                sym_cum[i] = c
                sym_freq[i] = (sym_freq[i] + 1) >> 1
                c += sym_freq[i]
            sym_cum[0] = c
        i = sym
        while sym_freq[i] == sym_freq[i - 1]:
            i -= 1
        if i < sym:
            ch_i, ch_sym = sym_to_char[i], sym_to_char[sym]
            sym_to_char[i], sym_to_char[sym] = ch_sym, ch_i
            char_to_sym[ch_i], char_to_sym[ch_sym] = sym, i
        sym_freq[i] += 1
        for k in range(i):
            sym_cum[k] += 1

    bits = _BitReader(data)
    low, high, value = 0, Q4, 0
    for _ in range(M + 2):
        value = 2 * value + bits.bit()

    def normalize():
        nonlocal low, high, value
        while True:
            if low >= Q2:
                value -= Q2; low -= Q2; high -= Q2
            elif low >= Q1 and high <= Q3:
                value -= Q1; low -= Q1; high -= Q1
            elif high > Q2:
                return
            low += low
            high += high
            value = 2 * value + bits.bit()

    def decode_char():
        nonlocal low, high
        rng = high - low
        x = ((value - low + 1) * sym_cum[0] - 1) // rng
        i, j = 1, N_CHAR
        while i < j:
            k = (i + j) // 2
            if sym_cum[k] > x:
                i = k + 1
            else:
                j = k
        sym = i
        high = low + (rng * sym_cum[sym - 1]) // sym_cum[0]
        low += (rng * sym_cum[sym]) // sym_cum[0]
        normalize()
        ch = sym_to_char[sym]
        update(sym)
        return ch

    def decode_position():
        nonlocal low, high
        rng = high - low
        x = ((value - low + 1) * pos_cum[0] - 1) // rng
        i, j = 1, N
        while i < j:
            k = (i + j) // 2
            if pos_cum[k] > x:
                i = k + 1
            else:
                j = k
        pos = i - 1
        high = low + (rng * pos_cum[pos]) // pos_cum[0]
        low += (rng * pos_cum[pos + 1]) // pos_cum[0]
        normalize()
        return pos

    text = bytearray(b" " * N)
    r, out = N - F, bytearray()
    while len(out) < size:
        c = decode_char()
        if c < 256:
            out.append(c)
            text[r] = c
            r = (r + 1) & (N - 1)
        else:
            i = (r - decode_position() - 1) & (N - 1)
            for k in range(c - 255 + THRESHOLD):
                b = text[(i + k) & (N - 1)]
                out.append(b)
                text[r] = b
                r = (r + 1) & (N - 1)
    return bytes(out[:size])


def read_max(raw):
    magic, _crc, dirname, _icon, clen, count, length = MAX_HEADER.unpack_from(raw, 0)
    if magic != b"Ps2PowerSave":
        raise CardError("not an Action Replay MAX file (no Ps2PowerSave header)")
    body = raw[MAX_HEADER.size:MAX_HEADER.size + max(clen - 4, 0)] if clen > 4 else raw[MAX_HEADER.size:]
    plain = lzari_decode(body, length)
    at, files, stamp = 0, [], now_tod()
    for _ in range(count):
        size, name = struct.unpack_from("<L32s", plain, at)
        at += 36
        files.append((Entry(MODE_FILE, size, stamp, 0, 0, stamp, 0, name.split(b"\0")[0]), plain[at:at + size]))
        at += size
        at = ((at + 8 + 15) & ~15) - 8
    return SaveFolder(dirname.split(b"\0")[0].decode("ascii", "replace"), files)


# ---------------------------------------------------------------------------------------------------------------------
def read_any(path):
    """Card or SaveFolder, by the file's contents (not its name)."""
    with open(path, "rb") as f:
        raw = f.read()
    if raw[:12] == b"Ps2PowerSave":
        return read_max(raw)
    if len(raw) == mf.CARD_BYTES:
        return Card(raw)
    return read_psu(raw)


def backup_name(path):
    return "%s.%s.bak" % (path, time.strftime("%Y-%m-%d_%H-%M-%S"))


def write_file(path, data, backup=True):
    """Writes a whole file safely: an existing file is first copied to "<path>.<date>_<time>.bak", and the new bytes go to
    "<path>.tmp" and then take its place in one step. Returns the backup's name, or None."""
    saved = None
    if backup and os.path.exists(path):
        with open(path, "rb") as f:
            old = f.read()
        if old == data:
            return None
        saved = backup_name(path)
        n = 1
        while os.path.exists(saved):
            saved = "%s.%s-%d.bak" % (path, time.strftime("%Y-%m-%d_%H-%M-%S"), n)
            n += 1
        with open(saved, "wb") as f:
            f.write(old)
    temp = path + ".tmp"
    with open(temp, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.replace(temp, path)
    return saved


def main(argv):
    if len(argv) >= 2 and argv[0] == "ls":
        thing = read_any(argv[1])
        saves = [thing.read_folder(e.text) for e in thing.folders()] if isinstance(thing, Card) else [thing]
        for s in saves:
            print("%s/" % s.name)
            for e, data in s.files:
                print("    %-32s %8d  mode %04x" % (e.text, len(data), e.mode))
        return 0
    if len(argv) == 4 and argv[0] == "get":
        card = Card.load(argv[1])
        save = card.read_folder(argv[2])
        if save is None:
            raise SystemExit("no folder %s on %s" % (argv[2], argv[1]))
        os.makedirs(os.path.join(argv[3], save.name), exist_ok=True)
        for e, data in save.files:
            with open(os.path.join(argv[3], save.name, e.text), "wb") as f:
                f.write(data)
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
