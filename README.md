# Mystics
Mystics is a fan-project static recomp of Legaia 2: Duel Saga made with [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp). This translates the compiled code of legaia 2 to C++. This is seperate from the soon-to-be-deprecated [Legaia2-Decomp](https://github.com/WeAreTommyBruh/Legaia2-Decomp) (More details on that soon). This is for now an early community playtest so expect bugs.

- Screenshots of game running on debian 13.
![image](legaia2_collage_2.png)

# Status

| PLATFORM  | PLAYABLE |
| ------------- | ------------- |
| LINUX X86-64  | UNCERTAIN  |
| WINDOWS X86-64  | UNCERTAIN  |

- NOTE: Windows build has been tested through wine on debian 13.

# How to Setup?
No game files or built game are uploaded here. You build the game yourself from your own legal copy of the USA disc (SLUS-20414). The build runs on Linux (Windows players can build it on Linux or WSL and copy the Windows version over).

- Install what the build needs (Debian/Ubuntu):
```bash
sudo apt install git clang cmake ninja-build python3 gcc g++ curl p7zip-full libx11-dev libxext-dev libwayland-dev libxkbcommon-dev libpulse-dev libasound2-dev libudev-dev
```
- Download the source and build it from your disc image. This takes about 10-30 mins to finish depending on your pc.
```bash
git clone https://github.com/WeAreTommyBruh/Mystics.git
cd Mystics
./build.sh "/path/to/Legaia 2 - Duel Saga (USA).iso"
./package.sh
```
- The game ends up in `dist/Legaia2-linux/`. Put your disc image in its `disc` folder then run `Legaia2`.
- For the Windows version run these after `./build.sh`, then copy `dist/Legaia2-windows/` to your windows pc and put your disc image in its `disc` folder:
```bash
./build-windows.sh
./package.sh --windows
```
- Dont share or upload the built game, its made from the game's own code. Everyone needs their own copy.

# What about other versions?
I decided to do SLUS-20414 since most of the community is from USA. I will research PAL and JAPANESE versions once the recomp gets to a decent or good state.

# Why recompile instead of emulation?
Because static recomps has more potential then emulation. It will be much more easier to mod the game and add any stuff yous may want and this is one of the games of where it needs quality-of-life improvements. Its also running natively on systems so this means you can reach up to 240+ fps,easier to add reshade and more.

# Is this better then pcsx2?
For now no, So keep playing on emulation or real hardware.

# Hardware tested on
This has only been tested on my main pc which is a
- RYZEN 5 3400G
- RX 5600 XT
- 24GB RAM
- MSI MPG B550 GAMING PLUS
- DEBIAN 13

