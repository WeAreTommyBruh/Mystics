# Legaia 2: Duel Saga — native PC port (project overview)

See the repository's own [README.md](../README.md) for the project's front page; this file is the
more technical "what's actually in here and how do I build it" reference it links to.


A native PC build of **Legaia 2: Duel Saga (USA, SLUS-20414)**, made by static recompilation with
[ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) (translates the PS2's main
processor code to C++ once, ahead of time, instead of emulating it while you play).

> **This repository is private and must stay that way.** It is built from, and only works with, a
> disc image of a game you own. See "What's in this repo" below before changing its visibility or
> sharing anything out of it.

## What's in this repo

- **No game code or data of any kind.** No disc image, no extracted executable, no C++
  translated from the game's code, no built game program, no save data, no screenshots or
  recordings of the game running. All of that is produced locally by the scripts here, from your
  own disc image, and `.gitignore` keeps it all out of git (`/analysis/`, `/dist/`,
  `/screenshots/`, `*.iso`, `ps2-native-recomp/{games,generated,build}/`, memory cards, states).
- **`ps2-native-recomp/`** — a vendored copy of the open-source recompiler/runtime this project is
  built on (MIT), with a handful of small, game-independent additions made here (a standalone
  game mode, a settings menu, a renderer choice, an anti-blur option). See
  [docs/ps2-native-recomp-changes/](docs/ps2-native-recomp-changes/) for exactly what changed and
  where it came from.
- **Our own build scripts, docs and the game's patch data** — `build.sh`, `package.sh`, `env.sh`,
  `port/` (a handful of memory addresses and replacement values: the same kind of thing PCSX2's
  own public widescreen-patch database ships, not the game's own code), and the project's working
  notes (`PROGRESS.md`, `KNOWN_ISSUES.md`, `GAME_PATCHES.md`).

## Building it

You need your own legally obtained copy of **Legaia 2: Duel Saga (USA)**, as a disc image (`.iso`).

```bash
./build.sh "/path/to/Legaia 2 - Duel Saga (USA).iso"   # translate + build (several minutes)
./package.sh                                            # -> dist/Legaia2-<linux|windows>/
```

`build.sh` builds its own SDL2 into `deps/` on first run (no root needed) and the translator
tools, then runs `ps2-native-recomp/scripts/port.sh` to extract the boot executable, translate
its code to C++, explore the game headless to find anything the static pass missed, and build the
native runner. `package.sh` then assembles a standalone game folder: a program that starts the
game directly (no disc image or extracted files shipped with it — you drop your own `.iso` into
its `disc/` folder), with its own settings menu (resolution up to 4K, 16:9/4:3, display mode,
VSync, renderer, anti-blur, filtering, volume, key bindings). See
[port/README-player.txt](port/README-player.txt) for the player-facing instructions that ship
with it, and [PROGRESS.md](PROGRESS.md) for what's been tested so far.

For Windows, after `./build.sh`: `./build-windows.sh && ./package.sh --windows` cross-compiles the
same translation into `dist/Legaia2-windows/` (Legaia2.exe + SDL2.dll), on Linux, with the
framework's pinned llvm-mingw toolchain. It renders with Vulkan unless Microsoft's DXC
(`dxcompiler.dll`) is put beside the program, which isn't shipped because of its licence terms.

The underlying framework also builds natively on Windows with `llvm-mingw`; see
`ps2-native-recomp/README.md` for the full list of requirements if building outside the
environment this was developed in.

## CI / devbuild releases

`.github/workflows/devbuild.yml` rebuilds the game on a **self-hosted runner that holds the
disc image** every time `main` changes, and republishes the result as the repository's
`devbuild-latest` pre-release. See that file's comments, and the note in
[docs/ci-devbuild.md](docs/ci-devbuild.md), for why this cannot run on GitHub's own hosted
runners and what the self-hosted runner needs.

## License

Our own files (scripts, docs, the game's patch data) are MIT, see [LICENSE](LICENSE).
`ps2-native-recomp/` carries its own MIT license (`ps2-native-recomp/LICENSE`) from the project it
is vendored from.

PlayStation and PS2 are trademarks of Sony Interactive Entertainment. Legaia 2: Duel Saga is a
trademark of its owners. This project is not affiliated with or endorsed by Sony or any game
publisher, and ships none of their copyrighted material.
