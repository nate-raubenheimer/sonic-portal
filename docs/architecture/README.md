# Sonic Portal M1 architecture

## Summary

The track plugin owns the sound. The master plugin owns the conversation. Each track plugin keeps two layers per control. The **user layer** is the host parameters, automatable and the human's. The **agent layer** is additive offsets in plugin state, and it is the only thing MCP can change. Every agent move is a delta that passes one pure function, `GuardrailEngine::admit`, which clamps it into `reach`. `reach` is the interval a control may move in the next apply after the step clamp, the cumulative clamp (measured on the agent layer, so "how far from what the human set" is one number) and the absolute range. The agent sees the same `reach` in `sp_status`, and each track re-checks every layer it receives against it. The master hosts a **hub**: one non-JUCE, single-threaded actor that owns the registry, the loop state machine, checkpoints and the MCP server. Tracks connect out to it over localhost TCP with a per-install token. One listener per master serves both `/mcp` (HTTP) and the track protocol (NDJSON). The loop is a pure reducer, `step(model, event) -> (model, effects)`, so every rule runs in unit tests with no DAW. The agent sees four tools: `sp_status`, `sp_measure`, `sp_apply`, `sp_resolve`. `sp_apply` names the snapshot it was based on and blocks through apply, settle and verify. An improved move commits and a regressed or invalid move rolls back before the reply. Only a neutral move waits for `sp_resolve`. Every reply says what to do next in `next_action`. After the first measurement a move costs one call. Agent moves never touch host parameters, so DAW undo and automation are left alone, and committed offsets survive project save in the track's own state.

```
 MCP client (Claude Code, direct URL + token)  MCP client (Claude Desktop, Claude Code)
        | HTTP POST /mcp, Bearer token                    | stdio
        |                                         +-------v--------+
        |                                         | sonic-portal-mcp|  reads discovery files
        |                                         | (bridge, sp-net)|  and the token file,
        |                                         +-------+--------+  picks the project
        +---------------------+---------------------------+
                              | 127.0.0.1:47900..47909 (one port per live master)
 +----------------------------v--------------------------------------------+
 | MASTER PLUGIN (JUCE glue)                                               |
 |  audio thread: pass-through, copy to ring, publish TransportCell        |
 |  analysis thread: master-bus Analyzer                                   |
 |  +--------------------------- HUB (sp-core + sp-net, one thread) ----+  |
 |  | HTTP/MCP codec | track-link codec | Registry | LoopModel+step()   |  |
 |  | GuardrailEngine (reach, admit) | Snapshot builder (masking C2)    |  |
 |  | Checkpoints | parked calls (blocking sp_apply, sp_measure)        |  |
 |  +--------------------------------------------------------------------+  |
 |  message thread: UI (Continue, Hold, label, separate project) -> MPSC   |
 +----------------------------^--------------------------------------------+
                              | NDJSON over TCP, opened by each track
      +-----------------------+-----------------------+
 +----v-------------------+                      +----v-------------------+
 | TRACK PLUGIN           |        ...           | TRACK PLUGIN           |
 | audio: strip DSP, ring,| host params = user   | net thread: client,    |
 | sample-exact window    | layer; AgentState =  | reconnect, dead-man    |
 | start (EpochRequest)   | committed + optional | message thread: host   |
 | TrackController -> RT  | trial (in state)     | info, UI, state        |
 +------------------------+                      +------------------------+
```

## 1. Modules and boundaries

| Module | Contents | Depends on | Portable? | Licence |
|---|---|---|---|---|
| `sp-core` | `core/include/sp/*.h` types; `GuardrailEngine` (`reach`, `admit`, `check_layer`); `step()`, `verify()`, `next_action()`; `Analyzer` (LUFS, true peak, FFT bands, C2 masking); `StripProcessor` (gain, pan, M/S width, 5 biquads); the `rt.h` primitives (`TripleBuffer`, `EpochRequest`, `SampleRing`, `TransportCell`), header-only; JSON codecs for wire and MCP; `Hub` (registry, routing, snapshot builder); ports | C++20 std, one header-only JSON library, and vendored pocketfft (header-only, BSD-3) for the FFT | Yes. No JUCE, no sockets, no clock, no threads. Compiles on CI with no JUCE include path. | AGPL-3.0-or-later or MIT |
| `sp-net` | `LineSocket`, `Listener`, minimal HTTP/1.1 server, discovery store, token file, `poll` loop, `Clock` | POSIX, Winsock | Per OS, thin. | AGPL-3.0-or-later or MIT |
| `sp-juce` | `TrackProcessor`, `MasterProcessor`, editors, host-info adapters, playhead adapter, state (de)serialiser, thread ownership | JUCE 8, clap-juce-extensions, `sp-core`, `sp-net` | No. This is the only code that includes JUCE. | AGPL-3.0-or-later |
| `sonic-portal-mcp` | stdio MCP bridge | `sp-net`, JSON codec | Yes. | AGPL-3.0-or-later or MIT |
| `schemas/` | JSON Schema for the tools, the wire and discovery | none | Yes. | AGPL-3.0-or-later or MIT |
| `sp-hub` (not in M1) | the same `Hub` class in its own process | `sp-core`, `sp-net` | Yes. | AGPL-3.0-or-later or MIT |

Rules, enforced by CMake target visibility and a CI grep:

- `sp-core` never includes JUCE or an OS header. Time enters as `ports::Clock` and `TransportView`. Sockets enter as `ports::TrackLink`.
- The hub never calls into a processor. The master's audio thread publishes `rt::TransportCell` through a seqlock, and the hub reads it.
- The hub is hostable in the master plugin (M1) or in a helper process (spike #1's fallback for a sandboxed AU master). The master plugin then becomes a client that sends transport and master-bus results. Nothing in `Hub` changes. This is why the hub is its own module.
- Never set `AU_SANDBOX_SAFE` on the master AU (spike #1). The track AU may be sandbox safe, because outbound connect works inside the sandbox.
- Nothing in an MIT-offered module may include a JUCE header or copy JUCE code. The CI grep that keeps JUCE out of `sp-core` also keeps the MIT offer honest.

Testing the pure core: `step()` runs under fake ports with scripted events. `reach()` and `check_layer()` get property tests: for random user values and layers, `reach` contains 0, and every delta inside `reach` passes `check_layer`. The `Analyzer` is checked against the 73 golden checks from `prototypes/telemetry-dsp`. The schemas in `schemas/` are validated by `schemas/validate.sh`.

## 2. State ownership

Each piece of state has one owner. Where a copy exists, it is a cache that the owner can rebuild, and nothing else writes it.

| State | Owner | Lives in | Persisted |
|---|---|---|---|
| User params (level, pan, width, EQ, bypass) | The host, through the track's parameter tree | Track plugin, host parameters | By the DAW |
| `user_rev`, a counter of user edits | Track plugin | Track memory, reported in `track_state` | No. Starts at a random value in each plugin instance, so a restarted counter cannot repeat an old stamp. |
| Committed agent layer and `layer_rev` | Track plugin | `AgentState.committed` in the track's state chunk | Yes, with the project |
| Trial agent layer | Track plugin | `AgentState.trial`, one optional `{id, layer}`, volatile | No. Dropped on save and by the dead-man timer |
| Track name override, role, group, `track_uid`, `bound_session`, agent A/B switch | Track plugin | Track state chunk | Yes |
| Host-given name, colour, role flags | Host (read-only) | Cached in `TrackInfo` | No, re-delivered on load |
| Registry (who is connected, last `TrackState`) | Hub | Hub memory | No. Rebuilt from `hello` and `track_state` |
| Loop state, iteration counter, open trial, last trial, parked calls | Hub (`LoopModel`) | Hub memory | No. A reload starts at `Idle` |
| Undo checkpoints (committed layers of every track at each apply) | Hub | Ring of 16 in hub memory | No. They are a convenience for `revert_all` |
| Snapshots, each with per-track stamps (`user_rev`, the agent layer that played) | Hub | Ring of 8, `shared_ptr<const Snapshot>` | No |
| Session id, label, window loops, fallback bars, iteration cap | Master plugin | Master state chunk | Yes |
| Transport (playing, loop, tempo, position) | Host, read by the master's audio thread | `rt::TransportCell` seqlock | No |
| Discovery record, including standby | Hub | `<dir>/hubs/<instance>.json` | Written on start, removed on stop |
| Install token | sp-net, first writer wins | `<dir>/token`, mode 0600 | Yes, per user account |
| Audit log (every call, move, verdict) | Hub, written by a log thread | JSONL file | Append-only, for research |

The one deliberate duplicate is the committed layer. The track holds it, because it is the authority and it must work with no master. The hub holds a copy in the registry only to build checkpoints and to compute `reach`. On every `hello`, `track_state` and `layer_ack` the hub overwrites its copy from the track. The hub never invents a committed layer. For the same reason a commit waits in `Committing` for the acks before the loop returns to `Ready`.

## 3. Threads and data crossing

The audio thread never allocates, locks, or does I/O. It reads and writes only pre-allocated memory, atomics and lock-free queues. The types are in `core/include/sp/rt.h`.

| Thread | Where | Does | Receives from | Sends to |
|---|---|---|---|---|
| Audio | Each plugin | Strip DSP (track), ring copy from the exact window start, transport publish | `rt::RtParams` triple buffer, `rt::EpochRequest` | `rt::SampleRing` (`BlockMeta` plus samples), meter atomics, `rt::TransportCell` (master) |
| Message (host UI) | Each plugin | Host callbacks, parameter edits, editor, state load and save, `user_rev` | Host | `TrackController` (mutex), hub MPSC (master) |
| Analysis | Each plugin | `Analyzer`: K-weighting sums, true peak, FFT bands, cells | `SampleRing` | `WindowResult` to the net thread (SPSC) |
| Net | Track: client loop. Master: hub thread | Sockets, parse, route, `admit()`, `step()`, timers, parked-call deadlines | Sockets, MPSC, analysis results | Sockets, `EpochRequest` (track) |
| Log | Master | Audit JSONL | Hub (SPSC) | Disk |

Crossings:

- **Params to audio.** `TrackController` composes `effective(user, active_layer)` into a plain `RtParams` struct and publishes it to a `TripleBuffer`. Writers (the message thread for host parameters, the net thread for layers) are serialised by one mutex that the audio thread never takes. The audio thread picks up the newest buffer with one atomic exchange at block start. `RtParams` is trivially copyable, so nothing is allocated on the swap.
- **Smoothing.** Level, pan and width ramp linearly over `ramp_samples` (default 50 ms, set by the hub per move). EQ gain, frequency and Q ramp per 64-sample control block, and biquad coefficients are recomputed on the audio thread from the ramped values (pure arithmetic, no allocation). Host automation uses a 20 ms ramp.
- **Window start, sample-exact.** `window_arm` gives the window's first sample on the host timeline, on the shared 1024-sample grid. The net thread writes it into `rt::EpochRequest`, a seqlock whose fields are all atomics. At each block start the audio thread reads it. On the block whose timeline range contains `start_sample`, it writes `BlockMeta.epoch_start_offset = start_sample - block_start` and copies samples from that offset on. The analysis thread resets its accumulators at that sample. So every track's window opens on the same timeline sample whatever its block size (REAPER delivered 15 to 512 samples in spike #3), and no audio from before the reset leaks into a frame. If an agent ramp is still running at the start sample, the track aborts the window with `missed`. Host automation ramps do not count, because baseline and verify hear the same automation. A window whose start never comes within one loop plus the margin is also `missed`.
- **Audio to analysis.** The audio thread copies into a per-plugin SPSC ring (about 11 s of stereo float, allocated in `prepareToPlay`) only from the window start until the window and the band frame that settles it have been processed. Nothing is copied when idle. `BlockMeta` carries the timeline position and the length. The audio thread decides every early end itself (`WindowCapture`: stopped, a jump that is not a loop wrap, a full ring as `overrun`, a ramp or a start that never came as `missed`) and pushes one record with no samples that names it, so the analysis thread reads the window's whole story in order. The audio thread never waits.
- **Offline render.** When `isNonRealtime` is true, the audio thread drains the ring through the same `Analyzer` after each block, with the same start offset. A non-real-time host has no deadline, and this keeps a 90x render correct. Windows count samples, never milliseconds.
- **Window buffers.** The net thread allocates the cell matrix when `window_arm` arrives (up to 1 MB for a 64 s window) and hands it to the analysis thread. Allocation never happens on the audio thread.
- **Transport.** The master's audio thread writes `rt::TransportCell`, a seqlock over atomics. The hub reads it every 50 ms and emits `EvTransport` on a change. `jump_epoch` bumps on a seek that is not a loop wrap, a tempo change, or a sample-rate change.
- **UI to hub.** Buttons (Continue, Hold, Make this a separate project, settings) push commands into a mutex-guarded MPSC queue and ring a self-pipe. The hub thread is the only writer of hub state.
- **Hub I/O.** One `poll` loop serves the listener, every track socket and every MCP socket. All sockets are non-blocking. A connection whose send backlog passes 1 MiB is dropped. A blocking `sp_apply` or `sp_measure` is a `ParkedCall` with a deadline in `LoopModel`, not a blocked thread.

## 4. Track to hub wire protocol

**Framing.** UTF-8 JSON, one object per line, `\n` terminated, over a TCP connection the track opens to `127.0.0.1`. Maximum line 4 MiB. Each line is `{"v":1,"id":n,"re":m?,"t":"<type>", ...}`. `id` is the sender's counter and `re` answers a request id. JSON keeps it debuggable with `nc`, and spike #1 already ran it. Binary frames are not needed, because the cell matrix travels once per window as base64 (45 kB for 8 s).

**One port, two protocols.** The hub listens on the first free port in 47900..47909. The first byte of a connection decides. `{` is the track protocol, and an uppercase ASCII letter is HTTP. This means one firewall exposure, one discovery value and one thing to bind in a sandbox.

**Messages** (schemas in `schemas/wire/`, direction in the types in `core/include/sp/wire.h`):

| Direction | `t` | Purpose |
|---|---|---|
| track to hub | `hello` | Protocol range, install `token`, `uid`, pids, format, `resume{bound_session, layer_rev, trial}` |
| track to hub | `track_state` | Name, role, user params, `user_rev`, agent state (committed plus optional trial), `layer_rev`, latency, suspended. Sent after `welcome` and on every change |
| track to hub | `layer_ack` | Answer to `layer_set`, with the resulting `layer_rev` |
| track to hub | `window_result` | Metrics plus base64 `frames x 30` float32 cell powers |
| track to hub | `window_abort` | `transport_stopped`, `transport_jumped`, `host_suspended`, `overrun`, `sample_rate_changed`, `missed` |
| hub to track | `welcome` / `reject` | Chosen protocol, hub identity, `track_id`, `bind_to_hub`. Reject codes include `bad_token` and `duplicate_track`. A later `welcome` with a new session is a rebind |
| hub to track | `layer_set` | `op` = `trial`, `commit`, `rollback`, `restore`, plus the full layer, `ramp_ms`, `layer_rev` |
| hub to track | `window_arm` / `window_cancel` | Window spec in timeline samples |
| hub to track | `agent_enable`, `bye` | A/B bypass of the agent layer, orderly close |
| both | `ping` / `pong` | Heartbeat |

**Versioning.** `hello.proto = {min,max}`. The hub answers `welcome.proto` with the highest shared major, or `reject proto_unsupported` and closes. New optional fields and new message types do not bump the major. A reader ignores unknown fields, and ignores and logs an unknown `t`.

**Idempotence.** The agent layer changes only through `layer_set`, which is a full replacement carrying `(trial, op, layer_rev)`. The track keeps `layer_rev` and treats a repeated `(trial, op, rev)` as a no-op that it acks again. Before it touches the audio path, it re-validates the layer with `check_layer(op, next, committed, user)`. For a trial, every control's change from the committed layer must lie inside `reach`. For a restore, every offset must lie inside its cumulative limit. Anything else gets `ok:false, layer_outside_limits`. A track never trusts the hub for safety.

**Heartbeat and loss.** The hub pings every second. Either side declares the link dead after 5 s of silence. A track that loses the hub keeps playing with its last effective state, shows "disconnected", and starts a 10 s dead-man timer. When the timer fires, it drops its trial layer (a 50 ms ramp back to committed). A committed layer is never dropped. Hub side, a lost track in `Applying`, `Settling` or `AwaitingDecision` sends the whole trial to `RollingBack`.

**Reconnect.** Backoff 250 ms doubling to 2 s with jitter. Each attempt re-reads the discovery directory, then falls back to scanning 47900..47909 with `hello`. After a reconnect, `hello.resume` lets the hub reconcile:

| Track says | Hub has | Hub does |
|---|---|---|
| `trial` set | the same trial open | Nothing. The trial continues. |
| `trial` set | `last_trial` is that trial, outcome `committed` (the commit was lost in flight) | `layer_set commit` again |
| `trial` set | anything else (the master was reloaded, or the trial was rolled back) | `layer_set rollback` |
| `layer_rev` differs from the hub's copy | any | Overwrite the copy from `track_state`. Never push. If the track already dropped a trial the hub committed, the next `sp_apply` on that track is refused as `stale_snapshot`, so the agent measures again. |
| `bound_session` differs from this hub's | n/a | `reject session_mismatch` unless the user picked this hub |

**Two masters and two projects.** A track binds by the first rule that gives one answer:

1. A live, listening hub whose session id equals `bound_session` (saved in the track's state).
2. If unbound: the hubs whose `pid` or `parent_pid` equals the track's. This separates two DAW processes. It does not separate two projects in one process, nor out-of-process hosts such as Bitwig or REAPER bridging, so it is a tie-break only.
3. If unbound: exactly one live hub.
4. Otherwise `welcome.bind_to_hub = false`, and the track window shows a picker (project label, pid, track count). The choice is saved as `bound_session`.

A bound track never auto-switches. If its hub is absent it waits and says so.

Rule 1 needs one listening hub per session id. A new master mints its own session id, so two live masters share one only when a master is duplicated in the DAW (its state is copied) or a project is open twice (a copy, or "save as" while the original stays open). The later master goes **standby**. A master checks the discovery directory on start, before it binds, and every 2 s. If it finds a live, listening record with its own session id and an earlier `started_unix_ms` (instance string breaks a tie), it does not bind a port, publishes its record with `standby: true` and no port, and serves neither tracks nor MCP. Its window says "Another open master uses this project ID" and offers **Make this a separate project**. That button mints a new session id, records `forked_from` with the old id, and starts listening. A standby master that finds no live holder of its id any more leaves standby by itself, which covers closing the original after "save as".

The copied project's tracks carry the same `track_uid`s and `bound_session` as the original's, so they reach the original's hub. The second `hello` with a live uid gets `reject duplicate_track`. A track rejected that way does not mint a new uid. It shows "This project appears to be open twice" and waits. When a hub with `forked_from` equal to its `bound_session` appears, the track runs the unbound rules over the forked hubs only, binds to the one that gives one answer, and saves the new `bound_session`. A track that was never duplicated binds as usual. In one DAW process with two copies of a project open, which copy's track wins the uid race is not deterministic. A track whose transport does not run with its hub's transport during a window is left out of the snapshot and listed in a `transport_mismatch` warning, so a cross-wired track cannot be measured or moved, and the track picker fixes it.

## 5. Discovery, auth and the stdio bridge

**Directory.** `<dir>` is `~/Library/Caches/SonicPortal` on macOS, `%LOCALAPPDATA%\SonicPortal` on Windows, and `$XDG_RUNTIME_DIR/sonic-portal` on Linux. On macOS the home directory comes from `getpwuid(getuid())`, not `$HOME`. `getpwuid` returns the account's home even when a host process sets `$HOME` to something else, as a full App Sandbox host does with its container. This is a precaution inferred from Apple's documented sandbox behaviour. Spike #1 saw no `$HOME` redirect in any row, including the sandboxed AU service, so it is not a finding.

**Discovery records.** Each hub writes `<dir>/hubs/<instance>.json` atomically (temp file, then rename) with `{session, label, instance, pid, standby, port, mcp_url, forked_from?, started_unix_ms, version}` (`schemas/discovery/hub_record.json`). A standby record has no `port` and no `mcp_url`. A reader treats a record as stale if its pid is dead or its port refuses. Spike #1 saw a killed host leave files behind, so staleness is checked on every read. If the directory is unreadable, tracks and the bridge port-scan 47900..47909.

**Token.** One random 32-byte token per user account, hex encoded, in `<dir>/token` with mode 0600. On Windows the file has an ACL for the user only. On Linux it is `$XDG_CONFIG_HOME/sonic-portal/token`, because `$XDG_RUNTIME_DIR` is cleared at logout. The first plugin or bridge that needs it creates it with `O_EXCL`. The token is required by default, with no switch to turn it off. MCP HTTP requests need `Authorization: Bearer <token>` and get 401 without it. A track sends it in `hello` and gets `reject bad_token` without it. The token never appears in a discovery record. Without it, any local process could drive the mix. With it, a process needs to read a file that only the user can read, and the audit log records every call. macOS may purge `~/Library/Caches`. The bridge re-reads the token file on every call, so it is unaffected. A client configured with a direct URL needs the setup command again. A track that cannot read the token file cannot connect. That is expected only in a full App Sandbox host such as GarageBand, which is untested and not supported in M1.

**MCP transport** (spike #2). Stateless Streamable HTTP at `POST /mcp` on `127.0.0.1`.

- Implements `server/discover` (Claude Code calls it first), `initialize` (echoes the client's version if it is one of 2026-07-28, 2025-11-25, 2025-06-18, 2025-03-26), `tools/list`, `tools/call`, and answers notifications with 202.
- No sessions. GET and DELETE answer 405. A non-local `Origin` or `Host` gets 403. A missing or wrong bearer token gets 401.
- Tool results carry `structuredContent` that matches the tool's `outputSchema`, plus the same JSON as one text block for clients that ignore structured content.
- A blocking call holds its POST open for up to 25 s (`wait_s`). If the client disconnects, the parked call is dropped. For `sp_measure` no state changes. For `sp_apply` the trial carries on to its verdict, and the agent picks it up with `sp_measure` or `sp_status`.

**Clients.**

- One master, Claude Code. The master window has a **Copy setup command** button that fills in the real port and token: `claude mcp add --transport http sonic-portal http://127.0.0.1:47900/mcp --header "Authorization: Bearer <token>"`.
- Claude Desktop, or two masters. `sonic-portal-mcp` is a small stdio bridge. Register it once with `claude mcp add sonic-portal -- sonic-portal-mcp`. The bridge reads the discovery directory and the token file on each call, adds one local tool, `sp_projects`, and forwards the four hub tools to the selected hub with the token. It skips standby records. With exactly one live hub it selects it. With more than one, hub tools return `{status:"rejected", reason:"project_not_selected", next_action:"select_project", projects:[...]}` until the agent or user calls `sp_projects {select: "<instance>"}`. Every forwarded call carries `X-SP-Session`, and the hub answers `session_mismatch` if the project changed underneath, so an agent never sends moves to a project it did not choose.

## 6. MCP tool surface

Four tools. Schemas: `schemas/tools/*.json`. Examples: `schemas/examples/tools.*`. Errors are results (`status: "rejected"` with a code), not JSON-RPC errors, so the model can read them. Every reply carries `phase` and `next_action`, and `user_prompt` when the human has to act.

| Tool | Input | Output | Notes |
|---|---|---|---|
| `sp_status` | none | Session, `phase`, `next_action`, `user_prompt`, transport, budget, deadband, limits, every track (user params, agent offsets, effective, `reach`), warnings, `baseline_snapshot_id`, `trial` | Read-only and cheap. The agent calls it first. `reach` tells it, per track and control, the delta its next move may take, so it never does clamp arithmetic. |
| `sp_measure` | `wait_s` (0..25), `loops` (1..4), `fresh` | `phase`, `next_action`, `user_prompt`, `progress`, `snapshot` when complete, `trial` and `verification` once a trial has a report | Idempotent long-poll. Not playing: returns `waiting_for_playback`, `ask_user_to_play_loop` and a prompt such as "Set a loop on the section to balance and press play." Playing with the host's loop switch off: returns `waiting_for_playback` and `ask_user_to_set_loop`. Ready and not `fresh`: returns the held baseline at once. During or after a trial it returns that trial's state and report. |
| `sp_apply` | `based_on` (snapshot id), `moves` (1..4), `expect` (1..6), `reason`, `wait_s` (0..25), `dry_run` | `status` (`committed`, `rolled_back`, `awaiting_decision`, `settling`, `waiting_for_playback`, `rejected`, `dry_run`), `rejection`, per-move `outcome` with `requested`, `applied`, `clamp` or `rejection`, `trial_id`, `verification`, the verify `snapshot`, `baseline_snapshot_id`, `next_action` | Moves are deltas: `level` (dB), `pan`, `width` (side gain dB), `eq` (band 1..5, any of `gain_db`, `freq_oct`, `q_log2`). Blocks through apply, settle and verify. `dry_run` returns the clamped result without applying. |
| `sp_resolve` | `action`: `commit`, `rollback`, `revert_all`; `trial_id` | `status`, `refusal`, `phase`, `next_action`, `baseline_snapshot_id`, budget | `commit` and `rollback` decide a neutral trial. `revert_all` returns every track to the committed layers of checkpoint 0, the start of the pass. |

**`next_action`.** The plugin computes it with `next_action(model, refusal)`, a pure function in `loop.h`, so the model never has to infer the state machine.

| Loop state or refusal | `next_action` |
|---|---|
| `idle`, or refusal `no_baseline` or `stale_snapshot` | `call_measure` (with `fresh: true` after `stale_snapshot`) |
| `ready` with budget left | `propose_move`, or `stop` when the baseline has no medium or high masking alert |
| `measuring`, `applying`, `settling`, `committing`, `rolling_back`, or refusal `trial_pending` outside `awaiting_decision` | `wait` |
| `awaiting_decision` | `resolve_trial` |
| `waiting_for_playback` because the transport stopped or jumped | `ask_user_to_play_loop` |
| `waiting_for_playback` because the host plays with looping off | `ask_user_to_set_loop` |
| `paused` (iteration cap or Hold) | `ask_user_to_approve` |
| bridge, more than one project and none selected | `select_project` |
| `faulted` | `stop` |

`stop` is a hint. The agent may still propose a move, and the deadband still refuses one that chases a target already met.

**`based_on`.** Each snapshot stamps, per track, the `user_rev` and the agent layer that was playing when its window was armed. `sp_apply` names the snapshot it reasoned from. `admit` refuses the whole call with `stale_snapshot` if any targeted track's `user_rev` or committed agent layer differs from that snapshot's stamp, or if the hub no longer holds the snapshot. The comparison is by value, so a commit (the trial layer becomes committed, and the sound does not change) keeps the verify snapshot current, and a rollback makes the old baseline current again. Every reply names the snapshot to use next as `baseline_snapshot_id`.

This also makes a retried delta call safe. Deltas are not idempotent on their own: sending "+1 dB" twice would move 2 dB. If a reply is lost and the agent sends the same `sp_apply` again, the hub answers `trial_pending` while the first trial runs. After it commits, the targeted layer differs from the old snapshot's stamp, so the retry gets `stale_snapshot`. After it rolls back, the layer matches again and the retry is applied, which is right because the first attempt left nothing behind.

`user_rev` counts user edits, not automation playback. During playback, a control whose value changes in two or more blocks within one loop pass is treated as automated, and those changes do not bump `user_rev`. Every other change to a user parameter bumps it. This rule is inferred, not tested in hosts. Leaving automation out is safe, because baseline and verify hear the same automation and deltas hold (section 8). A knob turned by hand during playback may be counted as automation. The cost is a missed `stale_snapshot`, never an unsafe move, because `admit` and `check_layer` read the current user values.

**Typical call sequence.**

1. `sp_status`: `phase: idle`, `next_action: call_measure`.
2. `sp_measure`: blocks about 9.3 s at 4 bars, 120 bpm (1 s margin, one window plus one frame), returns `snap_042` and `propose_move`.
3. `sp_apply {based_on: "snap_042", ...}`: blocks through apply, settle and verify, about 9.5 s at 4 bars, 120 bpm (ack and ramp, 1 s margin, one window plus one frame). It returns `committed`, the verify snapshot `snap_043`, `baseline_snapshot_id: "snap_043"` and `propose_move`.
4. `sp_apply {based_on: "snap_043", ...}` for the next move, and so on.

So a pass costs two calls for the first move and one call for each move after it. A neutral verdict adds one `sp_resolve`. A window longer than `wait_s` (8 bars at 90 bpm is 21.3 s) returns `settling` with `next_action: wait`, and one `sp_measure` collects the result. `expect` is required so the verdict is computed from a stated intent and not from the model's story afterwards. An expectation with a `target` inside the 1.5 dB deadband is refused as `within_deadband`, which is how the plugin stops the agent from chasing a balanced mix.

Rejected as too many tools: one tool per control (`set_level`, `set_pan`, `set_width`, `set_eq`, `get_masking`, `undo`...). That is 8 or more tools with the same guardrail text repeated. Masking is part of the snapshot, so it needs no tool of its own.

## 7. The closed loop

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> WaitingForPlayback: sp_measure, transport stopped or looping off
    Idle --> MeasuringBaseline: sp_measure, playing
    WaitingForPlayback --> MeasuringBaseline: playing, looping on or not reported
    WaitingForPlayback --> Settling: playing again (verify resumes)
    MeasuringBaseline --> Ready: EvSnapshot
    MeasuringBaseline --> WaitingForPlayback: transport stopped or looping off
    Ready --> Applying: sp_apply admitted (iterations + 1, checkpoint saved)
    Ready --> Idle: loop range or tempo changed, track lost, revert_all
    Applying --> Settling: every layer_ack ok
    Applying --> WaitingForPlayback: every layer_ack ok, transport stopped or looping off
    Applying --> RollingBack: ack refused or timed out, track lost, Hold, tempo or loop changed
    Settling --> Committing: verdict improved
    Settling --> AwaitingDecision: verdict neutral
    Settling --> RollingBack: verdict regressed or invalid, track lost, Hold, tempo or loop changed
    Settling --> WaitingForPlayback: transport stopped or looping off
    AwaitingDecision --> Committing: sp_resolve commit
    AwaitingDecision --> RollingBack: sp_resolve rollback, lease expired, track lost, Hold
    WaitingForPlayback --> RollingBack: track lost, Hold, tempo or loop changed, verify pending
    Committing --> Ready: every commit ack or ack timeout (baseline = after)
    RollingBack --> Ready: every rollback ack or ack timeout (old baseline kept)
    Committing --> Idle: track lost
    RollingBack --> Idle: track lost, or every rollback ack after a lost track or a tempo or loop change
    Ready --> Paused: Hold, or a trial ends at the cap or by Hold
    Idle --> Paused: Hold
    WaitingForPlayback --> Paused: Hold, no trial
    MeasuringBaseline --> Paused: Hold
    Paused --> Ready: human presses Continue (counter = 0)
    Paused --> Idle: human presses Continue, no baseline held
    Idle --> Faulted: hub error
```

States are one `std::variant` (`core/include/sp/loop.h`), and each carries only its own data. A `Trial` exists only inside `Applying`, `Settling`, `AwaitingDecision`, `Committing` and `RollingBack`, and it holds the non-null baseline. `Ready` and `Paused` hold the baseline only. `Snapshot` has no public constructor, so "an unsettled snapshot" cannot be built. The agent cannot leave `Paused`. Only `EvUserContinue` from the master window does. Hold in the master window rolls back any trial and pauses. A Hold that lands while a commit or rollback is already sent ends the trial at once: the commit stands, because its verdict was improved or the agent chose it. `Paused` holds no baseline when Hold came before one, or when a lost track or another loop made it stale, so Continue returns to `Idle`.

**Interruptions.** A lost track rolls back any open trial, because its verify window can no longer hear every track, and the rollback waits only for the other tracks. Every baseline held then heard the lost track, so the loop keeps none: `Ready` returns to `Idle`, a trial ends in `Idle` (a commit or rollback already sent ends at once, its late acks not needed because no apply can follow before a fresh baseline), `Paused` drops its baseline, and a baseline window is re-armed. In `Ready`, a tempo change, or a loop that no longer fits the window the baseline heard (its length differs, or the baseline's start lies outside it), returns the loop to `Idle`. The comparison is with the baseline's window and the tempo it was measured at, so a change made while stopped counts too. The same check runs before every verify window is armed: after the trial acks, on a re-arm mid-verify, and when playback resumes a verify that waited. If the baseline no longer fits, the verdict would compare other music, so the trial rolls back as `transport_jump` and the loop ends in `Idle` with no baseline, as after a lost track. `revert_all` is accepted in `Idle` and `Ready`, restores checkpoint 0 and returns to `Idle`. The pass's first apply saves checkpoint 0, so before it `revert_all` changes nothing. With a trial open it is refused as `trial_pending`, and in `Paused` as `wrong_loop_state`. `sp_apply` in a `Paused` reached by the iteration cap is refused as `iteration_cap_reached`. A hub error faults the loop from `Idle`, as the hub starts. No event leaves `Faulted`.

**Blocking apply.** `sp_apply` is admitted in `Ready` and parks its call with a deadline of `wait_s`. `step()` answers the parked call when the loop reaches `Idle`, `Ready`, `AwaitingDecision`, `WaitingForPlayback`, `Paused` or `Faulted`, or when the deadline passes. On `EvSnapshot` in `Settling`, `step()` calls `verify()` and follows `disposition(verdict)`. `Improved` commits, `Regressed` and `Invalid` roll back, and `Neutral` asks the agent. `disposition` is derived from the report and never stored, so it cannot disagree with it. `LoopModel.last_trial` keeps the outcome, the report and the verify snapshot after the trial state is gone. That lets a late `sp_measure` or `sp_status` report a trial whose `sp_apply` timed out, and lets the reconnect table resend a lost commit.

**Window rule** (spike #5, `plan_window()`). A window is a whole number of loops (default 1), on a shared frame grid of 1024 samples, in timeline samples. Loop length comes from the host loop points, read only while playing (spike #3). If the host gives no loop information, the window is `fallback_bars` (default 4, set in the master window) from tempo and time signature. If the host plays with its loop switch off, no window is planned: the playhead runs on, so a baseline and its verify window would hear different music. The loop waits in `WaitingForPlayback` and asks the user to set a loop. Start = now + 1 s of audio, wrapped into the loop range and rounded up to the grid. Each track starts at exactly that sample (section 3). A snapshot is ready when the window has elapsed plus one analysis frame (8.34 s at 4 bars, 120 bpm, 48 kHz). A seek or a tempo change while playing aborts the window and arms a fresh one, unless a verify window can no longer match its baseline (see Interruptions). A stop, or the loop switch turned off, aborts the window and returns the loop to `WaitingForPlayback`, which keeps an open trial and resumes its verify window when playback starts again.

**Settling rule** (spike #5). `layer_set trial` makes the track ramp. The hub arms the verify window only after every ack plus the ramp, with the 1 s margin. The window then starts at its exact sample, so no pre-move audio is in it, and a ramp that is somehow still running aborts it as `missed`. Offline render uses the same rule because it counts samples.

**Reach and clamps.** The numbers are in `Limits` (`guardrails.h`). The agent cannot change them. For one control with user value u, committed offset a, step s, cumulative limit c and absolute range [L, H] (EQ frequency and Q in log2 space):

```
hi = max(0, min( s,  c - a,  H - (u + a)))
lo = min(0, max(-s, -c - a,  L - (u + a)))
```

`reach` always contains 0, so it never inverts. If a user edit pushes u + a past a bound, that side closes to 0 and the way back stays open. `effective()` saturates each control at its range, so the sound is always legal while that is so. `admit` clamps each requested delta into `reach` and names the term that bit as `clamp`. The track's `check_layer` uses the same function. The hub, the agent's view and the track can therefore not disagree about a limit.

| Control | Min move | Step clamp | Cumulative clamp (agent layer, per control) | Absolute range |
|---|---|---|---|---|
| Level | 0.25 dB | ±3 dB | ±6 dB | -60..+12 dB |
| Pan | 0.05 | ±0.25 | ±0.5 | -1..+1 |
| Width (M/S side gain) | 0.5 dB | ±3 dB | ±6 dB | -24..+6 dB |
| EQ gain, per band | 0.5 dB | ±3 dB | ±6 dB | -15..+15 dB |
| EQ frequency, per band | 0.05 oct | ±1/3 oct | ±2/3 oct | 20 Hz..20 kHz |
| EQ Q, per band | 0.1 (log2) | ×1.5 | ×2 | 0.2..10 |
| Auto gain after EQ | n/a | n/a | ±3 dB, own budget | n/a |

Other rules: at most 4 moves and 2 tracks per apply. One move per control per apply (`duplicate_control`). A move on a track with the agent switched off, a disconnected track, or a master is refused. A move whose clamped delta is below the minimum move is refused as `at_limit` when a limit shrank it, and as `below_min_move` when the request was too small. `iteration_cap` is 4 per pass (the user can set 1..5, and 5 is a compile-time ceiling). It counts every admitted apply, including rolled-back ones, and only a human press resets it. The hub checks the loop state (`trial_pending`, `no_baseline`, `iteration_cap_reached`) before `admit` runs, so the most useful refusal comes first. The deadband (1.5 dB) refuses an expectation whose target is already met within 1.5 dB. A clamp is not an error. The move is applied at the clamped value and the response says `clamped` and why, so the model learns the limits.

Why two clamps, and why on the agent layer: the step clamp bounds one decision. The cumulative clamp bounds the sum of decisions across passes, and measuring it on the agent layer means it needs no history log. When the human is happy, **Bake** folds the layer into the user params and zeroes it, which refills the budget. Only the human can do that.

**Auto gain.** After EQ moves the hub computes `makeup = predict_makeup(layer, user, tonal_db)` from the baseline spectrum and adds it to the trial layer (±3 dB). Verification looks at `tonal_db` and band deltas, which are gain-invariant (spike #5), so the makeup cannot hide a tonal change.

**Verdict** (`verify()`). Each expectation is `met` if its metric moved the right way by at least 0.5 dB, and, for a `target`, ended closer to it.

- `improved`: all met and no blocking collateral. Commits automatically.
- `neutral`: none regressed and some not met. Waits for `sp_resolve`, under a 10-minute lease, then rolls back.
- `regressed`: an expectation moved the wrong way, or blocking collateral. Rolls back automatically.
- `invalid`: the measurement cannot be trusted. Rolls back automatically.

Blocking collateral is master true peak above -1.0 dBTP and up more than 0.5 dB, master or track phase correlation down more than 0.3, a new `high` masking alert, or any track lost. `verify()` folds it into the verdict, so a trial that reaches `AwaitingDecision` can always be committed.

**Pre-fader measurement.** Insert plugins measure before the DAW fader (spike #5, issue #6). The design does not pretend otherwise.

1. Every snapshot is labelled `measurement_point: insert_pre_daw_fader`.
2. **Deltas are fader-invariant.** A constant DAW fader scales before and after by the same amount, so every before-and-after comparison, and every `expect`, stays right. Only absolute cross-track values (masking, level order) depend on faders.
3. **`mix_check`.** Per band, master power minus the power sum of leaf tracks (role `track`. `group` plugins are left out because they contain their children.). Within 1.5 dB it is `ok`. Beyond that it is `suspect`, and `sp_status` carries a warning telling the agent that masking may be wrong and the human should set DAW faders to unity or use the plugin level as the fader. Sends, bus FX and a master chain also trip it, which is why it is advisory.
4. **Fader moved mid-trial.** If `mix_check` shifts by more than 1.5 dB between baseline and verify without a track move that explains it, the verdict is `invalid` (`mix_check_changed`) and the trial rolls back automatically.

## 8. Persistence, undo and automation

What survives a project save and reload:

- The track's host parameters, saved by the DAW.
- The track's committed agent layer, name override, role, group, `track_uid`, `bound_session` and A/B switch.
- The master's session id, label and settings.
- The install token.

What does not: trial layers, snapshots, checkpoints, the iteration counter, transport, loop state and `user_rev`. After a reload the hub starts `Idle`, tracks reconnect by `bound_session`, and the agent starts from `sp_status`.

- **A project saved mid-trial** stores the committed layer. The trial is lost by construction, and the mix reloads at the last committed state.
- **No master loaded.** Tracks still sound as saved, including the committed agent layer. Offline render and freeze therefore include the agent's committed work.
- **DAW undo.** Agent moves never call `setValueNotifyingHost`, so they add no undo steps and cannot be reverted by a stray Cmd-Z. The agent's own undo is `sp_resolve rollback` and `revert_all`. The hub's checkpoints are the only undo for agent work, and they are memory only.
- **Automation.** Automation drives the user layer. The agent layer is added on top and is not recorded. If the user layer changes inside the measured loop, both baseline and verify see the same automation, so deltas hold. A write-mode lane cannot fight the agent, because the agent never writes the lane.
- **Bake and Clear.** Two buttons in the track window. Bake folds the agent layer into the user params as host parameter changes, so the DAW records them and undo works. Clear zeroes the agent layer. Both bump `layer_rev`, so a snapshot taken before them is stale for that track. A project that carries an agent layer shows an "Agent: on" badge and an A/B switch.

## 9. ADR: framework and licence (issue #4)

**Decision.** JUCE 8 with clap-juce-extensions. The repository is licensed AGPL-3.0-or-later. `sp-core`, `sp-net`, the bridge (`sonic-portal-mcp`) and `schemas/` are also offered under MIT from the first commit.

**Context.** The project is open-source research (issue #4 update), so JUCE's AGPL option costs nothing. Spikes #1 to #3 ran on JUCE 8.0.12. clap-juce-extensions needed 4 lines of CMake and produced a CLAP that loaded in REAPER, and CLAP gives the only master and bus role flags in any format. A JUCE patch passes the VST3 channel index and master flag, and a clap-juce-extensions patch passes CLAP's role flags.

**Version facts, checked on 2026-11-23 against GitHub.**

| Fact | Source |
|---|---|
| JUCE 9.0.6 was published 2026-11-19. | https://github.com/juce-framework/JUCE/releases/tag/9.0.6 |
| JUCE 9.0.6 has no CLAP client. `modules/juce_audio_plugin_client` holds AAX, AU, LV2, Standalone, Unity and VST3 directories, plus VST2 and AUv3 sources. | https://github.com/juce-framework/JUCE/tree/9.0.6/modules/juce_audio_plugin_client |
| JUCE 9.0.6 keeps the AGPLv3 and commercial dual licence. | https://github.com/juce-framework/JUCE/blob/9.0.6/LICENSE.md |
| The newest 8.x tag is `8.0.17-security` (2026-11-02), a security patch release (AIFF, WAV, ZipFile, XML, GIF, PNG, OSC, JSON and ValueTree hardening). The newest 8.x tag without the suffix is 8.0.15. | https://github.com/juce-framework/JUCE/releases/tag/8.0.17-security, https://github.com/juce-framework/JUCE/tags |
| The VST3 SDK bundled with JUCE 8.0.17 is MIT licensed, so it is compatible with AGPL. | https://github.com/juce-framework/JUCE/blob/8.0.17-security/modules/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt |
| clap-wrapper v0.18.0 was published 2026-11-19. | https://github.com/free-audio/clap-wrapper/releases/tag/v0.18.0 |
| clap-juce-extensions had a commit on 2026-11-17 (`3837f4a`). | https://github.com/free-audio/clap-juce-extensions/commit/3837f4a6ed2ab0ba46aba69ae5b7041c7c64ce74 |

Not checked: whether `8.0.17-security` builds the spike patches unchanged, and the AU SDK terms.

**Licence details.**

- The copyright holder can offer the MIT grant on the four directories now, because no outside contribution exists yet. No CLA is needed for that initial grant.
- Contributions use the DCO (`Signed-off-by:` on each commit), not a CLA.
- A contribution to `sp-core`, `sp-net`, the bridge or `schemas/` is accepted under both AGPL-3.0-or-later and MIT. `CONTRIBUTING.md` says so, and each of those directories carries both licence texts. A contributor who will not grant MIT can contribute only to the AGPL-only code.
- The MIT offer lets other tools speak the wire and MCP protocols and reuse the DSP and guardrails without taking on AGPL. Binaries that link JUCE are AGPL whatever their parts are offered under.
- AGPL's network clause applies to anyone who modifies the master and runs it as a service. For a local plugin that is a non-issue.

**Consequences.**

- Pin JUCE to the 8.0.x line (`8.0.17-security` or later) and rebase the two spike patches. The VST3 patch is replaced by a `VST3ClientExtensions` `IInfoListener` as spike #3 advised, so the real build carries less patching. The CLAP flags need either the clap-juce-extensions patch or a handler of our own. Re-evaluate JUCE 9 after M1.
- AU, VST3 and CLAP come from one code base. Plugin hosting (M2) can use JUCE's `AudioPluginFormatManager`.

**Alternatives considered.**

| Option | Why not for M1 |
|---|---|
| CLAP-first with clap-wrapper for VST3 and AU | Cleanest licence story (MIT or Apache for everything). But clap-wrapper still needs its own UI toolkit, parameter and state layer, and thread plumbing, and the spikes already ran on JUCE. Track info for VST3 and AU would be reimplemented against the wrapper. It stays viable because `sp-core` is framework-free: the switch costs `sp-juce` only. |
| iPlug2 or DPF | Smaller communities for AU plus CLAP plus VST3 together, no spike evidence, and M2 plugin hosting would be harder. Their AU and CLAP status was not checked. |
| JUCE under the commercial licence | Costs money and removes no technical problem for an open-source project. |
| MIT or Apache for the whole repo | Not possible while linking JUCE under AGPL. The dual-licensed directories give the permissive part now. |

## 10. Alternatives considered and rejected

| Alternative | Rejected because |
|---|---|
| Master owns all track state, tracks are dumb DSP | Tracks would sound wrong when the master is missing, offline render would depend on a live socket, and the committed layer would live in the master's project chunk, which breaks when a track is copied to another project. |
| Shared memory or Unix sockets for the track link | Rejected by spike #1: no project identity, sandbox limits. |
| Separate ports for MCP and tracks | Two firewall exposures and two discovery values for no gain. |
| Binary frames on the wire | One base64 matrix per window is small enough, and NDJSON can be read with `nc`. |
| Streaming cell frames continuously | Costs CPU and bandwidth all the time. Windows are bounded and aligned, so one message per window is enough. |
| Analysis inline on the audio thread in real time | A 16384-point FFT is a spike in a 32-sample callback. An analysis thread removes it. Inline is used only in offline render. |
| Window start at a block boundary | Block sizes vary from 15 to 512 samples within one session (spike #3), so tracks would start up to a block apart. The audio thread stamps the exact sample instead. |
| A separate propose tool (`sp_propose`) | `sp_apply {dry_run:true}` does the same with one fewer tool. |
| Dual-pan width for the agent | Not measurable with one number. M/S side gain maps one to one onto `stereo_width_db` (spike #5). The plugin may offer dual pan to the human later. |
| An optional token the user must turn on | Any local process could drive the mix. Spike #2 recommends a per-install token, and the bridge makes it invisible. |

## 11. Riskiest assumption

**Track frames line up on the host timeline after plugin delay compensation.** C2 masking takes a per-frame minimum across tracks, so frames must be keyed to the same timeline sample. The sample-exact window start makes alignment exact if, and only if, the host reports the same project position to every track for audio that plays together. Spike #5 listed this as untested. If a host reports PDC-shifted positions, masking drifts by the latency difference.

Two checks guard it:

1. **The gate before masking ships.** Put a click on two tracks. Insert a plugin with 2048 samples of latency before the track plugin on one of them. Record the onset frame index each track plugin reports, in REAPER, Bitwig, Live and Logic. The onsets must fall in the same 1024-sample frame. A host that fails ships with masking turned off and a warning, until a fix exists. One possible fix, untested, is to cross-correlate the two tracks' broadband frame energy and shift by the best lag before taking minimums.
2. **At run time.** Each `track_state` reports `latency_samples`. The hub compares the window start each track actually used and aborts a window if two tracks differ by more than one hop.

Nothing here is tested in any DAW, so this is an inference, not a finding. Second risk: the master AU may be sandboxed in Logic in a way the Swift stand-in did not show. The hub seam is the fallback.

## 12. Decision record

**Base.** Three designs, C1 to C3, were written independently from one brief and scored by a judge on six criteria. This document starts from C3. Its types do the most to stop a future change from breaking a guardrail: `Admitted` and `TrackPlan` have private constructors, every track re-checks each layer it receives, and the verdict's consequence is derived rather than stored. Its user layer and agent layer model keeps agent moves out of host parameters, DAW undo and automation. Its hub is a separate non-JUCE module, so a helper process for a sandboxed AU master needs no change to it.

**Grafts.**

| Graft | Source | Where |
|---|---|---|
| `next_action` on every reply | C1 | Section 6, `loop.h` `NextAction`, `defs.json` `NextAction` |
| Blocking `sp_apply` with automatic commit on `improved` and rollback on `regressed` or `invalid`; `sp_resolve` only for `neutral` and `revert_all` | C1 | Sections 6 and 7, `loop.h` (`Disposition`, `Committing`, `ParkedCall`, `TrialSummary`), `mcp.h`, `sp_apply.output.json` |
| A second live master with the same session id goes standby and offers "Make this a separate project" | C1 | Section 4, `ports.h` `HubRecord`, `schemas/discovery/hub_record.json` |
| `based_on` and `stale_snapshot`, which also make a retried delta safe | C2 | Section 6, `guardrails.h` `admit`, `telemetry.h` `TrackStamp`, `sp_apply.input.json` |
| `reach` per track and control, from the same pure function the guardrails use | C2 | Section 7, `guardrails.h` `DeltaRange` and `reach`, `sp_status.output.json` |
| Sample-exact window start stamped by the audio thread | C2 | Section 3, `rt.h` `EpochRequest` and `BlockMeta` |
| AGPL repo with MIT on `sp-core`, `sp-net`, the bridge and `schemas/`; DCO | C2 | Sections 1 and 9 |
| PDC alignment test as the gate before masking ships | C2 | Section 11 |

Fixes made while merging:

- The `getpwuid` reason now matches spike #1, which saw no `$HOME` redirect.
- The token is required by default and lives in its own 0600 file.
- Each framework fact carries its GitHub source.
- The trial is one optional struct, `TrialLayer`, in `domain.h` and on the wire.
- `check_layer` now uses `reach`. Before, a user edit that pushed user plus offset past a bound made the track refuse even a layer that moved back toward the range.
- A commit waits for acks in `Committing`, so the hub never invents a committed layer.

**Rejected.**

- *Writing agent moves to host parameters.* User edits would land in the same number as agent moves and count against the agent's cumulative budget. Keeping a separate agent total fixes that, but the clamp interval computed from the current value and that total can invert after a user edit. Agent moves would also enter DAW undo and fight automation.
- *Absolute targets instead of deltas plus `based_on`.* An absolute target hides the step clamp and still needs a reference for the cumulative one. Its one advantage, a safe retry, comes from `based_on` here.
- *A separate measure-then-resolve round for every move.* It cost five calls per move and left the commit to the model under a lease. The plugin now commits and rolls back by itself and asks only when the verdict is neutral.

**Scores.** Judge totals out of 30: C3 26 (4, 5, 5, 3, 4, 5), C1 25 (5, 4, 4, 4, 4, 4), C2 24 (4, 4, 4, 5, 3, 4), across state ownership, spike fidelity, guardrails in types, MCP surface, robustness and realtime safety.

## 13. Verification output

Run from `docs/architecture` on 2026-11-23 with Apple clang 21.0.0 and Node 25.8.0. Each exit code is the command's own `$?`, not a pipe's. The headers and schemas have since moved to `core/include/sp/` and `schemas/`, where ctest runs the same checks as `headers.<name>` and `schemas.validate`.

`validate.sh` checks every example against its schema (47 valid checks, including wire examples against the `to_hub` and `to_track` unions), checks that 13 invalid examples are rejected, and fails if any schema has no example. The invalid examples added for this design cover `sp_apply` without `based_on`, `wait_s` above 25, an `sp_apply` reply without `next_action`, a `committed` reply without `verification`, a track without `reach`, a `reach` interval that excludes 0, `hello` without `token`, a trial on the wire without its layer, and a standby discovery record with a port.

```
$ clang++ -std=c++20 -fsyntax-only -I include include/sp/*.h
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
clang++: warning: treating 'c-header' input as 'c++-header' when in C++ mode, this behavior is deprecated [-Wdeprecated]
exit code: 0

$ for f in include/sp/*.h; do clang++ -std=c++20 -fsyntax-only -Wall -Wextra -x c++-header -I include "$f"; done
include/sp/domain.h exit 0
include/sp/guardrails.h exit 0
include/sp/ids.h exit 0
include/sp/loop.h exit 0
include/sp/mcp.h exit 0
include/sp/ports.h exit 0
include/sp/rt.h exit 0
include/sp/telemetry.h exit 0
include/sp/units.h exit 0
include/sp/wire.h exit 0

$ ./validate.sh
ok    schemas/examples/discovery.hub_record+standby.json (valid) vs schemas/discovery/hub_record.json
ok    schemas/examples/discovery.hub_record.json (valid) vs schemas/discovery/hub_record.json
ok    schemas/examples/snapshot.json (valid) vs schemas/snapshot.json
ok    schemas/examples/tools.sp_apply.input.json (valid) vs schemas/tools/sp_apply.input.json
ok    schemas/examples/tools.sp_apply.output+awaiting_decision.json (valid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/tools.sp_apply.output+dry_run.json (valid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/tools.sp_apply.output+rolled_back.json (valid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/tools.sp_apply.output+settling.json (valid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/tools.sp_apply.output+stale.json (valid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/tools.sp_apply.output.json (valid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/tools.sp_measure.input.json (valid) vs schemas/tools/sp_measure.input.json
ok    schemas/examples/tools.sp_measure.output+verify.json (valid) vs schemas/tools/sp_measure.output.json
ok    schemas/examples/tools.sp_measure.output+waiting.json (valid) vs schemas/tools/sp_measure.output.json
ok    schemas/examples/tools.sp_measure.output.json (valid) vs schemas/tools/sp_measure.output.json
ok    schemas/examples/tools.sp_resolve.input.json (valid) vs schemas/tools/sp_resolve.input.json
ok    schemas/examples/tools.sp_resolve.output.json (valid) vs schemas/tools/sp_resolve.output.json
ok    schemas/examples/tools.sp_status.input.json (valid) vs schemas/tools/sp_status.input.json
ok    schemas/examples/tools.sp_status.output.json (valid) vs schemas/tools/sp_status.output.json
ok    schemas/examples/wire.agent_enable.json (valid) vs schemas/wire/agent_enable.json
ok    schemas/examples/wire.agent_enable.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.bye.json (valid) vs schemas/wire/bye.json
ok    schemas/examples/wire.bye.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.heartbeat.json (valid) vs schemas/wire/heartbeat.json
ok    schemas/examples/wire.heartbeat.json (valid) vs schemas/wire/to_hub.json
ok    schemas/examples/wire.heartbeat.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.hello.json (valid) vs schemas/wire/hello.json
ok    schemas/examples/wire.hello.json (valid) vs schemas/wire/to_hub.json
ok    schemas/examples/wire.layer_ack.json (valid) vs schemas/wire/layer_ack.json
ok    schemas/examples/wire.layer_ack.json (valid) vs schemas/wire/to_hub.json
ok    schemas/examples/wire.layer_set.json (valid) vs schemas/wire/layer_set.json
ok    schemas/examples/wire.layer_set.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.reject.json (valid) vs schemas/wire/reject.json
ok    schemas/examples/wire.reject.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.track_state+trial.json (valid) vs schemas/wire/track_state.json
ok    schemas/examples/wire.track_state+trial.json (valid) vs schemas/wire/to_hub.json
ok    schemas/examples/wire.track_state.json (valid) vs schemas/wire/track_state.json
ok    schemas/examples/wire.track_state.json (valid) vs schemas/wire/to_hub.json
ok    schemas/examples/wire.welcome.json (valid) vs schemas/wire/welcome.json
ok    schemas/examples/wire.welcome.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.window_abort.json (valid) vs schemas/wire/window_abort.json
ok    schemas/examples/wire.window_abort.json (valid) vs schemas/wire/to_hub.json
ok    schemas/examples/wire.window_arm.json (valid) vs schemas/wire/window_arm.json
ok    schemas/examples/wire.window_arm.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.window_cancel.json (valid) vs schemas/wire/window_cancel.json
ok    schemas/examples/wire.window_cancel.json (valid) vs schemas/wire/to_track.json
ok    schemas/examples/wire.window_result.json (valid) vs schemas/wire/window_result.json
ok    schemas/examples/wire.window_result.json (valid) vs schemas/wire/to_hub.json
ok    schemas/examples/invalid/discovery.hub_record+standby_with_port.json (invalid) vs schemas/discovery/hub_record.json
ok    schemas/examples/invalid/tools.sp_apply.input+band_out_of_range.json (invalid) vs schemas/tools/sp_apply.input.json
ok    schemas/examples/invalid/tools.sp_apply.input+eq_move_without_delta.json (invalid) vs schemas/tools/sp_apply.input.json
ok    schemas/examples/invalid/tools.sp_apply.input+missing_based_on.json (invalid) vs schemas/tools/sp_apply.input.json
ok    schemas/examples/invalid/tools.sp_apply.input+wait_s_over_25.json (invalid) vs schemas/tools/sp_apply.input.json
ok    schemas/examples/invalid/tools.sp_apply.output+committed_without_verification.json (invalid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/invalid/tools.sp_apply.output+missing_next_action.json (invalid) vs schemas/tools/sp_apply.output.json
ok    schemas/examples/invalid/tools.sp_resolve.input+commit_without_trial.json (invalid) vs schemas/tools/sp_resolve.input.json
ok    schemas/examples/invalid/tools.sp_status.output+reach_excludes_zero.json (invalid) vs schemas/tools/sp_status.output.json
ok    schemas/examples/invalid/tools.sp_status.output+track_without_reach.json (invalid) vs schemas/tools/sp_status.output.json
ok    schemas/examples/invalid/wire.hello+missing_token.json (invalid) vs schemas/wire/hello.json
ok    schemas/examples/invalid/wire.hello+proto_min_zero.json (invalid) vs schemas/wire/hello.json
ok    schemas/examples/invalid/wire.track_state+trial_without_layer.json (invalid) vs schemas/wire/track_state.json
checked 60, failed 0
exit code: 0
```
