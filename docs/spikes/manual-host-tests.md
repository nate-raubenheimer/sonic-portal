# Manual host tests for the probe plugins

Use this kit to run the spike #1, #2 and #3 probes in hosts that the scripts cannot drive. That covers Bitwig, Logic Pro, Ableton Live, and REAPER's per-plugin "Run as" modes. Each test takes about 10 minutes per host mode. The plugins write every observation to log files, so you only click and then copy the logs.

The REAPER default mode and an out-of-process AU stand-in for Logic are already automated. See [01-ipc.md](01-ipc.md).

## What the probes are

| Plugin | Put it on | What it does |
|---|---|---|
| SP Probe Master (VST3, AU, CLAP) | Master bus | Listens for track probes over TCP (127.0.0.1:47810-47817), a Unix socket and POSIX shared memory, all at once. Serves MCP at `http://127.0.0.1:47900/mcp`, falling back to 47901-47909 if that port is busy. |
| SP Probe Track (VST3, AU, CLAP) | Each track | Connects to the master over all three mechanisms, registers, and answers a ping every second. |

Both log host track info, playhead and sample rate. Neither has a UI or parameters, and both pass audio through unchanged.

## One-time setup

1. Build and install the probes. This takes about 30 s after the first build.

   ```bash
   cd prototypes/probe-plugin
   CASES="" ./run-reaper-matrix.sh       # builds, installs, runs no cases
   ```

   Or copy the bundles from another Mac into the same folders:

   - `~/Library/Audio/Plug-Ins/VST3/SP Probe Master.vst3`, `SP Probe Track.vst3`
   - `~/Library/Audio/Plug-Ins/Components/SP Probe Master.component`, `SP Probe Track.component`
   - `~/Library/Audio/Plug-Ins/CLAP/SP Probe Master.clap`, `SP Probe Track.clap`

   The bundles are ad-hoc signed. On a second Mac, run `xattr -dr com.apple.quarantine <bundle>` on each one.

2. Confirm the AUs validate: `auval -v aufx Spt0 SPrt` and `auval -v aufx Spm0 SPrt` should end with `AU VALIDATION SUCCEEDED`.

3. Clear old logs before each run:

   ```bash
   rm -rf ~/Library/Logs/SonicPortalProbe ~/Library/Caches/SonicPortalProbe/{uds,mcp}
   ```

## The standard session

Run this in every host and mode below. It mirrors the automated REAPER case.

1. Set the project tempo to 128 BPM and the time signature to 3/4.
2. Create 4 audio tracks named `Lead Vocal`, `Rhythm Guitar`, `Bass` and `Drums Bus`, each a different colour.
3. Insert **SP Probe Track** on each track, and **SP Probe Master** on the master bus. Use the format the step names.
4. Set a loop from bar 2 to bar 5 and turn looping on.
5. Press play and let it run for 10 seconds.
6. While it plays, change the tempo to 100 BPM, then rename `Lead Vocal` to `Lead Vox (renamed)` and change its colour.
7. Stop.
8. Run the MCP check in a terminal:

   ```bash
   curl -s -X POST http://127.0.0.1:47900/mcp -H 'Content-Type: application/json' \
     -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_mix_telemetry","arguments":{}}}'
   ```

   Expect a JSON result whose `text` lists 4 tracks. Each track is listed once per IPC mechanism that reached the master, so up to 12 entries.

9. Optional, with a real client and no change to your MCP config:

   ```bash
   echo '{"mcpServers":{"spprobe":{"type":"http","url":"http://127.0.0.1:47900/mcp"}}}' > /tmp/spprobe.json
   claude -p --strict-mcp-config --mcp-config /tmp/spprobe.json --allowedTools mcp__spprobe__get_mix_telemetry \
     "Call get_mix_telemetry once and list the track names."
   ```

10. Remove SP Probe Master from the master bus. Rerun the curl. It should fail with "connection refused".
11. Undo the removal, or insert the master again. Rerun the curl. Expect the tracks back within about 2 seconds.
12. Close the project, then quit the host.
13. Write down any macOS prompt you saw: Local Network, firewall, or "app would like to access". These prompts are a result.
14. Save the logs and read the summary:

    ```bash
    cd prototypes/probe-plugin
    D=runs/manual-<host>-<mode>; mkdir -p $D && mv ~/Library/Logs/SonicPortalProbe/*.jsonl $D/
    python3 analyze.py runs manual-<host>-<mode>
    ```

    The `ipc tcp/uds/shm` rows give the result per mechanism. `instances` lists which process each probe ran in, which shows the host's process model. Send the `runs/manual-*` folders back, or paste the analyzer output into the spike docs.

## Bitwig Studio 6

Bitwig was not automated. Its projects are binary and GUI automation would take hours. Bitwig hosts VST3 and CLAP, not AU.

**Set the hosting mode.** Open Settings (the gear icon in the Dashboard) > Plug-ins and find **Plug-in Hosting Mode**. The options are `Within Bitwig`, `Together`, `By Manufacturer`, `By Plug-in` and `Individually`. The labels follow the Bitwig 5/6 user guide, so the exact wording may differ slightly. Restart the audio engine, or close and reopen the project, after each change.

Run the standard session once per mode:

| Run | Mode | Format | Folder name |
|---|---|---|---|
| 1 | Within Bitwig | VST3 | `manual-bitwig-within` |
| 2 | Together (default) | VST3 | `manual-bitwig-together` |
| 3 | By Manufacturer | VST3 | `manual-bitwig-bymanufacturer` |
| 4 | By Plug-in | VST3 | `manual-bitwig-byplugin` |
| 5 | Individually | VST3 | `manual-bitwig-individually` |
| 6 | Together | CLAP | `manual-bitwig-together-clap` |
| 7 | Individually | CLAP | `manual-bitwig-individually-clap` |

What to look for:

- In `By Plug-in` the master and track probes are different plug-ins, so expect 2 processes. In `Individually` expect one process per instance. The `instances` row shows the process names, which should be `Bitwig Plug-in Host ...`.
- In those two modes, TCP should still register 4/4. If shm or uds also register 4/4, that confirms Bitwig's plugin hosts are not sandboxed.
- In the CLAP runs, the `clap track-info flags` row shows whether Bitwig marks the master probe with `isMaster` and the tracks as plain tracks. This is the only source of a role flag in any format.
- Loop points. The `playhead loop points` row is unproven for Bitwig.

There is also a per-device override. Right-click the device header and look for a hosting-mode entry. If it exists, set one track probe to `Individually` while the rest stay `Together`, and run the session once more.

## REAPER "Run as" modes

The scripted REAPER runs cover in-process hosting and two REAPER processes side by side. Setting "Run as" per FX could not be scripted: it is not in the `.RPP` chunk fields we could find, and the FX window could not be driven in the background.

1. Open `prototypes/probe-plugin/runs/vst3/vst3.RPP` in REAPER.
2. For each track probe, open the FX window and click the **+** button, then **Run as** > **Dedicated process**. Do the same for the master probe.
3. Save, close and reopen the project so the instances restart in their bridge processes.
4. Run the standard session from step 4, using folder `manual-reaper-dedicated`.
5. Repeat with **Run as** > **Separate process**, using folder `manual-reaper-separate`.

Expect the `instances` row to show `reaper_host_arm64` processes. Also save the project once with a probe in dedicated mode, and diff the `.RPP` against the original. That diff shows how REAPER stores the setting, so the matrix script can set it from then on.

## Logic Pro (Apple Silicon)

Logic is the highest-risk host. It runs every third-party AU inside Apple's `AUHostingService` on Apple Silicon. The automated Swift stand-in loads the probes the same way, but Logic may set up that service differently, so a real Logic run is still needed. Logic hosts AU only.

1. Launch Logic, open Settings > Plug-in Manager, and make sure both `SP Probe` AUs are listed as validated. If not, select them and click **Reset & Rescan Selection**.
2. Run the standard session. In Logic, the loop is the Cycle area, and track colour comes from the colour palette (Option-C). Use folder `manual-logic-default`.
3. Repeat in Rosetta. Quit Logic, Get Info on Logic Pro.app, tick **Open using Rosetta**, and use folder `manual-logic-rosetta`. The probes are arm64-only, so this run should show Logic loading them through its Intel-to-arm bridge, or refusing them. Either outcome is a result. Untick Rosetta afterwards.
4. Repeat with the AU plist flags changed, which decides whether the hosting service sandboxes the plugin. Quit Logic first, then:

   ```bash
   cd prototypes/probe-plugin
   # sandboxSafe=true, keep JUCE's resourceUsage (network.client + file r/w)
   for R in Master Track; do P="$HOME/Library/Audio/Plug-Ins/Components/SP Probe $R.component"
     /usr/libexec/PlistBuddy -c "Add :AudioComponents:0:sandboxSafe bool true" "$P/Contents/Info.plist"
     codesign --force -s - "$P"; done
   killall -9 AudioComponentRegistrar
   ```

   Run the session with folder `manual-logic-sandboxsafe`. To restore the default, rerun `CASES="" ./run-reaper-matrix.sh`, which reinstalls the bundles.

What to look for:

- `instances` should show the probes running in `AUHostingServiceXPC_arrow`, or a similar name. Note whether master and tracks share one process.
- `mcp listen events`, and whether the curl from a terminal reaches the master. This is the key open question: can a plugin listen inside Logic's hosting service?
- `ipc tcp` should register 4/4. If uds or shm fail with errno 1 (EPERM), the service sandboxed the plugin.
- `track name` should arrive through the AU context name. Logic is expected to send no colour.
- Loop points should arrive through the AU transport-state callback.

## Ableton Live 12

Live hosts VST3 and AU in-process, so the IPC result is expected to match REAPER's default mode. The value of this run is in track info and transport.

1. In Settings > Plug-ins, turn on **Use VST3 Plug-in System Folders** and **Use Audio Units**, then click **Rescan**.
2. Run the standard session with VST3 probes, using folder `manual-live-vst3`. In Live, the loop is the Arrangement loop brace, toggled with the Loop switch in the Control Bar.
3. Run it again with AU probes, using folder `manual-live-au`.

What to look for:

- The `track name` and `colour` rows. Live reportedly sends name and colour in separate partial updates, and with AU only when the track is created.
- Whether the live rename reaches the probe (`live rename propagated`).
- Loop points, and whether `isLooping` changes when you toggle the Loop switch.
- The `vst3 IInfoListener extra keys` row, which shows whether Live sends a track index.

## GarageBand

Untested. GarageBand is the harshest sandbox case on macOS. It was not installed for this spike. If someone tries it later, use the Logic steps with AU probes and folder `manual-garageband`.

## Removing everything

```bash
rm -rf ~/Library/Audio/Plug-Ins/VST3/SP\ Probe\ *.vst3 \
       ~/Library/Audio/Plug-Ins/Components/SP\ Probe\ *.component \
       ~/Library/Audio/Plug-Ins/CLAP/SP\ Probe\ *.clap \
       ~/Library/Logs/SonicPortalProbe ~/Library/Caches/SonicPortalProbe
killall -9 AudioComponentRegistrar
```

Also remove the shared-memory registry, which persists until reboot: `python3 -c "import _posixshmem; _posixshmem.shm_unlink('/sp_probe_reg')"`.
