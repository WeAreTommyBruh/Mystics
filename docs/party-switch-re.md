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

## Model swap, step 2 (2026-12-20): preload + exchange — partly working

Code: `port/legaia2.toggles` (two toggles under halfword `0x10024`) and `runtime/src/system.cpp` namespace `party_switch`
(`keep_reserve_hidden`, `swap_battle_place`, test hooks `PS2_PARTY_SWAP=frame:place` and `PS2_CALL=frame:addr:gp[:args]`).
Nothing writes `0x10024` yet, so with no setting the game runs as before (toggles off, hooks idle).

**Route.** A host-polled `0x125440` call does not work: run through `call_ee_later` it waits for the disc inside the nested call and
never returns (`[ee] stuck in a game routine … 0x00125440 … pc 0x2CBA58`). Preload is used: while `0x10024` is 1, setup's party
loop takes 4 places (`0x117DC0 slti 3→4`) and the sound-bank loop 4 (`0x117DD4 addiu 2→3`), so the list's 4th word (the first
reserve; the touch, the debug fight and `fight()` already fill it from the order bytes) is loaded as unit 3. Only one reserve can be
preloaded: `0x125440` takes party slots from counter `0x49F084` (gp-0x61EC) only while < 4, and enemies start at unit 4.

**Hiding the reserve** (first frame of the round's party menu): party count `0x49F084` 4→3 (HUD boxes and command input then use
three places, no box drawn over Lang); actor word `0x325240[3]` = 0 and unit 3 flags `+0x12D0` = `0x0401E000` (an empty slot; the
host keeps both); actor `+0x28`/`+0x88` = 120000 (the model is drawn from another list whatever the flags, so it is moved off-stage).

**Command-input signal.** `0x4A3C98` is NOT a command flag (setup writes it too; it stayed 1 through a whole crab battle). The battle's
help-line pointer `0x4A43BC` (gp-0xEB4, rewritten each frame by `0x11A73C`) is: `0x42D280` "SELECT PARTY ACTION" at a round's start,
`0x42D2A8` / `0x42DE18` / `0x42D348` during each member's input, 0 during actions. The switch is made only while it is `0x42D280`.

**Exchange** (place p ↔ unit 3): swap the 0x1560 unit bytes (no pointers into the unit array; only `0x49F018` and one gp word point
at units), set `+0x1444` back to the place's stat block, swap stat blocks p/3, actor words, list words and the order bytes
`0x3FDC9C[p]/[3]`; the incoming actor takes the outgoing one's `+0x20..+0x2F`/`+0x80..+0x8F`, then unit 3 is hidden again.
Unit `+0x1440` (0..4 at load; the game rewrites it; seen since: the unit this one looks at) must travel with the unit: resetting it per place made the member's command
input be skipped.

**Results (headless, worktree build):**
* Fresh Avalon (171) boss battle started like `cheats::fight` from a walking state with 0x10024=1: Maya loaded into unit 3 with her
  model and stat block (`0x417738`), no freeze. Counter back to 3 removes her extra status box.
* Gather Crab (13), switch Sharon→Maya at the first party menu: Maya's status box (1374/289) and **her model** at the command camera,
  Sharon not on stage; battle won, results screen, back to walking (state 0xF). EXP to Lang/Kazan/Maya (+167 each), Sharon +0; HP/MP of
  both kept; order bytes `00 01 02 03 04` afterwards.
* Avalon boss, same switch: Maya gets her command (confirmation lists Lang/Maya/Kazan ATTACK), but in round 1 she is KO'd by Avalon
  before her turn (HP 0 in the dump). Avalon then reached 0 HP, and the battle **hung** afterwards on Lang's camera (frames
  22,000–24,000 unchanged, `0x4A43BC` = 0), so it never got to the results. A switch at round 2 hung the same way when the swapped place's turn came. Not resolved.

**Not done / not verified:**
* A swapped-in member's **Art** was not seen: she was KO'd before acting in the boss fight, and the crab died before her turn.
  So it is still unknown whether her Arts and animations work. The hang above suggests something per-place or per-load-index is
  still wrong for a switched unit once it acts or falls. Next step: `PS2_TRACK` the unit and the battle's action queue around
  the hang, and compare with an unswitched KO.
* Battle Speed 3x together with a switch: not run. Scripted/story battles: not run (a script that writes its own list puts -1 in
  the 4th word, so nothing is preloaded and `swap_battle_place` refuses: by design, but untested).
* Only the first reserve (order byte 3) can be switched in; the second reserve needs a second spare slot, which setup does not have
  (solved in step 6).
* No Settings row, menu or button yet. `0x10024` must be written by the host (e.g. `gameplay_flags` +0x10) once a setting exists.

## Step 3 (2026-12-20): the "hang after a boss win", and the open checks

**The hang is not the switch.** The debug-started Avalon (171) fight never finishes **with the feature off too**, and the dev-build
`ps2run` gives a RAM-identical dump of that run. The `cheats::fight`-style start cannot finish this boss, so the step-2 "hang" says
nothing about the switch. The real story Avalon battle (the owner's quick state) is tested below instead.

**Changes since step 2:**
* The hidden reserve's actor word and flags are now kept in EE RAM at `0x10028`/`0x1002C` (next to the switch), not in host
  variables, so a save state taken mid-battle still has them.
* The battle's own word copy of the list at `0x40CD48` is swapped along with `0x314808`.

**Enemy targeting.** Enemy single targets are picked at `0x282430` (writes enemy unit `+0x12CC` at `0x2826A0`/`0x282730`): a random
place 0..3 that has unit flags `& 0x40000001` set, is not the caster, and whose stat block `+0x6C` lacks bit `0x40000`. Nothing
per-place has to be swapped. Over a long switched Stiel run the enemy picked places 0/1/2/3 6/2/8/3 times; the place-3 picks are
retried because the hidden unit's flags are empty. Step 2's "never targeted" came from a sample that was too small.

**Results (headless, worktree build, `claude-test-frames`):**
* PASS. Switched-in member KO'd: Stiel (191) from `walk.state`, Sharon→Maya at place 1, enemy HP raised. Maya is hit and KO'd (unit
  HP 0). The enemy is then set to 1 HP and dies. The battle reaches state 0xF and the next story scene. EXP: Lang +1136, Kazan
  +1136, Maya (KO'd) +0, Sharon (benched) +0.
* PASS. Battle Speed 3x (`PS2_BATTLE_SPEED=3`) with the same switch: the battle ends (state 0xF). EXP +758 to Lang, Maya and
  Kazan; Sharon +0.
* PASS. Feature off: the story Avalon run from the quick state (`av.state` to frame 16110, Cross every 30 frames) gives an end dump
  **byte-identical** to the main checkout's dev-build `ps2run`. Same result earlier for a debug Avalon fight from `walk.state` to 27000.
* PASS. Switch turned on mid-battle (after setup) on the same story run: no preload, `swap_battle_place` refuses, and the end dump
  differs from dev-build only in the switch byte `0x10025`.
* PARTLY. Maya's moves: captured in the Gather Crab fight (`k4`) as her own model doing her attack animations (a 9-hit chain,
  damage totals 3581 and 3749). No named-Art banner was captured.
* NOT VERIFIED. A story or scripted battle that **starts** with the switch on. The only story state is already past setup, and the
  memory-card route meets no encounters (Item Grabber). Debug-started fights (crab 13, Stiel 191, Bubba 190) all end normally.

## Step 4 (2026-12-21): the player's side: setting, button, menu

**Setting.** Settings > Gameplay > "Party switching" (`settings.ini` `party_switch = on|off`, default off; also in the quick menu's
Gameplay page). `ps2::set_party_switch` holds it; the EE thread writes the switch halfword `0x10024` only **outside** a battle, so it
takes effect from the next battle. Off and never turned on, nothing is written. Turned off again, `0x10024` is put back to 0 at the
next frame out of battle. `PS2_PARTY_SWITCH=1` turns it on for tests.

**Button.** While the setting is on, the battle preloaded a reserve, and no menu is open: "L2  Switch Party" in the game's menu font in
a framed box, top right of the game's picture (the title Update button's drawing: `title_word`, `title_box`, `title_put`). It reads
"Switch next turn" while a request waits. It opens with L2 on a controller (left trigger), keys.ini's L2 keys, or a left click on it.
The game's menu art is read from the disc the first time it is needed in a battle. Not done: drawing it in the game's own command
boxes/banner (the battle HUD's own textures); this uses the settings menu's art instead.

**Menu.** `gamemenu::Page::party` ("Switch Party"): the reserve's line (name, HP, MP; it cannot be chosen) and the three places with
HP/MP (live from the units in battle, `+0x1460/+0x1464`; maximums from the character table `0x3FB7B0`) and "KO". The hand starts on
the first member who can go out. Greyed out with the reason in the help line: no reserve loaded (a battle whose list has no fourth
word, as a script that writes its own list), the reserve KO'd, the setting turned on after the battle began; and Lang (the story's
battles expect him on stage). Choosing a member asks `ps2::request_party_switch(place)` and closes the menu; the EE thread makes the
swap at the round's party menu ("SELECT PARTY ACTION"): at once if it is up, else at the next round's. No turn is used.

**Results (offscreen window, `SDL_VIDEODRIVER=offscreen --window`, test hook `PS2_PARTY_MENU=frame:place` opens the menu and picks the
place's row as the keys would, `PS2_MENU_ASSETS` names the art for a `--disc` run):**
* PASS. Debug-started Stiel (191) fight from the Avalon win: the button shows at the first party menu (frame 16419); the menu opens with
  Maya (reserve) 1374/1374 289/289, Lang greyed, the hand on Sharon; picking Sharon swaps at once; Maya's model takes the command;
  battle won, state 0xF; EXP +758 to Lang, Maya, Kazan, Sharon +0.
* PASS. The menu opened during an action (frame 16800), Kazan picked at 16890: the request waits ("Switch next turn") and is made at the
  next party menu (frame 19360); battle won, EXP to Lang, Sharon, Maya, Kazan +0.
* PASS. A battle whose list has no reserve (`list[3] = -1`): nothing preloaded, no button.
* PASS. Setting off: the story Avalon run (`av.state` to 16110) and a debug Stiel fight (to frame 20000) give end dumps byte-identical
  to the main checkout's dev-build `ps2run`.
* NOT VERIFIED. A KO'd reserve greyed out: a reserve at 0 HP before the battle is loaded with 1 HP, so it could not be produced.
  Mouse click and the controller's L2 were not driven (offscreen, no pad); whether the game itself uses L2 in battle was not checked
  (the button does not keep L2 from the game).

## Step 5 (2026-12-29): scrambled models, and the button only on the party menu

**Scrambled model when a switched-in member attacks: fixed.** While the party menu is up, the game already reads the first attacker's
motions (`0x129858`: `data/battle/plyNNb.mov` and that member's effects and sounds) and keeps the place they are for in `0x4A42A4`
(gp-0xFCC, -1 none). At the attack it only compares the place, so after a switch in that place the member coming in was drawn with the
motions of the one who went out. It showed with one switch too, whenever the switched place acted first. `swap_battle_place` now calls
the game's own `0x12AB60` when the place matches: it sets the word to -1 and drops what was read or queued, and the game reads the right
files when the attack starts.

**Switched-in member runs on the spot and strikes the air: fixed.** Each battle actor carries its place number at `+0xAE` (s16); its
movement (`0x11C6C8`) finds its unit through it. The switch exchanged the units and the actor pointers but not this number, so the member
who went out ran to the enemy from off-stage while the one attacking stayed put, and weapon trails, hit effects and the Art banners were
missing. `swap_battle_place` now exchanges it. (`+0xAC` is the model's own number and stays with the actor.)

**Mystic of a switched-in member: fixed.** Setup loads the party's Mystics as units 10 and up from the list at `0x314848`; the table at
`0x419CF8` (one word per place, -1 none) says which of them a place calls. The routine that fills both (`0x26B6C4`) covers three places, so
the reserve's Mystic was not loaded, and Sharon's Thunderbolt Bow played its motions on Galea's model. The toggle at `0x26B84C`
(`port/legaia2.toggles`, under `0x10024` like the preload) makes it four, and `swap_battle_place` exchanges the two table words.
A save state taken in a battle that began before this has no Mystic for the reserve: the wrong model shows, nothing stops.

**Button.** Drawn, and L2 and the click taken, only while the help line is "SELECT PARTY ACTION". A switch is therefore always made at
once from the player's side, and the "Switch next turn" text is gone. The box is widened to both sides, so it is centred under AUTO.

**Results (Gather Crab, from a card save at the Demiurge Tower):**
* PASS. Sharon into place 2, AUTO chosen 140 and 3 frames after the switch: her own attack animations and Arts (Peach Surprise,
  Crescent Hee). Before the fix the same run was scrambled.
* PASS. Two switches (Sharon into place 1, then Maya into place 2): Maya's Inferno and Toxic Cloud with her own model; the battle ends in
  state 0xF.
* PASS. The switch made through the menu in a window (`PS2_PARTY_MENU`); the button goes when BATTLE or AUTO is chosen.
* PASS. Distance from attacker to enemy, closest during the attack: 9,739 without a switch; 34,759 (never moved) switched before the
  place number fix; 10,539 after it (Sharon into 2; Sharon into 2 then Kazan into 1), 13,709 (Kazan switched out and back in).
* PASS. Mystics: unit 13 is loaded (Arrode, model 210); Sharon in place 0 calls Arrode; Kazan switched out of place 2 and into place 0
  calls Deva; Lang's Galea unchanged. With the switch off, main memory at the first party menu is byte-identical to the build before.
* NOT VERIFIED. L2 on a real controller and a mouse click.

## Step 6 (2026-12-29): the second reserve

There are 20 units: 0 to 3 party, 4 to 9 enemies, 10 to 19 Mystics. Setup fills at most four enemy places (the list at `0x3147C8`), so unit 9
is free, and it has a stat block (ten blocks). The fifth party place is loaded there: setup's party loop covers five words of the list (the
host writes the fifth at `0x314818` from the order's fifth byte, -1 when the fourth word is not the order's, as in a script's list), and at
that one call of the loader `0x125440` the unit number is 9 and the party count stays 4 (toggles at `0x125534`, `0x12553C`, `0x125558`,
the last two conditional on the count `0x49F084` being 4). The stat block routine `0x290F48` takes units above 3 for enemies; while gp-0xE80
(the place being loaded) is 4 it looks unit 9 up in the party list (`0x290FC0`, `0x290FD0`). Without that Ayne had level 1 and 1 HP. Ayne has no
Mystic in `0x26B6C4`. The hidden unit's actor and flags are kept at `0x10030`/`0x10034`. A sixth enemy called in during a battle would take
unit 9; the switch then refuses that reserve (its actor word is no longer 0).

Unit `+0x12CC` changes during a battle (4 at load, 2 seen after a Mystic): it does not say whether a unit is a party member.

**Results (test fights from the Demiurge Tower save):** Ayne in through the menu with LV 53, HP 2791/3405; an 11-hit chain ending in Full Impact;
both reserves in at once, battle won, EXP to Ayne; out and back in across two rounds; loaded without trouble against Avalon, Bubba, Stiel, four
Gather Crabs and four Avalons. NOT VERIFIED: a battle that calls in more enemies, story battles that start with the switch on.

The reserves waited at z 120000, which an open field shows behind the enemies (seen by the owner, 2026-12-29). They now wait at 1.0e8, less than
a pixel tall. The new distance was tested on the forest stage only.

## Step 7 (2026-12-31): parties of one and two

The loader `0x125440` numbers a party unit by the count so far (`0x49F084`). With Party size 1 or 2 the count is 1 or 2 when the fourth place
is loaded, so the reserves went into units 1 and 2 and fought as members that the party list (`0x314808`) does not have. Seen by the owner:
two blank panels with LV 0 on the results screen, the EXP divided by three, no Switch Party button.

The toggles now go by the place being loaded (gp-0xE80, `0x4A43F0`), not by the count: at place 3 the count is taken as 3 (`0x125530`), so the
unit is 3; at place 4 the unit is 9 (`0x12553C`) and the count stays (`0x125558`). The count is then 4 whatever the party's size, and the host
(`system.cpp`, `keep_reserve_hidden`) puts back the number of the list's first three places that are filled.

**Results (test fights from the Demiurge Tower save, Gather Crab, to the end of the battle):**
* PASS. Party size 1: Lang alone, the button shows, one panel, all the EXP. The build before showed the owner's screen.
* PASS. Party size 2, without a switch and with Sharon switched into place 1: two panels, party order 0 3 2 1 4 afterwards.
* PASS. Party size 3 with Ayne switched into place 2: order 0 1 4 3 2 afterwards, and the field menu lists Lang, Maya, Ayne.
* PASS. Party size 1 with Sharon first in the order, Ayne switched into place 0: Ayne fights, gets the EXP and is first afterwards.
* PASS. Party size 1 against Avalon: loads, one member, both reserves hidden (not played to the end).
* NOT VERIFIED. Story battles with a small party.
