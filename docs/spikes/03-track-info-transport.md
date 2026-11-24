# Spike #3: track info and transport per format

Spike for [#3](https://github.com/nate-raubenheimer/sonic-portal/issues/3), run 2026-11-23 on REAPER 7.86 (VST3, AU, CLAP) and a Swift out-of-process AU host. Desk research for other hosts is in [host-process-models.md](host-process-models.md#c-track-info-and-transport).

## Decision

- **Track name.** Take it from the host whenever it arrives, store it in plugin state, and let a user-entered name override it. In REAPER, every format delivered the name within 0.6 s of construction and again on every rename.
- **Role (track, bus or master).** Ship a role picker. Pre-fill it from the CLAP `IS_FOR_MASTER` flag or the VST3 channel namespace `MASTER` when present. AU gives no role.
- **Colour.** Optional, for display only. VST3 and CLAP gave it. AU did not.
- **Loop range.** Read it only while the transport is playing. When stopped, AU and CLAP report no loop in REAPER. This fits the M1 flow, where the agent asks the user to press play anyway.
- **Patch the VST3 wrapper.** We need index and namespace, which JUCE's `TrackProperties` drops. The spike patched JUCE's `setChannelContextInfos`. The real build should register its own `IInfoListener` through `VST3ClientExtensions` instead.

## What we built

The probe from [01-ipc.md](01-ipc.md) logs everything the host hands it:

- `updateTrackProperties` (name and colour, all formats) → `track_properties`.
- The full VST3 `IInfoListener` attribute list, through a 3-line hook in a patched copy of JUCE (`patch-juce.sh`). It logs UID, name, index, namespace, namespace order, plugin location and colour → `vst3_channel_context`.
- The raw CLAP `clap_track_info` flags, through a hook in a patched clap-juce-extensions → `clap_track_info`.
- `getPlayHead()->getPosition()` every block, logged on every change and every 2 s while playing → `playhead`.
- `prepareToPlay` sample rate, maximum block size and `isNonRealtime`, plus the smallest and largest block actually seen.

The REAPER driver sets tempo 128 in 3/4 and loops bars 2 to 5 (ppq 3 to 12). It plays, changes the tempo to 100, renames track 1 and changes its colour, then stops.

## Results in REAPER

| Field | VST3 | AU | CLAP |
|---|---|---|---|
| Track name | yes, 4/4. The master gets `MASTER`. | yes, 4/4, from `kAudioUnitProperty_ContextName`. The master gets `MASTER`. | yes, 4/4. The master gets an empty name. |
| Live rename | yes | yes | yes |
| Colour | yes, ARGB, for example `ffff0000`. Rename colour `ffff8000` arrived. | no | yes. REAPER's theme-tinted RGB arrives, for example `ffb12121` for pure red. |
| Track index | yes: `kChannelIndexKey` 1 to 4 (patched wrapper) | no | no |
| Master or track | namespace `MASTER` or `TRACK` (patched wrapper) | no | `IS_FOR_MASTER` true on the master (patched wrapper) |
| Bus or return flag | no | no | `IS_FOR_BUS` false on every track, including `Drums Bus`, which is a plain track and not a folder |
| UID | yes, a stable GUID per track | no | no |
| Plugin location (pre or post fader) | not sent | n/a | n/a |
| Name latency after construction | 7 to 561 ms, then 3 calls per instance | 11 to 191 ms, 1 call | 61 to 359 ms, 1 call |
| Callback thread | message thread, 17 of 17 | message thread | message thread |
| Tempo (and the change to 100) | yes | yes | yes |
| Time signature | 3/4 | 3/4 | 3/4 |
| ppq position and bar start | yes. Bar start `2.99999999999`, so round it. | yes | yes, exact `3.0` |
| `isPlaying` | yes | yes | yes |
| `isLooping` and loop points while playing | yes, ppq 3 to 12 | yes, ppq 3 to 12 | yes, ppq 3 to 12 |
| `isLooping` and loop points while stopped | **yes**: looping true, 3 to 12 | **no**: looping false, loop (0, 0) | **no**: looping false, loop (0, 0) |
| Bar count | no (-1) | no (-1) | yes (0, 1, 2, 3) |
| Host time | yes | no | no |
| Sample rate and max block | 48000 / 512 | 48000 / 512 | 48000 / 512 |
| Actual block sizes | 31 to 512 | 31 to 512 | 15 to 512 |

REAPER splits blocks at loop boundaries. Analysis code must accept any block size up to the maximum, and cannot assume fixed-size frames.

### Offline render (`-renderproject`, VST3)

The recorded run rendered a 1200 s range. `gen.py` now renders 120 s, so a rerun does not write a 300 MB wav.

`prepareToPlay` ran twice: first with `nonRealtime=false`, then with `nonRealtime=true` before the render. During the render the playhead reported `playing: true`, `looping: true`, and loop points 0 to 2560 ppq, which equals the render range. The 20-minute range rendered in about 13.7 s of wall-clock time, roughly 90 times real time (measured from `timeSamples` across the render). Telemetry windows must count audio, not wall-clock time. A telemetry snapshot must also refuse to mix render blocks with live blocks.

### Out-of-process AU (Swift host)

The stand-in sets `contextName` and supplies tempo, position and a cycle 4 to 12 beats through `musicalContextBlock` and `transportStateBlock`. Every row of the AU host sweep delivered the context name (`Lead Vocal`, `Bass`, `Stereo Out`), playing and looping state, 120 BPM and loop points 4 to 12, both sandboxed and unsandboxed. So AU track info crosses the out-of-process boundary intact. Whether Logic fills those callbacks the same way is untested.

## Fallbacks

| Missing | Fallback |
|---|---|
| Name | A user-entered name in the track plugin UI, saved in plugin state. Show the host name as a placeholder when it arrives. |
| Role | A role picker (track, bus, master, plus a free-text group such as `Drums`). Pre-fill it from CLAP `IS_FOR_MASTER` or VST3 namespace `MASTER`. |
| Colour | None. Colour is cosmetic. |
| Index | Order tracks by registration time, and let the agent ask. The index is a REAPER and VST3 extra, not something to rely on. |
| Loop points | The agent asks the user to loop the section and press play, then reads the loop from the playhead. If `isLooping` is false or the loop is (0, 0), report "unknown", not "no loop". |
| Bar position | Compute it from ppq and the time signature. `ppqPositionOfLastBarStart` was present in all three formats here. |

## CLAP via clap-juce-extensions

It was worth adding. It took 4 lines of CMake and built cleanly against JUCE 8.0.12. It gives the only role flag in any format. One limit: the stock wrapper maps only name and colour into `TrackProperties` and drops the flags. We need a small patch, or our own CLAP extension handler, to read `IS_FOR_MASTER`, `IS_FOR_BUS` and `IS_FOR_RETURN_TRACK`. JUCE reports the wrapper type as `Undefined` for CLAP builds.

## What stays unproven

- **Bitwig** (VST3 and CLAP flags, loop points), **Logic** (context name, cycle through the transport callback, no colour expected) and **Live** (partial name or colour updates). Steps are in the [manual kit](manual-host-tests.md).
- **REAPER with repeat off.** The research says REAPER sends loop points even with repeat off, for VST3. Not scripted.
- **Folder tracks and real buses.** None of our tracks was a folder, so `IS_FOR_BUS` never had a chance to be true.
- **Recording state.** It was never exercised.
- **Cubase, Studio One, FL Studio and Pro Tools.** Desk research only.
