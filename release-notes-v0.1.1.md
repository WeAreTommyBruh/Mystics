# v0.1.1 Early Community Playtest

This is the second playtest release of Mystics, a static recomp of Legaia 2: Duel Saga (USA, SLUS-20414) made with [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp).

> [!WARNING]
> **This is EXPERIMENTAL.** Expect bugs, crashes and stuff looking off. Make backups of your memory card before playing on it. For now if yous want the game in a good state keep playing on pcsx2 or real hardware.

# How to Setup?
No game files or built game are uploaded, you build the game yourself from your own legal copy of the USA disc. Full steps are in the [README](https://github.com/WeAreTommyBruh/Mystics#how-to-setup).

1. Download the source zip below (or `git clone https://github.com/WeAreTommyBruh/Mystics.git` and check out the `v0.1.1` tag).
2. Put your disc image (`.iso`) in the `disc` folder.
3. **Linux:** run `./build.sh` (install the packages listed in the README first). **Windows:** double-click `build-windows.bat`, it installs what it needs the first time.
4. This takes about 10-30 mins depending on your pc. When it's done run `Legaia2` (Linux) or `Legaia2.exe` (Windows) in the root of the folder.

- NOTE: The Windows game has only been tested through wine on debian 13, and `build-windows.bat` hasnt been run on a real Windows pc yet.
- If you're updating from v0.1, copy your `userdata` folder across to keep your saves and settings.

# New stuff
- **FSR upscaling** (AMD FSR 1) as its own setting, for a sharper picture at high resolutions.
- **Anti-aliasing**: Off, FXAA, SSAA or SSAA + FXAA.
- **Save anywhere**: SAVE in the field menu is never greyed out, so you can save anywhere, not just at save spots.
- **Boss HP bars**: bosses show their HP bar under their name like normal enemies do.
- **Random encounters** On/Off. Scripted and story battles still happen.
- **Always escape**: Run always works in battles that let you run.
- **HD textures**: load a texture pack from `userdata/textures/` (needs a GPU renderer, used after a restart). `port/map-textures.py` converts PCSX2 texture packs, see the README. Only part of a PCSX2 pack converts for now.

# The F1 menu
New lines in the settings menu (F1, or hold **Select and press Start** on a controller). Everything gets saved to `userdata/settings.ini`.
| SETTING | WHAT IT DOES |
| ------------- | ------------- |
| FSR upscaling | On or Off |
| Anti-aliasing | Off, FXAA, SSAA, SSAA + FXAA |
| HD textures | On or Off, used after a restart |
| Random encounters | On or Off |
| Always escape | On or Off |

# Bugs fixed
- Anti-blur now also removes the TV-style averaging of the two fields, so the picture is fully sharp.
- Fixed the picture shaking up and down by half a line with Anti-blur on.
- Widescreen UI: the Select Enemy name boxes no longer get pinned to the left edge by the hand cursor.
- Widescreen UI: the Arts list in battle is no longer pinned to the right edge.
- Widescreen UI: the banner at the top of battles keeps its 4:3 shape and is no longer stretched.

# Known issues
- Battles and later parts of the game are still mostly untested. Battle screens beyond Command, Arts and Select Enemy havent been checked in widescreen.
- The world map has a thin strip at the top that may look off with the widescreen UI.
- The game is drawn at up to 4x its own resolution and runs at the PS2's frame rate, no 60+ fps yet.
- Controller buttons cant be rebound yet (keyboard and mouse can).
- Direct3D 12 on windows needs Microsoft's dxcompiler.dll and dxil.dll next to the exe. Auto uses Vulkan.

Please report any bugs yous find with screenshots and what you were doing when it happened.

Dont share or upload the built game, its made from the game's own code. Everyone needs their own legal copy.
