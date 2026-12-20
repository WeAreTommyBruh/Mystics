# In-battle party switch: reverse-engineering notes (2026-12-20)

Research and a feasibility verdict, not the feature. All addresses are EE addresses in SLUS_204.14 / RAM. Evidence comes from the
disassembly (`llvm-objdump-22 -d --triple=mipsel --mcpu=mips3`), the Avalon quick state (`quick_2026-11-29_12-33-31_f012296.state`,
EE at file offset 0x5C4), and two headless runs to the results screen.

## 1. Battle setup and the data a member is made of

### Setup loops (`0x117AAC`–`0x117F00`)
Battle setup loads three lists, one unit at a time, each through the same creator **`0x125440(kind, id, pos_ptr, flag)`**, and after each
call polls **`0x125FA8`** until it returns 0 (the disc/loading wait; that wait is why a list changed in the same frame is cut, G13):

| loop | list | kind | places | debug string |
|---|---|---|---|---|
| `0x117BC8` | enemies `0x3147C8` (4 words) | 1 | slots 4–7 | `ModelReadMonster`, `monster read end` |
| `0x117CE8` | party `0x314808` (`slti 3`: 3 places) | 0 | slots 0–2 | `player read %d`, `player read end` |
| `0x117E40` | others `0x314848` (8 words, summons) | 2 | — | `sammon read end` |

Before each party member, `0x12AE60(id)` and `0x2D8FE0` run; position data comes from `0x31F140 + place*0x10` (`$fp`). After the
loop `0x21EE30` / `0x21EE80(…, id)` run for each id < 5 in the list (per-character resources, likely voice/Arts banks: see risks).

### Units
`*(0x49F018)` (also `*(gp-0x6258)`) = unit array, **10 units × 0x1560**; slots 0–2 party, 3 an unused party place, 4+ enemies. Active
flags/pointers: 10 words at `0x325240` (Avalon: slots 0, 1, 2, 4 set; slot 3 = 0).

| unit field | meaning |
|---|---|
| +0x12C0 | model pointer (G9 note) |
| +0x12CC, +0x12D0 | kind / flags word (`0x12D0 |= 0x800` from `0x1266DC`) |
| +0x1308 | name (8 bytes) |
| +0x1444 | pointer to the unit's **battle stat block** (below) |
| +0x1460 / +0x1464 | current HP / MP (copied from block +0x38 / +0x3C by `0x126668`) |
| +0x1468 / +0x146C | shown HP / MP (gauge; `0x126708` clamps them) |
| +0x1474 | per-unit flags (bit 0x40 tested by the command HUD at `0x11FE6C`) |

### Battle stat blocks
`0x417528 + place*0xB0` (10 blocks, same index as the unit). Layout found by matching the Avalon state:
`+0x00` level, `+0x04` max HP, `+0x08` max MP, `+0x0C` h, then stats a, b, c, (b+c)/2, d, e, f, g, `+0x30` 100; a second row at
`+0x34` with current values (`+0x38` HP, `+0x3C` MP; a/b include equipment/buffs); `+0x74..+0x93` = a copy of the first 0x20 bytes
of the character's status table entry (status/flag words).

### Character status table and party records
* `0x3FB7B0 + char*0x48` (char 0 Lang … 4 Ayne): `+0x00..0x1F` status/flags (`+0x1C` accessory flags, G9), `+0x20` max HP, `+0x22` HP,
  `+0x24` max MP, `+0x26` MP, `+0x28..+0x36` stats a–h. Recomputed per character by `0x252748` (also looped over 10 by `0x252710`).
* `0x3FDCA8 + char*0x1D8`: party record (level `+0x1AA`, EXP `+0x94`, name `+0x1AC`).

### Results write-back (`0x2665A8` on)
The results loop walks the **places** i = 0..: `char = list[i]` (`0x314808`), stat block = `0x417528 + i*0xB0`, record =
`0x3FDCA8 + char*0x1D8`, then calls `0x252748(char)` (`0x2676B4`) and copies EXP etc. `PS2_WATCH` on Kazan's HP (`0x3FB860`) shows the
writes at frame 15079 from `0x266604`, `0x26769C` (ra `0x2676BC`) and `0x252728`. **So the place→character mapping is read from the
battle list at results time**: a swap must rewrite list[i] and block i, and then HP/MP/EXP land on the new character.

## 2. Per-member loading

`0x125440` is the whole per-unit load: it allocates the 0x1560 unit, reads the model and animation data (`0x24D0D8`, `0x117128`,
`0x12CC90`, `0x2194A0`, `0x11AD30`, `0x1620A0` …) and sets up the motion tables (+0x14EC.., +0x1504, +0x152C, +0x154C/+0x1550).
Loading is asynchronous: the caller spins on `0x125FA8`. The black screen seen when the list was cut mid-battle came from the
*results / scenes* reading a list that no longer matched the loaded units, not from a load.

Reserve data during a battle: **not loaded anywhere**. The two reserve characters have no unit, no model, no Arts tables. Options:
1. Call `0x125440(0, char, pos, flag)` for place 3 (the empty unit slot) during a command phase and poll `0x125FA8` from the host each
   frame (no blocking in the game thread), then hide the outgoing unit and move the new one to its position. Needs a host-driven call
   into recompiled code between frames, and memory: battle setup allocates from a pool that is sized for the battle; an extra model
   could fail to fit (unverified).
2. Reuse the outgoing unit's slot: free it and re-create it. Freeing is not understood yet (no "unload unit" routine identified).
3. Preload: with a code toggle make setup's party loop run 5 places (`slti 3` → 5 at `0x117DC0`, like the G13 four-member trial), park
   places 3–4 off-screen and hidden. G13 found that a 4th place is drawn over the first status box, so the HUD/turn code must also
   be told to skip them. Most robust (loading happens where the game expects it) but touches more code.

## 3. When to swap

* `0x4A3C98` = 1 while waiting for command/target input (Avalon 12297–12778), 0 during actions (from the Battle Speed work; only one
  round checked). Command input runs per unit in `0x11FBD0`/`0x11FE..` (unit index in `$19`, `*(gp-0x6258)` base).
* Turn order per round was not traced in this session. Input is gathered for each party unit in place order, then actions run; the
  safe point is the first frame of a round's input (phase 0→1) before the first unit's command is entered. Swapping between units'
  inputs risks a stale queued command for the outgoing place.

## 4. Command HUD

`0x11FE..–0x11FFCC` picks the banner text and stores a **string pointer** in the HUD object at `$fp+0x13E0+0x70`:
`0x42D2D8` "ENTER COMMAND", `0x42DE18` "… BUTTON DISPLAYS ARTS LIST", `0x42DE48` "… NO ARTS WHEN CONFUSED", `0x42DE70`, `0x42DEA0`;
`0x42D2A8` "SELECT CHARACTER ACTION". The game draws whatever that pointer names with its own font, so a "SWITCH PARTY" line can use
the same trick as G9's ORDER help: the host keeps text at a free address (e.g. near `0x8100`) and a toggle or host write points
`+0x70` at it while the switch menu is up. Drawing an extra command *box* needs the box drawer (`0x11F560` is called with the flags
here; `0x129710(…,2,…)` plays the menu sound) — not traced further.

## Prototype (data-only swap, headless) — WORKS to results

`tools/party_switch_poke.py <state> <frame> <place> <char>` prints a `PS2_POKE` that rewrites list[place], stat block[place],
unit name and unit HP/MP from the reserve character's status table. Test: Avalon state, place 1 (Sharon) → Maya at frame 12300
(phase 1), Cross every 30 frames from 12310, 15400 frames.

Result (`PS2_DUMP` vs an unmodified run): the battle finished and returned to walking (state 0xF). Maya got the +10,000 EXP
that Sharon gets in the baseline (Maya 904,082 → 914,082; Sharon 7,213,396 in the baseline, 7,203,396 here). HP/MP of all five unchanged and
consistent. **The model on screen is still Sharon's** and her Arts stay hers: this proves the bookkeeping, not a visual swap.

## Verdict

* **Stats/status/rewards:** feasible and safe. The list + stat block + unit HP fields are the whole contract with the results code.
* **Visual/Arts swap:** feasible only with more work; the risky part is loading a model/Arts set mid-battle. Recommended route:
  option 3 (preload the reserves as hidden units 3–4 at setup) or option 1 (host-polled `0x125440` into slot 3). Neither was tried.

## Proposed plan
1. Host: detect phase 0→1 (`0x4A3C98`) in field state 0xA/0xB; L2 (or a HUD hint) opens a host menu listing reserves with HP/MP/status
   from `0x3FB7B0`; draw it with the existing quickmenu overlay first, game font later.
2. Apply: write list[i], order bytes (`0x3FDC9C`, so the field matches), stat block i (copy current HP/MP of outgoing *back* to its
   status table first so it keeps damage), unit +0x1308/+0x1460..+0x146C, and recompute with `0x252748` semantics.
3. Visual: preload reserves (toggle on `0x117DC0`/`0x117DD4` with hidden places) or call `0x125440` for slot 3, then exchange the
   unit pointers/positions (+0x20/+0x28 of the model) and the `0x325240` active words.
4. Queue requests made during actions until the next 0→1 edge.

## Risks
* **Scripted/boss battles** fill `0x314808` themselves (`0x117A1C`, `0x117A88`) and their scene scripts look for specific members;
  disable switching when the list was written by a script or a scene is playing (`cheats::scene_playing`).
* **G9 (Lang-less scenes)**: commands `0x14B468`, `0x14B5FC`, `0x1506D8` look for char 0 in the list; the host's `0x8140` copy must be
  refreshed after a swap (keep_scene_party does it every vblank — verify it follows a mid-battle change). Swapping Lang out mid-battle
  inherits G9's "experimental" status.
* **G13 (Party size)**: `write_party_limit` rewrites places past the size each vblank; a swap must write only places < size, and
  `g_party_size_used` must not refill from the order bytes mid-battle.
* Per-character resources loaded after setup (`0x21EE80` per id: voices/Arts) are missing for a reserve; an Art by a swapped-in member
  without a visual reload will use the wrong data or crash. Block Arts for a data-only swap.
* Turn order and queued commands per round untraced; only one command round of one battle was tested.
