---
name: verify-sonic-portal
description: Drive the real Sonic Portal plug-ins (SP Track, SP Master) in REAPER and in an out-of-process AU host, and capture evidence (plug-in event logs, offline renders, driver readbacks, a pass table). Use to prove a change works in a real DAW, to tick a PR's live box, or when a REAPER or AU host run misbehaves.
---

# Verify Sonic Portal

Sonic Portal's user surface is a pair of audio plug-ins (SP Track on each track, SP Master on the master bus) loaded by a DAW. This kit drives REAPER the way a user would: it opens a generated project, inserts the plug-ins by name, plays, edits and renders, quits, then checks the plug-ins' own logs and the rendered audio. A second helper loads the AUs out of process, as Logic does on Apple Silicon.

Everything here runs on macOS only. Read `features/README.md` for the feature map, then pick the feature file that matches what you are proving.

## Launch

1. Build and install the plug-ins. `SP_INSTALL_PLUGINS` (ON by default) copies the 6 bundles into `~/Library/Audio/Plug-Ins/{VST3,Components,CLAP}`:

   ```sh
   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=ON
   cmake --build build
   ```

2. Run a scenario. Each variant is one REAPER launch that quits by itself:

   ```sh
   verify/reaper/run.sh render_null        # VST3, AU and CLAP
   verify/reaper/run.sh load fmt=clap      # one variant
   ```

   Ready means the pass table printed. There is no server to keep alive. `run.sh` exits 0 when every check passes, 1 when one fails, 2 when the run could not start.

REAPER always runs with the kit's own config, `~/Library/Caches/SonicPortal/reaper-cfg/` (override with `SP_VERIFY_CFG`), never the user's. The first run on a fresh config warms it: REAPER scans every installed plug-in, which takes several minutes and can stall on a third-party plug-in. `run.sh` relaunches up to 3 times, 5 minutes each, until REAPER loads SP Track in all three formats. To warm it ahead of time, run `verify/reaper/run.sh --warm`. If all 3 launches stall, run `--warm` once while someone watches the screen and dismisses the plug-in's dialog.

## Doctor

```sh
verify/reaper/run.sh --doctor
```

Read-only. It checks REAPER and its version, `python3`, `ffmpeg`, `swiftc`, and the 6 installed bundles with their bundle IDs (`io.github.nate-raubenheimer.sonic-portal.{track,master}`) and install times. It also checks that the kit config is warm, that no REAPER is still running on the kit config, and who holds the lock. Run it first whenever anything looks off. Compare the install times with your last `cmake --build`: other checkouts on this machine install the same bundles.

## Drive

A scenario is a Python module in `verify/scenarios/`. It defines `VARIANTS`, a list of parameter dicts, and `scenario(**params) -> Scenario`. `verify/checks.py` defines the contract.

- `Scenario.tracks`: `Track(name, fx=[...], media=<wav>, gain=1.0, rgb=(r, g, b))`. FX are REAPER FX names, inserted in order after the project loads: `"VST3:SP Track"`, `"AU:SP Track"`, `"CLAP:SP Track"`, `"JS: Volume Adjustment"`.
- `Scenario.master_fx`: FX names for the master track.
- `Scenario.steps`: driver actions run after the FX are inserted. Each is a dict with `act` and an optional `after` (seconds). `verify/reaper/gen.py` lists them in `ACTIONS` and rejects an unknown action or key before REAPER starts. The actions are `insert_fx` (`track`, `fx`, optional `slot`), `delete_fx` (`track`, `slot`), `play`, `stop`, `loop` (`start`, `end` in seconds), `tempo` (`bpm`), `rename` (`track`, `name`), `recolour` (`track`, `rgb`), `automate` (`track`, `slot`, `param`, `points` as `[[seconds, value], ...]`, reads back the parameter name), `fx_config` (`track`, `slot`, `key`, `value`: `TrackFX_SetNamedConfigParm`, such as `channel_config` `"1"` for a mono VST3 instance), `save` (optional `path`), `render`, `undo_state` and `handshake` (`name`). `track` is a 0-based index or `"master"`.
- `Scenario.checks(run)`: returns `Check`s from the predicates in `verify/checks.py`: `constructed`, `prepared`, `destructed` and `nulls`.
- `Scenario.hooks`: `{name: fn(run) -> [Check]}`. A `handshake` step pauses the driver while `fn` runs against the live logs. That is where a later scenario calls MCP while REAPER plays.

`key=value` arguments override that parameter in every variant: `run.sh render_null gain=0.5` runs all three formats at half gain. Add a scenario by adding a file. `run.sh`, `gen.py` and `driver.lua` need no change.

The AU host:

```sh
verify/auhost/run.sh                         # SP Master + 2 SP Tracks inside AUHostingService
verify/auhost/run.sh --inproc --seconds 10 m "t:Lead Vocal"
```

## Evidence

Each REAPER run writes `verify/runs/<scenario>/<UTC time>/`, and `verify/runs/<scenario>/latest` points at it. `verify/runs/` is git-ignored.

- `checks.jsonl`: one line per check per variant. It is the pass table as data.
- `<variant>/logs/<pid>-<role>-<format>-<n>.jsonl`: the plug-ins' own event logs (construct, prepare, blocks, release, destruct), collected by REAPER pid.
- `<variant>/driver.jsonl`: every driver step with its readback, such as the name read back after `rename` or the render time after `render`.
- `<variant>/render.wav`, `saved.RPP`, `project.RPP`, `steps.lua`, `reaper.json` (exit code, timed out, wall time) and `hook-checks.jsonl`.

The AU host writes `verify/runs/auhost/<UTC time>/` with `logs/`, `auhost.json`, `auhost-output.txt` and `checks.jsonl`.

Proof standards. The plug-ins prove themselves through their own logs, written by the real binaries in the real host. Never accept a driver readback alone as proof that a plug-in did something. A render proves audio behaviour only when compared against a reference (`nulls`). A check that cannot fail proves nothing: when you add a predicate, run it once with the behaviour broken. `render_null gain=0.5` is the model, and it must fail the null check. Link the run directory and paste the pass table into the PR.

## Cleanup

Each run cleans up after itself, on a timeout, Ctrl-C or SIGTERM too. It kills its REAPER's whole process group (REAPER spawns plug-in scanner children), releases the lock, and turns the debug-log switch off again if it turned it on. If a run was killed with SIGKILL or the machine slept through it:

```sh
verify/reaper/run.sh --cleanup
```

This kills only REAPER processes started with the kit's config file, removes a lock whose owner is dead, and keeps `verify/runs/`. It never kills by process name, so the user's own REAPER is safe. To start the config from cold, delete `~/Library/Caches/SonicPortal/reaper-cfg/`.

## Helpers

| Helper | Invocation | What it does |
|---|---|---|
| `verify/reaper/run.sh` | `run.sh <scenario> [key=value ...]`, `--list`, `--doctor`, `--warm`, `--cleanup` | Runs scenarios in REAPER and prints the pass table |
| `verify/reaper/gen.py` | `gen.py <scenario> <run-dir> [key=value ...]` | Writes each variant's `project.RPP`, `steps.lua`, `run.lua`, `variant.json` (run.sh calls it) |
| `verify/reaper/driver.lua` | started by REAPER through `run.lua` | Runs the steps and logs each readback to `driver.jsonl` |
| `verify/checks.py` | `checks.py evaluate <run-dir>`, `checks.py auhost <run-dir>` | Re-evaluates a finished run without relaunching REAPER |
| `verify/auhost/run.sh` | `run.sh [--inproc] [--seconds N] [spec ...]` | Builds `auhost.swift`, loads the AUs, prints the pass table |

## Gotchas

- One kit run per machine. The lock is `~/Library/Caches/SonicPortal/verify.lock`, because the debug-log switch, the log directory and the installed bundles are shared by every checkout. A second run exits 2 and names the owning pid.
- The plug-ins log only while `~/Library/Caches/SonicPortal/debug-log` exists. The kit turns it on for the run. A host started by hand needs `touch` on that file.
- REAPER started in the background sometimes leaves an item's media offline, and the render is silent. The driver reloads any source whose rate reads 0 before `play` and `render`, and logs `media_reloaded`. The driver also deletes an old `render.wav` before rendering.
- A REAPER that hangs until the timeout with an empty `driver.jsonl` is stuck behind a startup dialog. Two causes have been seen. One: the config named no audio device, so REAPER opened its audio setup. `run.sh` now writes `<default>` input and output devices, 48 kHz and 512 into the kit config on every run. Two: a Lua error, which REAPER shows as a modal dialog. The driver runs each step under `pcall`, and a driver that fails to load writes a `driver_error` line and quits.
- REAPER renders a CLAP offline without reactivating it when the device rate already matches, so a CLAP never logs `non_realtime: true`. Do not use that flag to tell a render from playback.
- An AU or CLAP rebuilt with a changed ID needs a rescan. REAPER rescans changed bundles at startup. If a format goes missing, delete the kit config and warm it again.
