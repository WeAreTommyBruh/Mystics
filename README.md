# Mystics
Mystics is a fan-project static recomp of Legaia 2: Duel Saga made with [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp). This translates the compiled code of legaia 2 to C++. This is separate from the deprecated [Legaia2-Decomp](https://github.com/WeAreTommyBruh/Legaia2-Decomp) (More details on that soon). This is for now an early community playtest so expect bugs.

![image](legaia2_collage_2.png)

# How to Setup?
No game files or built game are uploaded here. You build the game yourself from your own legal copy of the USA disc (SLUS-20414).

1. Download this repo (`git clone https://github.com/WeAreTommyBruh/Mystics.git`, or the source zip from the release).
2. Put your disc image (`.iso`) in the `disc` folder.
3. Run the build script for your system. It takes about 10-30 mins depending on your pc.
4. When it finishes the game is in the root of the folder: run `Legaia2` (Linux) or `Legaia2.exe` (Windows).

### Linux
Install what the build needs (Debian/Ubuntu):
```bash
sudo apt install git clang cmake ninja-build python3 gcc g++ curl p7zip-full libx11-dev libxext-dev libwayland-dev libxkbcommon-dev libpulse-dev libasound2-dev libudev-dev
```
Then run:
```bash
./build.sh
```

### Windows
Double-click `build-windows.bat`. The first time it installs what the build needs with winget (llvm-mingw, CMake, Ninja, Python, Git for Windows, 7-Zip), then builds the game.

- Dont share or upload the built game, its made from the game's own code. Everyone needs their own copy.

### Android (experimental)
**Dev build only for now:** this is not in a release yet. Tested on one phone (Snapdragon 888): it boots through the logos to the intro with touch controls, but runs well below 60 fps.

Build on Linux after `./build.sh` has run once. You need the Android SDK with `platforms;android-34`, `build-tools;34.0.0` and `ndk;27.2.12479018`, plus JDK 17. No Gradle is used.
```bash
ANDROID_HOME=~/Android/Sdk JAVA_HOME=/path/to/jdk-17 port/android/build-apk.sh
```
This makes `Mystics-arm64.apk`. Install it on a 64-bit phone with Android 9 or newer and Vulkan. The first time you open the app, tap **Choose disc image**, pick your `.iso` and wait for the copy to finish, then tap **Continue**. The app checks that it is the right disc. After that, the app goes straight to the game.
- On-screen controls: D-pad (also moves the left stick), the four face buttons, L1/L2/R1/R2, Select, Start and Menu (Settings). A game controller hides them until you touch the screen again.
- It starts at the console's own resolution (Settings → Display → "Native (fastest)") for weaker phones.
- Leaving the app pauses the game and saves the memory card.
- Like the PC build, the APK holds the game's own code: dont share it.

## Checking for updates

The Windows and Linux builds check GitHub at startup. Open **F1 → Updates** to check again or change the saved **Update channel**.
**Stable** checks published releases. **Dev build** follows the latest source on `main` and shows when it differs from your build.
Use **Open source page** to get the selected source and rebuild with your disc. The checker uses `curl`.

## Gameplay settings

Open **Settings > Gameplay** to switch **Random encounters** off or **Always escape** on, or to set an **EXP multiplier** (0x to 10x, in 0.1x steps up to 1x). At 0x characters earn no battle EXP. Ra-Seru EXP uses its own reward. Changes apply during play and are saved between launches. Scripted encounters still occur, and Always escape applies to battles that allow escape.

**Button icons** under **Settings > Display** shows Xbox buttons in the game: the face-button icons become A, B, X and Y, the L1/R1 badges become LB/RB, the camp's SELECT badge becomes VIEW, and menu, story and minigame text names VIEW, MENU, LB, RB, LT, RT and A instead of SELECT, START, L1, R1, L2, R2 and X. It takes effect the next time the game starts.

**Menu size** under **Settings > Display** sets how big the settings menu is drawn: Auto (the default) sizes it from the window's height. To resize it, drag the grip in the menu's bottom-right corner, use Ctrl + mouse wheel or Ctrl + plus / minus (quarter steps), or change the entry; Ctrl + 0 goes back to Auto. The menu never grows past what fits in the window. The size is saved.

**Lang** under **Settings > Gameplay** (experimental) moves Lang to the reserve so the active party can be any three of the others, or brings him back. The game's own ORDER menu can swap Lang too. The field still shows Lang walking.

**Party size** under **Settings > Gameplay** sets how many members fight: 3 (all, the default), 2 or 1 (solo). The first members of
the party order fight; the others sit the battle out and stay in the party (saves keep everyone). It applies from the next battle.
Story battles that choose their own party keep it.

**Rainbow Lang** under **Settings > Gameplay** makes Lang shimmer through the colours of the rainbow, in the field and in battle. It only changes how he looks and switches on and off at once.

**Voices** *(dev build only for now)* under **Settings > Gameplay** switches the voices to Japanese, from your own copy of the Japanese disc (Legaia Duel Saga, SCPS-15020). Put its `.iso` in the `disc` folder next to the US one; nothing from it is copied. The change applies the next time the game starts.

**Debug and cheats** in **Settings** can:
- teleport to any area of the game, or to any map of the area you are in;
- start any boss fight (119 of them, story bosses and the arena's) right where you stand;
- change a character's HP, MP and stats, or max them out;
- restore the party, and set your money;
- give any item, weapon or piece of equipment (1 to 99 at a time, or a whole group).

Highlight HP, MP, a stat, Money or How many and type the exact value. Press Enter to apply it or Esc to cancel. Setting HP or MP changes the maximum and fills it.

Teleporting and boss fights work while you walk about, and leave the story where it is. After a boss fight you are back where you were.

**Rename characters** under **Settings > Gameplay** renames any party member at any time. Type the new name (up to 6 letters) and press Enter. On a controller, Up and Down change the last letter, Right adds a letter, Left removes one, and Cross confirms. The new name is part of your save the next time you save.

## Mods

**Dev build only for now:** this is not in a release yet.

Mystics loads enabled texture replacements and EE data patches from `userdata/mods/`. See the [modding guide](docs/MODDING.md) to install or make a mod.

## Graphics effects

**Smooth motion (120 Hz+)** under **Settings > Graphics** shows extra in-between frames on a 120 Hz or faster screen (one at 120 to 165 Hz, up to three at 240 Hz), made from the motion between the game's own 60 frames. Legaia 2 itself always runs at 60. It needs VSync and a GPU renderer, pauses during speed-up, and fast effects can smear a little.

**Ambient occlusion** and **Depth of field** *(dev build only for now)* under **Settings > Graphics** read the game's depth buffer. Ambient occlusion adds soft shadows where 3D surfaces meet (around rocks, plants and the characters' feet). Depth of field blurs what is far from the middle of the view, where the party stands, and keeps menus, text and battle panels sharp. Both need a GPU renderer and cost some speed (on a desktop at 1080p with both on, the uncapped frame rate fell by about a quarter, still far above 60).

**Real-time lighting** *(dev build only for now)* under **Settings > Graphics** adds directional highlights and shading to visible 3D surfaces. The light follows the camera and uses the game's depth buffer. It starts off by default, switches live, and needs a GPU renderer.

## HD texture packs

Place the pack's `textures_index.tsv` and PNG files in `userdata/textures/` beside the game executable. Keep the relative file paths listed in the index. In the game's settings, turn **HD textures** on and restart. Texture packs require a GPU renderer and use the PS2-Native-Recomp texture index format, with PNG replacements at 2×, 4×, or 8× the original dimensions.

### Convert a PCSX2 texture pack

Install Pillow for Python, then run:

```sh
python3 port/map-textures.py "path/to/replacements/pack" "path/to/PCSX2/dumps" "path/to/native-dump/textures_index.tsv" converted-pack
```

Enable texture dumping in PCSX2 to capture the original PNGs. For the native game, launch with `PS2_TEX_DUMP=path/to/native-dump ./Legaia2 --dev`. Visit the same areas in both games with replacement loading disabled. You can pass several native index files before the output folder and repeat `--extra-pcsx2-dumps PATH` to search additional original dump folders.

The converter matches the visible pixels of original dumps and writes the compatible replacements and index into a new directory. Read `mapping-report.tsv` for missing originals, unmatched textures, and conflicting replacements. Copy the converted PNGs and index into `userdata/textures/` to use the mapped portion.

# What about other versions?
I decided to do SLUS-20414 since most of the community is from USA. I will research PAL and JAPANESE versions once the recomp gets to a decent or good state.

# Why recompile instead of emulation?
Because static recomps has more potential than emulation. It will be much more easier to mod the game and add anything you may want and this is one of the games of where it needs quality-of-life improvements. Its also running natively on systems so this means you can reach up to 240+ fps,easier to add reshade and more.

# Is this better than pcsx2?
For now no, So keep playing on emulation or real hardware.

# Hardware tested on
This has only been tested on my main pc which is a
- RYZEN 5 3400G
- RX 5600 XT
- 24GB RAM
- MSI MPG B550 GAMING PLUS
- DEBIAN 13


## [Contributors](https://github.com/WeAreTommyBruh/Mystics/graphs/contributors)
- [WeAreTommyBruh](https://github.com/WeAreTommyBruh) - project lead, testing
- [Claude](https://claude.com/claude-code) (Anthropic's AI, through Claude Code) - recomp work, build scripts, widescreen and settings features, docs
- [Codex](https://github.com/openai/codex) (OpenAI) - title menu fixes, HD texture pack support and conversion, encounter and escape settings
- Built on [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) by exoteric33, itself built on [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp) by Samir Nuri
