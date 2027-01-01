# Making mods for Mystics

A Mystics mod is a folder. It can replace any of the game's files (models, maps, sounds, music, voices, text and data tables), replace textures with PNGs, change gameplay settings, and write game data to emulated EE RAM. Mods are read when the game starts. They never change your disc image, your settings or your saves on disk: turn a mod off, restart, and the game is as it was.

Each player builds Mystics from their own disc image, and a mod is made for one version of the game: USA (SLUS-20414) or PAL (SLES-50891).

- [Install, enable and order mods](#install-enable-and-order-mods)
- [The Mods page](#the-mods-page)
- [Make a mod: the folder and mod.ini](#make-a-mod-the-folder-and-modini)
- [Replace game files](#replace-game-files)
- [Gameplay settings](#gameplay-settings)
- [Replace textures](#replace-textures)
- [Patch game data in RAM](#patch-game-data-in-ram)
- [Conflicts, dependencies and versions](#conflicts-dependencies-and-versions)
- [When a mod fails](#when-a-mod-fails)
- [Package and share a mod](#package-and-share-a-mod)
- [Example mods](#example-mods)
- [Limits](#limits)

## Install, enable and order mods

Mods live in `userdata/mods/` next to the game executable. To install one, unpack it so that its folder sits directly in there:

```text
userdata/
  mods/
    enabled.txt
    easy-battles/
      mod.ini
    my-music/
      mod.ini
      files/
        sndat/
          bgm01
```

Folder names can use letters, digits, `_` and `-`. A mod's folder name is its id: other mods name it that way.

Turn mods on and off on the in-game [Mods page](#the-mods-page), or by editing `userdata/mods/enabled.txt` (one folder name per line, `#` starts a comment). A change is used from the next start.

The order of `enabled.txt` is the priority: **the first mod listed wins**. When two mods replace the same game file, the higher one's file is used. When they set the same gameplay setting, the higher one's value is used. When they patch the same RAM, the higher one writes last. A mod turned on from the Mods page goes to the end of the list; move lines in `enabled.txt` to change the order.

Start the game with `--no-mods` (or `PS2_DISABLE_MODS=1`) to start once without any mod. The list stays as it is.

## The Mods page

Settings → **Mods** lists every mod folder, enabled ones first in priority order. It is drawn by the game in its own menu style and works with a controller, the keyboard or the mouse.

| Control | What it does |
| --- | --- |
| Left / Right on a mod | Turns it on or off for the next start. `enabled.txt` is rewritten, and its comments are kept. |
| Cross / Enter on a mod | Opens the mod's page: author, version, status, what it changes, its full description and any problem. |
| Refresh | Reads the mods folder again, for mods added or removed while the game runs. |
| Open the mods folder | Opens `userdata/mods/` in your file manager. |
| Circle / Escape | Back. |

The grey note after each mod says where it stands:

| Note | Meaning |
| --- | --- |
| active | Loaded in this run. |
| inactive | Off, and not loaded. |
| next start | Turned on or off since the game started. The change is used when the game starts again. |
| conflict | It conflicts with a mod higher in the list, so it was left out. |
| needs a mod | A mod it requires is missing, too old, off or cannot load. |
| incompatible | Made for another game or another version of Mystics. It cannot be turned on. |
| broken | Its `mod.ini` or its files have a mistake. It cannot be turned on. |
| failed | It loaded, but the game could not use part of it (for example a file name the disc does not have). |

A mod that cannot load can still be turned off. The help line and the mod's page say why it did not load.

## Make a mod: the folder and mod.ini

A mod folder holds any of these:

| In the folder | What it does |
| --- | --- |
| `mod.ini` | Name, author, version, description and compatibility. Also `[files]` and `[settings]` sections. Optional, but recommended. |
| `files/<folder>/<file>` | Game files served in place of the disc's. See [Replace game files](#replace-game-files). |
| `textures_index.tsv` and images | Texture replacements. See [Replace textures](#replace-textures). |
| `patches.txt` | RAM writes. See [Patch game data in RAM](#patch-game-data-in-ram). |

A folder without `mod.ini` still works: its name is its folder name and it has no version or requirements.

`mod.ini` is plain text in UTF-8. Lines are `key = value`; `#` or `;` at the start of a line makes a comment.

```ini
[mod]
name = Peaceful Roads
author = Your Name
version = 1.2.0
description = No random battles, on top of Easy Battles.
game = SLUS-20414
mystics_min = 0.1.7
mystics_max = 0.9
requires = easy-battles >= 1.0, other-mod
conflicts = hard-battles

[files]
sndat/bgm03 = music/calm.bin
voicar01/3ky_ar02 = game:voicar01/3ky_ar03

[settings]
random_encounters = off
```

| `[mod]` key | Meaning |
| --- | --- |
| `name` | Shown on the Mods page. Default: the folder name. |
| `author` | Shown on the mod's page. |
| `version` | Numbers with dots, like `1.2.0`. Other mods can require a version or newer. |
| `description` | One or two sentences. The Mods page's help line shows the first 50 or so letters, and the mod's page shows all of it. |
| `game` | The disc's serial: `SLUS-20414` (USA, also when the line is missing) or `SLES-50891` (PAL). Mods with only textures and settings work in both versions. One with patches or game files works only in its own and is marked incompatible in the other. |
| `mystics_min`, `mystics_max` | The oldest and newest Mystics version the mod works with, like `0.1.7`. Builds between releases (no version tag) accept every range. |
| `requires` | Mods that must be installed and enabled, separated by commas, each optionally with `>= version`. |
| `conflicts` | Mods that must not load together with this one, separated by commas. |

Unknown keys or sections are reported as mistakes, so a typo does not go unnoticed. The menu draws with the game's own font, so keep names and descriptions to plain English letters, digits and basic punctuation.

## Replace game files

Almost everything Legaia 2 loads comes from its packed file system (FS.DIR with FS.BIN): character and enemy models, field maps, battle data, sounds, music, voices, event scripts and the text in them. A mod can serve any of these files in place of the disc's. The game reads the replacement exactly as it would read the original, so the replacement must be in the game's own format.

1. List the game's files and extract the ones you want to edit with the tool in this repository. It only reads your disc image.

   ```sh
   python3 tools/legaia2_files.py list "disc/Legaia 2 - Duel Saga (USA).iso"
   python3 tools/legaia2_files.py list "disc/Legaia 2 - Duel Saga (USA).iso" --folder sndat
   python3 tools/legaia2_files.py extract "disc/Legaia 2 - Duel Saga (USA).iso" originals --folder sndat
   ```

   Names are printed as `folder/file`, in lower case. A name used twice in one folder appears as `file~2` for the second. Extracted files are whole sectors long (a multiple of 2048 bytes), as the game reads them.

2. Edit the file with a tool that knows its format.
3. Put it in your mod as `files/<folder>/<file>`, for example `files/sndat/bgm03`, or list it in `mod.ini`:

   ```ini
   [files]
   # a file of the mod, any name and folder
   sndat/bgm03 = music/calm.bin
   # another of the game's own files
   voicar01/3ky_ar02 = game:voicar01/3ky_ar03
   ```

   Comments go on their own lines. A `game:` line needs no file at all, so a mod can rearrange the game's own data without shipping any of it.

A replacement may be larger or smaller than the original, up to 128 MB per file. The game loads it into memory, so a file much larger than the original can run past the space the game set aside for it. Test larger files thoroughly.

If a folder name appears more than once in the index (`batt_dmy` does), a replacement applies to every copy. With the Japanese voices on (Settings → Gameplay → Voices), a mod's voice file replaces the Japanese one of that name.

## Gameplay settings

`[settings]` in `mod.ini` sets gameplay values for the run. The player's own choices in Settings are kept in `settings.ini` and come back when the mod is turned off.

| Key | Values |
| --- | --- |
| `exp_multiplier` | `0` to `10`, decimals allowed (`0.5`, `2`). The EXP each character gets from a battle. |
| `always_escape` | `on` or `off`. Running from a battle always works. |
| `random_encounters` | `on` or `off`. |
| `party_size` | `1`, `2` or `3` members in battle. |

For stats, items and enemies, replace the game files that hold them ([Replace game files](#replace-game-files)) or patch them in RAM ([Patch game data in RAM](#patch-game-data-in-ram)).

## Replace textures

1. Set **Renderer** to **Vulkan** (on Windows also Direct3D 12): Fast shows replaced textures but cannot write the dump. Start Mystics with `PS2_TEX_DUMP` pointing to an empty directory, then visit the menu or area whose textures you want to change.

   Linux

   ```sh
   PS2_TEX_DUMP=texture-dump ./Legaia2
   ```

   Windows PowerShell

   ```powershell
   $env:PS2_TEX_DUMP = "texture-dump"
   .\Legaia2.exe
   Remove-Item Env:PS2_TEX_DUMP
   ```

2. Close the game and open the dump's `textures_index.tsv`. Find the texture by inspecting its PNG. A PNG can be a sheet of several icons or text glyphs, so keep its layout and transparency when drawing your replacement.
3. Put your replacement PNG in your mod folder. Keep the original dimensions or scale both axes by the same factor of 2, 4, or 8.
4. Copy just the matching index row to your mod's `textures_index.tsv`. Keep the original texture key, width, and height. Set the timestamp and file size to zero and change the last column to the path of your replacement inside the mod folder. Separate the six fields with tabs.

   ```text
   # key_hex	width	height	mtime_ns	size_bytes	rel_path
   YOUR_TEXTURE_KEY	256	128	0	0	images/menu.png
   ```

   Replace the example key and dimensions with the values from your dump. Paths are relative to the index. Use forward slashes on both platforms.

5. Enable the folder, restart, and revisit the same area. Texture mods load independently of the **HD textures** option, which still controls the legacy pack in `userdata/textures/`. Enabled mods are checked before that pack. They work with every GPU renderer. The game's own texture shows for a moment until the file has been read.

An existing PCSX2 pack can be converted with `port/map-textures.py` and the matching original texture dumps. See [Mods and HD textures](../README.md#mods-and-hd-textures).

## Patch game data in RAM

Create `patches.txt` in your mod folder. Each data line has four space-separated fields.

| Field | Accepted values |
| --- | --- |
| Timing | `boot` runs once before the game starts. `frame` runs on every vertical blank. |
| Address | A hexadecimal physical EE RAM address from `00000000` through `01FFFFFF`. Use an address aligned to the write size. |
| Width | `1`, `2`, `4`, or `8` bytes in decimal. |
| Value | Hexadecimal data that fits the write size. |

Use `#` for full-line or inline comments. For example, the form for writing a one-byte value of `01` each frame is `frame ADDRESS 1 01`. Replace `ADDRESS` with the verified address of a game data field for the USA build. Stock PCSX2 patch files use a different format. Writes to translated executable instructions do not replace the compiled code.

Test data patches with a copy of your memory card. A mod can change state the game later saves.

## Conflicts, dependencies and versions

Mystics works these out at every start, and again on the Mods page's Refresh, in this order:

1. **Each mod on its own.** A mistake in `mod.ini`, a missing file it names, or nothing to load marks it *broken*. A `game` other than SLUS-20414, or a Mystics version outside `mystics_min`–`mystics_max`, marks it *incompatible*.
2. **Conflicts.** Going down `enabled.txt`, a mod that conflicts with one already accepted is left out (*conflict*). It does not matter which of the two declares the conflict. The higher mod always stays.
3. **Dependencies.** A mod whose `requires` names a mod that is not installed, older than the version asked for, not enabled, or unable to load is left out (*needs a mod*). This repeats until nothing changes, so a chain of requirements falls together.
4. **Overlaps without a declared conflict.** When two loaded mods replace the same game file, the higher one's file is used and the log says which one was left out. Settings and RAM patches follow the same priority.

A mod left out never stops the game: the others load, and the game starts.

## When a mod fails

The startup log (`userdata/logs/`) has a `[mods]` line for each mod. It says whether the mod loaded and, when it did not, why:

```text
[mods] enabled Easy Battles 1.0 (settings)
[mods] skipped no-encounters: needs Easy Battles, which cannot load
[mods] skipped broken-mod: mod.ini line 4 has no =
[mods] my-music: sndat/bgm99 is not a file of the game (tools/legaia2_files.py list)
[mods] 2 of 4 mods loaded from .../userdata/mods
```

The same reason is shown on the Mods page. An invalid `patches.txt` line skips that mod with its line number. A game file name the disc does not have, or a file that cannot be read, is skipped and the mod is marked *failed*; its other files still load.

## Package and share a mod

1. Give it a `mod.ini` with `name`, `author`, `version`, `description` and `game = SLUS-20414`, and the Mystics versions you tested in `mystics_min` (and `mystics_max` if a newer one is known to break it).
2. Zip the mod's folder itself, so unpacking it into `userdata/mods/` gives `userdata/mods/<your-mod>/mod.ini`.
3. Raise the version each time you share a change, so mods that need yours can ask for it.

Share only what you made and have the right to share. Leave out the game disc, game files extracted from it that you did not change, the executables, memory cards and save states. Where a mod only moves the game's own files, use `game:` lines so it ships no game data at all.

## Example mods

[docs/example-mods/](example-mods) has working examples. Copy any of them into `userdata/mods/` to try them.

| Folder | Shows |
| --- | --- |
| `easy-battles` | Gameplay settings, and a conflict with `hard-battles`. |
| `hard-battles` | The other side of that conflict. |
| `no-encounters` | A dependency on `easy-battles >= 1.0`, and a minimum Mystics version. |
| `swap-voices` | Replacing game files with others of the game's own (`game:` lines). |
| `texture-template` | The layout of a texture mod, to fill in from your own dump. |
| `patch-template` | The layout of a RAM patch mod. |

## Limits

- Changes need a restart. The game has its files and settings loaded once it runs; the Mods page records the change and says *next start*.
- Replacement files must be in the game's own formats. Mystics does not convert images, models or audio into them. Converters for the game's formats are not part of Mystics yet.
- New content (new maps, characters or items) is possible only by replacing existing files and data, since the game's index of files and its tables have a fixed set of entries.
- Only the files in the game's packed file system (what `tools/legaia2_files.py list` shows) can be replaced. The boot program is translated into native code at build time, so its code cannot be modded; its data in RAM can be patched.
- Texture replacements need a GPU renderer.
- RAM patches write fixed addresses, which differ between the USA and the PAL disc (GAME_PATCHES.md, "The PAL version"). They are not checked against what the game is doing.
- A save state holds whatever game data was in memory when it was made. Files the game loads after the state is loaded come from the mods enabled now. Start from a memory card save to test a mod's files cleanly.
