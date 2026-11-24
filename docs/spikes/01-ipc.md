# Spike #1: how track plugins reach the master plugin

Spike for [#1](https://github.com/nate-raubenheimer/sonic-portal/issues/1), run 2026-11-23 on macOS 27.2 (arm64), REAPER 7.86 and JUCE 8.0.12. Desk research on hosts we could not run is in [host-process-models.md](host-process-models.md). Manual steps for Bitwig, Logic, Live and REAPER's "Run as" modes are in [manual-host-tests.md](manual-host-tests.md).

## Decision

**Use localhost TCP. The master listens on `127.0.0.1`, and each track plugin connects out and keeps the connection open.** The master pushes commands back down that connection. The wire format is newline-delimited JSON.

Plan for a fallback from day one. In one configuration the master cannot listen at all: an Audio Unit marked `sandboxSafe` and loaded out of process by Apple's `AUHostingService`. In that case, a small helper process outside the DAW does the listening. Track plugins and the master both connect out to it, and the protocol stays the same. Never set `AU_SANDBOX_SAFE` on the master AU.

Why TCP over the other two mechanisms we built:

- All three mechanisms passed every test we could run. Even so, the MCP server has to listen on TCP anyway (see [02-mcp-in-plugin.md](02-mcp-in-plugin.md)). One listener and one protocol is less to build and debug than two.
- TCP is the only mechanism that also works from Windows and from a helper process without changes.
- Shared memory has no concept of "which master". With two masters open, every master sees every track (measured below).
- UDS and shm passed inside Apple's AU sandbox here, but the research says a real App Sandbox host such as GarageBand needs an app-group name that a plugin cannot claim. TCP connect has a declared entitlement path (`network.client`).

## What we built

A throwaway JUCE plugin pair in [`prototypes/probe-plugin/`](../../prototypes/probe-plugin/): **SP Probe Master** and **SP Probe Track**, each as VST3, AU and CLAP. All three IPC variants run at the same time in every instance, so one host run fills a whole row of the matrix. `SP_PROBE_IPC=tcp` (or `uds`, `shm`) restricts a run to one variant.

| Variant | Master | Track | Discovery |
|---|---|---|---|
| `tcp` | Listens on `127.0.0.1:47810`, or the next free port up to 47817 | Connects to the first port in the range that accepts | Port scan of a fixed range |
| `uds` | Binds `~/Library/Caches/SonicPortalProbe/uds/m-<id>.sock` | Connects to the first socket in that directory | Directory listing |
| `shm` | Opens the POSIX shm segment `/sp_probe_reg`, a table of 64 slots | Claims a free slot by compare-and-swap and writes a heartbeat | The master scans the table every second |

On `tcp` and `uds`, the track sends `{"t":"reg",...}`, the master replies `ack`, then pings every second and the track answers `pong`. On `shm`, the master bumps a per-slot ping counter and the track copies it into a pong field. A slot whose heartbeat is older than 5 s is reclaimed.

Every event goes to `~/Library/Logs/SonicPortalProbe/<pid>-<role><format><n>.jsonl`, for example `7677-tv2.jsonl` for the second VST3 track probe in process 7677.

## Results

### REAPER, scripted

`prototypes/probe-plugin/run-reaper-matrix.sh` builds, installs, generates `.RPP` projects plus a Lua driver, runs REAPER with an isolated resource directory, and prints the table. The last full run gave 104 pass, 0 fail, 63 info. Each cell is the number of track probes that registered and answered pings, out of the number loaded.

| Case | Process layout (measured) | tcp | uds | shm |
|---|---|---|---|---|
| `vst3`: master and 4 tracks | 1 process, `REAPER` | 4/4 | 4/4 | 4/4 |
| `au`: master and 4 tracks | 1 process, `REAPER` | 4/4 | 4/4 | 4/4 |
| `clap`: master and 4 tracks | 1 process, `REAPER` | 4/4 | 4/4 | 4/4 |
| `xproc`: master in one REAPER, 2 VST3 and 2 AU tracks in a second REAPER (`-newinst`) | 2 processes | 4/4 | 4/4 | 4/4 |
| `two-masters`: 2 masters and 2 tracks | 1 process | 2/2 | 2/2 | 2/2 |
| `render`: offline `-renderproject` | 1 process | 2/2 | 2/2 | 2/2 |

Round-trip time on the TCP and UDS links never exceeded 5 ms (the `rtt max` in the table output). In the `vst3` and `au` cases, the master was deleted and inserted again mid-session. All 3 remaining tracks registered with the new master on every variant within 0.3 s of its listen event. The order was shm at about 100 ms, then TCP and UDS at about 290 ms (`runs/vst3`).

### Out-of-process AU: a stand-in for Logic on Apple Silicon

`prototypes/probe-plugin/run-auhost-matrix.sh` builds a 100-line Swift host (`auhost/auhost.swift`). The host loads the probe AUs with `AUAudioUnit.instantiate(options: .loadOutOfProcess)`. That puts them in `AUHostingServiceXPC_arrow`, the same service Logic uses for every AU on Apple Silicon. The script sweeps the two plist keys that decide whether the service sandboxes the plugin, re-signing ad hoc each time.

| AU plist | Layout | Master listens on TCP (MCP and registry) | tcp | uds | shm |
|---|---|---|---|---|---|
| JUCE default: `sandboxSafe` absent, `resourceUsage` = `network.client` + file read-write | In-process baseline | yes | 2/2 | 2/2 | 2/2 |
| JUCE default | All 3 probes in one service process | yes | 2/2 | 2/2 | 2/2 |
| JUCE default | Master and tracks in 2 service processes | yes | 2/2 | 2/2 | 2/2 |
| `resourceUsage` removed | Both layouts | yes | 2/2 | 2/2 | 2/2 |
| `sandboxSafe=true` | Both layouts | **no: `bind` fails with errno 1 (EPERM)** | 0/2 | 2/2 | 2/2 |
| `sandboxSafe=true`, `resourceUsage` removed | Both layouts | **no: errno 1** | 0/2 | 2/2 | 2/2 |
| `sandboxSafe=true`, master unsandboxed in-process, tracks sandboxed in the service | 2 processes | yes | 2/2 | 2/2 | 2/2 |
| `sandboxSafe=true`, `resourceUsage` removed, same mixed layout | 2 processes | yes | 2/2 | 2/2 | 2/2 |

The log line behind the "no" rows (`runs/auhost-oop-safetrue-rukeep/`):

```json
{"variant": "tcp", "port": 47810, "errno": 1, "id": "17092-ma1", "ev": "ipc_listen_busy"}
{"port": 47900, "errno": 1, "id": "17092-ma1", "ev": "mcp_port_busy"}
```

What the table says:

- When the plugin is not marked `sandboxSafe`, the hosting service does not sandbox it. Listening, connecting, UDS and shm all work. This matches the research reading that the service drops its sandbox for components that are not sandbox safe.
- When the plugin is marked `sandboxSafe`, the service sandboxes it, and the master cannot listen on any port. Outbound TCP from a sandboxed track still works, even with `network.client` removed from the plist. UDS and shm under `~/Library/Caches` also still work.
- The sandbox did not set `APP_SANDBOX_CONTAINER_ID` or redirect `$HOME` in any row. A plugin cannot detect this sandbox by looking at its environment. It has to try the operation.

### Bitwig, Logic, Live, REAPER "Run as"

Not run. These steps are in the [manual test kit](manual-host-tests.md).

- **Bitwig.** Its projects are binary. Its GUI could not be driven in the background in the time allowed, so I stopped and wrote the manual steps.
- **REAPER "Run as".** The setting could not be scripted. Changing the second field of `WAK` (values 0 to 4) left every probe inside the `REAPER` process. REAPER's own strings say the browser-level setting is stored in the plugin cache ("Changes will be reverted if the plugin cache is cleared"). The FX window sat on another macOS Space, where background clicks cannot reach it.

The `xproc` case covers the same boundary that REAPER's bridge would. The bridge process `reaper_host_arm64` is unsandboxed (see the research doc), so the expected result is the `xproc` row.

## Other findings

- **Statics are per binary, not per process.** Our first run gave the master and a track the same instance id, because each bundle had its own instance counter. A later run did the same to an AU and a VST3 track probe in one process. Their logs were interleaved and corrupt, because each binary had its own mutex on the same file. Never rely on `static` or `SharedResourcePointer` to find the other plugin, even inside one process.
- **Two masters.** TCP and UDS tracks all attached to the first master found. Master 1 logged 10 registrations. Master 2 logged 2, and both were shm. On shm, both masters saw every track. A track has no way to tell which project a master belongs to. The real design needs a project identity, such as a session token the master writes into its own plugin state and the user confirms.
- **A crash leaves litter.** When REAPER was killed, the master's socket file and its MCP discovery file stayed behind (`m-4925-ma2.sock`, `4925-ma2.json`). Discovery has to treat a refused connection or a dead pid as stale and skip it.
- **Offline render runs far faster than real time.** 20 minutes of audio rendered in about 13.7 seconds, roughly 90 times real time, and the probes reported `playing: true` throughout. A one-second ping cadence sees only about a dozen pings per render. Measurement windows must count audio samples, not wall-clock time.

## What stays unproven

- Whether **Logic itself** marks AUs as sandboxed, or configures `AUHostingService` differently from our Swift host. Our probe matches JUCE's default plist, which kept the plugin unsandboxed in the stand-in. Logic is the live test that settles it.
- **GarageBand**, a full App Sandbox host. It was not installed, so it is untested.
- **Bitwig** in all five hosting modes, and **REAPER** "Run as" separate or dedicated process. Both are expected to pass like `xproc`, because their plugin hosts are unsandboxed.
- **Ableton Live, Cubase, FL Studio, Studio One and Pro Tools.** They are in-process per the research, so they are expected to pass like `vst3`.
- **Local Network or firewall prompts.** None appeared in any run on this Mac. That covers REAPER, the Swift host and pluginval. Windows Firewall is untested.
- **Throughput.** Pings carry about 60 bytes. Telemetry at mix scale (tens of tracks, 10 bands, 10 Hz) is not measured.

## Rerun

```bash
cd prototypes/probe-plugin
./run-reaper-matrix.sh                  # build, install, all REAPER cases, table
CASES="xproc" SP_SKIP_BUILD=1 ./run-reaper-matrix.sh
./run-auhost-matrix.sh                  # out-of-process AU sweep, restores the default plist
```

The first REAPER run with a fresh `reaper-cfg/` scans every installed plugin. That took about 5 minutes on this Mac.
