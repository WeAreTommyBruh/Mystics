#!/usr/bin/env python3
"""Legaia 2: Duel Saga saves as plain files: look at them, fix their checksums, and move them between a memory card image
(.ps2), one-save exports (.psu, .max) and the editable slot folder Mystics keeps beside its card.

  python port/legaia2_save.py list   <card.ps2 | save.psu | save.max | slot folder | slot_NN.sav ...>
  python port/legaia2_save.py check  <slot_NN.sav ...>             is each file's checksum table right? (exit 1 if not)
  python port/legaia2_save.py fix    <slot_NN.sav ...>             rewrite the checksum table after an edit (.bak first)
  python port/legaia2_save.py import <card.ps2 | .psu | .max> [--to FOLDER] [--region us|eu]
                                                                   copy the game's saves into a slot folder
  python port/legaia2_save.py export [--from FOLDER] (--psu OUT.psu | --card OUT.ps2)
                                                                   write a slot folder as a .psu, or into a card image
                                                                   (an existing card keeps its other saves)

FOLDER defaults to userdata/saves/legaia2-slots, the folder the game itself keeps in step with userdata/saves/legaia2.ps2
(see docs/SAVE_FORMAT.md). Any file this tool replaces is first copied to "<file>.<date>_<time>.bak". Close the game before
importing into its own slot folder or exporting into its own card: the game reads the slot folder when it starts, and writes
the card while it runs.

The slot files are the game's own lega2save00..11 files byte for byte (slot_01.sav is lega2save00): 16276 bytes, little-endian,
no compression or encryption. The game checks them when it loads one: bytes 0x0000-0x2DFF in 64 blocks of 0xB8 bytes, each
block's bytes added up as signed numbers, the low 8 bits stored at 0x2EB0 + block number.
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, "ps2-native-recomp", "scripts"))
import mcfs  # noqa: E402

SLOT_BYTES = 0x3F94
SLOTS = 12
CHECKED_BYTES = 0x2E00       # 64 blocks
BLOCK_BYTES = 0xB8
CHECKSUM_AT = 0x2EB0
SAVE_VERSION = 25            # word 0 of a used slot; the game's "damaged save" message needs it
FOLDERS = {"us": "BASLUS-20414", "eu": "BESLES-50891"}
SYSTEM_FILES = ("icon.sys", "lega2.ico")  # plus the 8-byte file named like the folder
DEFAULT_SLOTS = os.path.join(REPO, "userdata", "saves", "legaia2-slots")


def card_name(slot):
    return "lega2save%02d" % slot


def host_name(slot):
    return "slot_%02d.sav" % (slot + 1)


# ---------------------------------------------------------------------------------------------------------------------
# the checksum
def block_sums(data):
    out = bytearray(64)
    for b in range(64):
        block = data[b * BLOCK_BYTES:(b + 1) * BLOCK_BYTES]
        out[b] = (sum(block) - 256 * sum(1 for x in block if x & 0x80)) & 0xFF
    return bytes(out)


def bad_blocks(data):
    want = block_sums(data)
    return [b for b in range(64) if data[CHECKSUM_AT + b] != want[b]]


def fixed(data):
    out = bytearray(data)
    out[CHECKSUM_AT:CHECKSUM_AT + 64] = block_sums(data)
    return bytes(out)


# ---------------------------------------------------------------------------------------------------------------------
# what a slot says about itself (the 0x80-byte preview the load menu shows, and a few fields of the game state)
def describe(data):
    if len(data) != SLOT_BYTES:
        return "not a Legaia 2 slot (%d bytes, a slot is %d)" % (len(data), SLOT_BYTES)
    version = struct.unpack_from("<L", data, 0)[0]
    bad = bad_blocks(data)
    state = "checksum ok" if not bad else "CHECKSUM WRONG in %d block(s)" % len(bad)
    if version == 0:
        return "empty (%s)" % state
    level, hp, hp_max, mp, mp_max = struct.unpack_from("<5L", data, 0x0C)
    name = data[0x2C:0x34].split(b"\0")[0].decode("ascii", "replace")
    money = struct.unpack_from("<L", data, 0x80)[0]
    party = [b for b in data[0x3C:0x41] if b != 0xFF]
    return "v%d %-6s LV %2d HP %d/%d MP %d/%d money %d party %s (%s)" % (
        version, name, level, hp, hp_max, mp, mp_max, money, ",".join(map(str, party)), state)


# ---------------------------------------------------------------------------------------------------------------------
# slot folders
def read_slot_folder(folder):
    """{slot: bytes} plus {name: bytes} for the system files, from a slot folder."""
    slots, system = {}, {}
    for slot in range(SLOTS):
        p = os.path.join(folder, host_name(slot))
        if os.path.exists(p):
            with open(p, "rb") as f:
                slots[slot] = f.read()
    for name in os.listdir(folder) if os.path.isdir(folder) else []:
        if name in SYSTEM_FILES or name in FOLDERS.values():
            with open(os.path.join(folder, name), "rb") as f:
                system[name] = f.read()
    return slots, system


def legaia_folder(thing, region):
    """The Legaia 2 SaveFolder of a card or export."""
    if isinstance(thing, mcfs.Card):
        names = [FOLDERS[region]] if region else list(FOLDERS.values())
        for name in names:
            save = thing.read_folder(name)
            if save is not None:
                return save
        raise SystemExit("no Legaia 2 save folder (%s) on this card" % " or ".join(names))
    if thing.name not in FOLDERS.values():
        print("note: the save folder is called %s, not one of %s" % (thing.name, ", ".join(FOLDERS.values())))
    return thing


def put(path, data):
    saved = mcfs.write_file(path, data)
    if saved:
        print("  %s replaced; the old file is kept as %s" % (path, saved))
    return saved


# ---------------------------------------------------------------------------------------------------------------------
def cmd_list(args):
    for path in args.files:
        if os.path.isdir(path):
            slots, system = read_slot_folder(path)
            print("%s (slot folder; system files: %s)" % (path, ", ".join(sorted(system)) or "none"))
            for slot in sorted(slots):
                print("  %s  %s" % (host_name(slot), describe(slots[slot])))
            continue
        thing = mcfs.read_any(path)
        if isinstance(thing, mcfs.SaveFolder) or isinstance(thing, mcfs.Card):
            try:
                save = legaia_folder(thing, None)
            except SystemExit as e:
                print("%s: %s" % (path, e))
                continue
            print("%s: %s/" % (path, save.name))
            for slot in range(SLOTS):
                data = save.file(card_name(slot))
                if data is not None:
                    print("  %s (%s)  %s" % (card_name(slot), host_name(slot), describe(data)))
    return 0


def cmd_check(args):
    worst = 0
    for path in args.files:
        with open(path, "rb") as f:
            data = f.read()
        print("%s: %s" % (path, describe(data)))
        if len(data) != SLOT_BYTES or bad_blocks(data):
            worst = 1
    return worst


def cmd_fix(args):
    for path in args.files:
        with open(path, "rb") as f:
            data = f.read()
        if len(data) != SLOT_BYTES:
            print("%s: %d bytes, not a Legaia 2 slot (%d); left as it is" % (path, len(data), SLOT_BYTES))
            continue
        bad = bad_blocks(data)
        if not bad:
            print("%s: checksum already right" % path)
            continue
        print("%s: %d block(s) did not match their checksum (blocks %s); fixed" % (path, len(bad), ",".join(map(str, bad[:16]))))
        put(path, fixed(data))
    return 0


def cmd_import(args):
    thing = mcfs.read_any(args.source)
    save = legaia_folder(thing, args.region)
    os.makedirs(args.to, exist_ok=True)
    print("importing %s/ from %s into %s" % (save.name, args.source, args.to))
    for slot in range(SLOTS):
        data = save.file(card_name(slot))
        if data is None:
            continue
        if len(data) == SLOT_BYTES and bad_blocks(data):
            print("  warning: %s has a wrong checksum (the game would call it damaged); imported as it is, run fix to repair it" % card_name(slot))
        put(os.path.join(args.to, host_name(slot)), data)
    for name in SYSTEM_FILES + (save.name,):
        data = save.file(name)
        if data is not None:
            put(os.path.join(args.to, name), data)
    print("done: %d slot file(s)" % sum(1 for s in range(SLOTS) if save.file(card_name(s)) is not None))
    print("note: the game imports edited slot files into its card when it starts (docs/SAVE_FORMAT.md)")
    return 0


def folder_from_slots(folder, region):
    slots, system = read_slot_folder(folder)
    if not slots:
        raise SystemExit("no slot_NN.sav files in %s" % folder)
    name = FOLDERS[region] if region else next((n for n in FOLDERS.values() if n in system), FOLDERS["us"])
    save = mcfs.SaveFolder(name)
    # the order the game makes them in: icon, the 8-byte file, the 12 slots, icon.sys
    if "lega2.ico" in system:
        save.put("lega2.ico", system["lega2.ico"])
    else:
        print("warning: no lega2.ico in %s; the card's save list shows no icon until the game saves once" % folder)
    save.put(name, system.get(name, bytes((0, 1, 0, 0, 3, 1, 1, 1))))
    for slot in range(SLOTS):
        data = slots.get(slot, bytes(SLOT_BYTES))
        if len(data) != SLOT_BYTES:
            raise SystemExit("%s is %d bytes; a slot is %d" % (host_name(slot), len(data), SLOT_BYTES))
        if bad_blocks(data):
            print("  %s: the checksum did not match (edited?); fixed in the export" % host_name(slot))
            data = fixed(data)
        save.put(card_name(slot), data)
    if "icon.sys" in system:
        save.put("icon.sys", system["icon.sys"])
    else:
        print("warning: no icon.sys in %s; the PS2 browser will not list the save until the game saves once" % folder)
    return save


def cmd_export(args):
    save = folder_from_slots(args.source, args.region)
    if args.psu:
        put(args.psu, mcfs.write_psu(save))
        print("wrote %s/ to %s" % (save.name, args.psu))
    if args.card:
        card = mcfs.Card.load(args.card) if os.path.exists(args.card) else mcfs.Card.blank()
        card.write_folder(save)
        put(args.card, bytes(card.raw))
        print("wrote %s/ into %s" % (save.name, args.card))
    return 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("list"); p.add_argument("files", nargs="+"); p.set_defaults(run=cmd_list)
    p = sub.add_parser("check"); p.add_argument("files", nargs="+"); p.set_defaults(run=cmd_check)
    p = sub.add_parser("fix"); p.add_argument("files", nargs="+"); p.set_defaults(run=cmd_fix)
    p = sub.add_parser("import"); p.add_argument("source"); p.add_argument("--to", default=DEFAULT_SLOTS)
    p.add_argument("--region", choices=sorted(FOLDERS)); p.set_defaults(run=cmd_import)
    p = sub.add_parser("export"); p.add_argument("--from", dest="source", default=DEFAULT_SLOTS)
    p.add_argument("--psu"); p.add_argument("--card"); p.add_argument("--region", choices=sorted(FOLDERS)); p.set_defaults(run=cmd_export)
    args = ap.parse_args(argv)
    if args.cmd == "export" and not (args.psu or args.card):
        ap.error("export needs --psu OUT.psu or --card OUT.ps2")
    try:
        return args.run(args)
    except mcfs.CardError as e:
        raise SystemExit("error: %s" % e)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
