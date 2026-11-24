# O1: Bitwig results

Checkpoint O1 (#11), run on 2026-11-24 in Bitwig Studio 6.1.8 on macOS arm64 with the spike probe plugins (`prototypes/probe-plugin`). The operator drove Bitwig. Each check was read live from the probes' logs and the master's MCP endpoint, then summarised with `analyze.py`. Raw logs are in `prototypes/probe-plugin/runs/manual-bitwig-*`. That folder is gitignored, so the logs stay on the test Mac.

The session ran at 128 BPM in 3/4 with a loop from bar 2 to bar 5, four named tracks and a probe on the master bus. Each run covered: tracks registering with the master, playback, a tempo change, renaming and recolouring a track, then removing the master and adding it back. No macOS prompt appeared in any run.

## Results

| Run | Mode | Format | Processes | TCP / UDS / shm registration | Master remove and re-add | Loop (ppq) |
|---|---|---|---|---|---|---|
| 6 | Together | CLAP | 1 shared plug-in host | 4/4 on each | Stopped in 48 ms, all tracks back | 3–12 |
| 7 | Individually | CLAP | 5, one per plugin | 4/4 on each, across processes | Stopped in 85 ms, all tracks back | 3–12 |
| 5 | Individually | VST3 | 5, one per plugin | 4/4 on each, across processes | Stopped in 90 ms, all tracks back | 3–12 |
| 2 | Together | VST3 | 1 shared plug-in host | 4/4 on each | Stopped in 59 ms, all tracks back | 3–12 |

Runs 1, 3 and 4 (Within Bitwig, By Manufacturer, By Plug-in) were skipped. Runs 5 and 7 already put every plugin in its own process, which is the strictest case, so the skipped modes add no new boundary.

## Findings

1. **IPC works in every Bitwig hosting mode, including Individually.** The track-connects-out TCP design holds when every plugin has its own process. Unix sockets and shared memory also worked, which matches the research: Bitwig's plug-in hosts are not sandboxed.
2. **Bitwig never tells a plugin it is on the master bus.**
   - Over CLAP, `track-info` sends name, colour and channels only (flags 7). `IS_FOR_MASTER` is never set.
   - Over VST3, the channel context gives name `"Master"`, a colour and index 6, with `pluginLocation` empty.
   - The role picker in the plugin window (architecture §4) is therefore required in Bitwig. The name `"Master"` can serve as a default guess.
3. **Loop points arrive in both formats while playing.** They update live while the loop marker is dragged (2.5 → 11.75 → 12). Bitwig stores the loop in beats. A loop drawn under 4/4 reads 4–16 after switching to 3/4, so the plugin must not assume the loop starts on a bar line.
4. **Names, renames, colours and tempo arrive live in both formats.** The rename arrived letter by letter as it was typed, as in REAPER.
5. **No macOS Local Network, firewall or access prompt appeared** for localhost listen and connect.
6. **A real Claude Code client worked against the master in Individually mode**, through `claude -p --strict-mcp-config` with no change to the user's config. It read loop `3–12` as bars, but the values are quarter-note beats. The real MCP replies (P25–P27) must state their units.

## Evidence notes

- Every `analyze.py` table shows one FAIL, "mcp server stopped for every master destroyed". In each case the logs were captured while the re-added master was still running, so its stop event had not happened yet. The removal itself stopped the server every time; see the remove-and-re-add column.
- In run 2 the first lines of each log were lost, because the logs were moved while the plugins still held them open. The `construct` lines were rebuilt from the file names; each rebuilt line carries a `note` field saying so. The `track_properties` events were lost the same way. The live MCP reply during the run lists all four track names.

## Effect on the plan

- **C1 (helper-process hub) is not needed for Bitwig.** Logic is still untested and still decides C1.
- **P29 (track host info):** the plugin must not depend on a host role flag; ship the role picker. Read loop points only while playing (spike #3), and don't assume they fall on a bar line.
- **P25–P27:** state units (`ppq`, `samples`, `dB`) in every MCP field that carries a position or level.
