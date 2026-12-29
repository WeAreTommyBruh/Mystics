# Legaia 2: Duel Saga — native PC port (project overview)

See the repository's own [README.md](../README.md) for the project's front page; this file is the
more technical "what's actually in here and how do I build it" reference it links to.


A native PC build of **Legaia 2: Duel Saga (USA, SLUS-20414)**, made by static recompilation with
[ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) (translates the PS2's main
processor code to C++ once, ahead of time, instead of emulating it while you play).

> **No game code or data is in this repository or its releases.** Everything game-specific is built
> locally from a disc image of a game you own. See "What's in this repo" below.

## What's in this repo

- **No game code or data of any kind.** No disc image, no extracted executable, no C++
  translated from the game's code, no built game program, no save data, no recordings of the game
  running. All of that is produced locally by the scripts here, from your
  own disc image, and `.gitignore` keeps it all out of git (`/analysis/`, `/dist/`, the built game in the root folder,
  `/screenshots/`, `*.iso`, `ps2-native-recomp/{games,generated,build}/`, memory cards, states).
  The only pictures of the game are the two screenshot collages shown in the README
  (`legaia2_collage*.png`), to show what the port looks like.
- **`ps2-native-recomp/`** — a vendored copy of the open-source recompiler/runtime this project is
  built on (GPL-3.0-or-later since v0.1.0, MIT before), with a handful of small, game-independent additions made here (a standalone
  game mode, a settings menu, a renderer choice, an anti-blur option). See
  [docs/ps2-native-recomp-changes/](ps2-native-recomp-changes/) for exactly what changed and
  where it came from.
- **Our own build scripts, docs and the game's patch data** — `build.sh`, `build-windows.bat`, `env.sh`,
  `port/` (a handful of memory addresses and replacement values: the same kind of thing PCSX2's
  own public widescreen-patch database ships, not the game's own code), and the project's working
  notes (`PROGRESS.md`, `KNOWN_ISSUES.md`, `GAME_PATCHES.md`).

## Building it

You need your own legally obtained copy of **Legaia 2: Duel Saga (USA)**, as a disc image (`.iso`).

Put the `.iso` in `disc/`, then:

```bash
./build.sh             # Linux: translate + build (about 10-30 minutes)
./build.sh --windows   # Linux: the same, plus Legaia2.exe cross-compiled with llvm-mingw
```

On Windows, `build-windows.bat` downloads the toolchain (llvm-mingw, CMake, Ninja, Python, MinGit, BusyBox) into
`ps2-native-recomp/tools/portable` with the engine's `scripts/portable.ps1`, without winget or administrator rights, and runs the same `build.sh` in Git Bash.

`build.sh` builds its own SDL2 into `deps/` on first run on Linux (no root needed), then runs
`ps2-native-recomp/scripts/port.sh` to build the translator tools, extract the boot executable, translate
its code to C++, explore the game headless to find anything the static pass missed, and build the
native runner. It then puts the game in the repo's root folder: `Legaia2` (or `Legaia2.exe`), SDL2,
`standalone.ini` and `LICENSES/`. The program starts the game directly, finds the `.iso` in `disc/`, keeps
settings and saves in `userdata/`, and has its own settings menu (resolution up to 4K, 16:9/4:3, display mode,
VSync, renderer, anti-blur, filtering, volume, key bindings). See
[port/README-player.txt](../port/README-player.txt) for the player-facing instructions, and
[PROGRESS.md](../PROGRESS.md) for what's been tested so far. What changed in each version is in
[CHANGELOG.md](../CHANGELOG.md).

The cross-compiled Windows program renders with Vulkan unless Microsoft's DXC (`dxcompiler.dll`) is
beside it; a native Windows build fetches DXC itself and puts it there.

The underlying framework also builds natively on Windows with `llvm-mingw`; see
`ps2-native-recomp/README.md` for the full list of requirements if building outside the
environment this was developed in.

## License

Our own files (scripts, docs, the game's patch data) are MIT, see [LICENSE](../LICENSE).
`ps2-native-recomp/` carries its own license from the project it is vendored from: GPL-3.0-or-later
since v0.1.0, because it now includes graphics code from PCSX2. See `ps2-native-recomp/LICENSE` and
`ps2-native-recomp/NOTICE.txt`; the MIT text of the older parts is in `ps2-native-recomp/LICENSE-MIT.txt`.

PlayStation and PS2 are trademarks of Sony Interactive Entertainment. Legaia 2: Duel Saga is a
trademark of its owners. This project is not affiliated with or endorsed by Sony or any game
publisher, and ships none of their copyrighted material.
