# Spike #2: an MCP server inside the master plugin

Spike for [#2](https://github.com/nate-raubenheimer/sonic-portal/issues/2), run 2026-11-23 on macOS 27.2, REAPER 7.86, Claude Code 2.1.330 and MCP Inspector CLI 2.16.

## Decision

**Run a minimal Streamable HTTP MCP server on a background thread of the master plugin, bound to `127.0.0.1:47900`, with fallback ports 47901 to 47909.** Answer every POST with a plain JSON body. Do not keep sessions. Answer GET and DELETE with 405. Target the stateless 2026-07-28 revision, and keep answering `initialize` for clients on 2025-11-25 and earlier. Claude Code is the first-class client. Claude Desktop needs a stdio bridge (see the research doc).

The server worked first time in VST3, AU and CLAP builds in REAPER, and inside Apple's out-of-process AU host. The one blocker is the sandboxed AU case from [01-ipc.md](01-ipc.md), where `bind` fails with EPERM. The fallback there is the same helper process.

## What we built

About 150 lines in `prototypes/probe-plugin/src/Probe.cpp` (`mcpLoop` and `handleHttp`). The server uses no HTTP library. A `poll` loop accepts one connection at a time, reads the headers and `Content-Length` body, answers, and closes with `Connection: close`.

- `initialize`: echoes the client's `protocolVersion` if it is in `2026-07-28`, `2025-11-25`, `2025-06-18` or `2025-03-26`. Sends `Mcp-Session-Id` only to pre-2026 clients and never requires it back.
- `tools/list`: one tool, `get_mix_telemetry`, with an empty input schema.
- `tools/call get_mix_telemetry`: returns the registered tracks per IPC variant (name, pid, pongs, round-trip time, last playhead) and the master's own playhead, as one text content block.
- Notifications get 202. A request with a non-local `Origin` gets 403.
- On start, the master writes `~/Library/Caches/SonicPortalProbe/mcp/<id>.json` with its URL. On shutdown it deletes that file.

## Evidence

### Real clients connect and call the tool

From `run-reaper-matrix.sh`, case `vst3`. The master runs in REAPER and the 4 track probes register over all three IPC variants.

| Client | Command | Result |
|---|---|---|
| curl | `initialize`, `notifications/initialized`, `tools/call` | 4 distinct tracks |
| MCP Inspector CLI | `npx @modelcontextprotocol/inspector --cli http://127.0.0.1:47900/mcp --transport http --method tools/call --tool-name get_mix_telemetry` | Tool result with all `track_id`s |
| Claude Code | `claude -p --strict-mcp-config --mcp-config <file> --allowedTools mcp__spprobe__get_mix_telemetry "...number of distinct track_id values... track names"` | `4` / `Lead Vocal, Rhythm Guitar, Bass, Drums Bus` |

The Claude Code run passed its server through `--mcp-config` on that one invocation. No user, project or local MCP config was changed. The same Claude Code check passed in the `au` and `xproc` cases. In `xproc`, the master and the tracks were in different REAPER processes, and Claude Code answered `4` / `Rhythm Guitar, Drums Bus, Lead Vocal, Bass`.

Traffic the server logged from each client (`runs/vst3`):

| Client | Requests in order | Negotiated version |
|---|---|---|
| curl | initialize, initialized, tools/call | 2025-06-18 |
| Inspector CLI (`node`) | initialize, initialized, GET (answered 405, twice), tools/list, tools/call | 2025-11-25 |
| Claude Code | **`server/discover`** (answered -32601), initialize, initialized, tools/list, tools/call | 2025-11-25 |

Claude Code tries `server/discover` first. That method belongs to the 2026-07-28 revision. Our probe answered "method not found", and Claude Code fell back to `initialize`. The real server should implement `server/discover`.

### Lifecycle

| Case | What happened | Evidence |
|---|---|---|
| Master FX removed (`TrackFX_Delete`) | The master logged `mcp_stopped` within 1 s of the delete. The driver's clock has 1 s resolution, and the gap measured 795 ms. Port 47900 then refused connections, and the discovery file was gone. | `check: mcp port 47900 closed after master FX removed` passed in `vst3` and `au` |
| Master FX inserted again | The new instance bound 47900 again. Tracks re-registered within 0.3 s, and `tools/call` returned 3 tracks (one track probe had been removed on purpose). | `check: mcp restart on re-added master` |
| Project closed and REAPER quit | Every master logged `mcp_stopped` before `destruct`. No socket or discovery file was left. | `mcp server stopped for every master destroyed` passed in all six cases |
| Two masters in one project | The first bound 47900. The second got EADDRINUSE (errno 48) on 47900 and bound 47901. Both served `tools/call`. | `two-masters`: `ports [47901, 47900], busy [47900]` |
| Three masters in two processes | The same fallback across processes. While pluginval process 20778 held 47900, process 20792 created two masters. One got errno 48 on 47900 and bound 47901. The other got errno 48 on 47900 and 47901 and bound 47902. | `runs/pluginval/*.jsonl` |
| Instance churn | pluginval (strictness 5) created and destroyed 14 instances. The server rebound 47900 every time with no TIME_WAIT failure, because of `SO_REUSEADDR`. | `runs/pluginval/` |
| Host killed | The discovery file and socket stayed behind. | Seen once before the quit fix: `4925-ma2.json` |
| Master destructor | 4 to 102 ms. The time is spent waiting on the 100 ms `poll` timeout. | `master destructor time` rows |

### Port collisions are the real design problem

The fallback range works mechanically, but it moves the problem to the client. Claude Code is configured with one URL. With two masters, the URL ending in `47900` always reaches whichever master started first. That may be the wrong project. Options for the real build, in order of preference:

1. A tiny stdio bridge (`sonic-portal-mcp`) that the user registers once. It reads the discovery files, drops stale ones, and exposes one tool per open project, or asks the agent which project to use. It also solves Claude Desktop, which cannot reach a localhost URL as a connector.
2. A fixed port per project, chosen by the user in the master's UI and stored in the plugin state. This is simple, but it puts a networking concept in front of musicians.
3. Accept only one active master per machine, and show a warning in the second master's UI. This is acceptable for M1 if the bridge slips.

## Tradeoffs

- **Hand-rolled HTTP versus a library.** The hand-rolled server is enough for JSON-only, one-request-per-connection traffic, and it adds no dependency. Use cpp-httplib or similar if we ever need SSE responses. The 2026-07-28 revision allows a request-scoped SSE stream for progress, which a long `snapshot` call might want.
- **Stateless versus sessions.** Stateless means a plugin reload or a project switch loses nothing on the client. All state lives in the plugin, and the agent re-reads it.
- **Background thread lifetime.** The server runs from construction to destruction. Hosts call neither on bypass, so a bypassed master keeps serving (inferred from JUCE's design, not tested). That is the behaviour we want, because the agent can still read the mix.

## What stays unproven

- **Logic Pro and a sandboxed AU master.** The server cannot listen there (errno 1 in the stand-in). This needs the helper-process fallback, or proof that Logic does not sandbox non-`sandboxSafe` AUs. See [01-ipc.md](01-ipc.md).
- **A second DAW with Claude Code.** Issue #2 asks for at least two DAWs. REAPER passed. The second DAW is the Swift AU host, which is a real AU host but not a DAW. Bitwig, Live and Logic are in the [manual kit](manual-host-tests.md), whose step 9 runs the same Claude Code check.
- **Claude Desktop.** Not tried. Per the research, it needs a stdio bridge.
- **Bypass, and project switching inside one REAPER instance.** Not scripted.
- **Authentication.** The server trusts any local process. The spec recommends auth. A per-install token in the discovery file, which the bridge reads, would cover it.
- **Windows.** The Firewall behaviour for a loopback-only listener is untested.
