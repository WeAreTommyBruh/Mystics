#!/usr/bin/env python3
"""List and extract Legaia 2's game files (FS.DIR / FS.BIN) from your own USA disc image, for mods.

Mystics mods replace game files by path: files/<folder>/<file> in a mod is served to the game in place of that file
(docs/MODDING.md, "Replace game files"). This tool shows the paths and copies the originals out so you can edit them.

  python3 tools/legaia2_files.py list  "disc/Legaia 2 - Duel Saga (USA).iso"            every folder and file, with sizes
  python3 tools/legaia2_files.py list  disc.iso --folder evena                          one folder
  python3 tools/legaia2_files.py extract disc.iso out-dir [--folder NAME] [--file NAME]  copies files to out-dir/<folder>/<file>

Nothing is written to the disc image. Names are as Mystics spells them: lower case, the index's two 4-letter halves one
after the other (voicar01, sndat). A folder name can occur more than once in the index; a replacement applies to every copy. A file name used
again in the same folder gets ~2, ~3 for the later ones.
"""
import argparse
import os
import struct
import sys

SECTOR = 2048


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def iso_find(f, name):
    f.seek(16 * SECTOR)
    pvd = f.read(SECTOR)
    if pvd[1:6] != b"CD001":
        sys.exit("not an ISO 9660 image")
    root, size = u32(pvd, 156 + 2), u32(pvd, 156 + 10)
    f.seek(root * SECTOR)
    d = f.read(size)
    at = 0
    while at + 33 < len(d):
        length = d[at]
        if length == 0:
            at = (at // SECTOR + 1) * SECTOR
            continue
        n = d[at + 32]
        found = d[at + 33:at + 33 + n].decode("latin-1").split(";")[0]
        if found == name:
            return u32(d, at + 2), u32(d, at + 10)
        at += length
    return None


def unscramble(raw):
    b = bytearray(raw)
    key = (0x6E6B7270 * (u16(b, 4) ^ u16(b, 6))) & 0xFFFFFFFF
    for at in range(16, len(b) - 3, 4):
        struct.pack_into("<I", b, at, u32(b, at) ^ key)
        key = (key * 5 + 1) & 0xFFFFFFFF
    return b


def half(raw4):
    return raw4[::-1].rstrip(b"\0").lstrip(b"\0").decode("latin-1").lower()


def row_name(r):
    return half(r[0:4]) + half(r[12:16])


def index(f):
    d = iso_find(f, "FS.DIR")
    b = iso_find(f, "FS.BIN")
    if not d or not b:
        sys.exit("no FS.DIR / FS.BIN: is this Legaia 2?")
    f.seek(d[0] * SECTOR)
    dirb = unscramble(f.read(d[1]))
    root = next(at for at in range(16, len(dirb) - 16, 4) if dirb[at:at + 4] == b"TOOR" and dirb[at + 4] == 1)
    rows = [dirb[at:at + 16] for at in range(root, len(dirb) - 15, 16)]
    out = []  # (folder, file, sector, sectors)
    i = 1
    while i < len(rows):
        r = rows[i]
        if r[4] == 0 and u16(r, 6):  # a folder: its rows follow
            folder, count = row_name(r), u16(r, 6)
            seen = {}
            for j in range(i + 1, min(len(rows), i + 1 + count)):
                fr = rows[j]
                name = row_name(fr)
                seen[name] = seen.get(name, 0) + 1
                if seen[name] > 1:
                    name += "~%d" % seen[name]  # the second file of that name in the folder, as Mystics names it
                out.append((folder, name, b[0] + u32(fr, 8), u16(fr, 6)))
            i += 1 + count
        else:
            i += 1
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=["list", "extract"])
    p.add_argument("iso")
    p.add_argument("out", nargs="?")
    p.add_argument("--folder")
    p.add_argument("--file")
    a = p.parse_args()
    with open(a.iso, "rb") as f:
        files = [x for x in index(f) if (not a.folder or x[0] == a.folder.lower()) and (not a.file or x[1] == a.file.lower())]
        if a.command == "list":
            for folder, name, sector, count in files:
                print(f"{folder}/{name}\t{count * SECTOR} bytes")
            print(f"{len(files)} files", file=sys.stderr)
            return
        if not a.out:
            sys.exit("extract needs an output folder")
        for folder, name, sector, count in files:
            os.makedirs(os.path.join(a.out, folder), exist_ok=True)
            f.seek(sector * SECTOR)
            with open(os.path.join(a.out, folder, name), "wb") as o:
                o.write(f.read(count * SECTOR))
        print(f"extracted {len(files)} files to {a.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
