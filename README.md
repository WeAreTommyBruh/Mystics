# Mystics
Mystics is a fan-project static recomp of Legaia 2: Duel Saga made with [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp). This translates the compiled code of legaia 2 to C++. This is separate from the soon-to-be-deprecated [Legaia2-Decomp](https://github.com/WeAreTommyBruh/Legaia2-Decomp) (More details on that soon). This is for now an early community playtest so expect bugs.

- Screenshots of game running on debian 13.
![image](legaia2_collage_2.png)

# Status

| PLATFORM  | PLAYABLE |
| ------------- | ------------- |
| LINUX X86-64  | UNCERTAIN  |
| WINDOWS X86-64  | UNCERTAIN  |

- NOTE: Windows build has been tested through wine on debian 13.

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


# Contributors
- [WeAreTommyBruh](https://github.com/WeAreTommyBruh) - project lead, testing
- [Claude](https://claude.com/claude-code) (Anthropic's AI, through Claude Code) - recomp work, build scripts, widescreen and settings features, docs
- Built on [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) by exoteric33, itself built on [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp) by Samir Nuri
