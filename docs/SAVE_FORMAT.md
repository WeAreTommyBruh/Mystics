# Legaia 2 save format and editable slot files

Mystics runs the game's own memory card code unchanged. The game's code is recompiled, the disc's own card modules (MCMAN and
MCSERV) run on the emulated IOP, and the runner emulates only the card hardware (`ps2-native-recomp/runtime/src/iop/sio2.cpp`)
over one 8 MB card image, `userdata/saves/legaia2.ps2`. On top of that, Mystics also keeps each save slot as a plain file that a
hex editor or a save editor can open.

## Where the files are

```
userdata/saves/legaia2.ps2              the memory card the game reads and writes (a standard .ps2 image, as PCSX2 uses)
userdata/saves/legaia2.backups/         copies of the card from before it was replaced (the runner keeps the newest 10)
userdata/saves/legaia2-slots/
    slot_01.sav … slot_12.sav           the game's lega2save00 … lega2save11, byte for byte (16,276 bytes each)
    icon.sys, lega2.ico, BASLUS-20414   the folder's other files, copied out for exporting (editing them does nothing)
    sync-state.txt                      what Mystics last wrote to each file (deleting it is safe)
    slot_NN.sav.<date>_<time>.bak       a slot file's earlier contents, kept before Mystics replaced it
```

The PAL version has its own card, `legaia2-pal.ps2`, with `legaia2-pal-slots/` and `legaia2-pal.backups/` beside it. The save data is laid out the
same, but the game only sees saves in its own version's folder on the card.

How the card and the slot files stay in step (`ps2-native-recomp/host/save_slots.cpp`):

- **When the game starts**, before it reads the card, each slot file that differs from the card and is not what Mystics wrote
  last counts as edited. It is put into its slot on the card. If the edit broke the checksum table (see below), the log says so
  and the table is fixed. The fixed file replaces the slot file, and the edited bytes are kept as a `.bak`. The card file is
  copied into `legaia2.backups/` first.
- **Each time the game saves**, once the card file is written, every slot that changed on the card is written to its slot file.
  A slot file is copied to a `.bak` first if it holds bytes Mystics did not write (an edit made while the game was running).
- If the card was changed elsewhere (in PCSX2, or with a card tool), the slot files that still hold what Mystics wrote last are
  updated from the card at the next start.

So: **edit slot files while the game is closed**, then start it. Edits made while it runs are not read until the next start, and a
save over that slot puts the edit aside as a `.bak`. `PS2_SAVE_SLOTS=0` turns the slot files off. Only the USA (SLUS-20414,
folder `BASLUS-20414`) and PAL (SLES-50891, folder `BESLES-50891`) discs have them.

The runner only overwrites slot files that are already on the card (same size, same clusters, as the game's own save does). A card
without the game's folder yet (a new card, before the first save) gets one the first time the game saves. To put slot files on
such a card without playing, use the tool below.

## Tool: `port/legaia2_save.py`

Plain Python 3, no packages to install. It uses `ps2-native-recomp/scripts/mcfs.py` (the card's files) and `mcformat.py` (the card
layout and ECC).

```bash
python3 port/legaia2_save.py list userdata/saves/legaia2.ps2        # or a .psu, a .max, a slot folder, or slot files
python3 port/legaia2_save.py check userdata/saves/legaia2-slots/slot_03.sav
python3 port/legaia2_save.py fix   userdata/saves/legaia2-slots/slot_03.sav
python3 port/legaia2_save.py import pcsx2/Mcd001.ps2                # → userdata/saves/legaia2-slots (or --to FOLDER)
python3 port/legaia2_save.py import save.psu                         # uLaunchELF / EMS export
python3 port/legaia2_save.py import save.max                         # Action Replay MAX export
python3 port/legaia2_save.py export --psu legaia2.psu                # for uLaunchELF on a real PS2
python3 port/legaia2_save.py export --card pcsx2/Mcd001.ps2          # into a PCSX2 card; its other saves stay
```

Every file the tool replaces is first copied to `<file>.<date>_<time>.bak`. `import` with `--region us|eu` picks a folder when a card
has both. `export` repairs the checksum of any slot whose table is wrong. Close the game before importing into its slot folder or
exporting into its card.

The `.max` reader follows the public layout (mymc's `ps2save.py`) and Okumura's LZARI. It is tested with files packed by an
encoder written from the same LZARI source, not yet with a file made by a real Action Replay MAX. `.max` is read only.

## The card folder

The game makes this folder the first time it saves (the PAL folder `BESLES-50891` has the same files):

| File | Bytes | What it is |
|---|---|---|
| `lega2.ico` | 78,182 | the 3D icon of the PS2 browser |
| `BASLUS-20414` | 8 | not yet known (`00 01 00 00 03 01 01 01` on the card this was written from) |
| `lega2save00` … `lega2save11` | 16,276 each | the 12 slots, always all present; an unused slot is zeros with a right checksum table |
| `icon.sys` | 964 | the PS2 browser's title and icon settings |

The game also renames old Japanese-named slot files (`れがいあ２００` …) to `lega2saveNN` (`0x1B8C94`).

## A slot file

Little-endian throughout, no compression or encryption. The load routine (`0x102888`) reads the whole file, then copies it to
memory in these pieces:

| File offset | Bytes | Goes to (EE RAM) | Contents |
|---|---|---|---|
| `0x0000` | `0x80` | the load list | preview (below) |
| `0x0080` | `0x2400` | `0x3FC3B8` | the game's main state: money, items, party, … |
| `0x2480` | `0x200` | `0x422D20` | not mapped yet |
| `0x2680` | `0x300` | `0x422F20` | not mapped yet |
| `0x2980` | `0x480` | `0x423220` | not mapped yet |
| `0x2E00` | `0x14` | | not mapped yet; not covered by the checksum |
| `0x2E14` | `0x1180` | `0x340EE0` | a second block; holds the checksum table at `0x2EB0`; not covered by the checksum |

A RAM address in the main state is `file offset - 0x80 + 0x3FC3B8`, so file offset = RAM address `- 0x3FC338`.

### Checksum

The game checks bytes `0x0000`–`0x2DFF` as 64 blocks of `0xB8` bytes. For each block it adds the bytes up as **signed** 8-bit
numbers (`lb`), keeps the low 8 bits, and compares that with the byte at `0x2EB0 + block`. All 64 must match (the loop at
`0x1029B0` counts matches and wants 64). Otherwise, for a slot whose version word is 25, the game says
"Memory card (PS2) in MEMORY CARD slot 1 error! Data may be corrupt." and does not load it.

```python
def block_sums(data):          # port/legaia2_save.py
    return bytes((sum(b - 256 if b & 0x80 else b for b in data[i * 0xB8:(i + 1) * 0xB8])) & 0xFF for i in range(64))
# data[0x2EB0:0x2EF0] = block_sums(data)
```

Checked on every slot of a real card (12 of 12 right). The game was also checked both ways: a slot whose money was changed and
whose table was fixed loads with the new money, and the same change with the old table gives the error above.

There is no other integrity check. The card's own per-page ECC is handled by the card tools and the runner, not the game.

### Preview (`0x0000`–`0x007F`)

The load and save lists show only this part. Loading a slot uses the main state, so after editing money or a stat, also change
the copy here if the list should show it.

| Offset | Type | Field | Checked |
|---|---|---|---|
| `0x00` | u32 | save version: 25; 0 for an unused slot (below `0x17` and below `0x3E7` the load code upgrades older saves) | yes |
| `0x04` | u32 | not known (6 or 7 on the test card; maybe the chapter or area) | |
| `0x08` | u32 | play time in 1/60 s (21,599,999 shows as TIME 99:59:59) | yes |
| `0x0C` | u32 | lead character's level | yes |
| `0x10` / `0x14` | u32 | lead's HP / max HP | yes |
| `0x18` / `0x1C` | u32 | lead's MP / max MP | yes |
| `0x20` / `0x24` | u32 | AP / max AP | yes |
| `0x28` | u32 | money (copy of `0x0080`) | yes |
| `0x2C` | char[16] | lead's name | yes |
| `0x3C` | u8[5] | party order (character ids, as at `0x1964`) | yes |

### Main state (`0x0080`–`0x247F`, RAM `0x3FC3B8`)

| File offset | RAM | Type | Field | Checked |
|---|---|---|---|---|
| `0x0080` | `0x3FC3B8` | u32 | money | in game (the edited value loaded and showed in the menu) |
| `0x0114` | `0x3FC44C` | bits | items seen (the bitset AddItem marks) | from code |
| `0x01F4` | `0x3FC52C` | u16[1200] | item slot ids | read on the test card |
| `0x0B54` | `0x3FCE8C` | u8[1200] | item slot counts (99 at most) | read on the test card |
| `0x1964` | `0x3FDC9C` | u8[5] | party order: three in the party, two in reserve (0 Lang, 1 Maya, 2 Kazan, 3 Sharon, 4 Ayne) | yes |
| `0x1970` | `0x3FDCA8` | 5 × `0x1D8` | character records, in id order | yes |

A character record (`0x1970 + id × 0x1D8`):

| Offset | Type | Field |
|---|---|---|
| `+0x94` | u32 | total EXP (capped at 9,999,999) |
| `+0x98` | u32 | Ra-Seru EXP |
| `+0x9C` | u32 | EXP to the next level |
| `+0xA4` / `+0xA8` | f32 | max HP / HP |
| `+0xAC` / `+0xB0` | f32 | max MP / MP |
| `+0xB4` … `+0xCC` | f32 × 7 | STR, DEF high, DEF low, INT, MEN, AGL, CHA (before equipment) |
| `+0xF8` | u16 … | battle-only bonuses (cleared at the end of a battle) |
| `+0x1AA` | u8 | level |
| `+0x1AB` | u8 | Ra-Seru level |
| `+0x1AC` | char[8] | name (6 letters at most, zeros after) |

The stats the Status screen shows (`0x3FB7B0 + id × 0x48`, halfwords) are not in the save. The game works them out again from
these floats and the equipment when it loads a slot (`0x252748`), so edit the floats. All of these were read back from a real
slot (for example Lang: level 99, HP 5004 of 5005, MP 420 of 484).

Not mapped yet: Arts, equipment, Ra-Seru and Mystic data, story and event flags, the world position, and the regions from
`0x2480` on. A RAM-dump diff (save, change one thing in game, save again, compare the two slot files) is the quickest way to
find them; a field found that way goes into these tables with how it was checked.
