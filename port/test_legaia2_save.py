#!/usr/bin/env python3
"""Checks port/legaia2_save.py and ps2-native-recomp/scripts/mcfs.py without the game or a real card:

  python port/test_legaia2_save.py            prints "legaia2 save tests: 0 failed"

It makes made-up Legaia 2 slots (random bytes with a right checksum table), puts them on a freshly formatted card, and checks:
the checksum rule and its repair; a card holding them passes mcformat.py's checker; a .psu written and read back is the same; the
tool's import / export / fix commands (and their .bak copies); and the .max reader, by packing a folder with an LZARI encoder
written here from Okumura's LZARI.C and reading it back. (No real .max file was available to test against.)
"""

import io
import os
import random
import shutil
import struct
import sys
import tempfile
from contextlib import redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import legaia2_save as ls  # noqa: E402
import mcfs  # noqa: E402  (legaia2_save put its folder on the path)
import mcformat  # noqa: E402

failed = 0


def check(ok, what):
    global failed
    print(("ok    " if ok else "FAIL  ") + what)
    failed += not ok


def made_up_slot(seed, money):
    rnd = random.Random(seed)
    data = bytearray(rnd.getrandbits(8) for _ in range(ls.SLOT_BYTES))
    data[0:4] = struct.pack("<L", ls.SAVE_VERSION)
    data[0x80:0x84] = struct.pack("<L", money)
    return ls.fixed(bytes(data))


# ---- an LZARI encoder ([lzari] Encode, the same model as mcfs.lzari_decode), only for the test ----
def lzari_encode(src):
    N, F, THRESHOLD, M = 4096, 60, 2, 15
    Q1, Q2, Q3, Q4 = 1 << M, 2 << M, 3 << M, 4 << M
    MAX_CUM, N_CHAR = Q1 - 1, 256 - 2 + 60
    char_to_sym, sym_to_char = [0] * N_CHAR, [0] * (N_CHAR + 1)
    sym_freq, sym_cum, pos_cum = [0] * (N_CHAR + 1), [0] * (N_CHAR + 1), [0] * (N + 1)
    for sym in range(N_CHAR, 0, -1):
        char_to_sym[sym - 1], sym_to_char[sym], sym_freq[sym] = sym, sym - 1, 1
        sym_cum[sym - 1] = sym_cum[sym] + 1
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
            a, b = sym_to_char[i], sym_to_char[sym]
            sym_to_char[i], sym_to_char[sym] = b, a
            char_to_sym[a], char_to_sym[b] = sym, i
        sym_freq[i] += 1
        for k in range(i):
            sym_cum[k] += 1

    out, state = bytearray(), {"buf": 0, "mask": 128, "low": 0, "high": Q4, "follow": 0}

    def put_bit(bit):
        if bit:
            state["buf"] |= state["mask"]
        state["mask"] >>= 1
        if not state["mask"]:
            out.append(state["buf"])
            state["buf"], state["mask"] = 0, 128

    def output(bit):
        put_bit(bit)
        while state["follow"]:
            put_bit(1 - bit)
            state["follow"] -= 1

    def encode(cum_lo, cum_hi, total):
        rng = state["high"] - state["low"]
        state["high"] = state["low"] + (rng * cum_lo) // total
        state["low"] += (rng * cum_hi) // total
        while True:
            if state["high"] <= Q2:
                output(0)
            elif state["low"] >= Q2:
                output(1)
                state["low"] -= Q2
                state["high"] -= Q2
            elif state["low"] >= Q1 and state["high"] <= Q3:
                state["follow"] += 1
                state["low"] -= Q1
                state["high"] -= Q1
            else:
                break
            state["low"] += state["low"]
            state["high"] += state["high"]

    text = bytearray(b" " * N)
    r, at = N - F, 0
    while at < len(src):
        best_len, best_pos = 0, 0
        for back in range(1, N - F):  # position p = distance - 1 in the decoder
            start = (r - back) & (N - 1)
            length = 0
            while length < F and at + length < len(src) and (text[(start + length) & (N - 1)] if length < back else src[at + length - back]) == src[at + length]:
                length += 1
            if length > best_len:
                best_len, best_pos = length, back - 1
                if length == F:
                    break
        if best_len <= THRESHOLD:
            best_len = 1
            sym = char_to_sym[src[at]]
            encode(sym_cum[sym - 1], sym_cum[sym], sym_cum[0])
            update(sym)
        else:
            sym = char_to_sym[255 - THRESHOLD + best_len]
            encode(sym_cum[sym - 1], sym_cum[sym], sym_cum[0])
            update(sym)
            encode(pos_cum[best_pos], pos_cum[best_pos + 1], pos_cum[0])
        for k in range(best_len):
            text[r] = src[at + k]
            r = (r + 1) & (N - 1)
        at += best_len
    state["follow"] += 1
    output(0 if state["low"] < Q1 else 1)
    for _ in range(7):
        put_bit(0)
    return bytes(out)


def make_max(save):
    body = bytearray()
    for entry, data in save.files:
        body += struct.pack("<L32s", len(data), entry.name) + data
        body += bytes(((len(body) + 8 + 15) & ~15) - 8 - len(body))
    packed = lzari_encode(bytes(body))
    return mcfs.MAX_HEADER.pack(b"Ps2PowerSave", 0, save.name.encode(), b"icon.sys", len(packed) + 4, len(save.files), len(body)) + packed


def run(*argv):
    sink = io.StringIO()
    with redirect_stdout(sink):
        code = ls.main(list(argv))
    return code, sink.getvalue()


def main():
    work = tempfile.mkdtemp(prefix="legaia2-save-test-")
    try:
        slots = [made_up_slot(n, 1000 + n) for n in range(3)] + [bytes(ls.SLOT_BYTES)] * 9
        save = mcfs.SaveFolder("BASLUS-20414")
        save.put("lega2.ico", bytes(range(256)) * 300)
        save.put("BASLUS-20414", bytes((0, 1, 0, 0, 3, 1, 1, 1)))
        for n, data in enumerate(slots):
            save.put(ls.card_name(n), data)
        save.put("icon.sys", b"PS2D" + bytes(960))

        # checksum
        broken = bytearray(slots[0])
        broken[0x1234] ^= 0x40
        check(not ls.bad_blocks(slots[0]), "a made-up slot has a right checksum table")
        check(ls.bad_blocks(bytes(broken)) == [0x1234 // ls.BLOCK_BYTES], "one changed byte breaks exactly its own block")
        check(ls.fixed(bytes(broken))[:0x2EB0] == bytes(broken)[:0x2EB0] and not ls.bad_blocks(ls.fixed(bytes(broken))), "fix rewrites only the table")
        tail = bytearray(slots[0])
        tail[0x2E05] ^= 1
        tail[0x3000] ^= 1
        check(not ls.bad_blocks(bytes(tail)), "bytes after 0x2DFF are not checked (as the game does)")

        # card and psu
        card_path = os.path.join(work, "card.ps2")
        card = mcfs.Card.blank()
        card.write_folder(save)
        card.save(card_path)
        with redirect_stdout(io.StringIO()):
            problems = mcformat.check_card(card_path)
        check(problems == 0, "a card with the folder passes mcformat.py check")
        again = mcfs.Card.load(card_path).read_folder("BASLUS-20414")
        check([(e.text, d) for e, d in again.files] == [(e.text, d) for e, d in save.files], "the folder reads back from the card")
        psu = mcfs.read_psu(mcfs.write_psu(save))
        check([(e.text, d) for e, d in psu.files] == [(e.text, d) for e, d in save.files] and psu.name == save.name, ".psu round trip")

        # max
        small = mcfs.SaveFolder("BASLUS-20414")
        small.put("BASLUS-20414", bytes((0, 1, 0, 0, 3, 1, 1, 1)))
        small.put("lega2save00", slots[0][:3000] + slots[0][:3000])  # repeats, so the encoder makes matches too
        small.put("icon.sys", b"PS2D" + bytes(960))
        got = mcfs.read_max(make_max(small))
        check([(e.text, d) for e, d in got.files] == [(e.text, d) for e, d in small.files], ".max (LZARI) round trip")

        # the tool: import from a card, edit, fix, export into a card that has another game's folder too
        slot_dir = os.path.join(work, "slots")
        code, _ = run("import", card_path, "--to", slot_dir)
        check(code == 0 and sorted(os.listdir(slot_dir)) == sorted(["BASLUS-20414", "icon.sys", "lega2.ico"] + [ls.host_name(n) for n in range(12)]),
              "import writes 12 slot files and the system files")
        p = os.path.join(slot_dir, "slot_02.sav")
        with open(p, "r+b") as f:
            f.seek(0x80)
            f.write(struct.pack("<L", 4242))
        code, _ = run("check", p)
        check(code == 1, "check sees the edit")
        code, out = run("fix", p)
        check(code == 0 and ".bak" in out and run("check", p)[0] == 0, "fix repairs it and keeps a .bak")
        other = mcfs.SaveFolder("BASLUS-99999")
        other.put("data", b"other game")
        target_path = os.path.join(work, "target.ps2")
        target = mcfs.Card.blank()
        target.write_folder(other)
        target.save(target_path)
        code, out = run("export", "--from", slot_dir, "--card", target_path, "--psu", os.path.join(work, "out.psu"))
        result = mcfs.Card.load(target_path)
        exported = result.read_folder("BASLUS-20414")
        check(code == 0 and exported is not None and struct.unpack_from("<L", exported.file("lega2save01"), 0x80)[0] == 4242
              and result.read_folder("BASLUS-99999").file("data") == b"other game", "export into a card keeps its other folders")
        check(any(n.startswith("target.ps2.") and n.endswith(".bak") for n in os.listdir(work)), "export makes a .bak of the card it replaces")
        code, _ = run("import", os.path.join(work, "out.psu"), "--to", os.path.join(work, "from-psu"))
        with open(os.path.join(work, "from-psu", "slot_02.sav"), "rb") as f:
            check(code == 0 and f.read() == ls.fixed(open(p, "rb").read()), "a .psu export imports back the same")
        # export twice into the same card: the folder is replaced, not doubled, and no clusters leak
        run("export", "--from", slot_dir, "--card", target_path)
        with redirect_stdout(io.StringIO()) as sink:
            problems = mcformat.check_card(target_path)
        check(problems == 0 and "belong to no file" not in sink.getvalue(), "exporting again replaces the folder cleanly")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("legaia2 save tests: %d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
