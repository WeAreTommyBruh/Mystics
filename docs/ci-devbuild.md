# The devbuild release, and why it needs a self-hosted runner

`.github/workflows/devbuild.yml` rebuilds the game and republishes it as the `devbuild-latest`
pre-release every time `main` changes. It can only do that on a **self-hosted** GitHub Actions
runner — specifically, a machine that already has your own `.iso` of the game on its disk.

GitHub's own ("hosted") runners are fresh cloud VMs with nothing on them; there is no way to give
one your disc image without uploading it somewhere first, and this repo never does that (see the
root README's "What's in this repo"). A self-hosted runner is just the GitHub Actions agent
running as an ordinary program on a machine you already control — here, the same machine the game
was built and tested on — so the disc image never has to leave it.

## One-time setup

1. **A repository variable for the disc image's path.** Settings → Secrets and variables →
   Actions → Variables → New repository variable:
   - `LEGAIA2_ISO_PATH` = the absolute path to your `.iso` **on the runner machine itself**, e.g.
     `/mnt/a651921e-efe7-48b4-ad06-7270e9717b9f/LEGAIA 2 STATIC RECOMP/Legaia 2 - Duel Saga (USA).iso`
     on this machine. This is just a file path, not the disc image itself, so it is fine as a
     plain (non-secret) variable — but it only means anything on the one machine you register as
     the runner.
   - Optional: `PUBLISH_DEVBUILD` = `false` to have every push build and test the project without
     uploading a release asset (useful while you're still deciding whether you want built copies
     of the game kept on GitHub at all — see "What this uploads" below).

2. **Register this machine as a runner.** Settings → Actions → Runners → New self-hosted runner,
   and follow GitHub's own instructions there (download the agent, run its `config.sh` with the
   token it gives you, labeling it `legaia2` in addition to the default `self-hosted` label, since
   the workflow targets `[self-hosted, legaia2]` specifically — so that if this repository is ever
   used from another machine, or shared with someone who adds their own generic self-hosted
   runner, this workflow never silently lands somewhere without the disc image). Then either run
   `./run.sh` in a terminal you leave open, or install it as a service (`sudo ./svc.sh install &&
   sudo ./svc.sh start`) so it keeps listening after you log out.

That's it — the next push to `main` runs the workflow.

## What this uploads

The workflow zips `dist/Legaia2-<platform>/` (the standalone game folder `package.sh` makes,
without your disc image or your saves) and attaches it to a **pre-release in this private repo**.
That does mean a built copy of the game — the recompiler's own README is explicit that a built
program "belong[s] to the game's owners" — sits on GitHub's servers, even though only you (and
anyone you explicitly give access to this private repo) can download it. If you'd rather it never
leave this machine at all, set `PUBLISH_DEVBUILD=false` as above: the workflow still builds and
packages on every push, so you always know main still compiles and runs, it just stops short of
uploading the result anywhere.

## Why `--no-explore` and `clean: false`

The workflow passes `--no-explore` to `build.sh`: the game's own entry points
(`ps2-native-recomp/games/legaia2/entries.txt` and its recorded VU programs) were already found by
the headless exploring runs done during development, and those don't change just because this
project's own framework code changes — only a change to the game's own executable (which this
project never ships or modifies in the repo sense — see `GAME_PATCHES.md`) would need
re-exploring. `clean: false` on the checkout step keeps that cache (and the built SDL2 in `deps/`)
between runs instead of `git clean -ffdx`-ing it away before every build, which is what makes
repeat builds fast.

## This machine's runner

Registered as `legaia2-devbox` (labels `self-hosted`, `legaia2`), installed in
`/home/tommy/actions-runner-mystics/`, and run by a **systemd user service** (no `sudo` needed):
`~/.config/systemd/user/actions-runner-mystics.service`. It restarts the runner 15 s after it
stops for any reason, and lingering is on for the account (`loginctl enable-linger tommy`), so
it also starts at boot without anyone logging in — after a crash or reboot the next push to
`main` is picked up by itself.

```bash
systemctl --user status actions-runner-mystics          # is it running?
journalctl --user -u actions-runner-mystics -f          # its log
systemctl --user restart actions-runner-mystics         # restart it
systemctl --user disable --now actions-runner-mystics   # stop it and keep it stopped
```

Jobs get the `PATH` and environment the runner saved when it was configured (`.path` and `.env`
in its folder), which hold the clang/cmake/ninja toolchain the build uses. To remove the runner
from the repo entirely: stop the service, then `./config.sh remove --token <a new token from
Settings > Actions > Runners>`.
