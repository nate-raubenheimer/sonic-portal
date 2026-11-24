# Sonic Portal verification map

This directory is the maintained source for verifying what a user of Sonic Portal can observe. Each feature file is a recipe for one user-facing feature. List this directory to see the features. This index deliberately names none, so a PR adds a feature by adding a file.

## Baseline preconditions

- The 6 bundles are built and installed, and `verify/reaper/run.sh --doctor` reports every row ok.
- REAPER runs only through `verify/reaper/run.sh`, on the kit config in `~/Library/Caches/SonicPortal/reaper-cfg/`. Never drive the user's own REAPER or its config.
- No other kit run holds `~/Library/Caches/SonicPortal/verify.lock`.

## Driving conventions

- A recipe is a scenario in `verify/scenarios/`. Run it with `verify/reaper/run.sh <scenario>`, or `verify/auhost/run.sh` for the AU host.
- Insert plug-ins by REAPER FX name, such as `VST3:SP Track` or `CLAP:SP Master`, never by a hand-written plug-in state chunk.
- Prove each format a feature supports. A VST3 pass says nothing about AU or CLAP.
- Read results from the pass table and `checks.jsonl`, not from REAPER's window.

## Proof and skip reporting

- Proof is the run directory (`verify/runs/<scenario>/<UTC time>/`) and its pass table, linked from the PR.
- Plug-in behaviour is proved by the plug-ins' own logs or by rendered audio compared against a reference. A driver readback proves only that REAPER did what the driver asked.
- Every new predicate is shown failing once, with the behaviour broken on purpose.
- When a path cannot run, report the command, the exit status and the unmet precondition. Do not report it as verified through a different path.

## Feature entry contract

Each feature file starts with an H1 title and one paragraph describing the user-visible behaviour. It then has exactly four H2 sections in this order.

1. `Sub-features` lists short IDs, one line each.
2. `How to get to it (user POV)` lists every way a user reaches the feature.
3. `Driving it with verify/reaper/run.sh` (or `verify/auhost/run.sh`) starts with `Preconditions:`, then pairs each user action with an exact command and its observable result.
4. `Gotchas` lists traps that can waste or invalidate a run.

Keep implementation details out. Name only user paths, FX names, commands, required state and observable proof.
