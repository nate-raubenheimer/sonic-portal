# Run a verification scenario in REAPER

The verification kit drives the real plug-ins in REAPER: it opens a generated project, inserts the plug-ins, plays, renders, quits, and checks the plug-ins' own logs and the rendered audio. It runs on macOS only. The full reference for agents is the [`verify-sonic-portal` skill](../../.claude/skills/verify-sonic-portal/SKILL.md), and the feature recipes are in [`features/`](../../.claude/skills/verify-sonic-portal/features/README.md).

## Before you start

You need REAPER in `/Applications/REAPER.app` (or set `SP_REAPER` to its binary), Python 3, ffmpeg, and the Xcode command-line tools for `swiftc`.

The kit runs REAPER with its own config in `~/Library/Caches/SonicPortal/reaper-cfg/`, never your own. Set `SP_VERIFY_CFG` to use another directory. One kit run at a time is allowed per Mac, because every checkout shares the installed plug-ins and the log directory.

## Build and install the plug-ins

The scenarios load the installed bundles from `~/Library/Audio/Plug-Ins/`. Build with `SP_PLUGINS` and `SP_INSTALL_PLUGINS` on. Pass both, because a build directory keeps the values it was first configured with:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=ON -DSP_INSTALL_PLUGINS=ON
cmake --build build --parallel 4
```

The build copies the 6 bundles into `~/Library/Audio/Plug-Ins/VST3`, `Components`, and `CLAP`. `ci/local.sh --jobs plugins-macos` also installs them. Another checkout on the same Mac installs the same bundles, so check the install times before you trust a run.

## Check the machine

```sh
verify/reaper/run.sh --doctor
```

Every row must say `[ok]`. The rows cover REAPER, `python3`, `ffmpeg`, `swiftc`, the 6 installed bundles with their install times, a warm kit config, and the lock. The command changes nothing.

If the config is not warm, warm it once. REAPER scans every installed plug-in, which can take several minutes:

```sh
verify/reaper/run.sh --warm
```

## Run a scenario

List the scenarios:

```sh
verify/reaper/run.sh --list
```

`--list` shows every file in `verify/scenarios/`. `hub_registry`, `mcp_status`, and `mcp_measure` are not REAPER scenarios. Run those with `python3 verify/scenarios/<name>.py --hubd build/tools/sp-hubd/sp-hubd`.

Run one. `render_null` runs once per format (VST3, AU, CLAP):

```sh
verify/reaper/run.sh render_null
```

REAPER opens and quits by itself for each variant, which took about 75 seconds for all three. The run ends with a pass table, one row per check per variant, and a count:

```
variant   check                                       result  detail
fmt=au    reaper quit cleanly                         PASS    exit 0, timed out False, wall 24.35 s
fmt=au    driver ran every step                       PASS    6 steps, failed [], quit True
fmt=au    4 track au constructed                      PASS    found 4: [...]
fmt=au    1 master au constructed                     PASS    found 1: [...]
fmt=au    every instance prepared at 48000 Hz, 512    PASS    5 instances
fmt=au    render nulls against source (<= -120 dBFS)  PASS    diff peak -inf dBFS, source peak -13.20 dBFS, 960000 frames
...
18 pass, 0 fail
```

The exit status is 0 when every check passes, 1 when one fails, and 2 when the run could not start.

To change a parameter in every variant, add `key=value`. To run one variant, name its parameter:

```sh
verify/reaper/run.sh render_null gain=0.5
verify/reaper/run.sh load fmt=clap
```

`render_null gain=0.5` must fail its null check, with `15 pass, 3 fail` and exit status 1. It shows that the check can fail.

## Read the evidence

Each run writes `verify/runs/<scenario>/<UTC time>/`, and `verify/runs/<scenario>/latest` points at the newest. The directory is git-ignored.

- `checks.jsonl` is the pass table as data.
- `<variant>/logs/` holds the plug-ins' own event logs.
- `<variant>/driver.jsonl` holds each driver step and what REAPER read back.
- `<variant>/render.wav` is the rendered audio.

To re-check a finished run without REAPER, run `python3 verify/checks.py evaluate verify/runs/<scenario>/latest`.

In a pull request, link the run directory and paste the pass table.

## Clean up after a killed run

A run cleans up after itself on a timeout, Ctrl-C, or SIGTERM. After a SIGKILL or a sleep, run:

```sh
verify/reaper/run.sh --cleanup
```

It kills only REAPER processes started with the kit's config, and removes a stale lock. Your own REAPER is safe.

## Add a scenario

A scenario is one Python file in `verify/scenarios/` that defines `VARIANTS` and `scenario(**params)`. `run.sh`, `gen.py`, and `driver.lua` need no change. The contract is in [`verify/checks.py`](../../verify/checks.py), and the driver actions are in the [skill's Drive section](../../.claude/skills/verify-sonic-portal/SKILL.md#drive).
