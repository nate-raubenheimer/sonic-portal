# MCP tools

The hub serves two tools today: `sp_status` and `sp_measure`. The design has four. `sp_apply` and `sp_resolve` have schemas in [`schemas/tools/`](../../schemas/tools/) but no hub serves them until P27 lands. The hub lists a tool only once it serves it, so `tools/list` never shows a stub.

Sources, which this page mirrors:

- The text the agent reads, the titles, and the input schemas: [`core/src/hub/tool_descriptions.cpp`](../../core/src/hub/tool_descriptions.cpp).
- The input and output schemas: [`schemas/tools/`](../../schemas/tools/), with shared types in [`schemas/defs.json`](../../schemas/defs.json).
- Example replies: `schemas/examples/tools.<tool>.output*.json`.

To print the live list from a running hub, see [Connect an MCP client to a test hub](../how-to/connect-an-mcp-client.md).

## Endpoint

| Property | Value |
|---|---|
| Transport | Stateless Streamable HTTP, `POST /mcp` on `127.0.0.1`, port 47900 to 47909 |
| Authentication | `Authorization: Bearer <token>`, the per-user install token. A missing or wrong token gets HTTP 401. |
| Other HTTP answers | 403 for a non-local `Origin` or `Host`, 405 for any method other than POST, 404 for any path other than `/mcp`, 202 for a notification |
| Methods | `server/discover`, `initialize`, `tools/list`, `tools/call`, `ping` |
| Protocol versions | `initialize` echoes `2026-07-28`, `2025-11-25`, `2025-06-18`, or `2025-03-26`. Any other version gets `2025-11-25`. |
| Tool results | `structuredContent` that matches the tool's output schema, plus the same JSON as one text block |
| Errors | A refusal is a tool result with `status: "rejected"`, not a JSON-RPC error |

## sp_status

| Property | Value |
|---|---|
| Title | Sonic Portal status |
| Read-only | yes |
| Input | none. The schema allows no properties. |
| Output schema | [`sp_status.output.json`](../../schemas/tools/sp_status.output.json) |

Output fields:

| Field | Always present | Meaning |
|---|---|---|
| `session_id` | yes | The project's session id, a UUID |
| `project_label` | yes | The project label |
| `phase` | yes | The loop state. See [phases](#phase-values). |
| `next_action` | yes | What the agent should do next. See [next actions](#next_action-values). |
| `user_prompt` | no | Text to relay to the human, present when a human action is needed |
| `transport` | yes | `playing`, `looping`, `loop_known`, `tempo_bpm`, `time_signature`, and, when known, `loop_start_bar` and `loop_end_bar` |
| `budget` | yes | `iterations_used` of `iteration_cap` moves spent in this pass |
| `deadband_db` | yes | Differences below this many dB count as balanced. 1.5 dB. |
| `limits` | yes | Per control (`level_db`, `pan`, `width_db`, `eq_gain_db`, `eq_freq_oct`, `eq_q_log2`): `min_move`, `step`, and `cumulative` |
| `tracks` | yes | One entry per connected track. See below. |
| `warnings` | yes | A list of `{code, message}` |
| `baseline_snapshot_id` | no | The snapshot to name as `based_on` in the next `sp_apply` |
| `trial` | no | The open or last trial. No hub fills it until P27. |

Fields of each entry in `tracks`:

| Field | Meaning |
|---|---|
| `track_id` | `trk_` and 6 hex digits. Stable across project reloads. |
| `name`, `role`, `group` | `role` is `track`, `group`, `master`, or `unknown` |
| `connected`, `agent_enabled` | A track whose role is `master` or whose `agent_enabled` is false takes no moves |
| `user` | What the human set: `level_db`, `pan`, `width_db`, and 5 `eq` bands (`band`, `kind`, `freq_hz`, `gain_db`, `q`) |
| `agent` | The agent's committed offsets: `level_db`, `pan`, `width_db`, `eq` (`gain_db`, `freq_oct`, `q_log2` per band), and `makeup_db` |
| `effective` | What plays now: `user` plus the agent layer |
| `reach` | Per control, the delta range `{lo, hi}` the next move may take, with `lo <= 0 <= hi` |

## sp_measure

| Property | Value |
|---|---|
| Title | Sonic Portal measure |
| Read-only | yes |
| Output schema | [`sp_measure.output.json`](../../schemas/tools/sp_measure.output.json) |

Input, from [`sp_measure.input.json`](../../schemas/tools/sp_measure.input.json). Every parameter is optional.

| Parameter | Type | Range | Default | Meaning |
|---|---|---|---|---|
| `wait_s` | integer | 0 to 25 | 20 | How long the call waits for something to report. Safe to call again. |
| `loops` | integer | 1 to 4 | set in the master | Window length in whole loops |
| `fresh` | boolean | | `false` | Take a new window even if a baseline exists |

Output fields:

| Field | Always present | Meaning |
|---|---|---|
| `phase` | yes | `waiting_for_playback`, `measuring`, or `ready` in today's hub |
| `next_action` | yes | `ask_user_to_play_loop` or `ask_user_to_set_loop` while waiting, `wait` while measuring, `propose_move` or `stop` when ready |
| `user_prompt` | no | Text to relay to the human, such as "Set a loop on the section to balance and press play." |
| `progress` | no | While measuring: `fraction` of the window heard, `tracks_reported` of `tracks_expected` |
| `snapshot` | no | When ready: the measurement. See below. |
| `warnings` | no | Anything that limits what the reply can be trusted for, such as `masking_unverified_host` |
| `trial`, `verification` | no | The trial's state and report. No hub fills them until P27. |

Fields of `snapshot` ([`schemas/snapshot.json`](../../schemas/snapshot.json)):

| Field | Meaning |
|---|---|
| `snapshot_id` | `snap_` and at least 3 digits, such as `snap_001` |
| `window` | `loops`, `seconds`, `samples`, `sample_rate`, `start_sample` on the DAW timeline, and `settled` |
| `measurement_point` | Always `insert_pre_daw_fader` |
| `master` | Metrics of the master bus |
| `tracks` | Per track: `track_id`, `name`, `role`, `group`, and `metrics` |
| `masking_alerts` | Up to 10 bands where two tracks cover each other: `band`, `tracks`, `overlap_db`, `level_diff_db`, `severity` |
| `mix_check` | `status` (`ok`, `suspect`, or `unknown`), `worst_abs_db`, and `diff_db` per band |

Metrics, per track and for the master: `lufs`, `true_peak_db`, `crest_factor_db`, `phase_correlation`, `stereo_width_db`, `balance_db`, `bands_db`, and `tonal_db`. The 7 bands are `sub_20_60`, `bass_60_250`, `low_mid_250_500`, `mid_500_2k`, `upper_mid_2k_4k`, `presence_4k_8k`, and `air_8k_20k`.

No host is verified for masking yet ([`core/src/hub/host_support.cpp`](../../core/src/hub/host_support.cpp)). Every snapshot therefore has an empty `masking_alerts` list and a `masking_unverified_host` warning, and `next_action` after a measurement is `stop`. `sp-hubd --masking on` turns masking on for tests.

## phase values

From `Phase` in [`schemas/defs.json`](../../schemas/defs.json): `idle`, `waiting_for_playback`, `measuring`, `ready`, `applying`, `settling`, `awaiting_decision`, `committing`, `rolling_back`, `paused`, `faulted`. The states from `applying` to `rolling_back` need a trial, which needs P27.

## next_action values

From `NextAction` in [`schemas/defs.json`](../../schemas/defs.json): `call_measure`, `propose_move`, `resolve_trial`, `wait`, `ask_user_to_play_loop`, `ask_user_to_set_loop`, `ask_user_to_approve`, `select_project`, `stop`. The table that maps each loop state to its `next_action` is in [architecture section 6](../architecture/README.md#6-mcp-tool-surface).
