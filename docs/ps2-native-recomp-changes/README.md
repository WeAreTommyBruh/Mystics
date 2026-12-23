# Where ps2-native-recomp/ came from, and what changed

> **Update 2026-12-21:** the vendored copy is now at upstream **v0.1.0** (commit `bc8859d` in this repository). Upstream is
> GPL-3.0-or-later since that version; the older MIT text is in `ps2-native-recomp/LICENSE-MIT.txt`. The rest of this page describes
> the first copy, from 2026-11-28.

`ps2-native-recomp/` in this repo is a vendored copy of
[exoteric33/ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) (MIT; itself
built on [snuri00/ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp) by Samir Nuri), at
its `main` commit `5ebcc590e1e81a2703eb8b1c52ff18f6fb326a1f`, plus six commits made in this
project for Legaia 2: Duel Saga. It is vendored as plain files (no git submodule, no fork) so the
whole project builds from one checkout; `ps2-native-recomp/LICENSE` is the original project's own
license and is unchanged.

The six commits are kept here as plain `git format-patch` files, in order, so they can be
re-applied with `git am` against a fresh clone of the upstream repo (at the commit above) to
reconstruct them as real commits with their original author, date and message:

```bash
git clone https://github.com/exoteric33/ps2-native-recomp
cd ps2-native-recomp
git checkout 5ebcc590e1e81a2703eb8b1c52ff18f6fb326a1f
git am ../docs/ps2-native-recomp-changes/*.patch
```

| Patch | Summary |
|---|---|
| 0001 | `--aspect-flag` (runner) and `port.sh --toggles FILE`: code patches the game's own widescreen fix switches at run time, instead of baking one aspect ratio into the build. |
| 0002 | Standalone game mode (`host/settings.*`): a `standalone.ini` turns the generic runner into one game's own program — it finds the player's disc image itself, keeps their settings/saves in a `userdata/` folder, and shows a settings menu styled like the game's own windows instead of the framework's menu. |
| 0003 | A Renderer setting (Auto, Vulkan, OpenGL, Software, and Direct3D 12 on Windows) in that settings menu. |
| 0004 | Small fix: hold the VSync setting for the software (SDL) renderer path too. |
| 0005 | Anti-blur: leaves out a full-screen "blend the previous frame in" pass many PS2 games end every frame with for TVs, found by tracing this game's own draw calls. |
| 0006 | Picks a standalone game's internal rendering scale from how many lines it actually draws a frame (`render_lines` in `standalone.ini`), so a game that renders interlaced half-height fields gets real full-height detail instead of doubled lines. |

None of this touches the game's own code or data — see [GAME_PATCHES.md](../../GAME_PATCHES.md)
for the separate, much smaller list of patches applied to the game's own executable (widescreen,
as data: a short list of addresses and replacement words, the same kind of thing PCSX2's own
widescreen patches are).

Changes made to `ps2-native-recomp/` after it was vendored here (for example the Windows "Auto
renderer means Vulkan without DXC" rule in `host/settings.cpp`) are ordinary commits in this
repository's own history: `git log -- ps2-native-recomp/` lists them.
