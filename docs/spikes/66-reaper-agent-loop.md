# Spike: can an agent balance a mix from the M1 snapshot? (REAPER, offline)

Spike for [#66](https://github.com/nate-raubenheimer/sonic-portal/issues/66). Status: planned, not run. Prototype will live in `prototypes/reaper-agent/`. It is throwaway, like the other spike code.

## Why this spike

M1 proves the plumbing, not the premise. The plan says so itself: P38 "proves the loop, the verdicts and the guardrails. It does not prove the agent makes mixes sound better" ([m1.md, What stays unproven](../plan/m1.md#what-stays-unproven-at-the-end-of-m1)).

The premise is the riskiest part of the project. If an LLM cannot make good balance decisions from the snapshot, cross-DAW plugins do not fix that. This spike tests the premise with no C++ and no plugin: REAPER renders, Python analyses with the spike #5 definitions, and Claude Code drives the same four MCP tools M1 will expose.

It also tests the reference-matching loop from [#9](https://github.com/nate-raubenheimer/sonic-portal/issues/9): give the agent a target, let it iterate until the mix measures within tolerance, and check whether "measures right" means "sounds right".

## Questions

1. **Recovery.** Given a balanced mix that was knocked off balance by known moves, does the agent undo them?
2. **Target.** Does giving the agent the reference mix's master-bus features, as a #9 reference file would, make it recover better?
3. **Loop.** With the iteration cap lifted, does the feature distance converge, stall or oscillate? When it falls, does the real parameter error fall with it, or does the agent fit the numbers with the wrong moves?
4. **Features.** Which parts of the snapshot does the agent actually use? In particular, do the masking cells help, or are the alerts enough?
5. **LLM versus solver.** Does the agent beat a plain numeric optimiser on the same controls and target?

## Setup

### Pipeline

```
Claude Code --mcp-config--> spike MCP server (Python, stdio)
                              | writes params into the .RPP
                              v
                            REAPER -renderproject  -> master + stem WAVs
                              |
                              v
                            dsp.py (spike #5) -> snapshot JSON -> tool reply
```

- **Offline only.** Each measure is a command-line render, the same way `run-reaper-matrix.sh` already renders. There is no transport, no loop points and no PDC to worry about. One render of a 4-bar loop should take a few seconds.
- **Python owns the state.** The MCP server keeps the user values and the agent layer for each track, writes them into the project as strip parameters, renders, and analyses. REAPER never runs between renders.
- **The operator can listen at any point.** Every iteration's `.RPP` is kept, so any state opens in REAPER as a normal project.

### Strip: a JSFX matching P06

Each track ends with `sp_strip.jsfx`: gain, constant-power pan, M/S side gain, and 5 RBJ biquads (low shelf, 3 bells, high shelf). This is the P06 spec, so the agent's moves mean the same thing they will mean in the plugin. DAW faders and pans stay at unity and centre, so the measurement point matches `insert_pre_daw_fader`.

REAPER's native `D_WIDTH` is not M/S side gain, and ReaEQ's band shapes are not exactly RBJ. Using them would make the results not transfer, which is why the strip is custom.

Check before use: render pink noise through the strip with each band set, and compare the measured response with the RBJ formula at 30 frequencies. The pass bar is 0.05 dB.

### Analysis

`prototypes/telemetry-dsp/dsp.py`, unchanged, on the rendered master and stems: `lufs`, `true_peak_db`, `crest_factor_db`, `phase_correlation`, `stereo_width_db`, `balance_db`, `bands_db`, `tonal_db`, and C2 masking alerts with the 30-cell matrix. The window is the whole render, which is a whole number of loops by construction.

### MCP server

The four tools with the same shapes as `schemas/tools/`. Replies are validated against those schemas, so drift from the M1 contract shows up as a failure.

- `sp_status`, `sp_measure`, `sp_apply` and `sp_resolve` work as in [architecture section 6](../architecture/README.md#6-mcp-tool-surface), minus the transport states. `sp_measure` renders and returns at once.
- `reach`, the limits table, `admit` and `verify()` follow [section 7](../architecture/README.md#7-the-closed-loop), ported to Python. Only the verdict rules and clamps carry over. Leases, `Paused` and reconnects do not.
- The iteration cap is a server flag: 4 for the M1 arms, 12 for the loop arm. In the loop arm, Continue is pressed automatically.
- **Spike extension:** in target arms, the snapshot carries a `reference` block with the reference mix's master `lufs`, `tonal_db`, `stereo_width_db` and `phase_correlation`, plus the current distance to it. This field is not in `schemas/snapshot.json`. It is a draft of the #9 surface.

### Agent

`claude -p --strict-mcp-config --mcp-config <file>`, as in spike #2, with the model pinned to `claude-opus-5-5`. The prompt is a fixed, committed file per arm, and it gives the agent no hint about which tracks were changed. Each run keeps its transcript, every tool call, every render and the final `.RPP`.

## Material

- **5 songs** from openly downloadable multitracks (Cambridge-MT or similar), 8 to 12 tracks each, cut to one 4- or 8-bar loop. Check each project's terms. No audio goes into git.
- **1 synthetic control**: the `masking_demo` signals from spike #5, where the right answer is known exactly.
- **Reference mixes.** For each song the operator builds a balanced mix using only the strip. Every reference is therefore reachable with the agent's own controls. This is the ground truth for recovery.
- **Perturbations.** 4 per song, from fixed seeds, inside the cumulative clamp: level ±2 to 6 dB on 3 tracks, pan ±0.2 to 0.5 on 1 track, and one EQ band ±3 to 6 dB on 2 tracks.

## Arms

| Arm | Target given | Iteration cap | Snapshot | Runs |
|---|---|---|---|---|
| **T0** | none | 4 | full | 5 songs × 4 perturbations × 3 repeats = 60 |
| **T1** | reference master features | 4 | full | 60 |
| **L** (loop) | reference master features | 12, auto Continue | full | 60 |
| **A1** | reference master features | 4 | alerts only, no cells | 2 songs × 4 × 3 = 24 |
| **A2** | reference master features | 4 | `bands_db` only, no `tonal_db` | 24 |
| **B0** | none | 0 | none (do nothing) | 20 |
| **B1** | reference master features | 50 renders | none: Nelder-Mead on the same controls, minimising the distance below | 20 |

The 3 repeats measure how much the agent varies run to run. Runs go one at a time, overnight. The report records token use and wall time per run.

## Measures

- **Parameter error** (recovery). Per control, the distance from the reference values, in the units of the limits table (level dB, pan, EQ gain dB). Before summing level errors, subtract the mean level offset across tracks, because a global gain change is not a balance error. The headline number is the **error reduction** `1 - err_end / err_start`.
- **Feature distance** (target). The maximum over master `tonal_db` bands of the absolute difference from the reference, plus the absolute differences in `lufs` and `stereo_width_db`. The starting guess for "within tolerance" is every band within 1.0 dB and width within 1.5 dB. It must stay above the 0.24 dB window spread measured in spike #5.
- **Goodhart rate** (loop). The share of runs where feature distance fell to tolerance but parameter error ended above its starting value. This is the direct test of caveat 1: measuring right without being right.
- **Contract use.** Clamp rate, rejection codes, verdict counts, iterations used, and how often `expect` named the track that was actually perturbed.
- **Listening.** For 2 songs, the operator does blind, loudness-matched comparisons of perturbed start versus agent end (T1 and L), and agent end versus reference. Each pair gets 10 trials.

## Pass bar

| Question | Pass | If it fails |
|---|---|---|
| Recovery (T1) | Median error reduction of 50% or more. Beats B0 in at least 80% of runs. No run ends with master true peak above -1.0 dBTP. | Find out whether the agent misreads the snapshot (transcripts) or the snapshot cannot show the problem (feature distance stays high). |
| Target (T1 vs T0) | T1's median error reduction beats T0's by 15 points or more. | Reference matching is a weaker lever than #9 assumes. Deprioritise it. |
| Loop (L) | Reaches tolerance in at least 70% of runs within 12 applies. Goodhart rate below 30%. | Master-only targets do not pin the mix. #9 needs per-track targets, a listening step, or a stop rule other than distance. |
| Features (A1, A2) | Report only. A feature whose removal changes neither error nor verdicts is a candidate to drop before P19 to P21 freeze it in C++. | n/a |
| Solver (B1) | Report only. | If B1 matches the target better at a similar render count, #9 should split the roles: the agent picks tracks and intent, a solver closes the gap. |
| Listening | Agent end preferred over the start in at least 75% of trials. | Numbers improved and the sound did not. The feature set is wrong, whatever the other rows say. |

The pass bars are starting guesses. If the first runs show they are badly placed, change them in this doc before the full run, with the reason recorded.

## What it decides

- **Pass:** P18 to P21 implement the snapshot as specified, and the feature cuts from A1 and A2 go into the plan. #9 gets a tested target surface and a loop design.
- **Partial pass** (recovery works, loop hits the Goodhart limit): M1 is unchanged. #9 is rescoped around per-track targets or human checkpoints.
- **Fail:** stop before P18. Iterating features in Python costs hours. Iterating them in the C++ analyzer costs PRs.

The spike does not block P01 to P17, which build infrastructure that every outcome needs. It should finish before P18 starts.

## Known limits

- **Offline is not live.** No transport, no PDC, no settling. Those are covered by P32, P33 and P38. Decision quality does not depend on them.
- **One operator's taste.** The reference mixes and the listening are one person's. The recovery test does not depend on taste, because it measures the distance to a mix the operator made. The listening row does.
- **Reachable references.** Every reference was built with the strip, so recovery is always possible. Real reference files, mixed with tools the agent does not have, will be harder.
- **One model.** Opus only. A Sonnet arm is cheap to add if the runner works.

## Build order

1. Strip JSFX and its response check. Prove that a stems render from the command line works with the isolated `reaper-cfg`.
2. Render plus `dsp.py` into a snapshot that validates against `schemas/snapshot.json`.
3. MCP server with `reach`, `admit` and `verify()`. Check its replies against `schemas/examples/tools.*`.
4. One manual Claude Code run on the synthetic control.
5. Operator builds the 5 reference mixes.
6. Runner script for the arms, then the full run.
7. Results go into this doc, replacing "planned" with a decision, in the format of the other spike docs.

Estimate: 2 to 3 days to step 4, the operator's reference mixes on top, then one or two overnight runs.
