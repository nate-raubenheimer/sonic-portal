# Run CI on your Mac

GitHub Actions runs CI on every pull request. [`ci/local.sh`](../../ci/local.sh) runs the same jobs, except Windows, on a Mac before you push, and prints one pass or fail row per job. It runs on macOS only. On Linux, run the build and test commands from [the tutorial](../tutorials/build-and-test.md) instead.

## Install what the jobs need

| Job | Needs |
|---|---|
| `core-macos` | CMake 3.25 or later, Xcode command-line tools, Node (`npx`), Python 3. Ninja is used when it is on `PATH`. |
| `core-linux` | `colima` and `docker`, for example `brew install colima docker`. The job builds an Ubuntu 24.04 image on first use. |
| `plugins-macos` | The `core-macos` tools. The job downloads pluginval 1.0.4 at the SHA-256 pinned in [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml). `auval` ships with macOS. |
| `rtsan-macos` | Homebrew LLVM 22: `brew install llvm@22` |
| `perf-macos`, `perf-linux` | The same as `core-macos` and `core-linux`, and an idle machine |

## Run the default jobs

```sh
ci/local.sh
```

The script always runs `core-macos` and `core-linux`. It adds `plugins-macos` and `rtsan-macos` when your change touches `juce/`, `bench/`, `cmake/`, `ci/`, or the sources of `sp-core` or `sp-net` (`core/include/`, `core/src/`, `net/include/`, `net/src/`), because the plug-ins link both libraries. The change is your working tree, untracked files included, against its merge base with the open pull request's base branch, or `origin/main` when there is no pull request.

When it finishes, it prints a table:

```
job            state   time  summary
core-macos     pass     55s  0 tests failed out of 42
core-linux     pass    155s  0 tests failed out of 48
plugins-macos  skip       -  no plugin paths changed since origin/main
rtsan-macos    skip       -  no plugin paths changed since origin/main
windows        not run: no Windows host here; GitHub Actions runs it on the pull request
```

The script exits 0 when every job passes and 1 when one fails. `core-linux` runs 6 more tests than `core-macos`, because the `golden` tests run on Linux only, as in CI.

## Choose jobs

| To | Run |
|---|---|
| Run only some jobs | `ci/local.sh --jobs core-linux` or `ci/local.sh --jobs core-macos,plugins-macos` |
| Run the perf tests | `ci/local.sh --perf` |
| Compare against another base branch | `ci/local.sh --base origin/<branch>` |
| Post commit statuses (maintainers) | `ci/local.sh --post` |

The job names are `core-macos`, `core-linux`, `plugins-macos`, `rtsan-macos`, `perf-macos`, and `perf-linux`.

`--perf` adds `perf-macos` and `perf-linux`, which run only the tests labelled `perf`. The core jobs leave those tests out, because a busy machine fails them. Run `--perf` on an idle machine. Each perf row ends with the 1, 5, and 15 minute load averages.

## Read the logs

Each job writes `build/local/logs/<job>.log`, and each build goes to `build/local/<job>/` (`build/local/plugins/` and `build/local/rtsan/` for the plug-in jobs). When a row says FAIL, open the job's log. The summary column shows the ctest result line, or the log's last line when the build failed.

## Know what the plug-in job changes

`plugins-macos` builds with `SP_INSTALL_PLUGINS=ON`, so it copies SP Track and SP Master into `~/Library/Audio/Plug-Ins/VST3`, `Components`, and `CLAP`. It replaces any copy that another checkout installed.

## Run from several worktrees

Jobs that share something on the Mac wait for each other across worktrees:

- `core-linux` and `perf-linux` share colima.
- `plugins-macos` shares the installed plug-ins and the AU registry.
- `perf-macos` shares the CPU.

A waiting run prints the pid, branch, and worktree it waits for. It gives up after `SP_LOCAL_LOCK_TIMEOUT` seconds, 3600 by default. When a run of the script started colima, the last run that still uses colima stops it.

## Post statuses on a commit

Maintainers verify a pull request with `--post`. It sets one GitHub commit status per job on `HEAD`, with the context `local/<job>`. It needs `gh` logged in with write access to the repository, a clean tree, and a `HEAD` that is already on GitHub. A job the change check skipped gets `success`.

A contributor from a fork cannot post statuses. Paste the table into the pull request instead. See [CONTRIBUTING.md](../../CONTRIBUTING.md#how-a-pull-request-is-verified).
