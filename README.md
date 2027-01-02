<p align="center">
  <img src="docs/banner.png" alt="Mystics" width="640">
</p>

<p align="center">
  A fan-made PC port of <b>Legaia 2: Duel Saga</b> (PS2), made by turning the game's code into C++.
</p>

---

## What is this?

Mystics turns the PS2 game's own code into a program that runs natively on your PC, without an emulator.
It is built with [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp).

- It is an **early community playtest**, so expect bugs.
- It is separate from the old [Legaia2-Decomp](https://github.com/WeAreTommyBruh/Legaia2-Decomp) project.
- For now PCSX2 or a real PS2 is still the better way to play the whole game.

![Screenshots](legaia2_collage_2.png)

## What you need

- Your own copy of the **USA disc** (SLUS-20414) as an `.iso` file. The **PAL disc** (SLES-50891) works too, in the
  [Devbuild](#devbuild) only for now.
- A PC with Windows or Linux and a graphics card with Vulkan or DirectX 12.

No game files are included here. You build the game yourself from your disc.

## How to install

1. Download this project: `Mystics-<version>-Windows-x64.zip` or `Mystics-<version>-Linux-x64.tar.gz` from the
   [latest release](https://github.com/WeAreTommyBruh/Mystics/releases), or
   `git clone https://github.com/WeAreTommyBruh/Mystics.git`
2. Put your `.iso` in the `disc` folder.
3. Run the build for your system (below). It takes about 10 to 30 minutes.
4. Start the game: `Legaia2.exe` on Windows, `Legaia2` on Linux. It is in the main folder.

**Windows:** double-click `build-windows.bat`. The first time, it downloads the tools it needs (about 300 MB) into the Mystics folder.

**Linux (Debian/Ubuntu):** install the tools, then run the build:

```bash
sudo apt install git clang cmake ninja-build python3 gcc g++ curl p7zip-full libx11-dev libxext-dev libwayland-dev libxkbcommon-dev libpulse-dev libasound2-dev libudev-dev
```

```bash
./build.sh
```

**PAL disc** (Devbuild only): with only the PAL `.iso` in `disc`, the same build makes `Legaia2-PAL` (`Legaia2-PAL.exe` on Windows). With
both discs there, `./build.sh` makes the USA game and `./build.sh --pal` the PAL one (Windows: `build-windows.bat --pal`). Both can stay in the
same folder. They share settings and mods, and each has its own saves.

> **Please don't share or upload the built game.** It contains the game's own code, so everyone needs to build it from their own disc.

## Settings

Open the settings from **SETTINGS** on the title screen, or from **Settings** at the bottom of the game's own CONFIG page. While walking around the field, **F1** (or Select + Start on a controller) opens **Debug & cheats**, which has a Settings row too. Everything is saved between launches. **Esc** closes the game.

*(dev build only)* means the feature is not in a release yet. See [Devbuild](#devbuild) to get it.

### Gameplay

| Setting | What it does |
|---|---|
| Random encounters | Turn random battles off. Story battles still happen. |
| Always escape | Running away from a battle always works (when the battle allows it). |
| EXP multiplier | Earn 0x to 10x the normal battle EXP. |
| Party size | Fight with 3, 2 or 1 member. The others sit out but stay in your party. |
| Solo battles / Duo battles | Quick on/off rows for Party size 1 and 2. Off goes back to 3. |
| Lang | Move Lang to the reserve so any three others can fight *(experimental)*. |
| Camera | **Game**, or **Third person**: an over-the-shoulder view on the field (see below). *(dev build only)* |
| Native loading | Load at your PC's speed instead of the PS2 disc drive's. On by default. |
| Battle Speed | Battles at 1x, 2x or 3x. Choosing commands stays at 1x. |
| Skip Arts | Press L3 (X on the keyboard) to skip an Art or a story scene. Hold to keep skipping. *(dev build only)* |
| Party switching | A Switch Party button (L2) in battle: swap in either reserve member. |
| Rename characters | Rename any party member at any time (up to 6 letters). |
| Rainbow Lang | Lang shimmers through the colours of the rainbow. Looks only. |
| Voices | Japanese voices from your own Japanese disc (SCPS-15020), from the next start. |

#### Third person camera *(dev build only)*

Turn it on with the Camera setting, **F7**, or **L1 + R3** on a controller. The same buttons turn it off again.

- Look around with the right stick, the mouse, or I J K L.
- The camera moves closer when a wall is behind you.
- It works while you walk around. Battles keep the game's own camera.
- You can see black areas where a map ends, because the game never built anything there.

### Display and graphics

| Setting | What it does |
|---|---|
| Resolution | Draw the game at 1x to 4x the PS2's resolution. |
| Button icons | Show Xbox buttons instead of PlayStation buttons (from the next start). *(dev build only)* |
| Renderer | **Fast** is the quickest: it needs far less of the graphics card. HD textures and mods work with it. TAA, FSR, ambient occlusion, depth of field, real-time lighting and Smooth motion work with it only with Vulkan (Linux). On Linux it needs the package `libshaderc1`. *(dev build only)* |
| Anti-aliasing | FXAA, SSAA or TAA, alone or together. TAA gives steadier edges and less shimmer with a slightly softer picture, and needs a GPU renderer. |
| Smooth motion | Extra in-between frames for 120 Hz and faster screens. |
| Ambient occlusion | Soft shadows where surfaces meet. |
| Depth of field | Blurs what is far from the party. |
| Real-time lighting | Extra light and shading on 3D surfaces. |
| HD textures | Use an HD texture pack (see below). |

### Debug and cheats

From Debug & cheats (F1 on the field) you can teleport to any area, start any of the 119 boss fights, play the opening movie, change HP, MP, stats and money, and give yourself any item. The movie ends on the title screen (Start skips it), so save first.

## Updates

The game checks for updates when it starts. Open **Settings → System → Check for updates** to check again.

- **Stable** follows the published releases.
- **Preview** follows the newest source code, the [Devbuild](#devbuild).

When a newer version is out, the title screen shows **New update available** and an **Update** button (press Triangle, click it, or press U on the
keyboard). It opens the download page in your browser; if no browser opens, the note gives the address. To update, download the new
source and build again with your disc.

The title screen shows the version you are running in its top left corner: the release (for example `v0.2.0`), or `dev` and the
commit for a build between releases. Under it is the version of the game: USA or PAL.

What changed in each version is in the [changelog](CHANGELOG.md).

## Devbuild

The Devbuild is the newest source, from the `dev-build` branch. It gets new features first, and new bugs too, so **back up your
`userdata` folder** before you use it.

**Only in the Devbuild for now:**

- Third person camera, Skip Arts and Xbox button icons
- RetroAchievements and the Android version
- The PAL version of the game (tested on Linux only)

**To get it:**

```bash
git clone -b dev-build https://github.com/WeAreTommyBruh/Mystics.git
```

Put your `.iso` in the `disc` folder and build as in [How to install](#how-to-install). To keep your saves and settings, copy your old
`userdata` folder into the new one.

**To update it later**, run this in the Mystics folder, then build again:

```bash
git pull
```

**Not tested enough yet:** the third person camera indoors, while talking and in menus, and the newest features on Windows. If something
looks wrong, turn off the newest settings first, then [report it](https://github.com/WeAreTommyBruh/Mystics/issues) with a screenshot and
the version from the title screen. More in [known issues](KNOWN_ISSUES.md).

## Achievements (Dev-Build Only)

RetroAchievements works in softcore mode (Linux build; save states, cheats and speed-up stay usable). To sign in, make
`userdata/retroachievements.ini` with your account:

```
username = your_name
password = your_password
```

After the first sign-in the password is replaced by a sign-in token in that file. Unlocks show as notes over the game. Without
the file nothing is sent. The game must be started from the ISO file. As on RetroAchievements anywhere, an achievement whose goal a
loaded save already meets does not unlock until it happens again.

## Saves

The memory card in slot 1 is `userdata/saves/legaia2.ps2` (`legaia2-pal.ps2` for the PAL version), a standard card image that PCSX2 can use too. Slot 2 has its own card,
`userdata/saves/legaia2.slot2.ps2`, made blank (already formatted) the first time you start, so you can save to either slot. Each of the 12 save slots on the slot 1 card is also kept
as a plain file in `userdata/saves/legaia2-slots/` (`slot_01.sav` to `slot_12.sav`). Edit one while the game is closed: the next
start puts it on the card and fixes the save's checksum. `port/legaia2_save.py` imports saves from a `.ps2`, `.psu` or `.max` file and
exports them to a `.psu` (uLaunchELF, real PS2) or into a PCSX2 card. While the game saves, a note at the top shows the card file
being written (`Saving to: ...`, then `Saved to: ...`). Layout, checksum and field offsets:
[docs/SAVE_FORMAT.md](docs/SAVE_FORMAT.md).

## Mods and HD textures

- **Mods** go in `userdata/mods/`. Turn them on and off in **Settings → Mods**. They can replace game files (models, music, voices, data), textures and gameplay settings. See the [modding guide](docs/MODDING.md) and the [example mods](docs/example-mods).
- **HD texture packs** go in `userdata/textures/`. Then turn on **HD textures** in the settings and restart. They work with both renderers.
- A **PCSX2 texture pack** can be converted (needs Python with Pillow):

```sh
python3 port/map-textures.py "PCSX2 pack folder" "PCSX2 dumps folder" "native dump/textures_index.tsv" converted-pack
```

## Android *(experimental, dev build only)*

There is an early Android version. It reaches the intro on a Snapdragon 888 phone but runs well below 60 fps.
To build it you need Linux, the Android SDK and NDK, and JDK 17:

```bash
ANDROID_HOME=~/Android/Sdk JAVA_HOME=/path/to/jdk-17 port/android/build-apk.sh
```

Install `Mystics-arm64.apk`, open it and tap **Choose disc image** to pick your `.iso`. Like the PC build, don't share the APK.

## Questions

**Which versions of the game work?** USA and PAL. The USA version has been played much more. The PAL version runs at 60 pictures a second
with the same speed as the USA one (on the PS2 it ran at 50), and its saves do not work in the USA version or the other way round. The Japanese version may come later.

**Why recompile instead of emulate?** A native program is easier to mod and improve, and it can run at high frame rates.

**Is it better than PCSX2?** Not yet. Keep using PCSX2 or a real PS2 for a full playthrough.

**What has it been tested on?** Ryzen 5 3400G, RX 5600 XT, 24 GB RAM, Debian 13.

## Contributors

- [WeAreTommyBruh](https://github.com/WeAreTommyBruh): project lead, testing
- [Claude](https://claude.com/claude-code) (Anthropic): recomp work, build scripts, features, docs
- [Codex](https://github.com/openai/codex) (OpenAI): title menu fixes, HD texture packs, encounter and escape settings
- Built on [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) by exoteric33, itself built on [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp) by Samir Nuri

[All contributors](https://github.com/WeAreTommyBruh/Mystics/graphs/contributors)

## License

Mystics' own files are [MIT](LICENSE). `ps2-native-recomp/` is [GPL-3.0-or-later](ps2-native-recomp/LICENSE) since its v0.1.0, because it
now includes graphics code from PCSX2 (see its [notice](ps2-native-recomp/NOTICE.txt)).
