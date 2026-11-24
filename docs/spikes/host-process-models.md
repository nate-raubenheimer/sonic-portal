# Host process models, IPC, track info and MCP transport

Desk research for spikes #1, #2 and #3, written 2026-11-23. No host was tested live for this document. It covers the hosts that are not installed on the dev Mac (Logic Pro, GarageBand, Ableton Live, Cubase, FL Studio, Studio One, Pro Tools) and adds context for REAPER and Bitwig, which the probe plugin tests directly.

Every claim carries a label and a source number from the [sources](#sources) list:

- **D**: documented by the vendor, an SDK header, a spec, or source code.
- **R**: reported by developers or users on a forum.
- **I**: inferred by us from D or R facts.
- **M**: measured on the dev Mac (macOS 27.2.1, REAPER, Bitwig 6.0.8). The command is given.

## Findings

1. Only Logic Pro and GarageBand put plugins inside an OS sandbox. Bitwig and REAPER isolate plugins in separate processes, but those processes are not sandboxed (M). Live, Cubase, Studio One and Pro Tools run plugins in-process (R).
2. Localhost TCP is the one mechanism that crosses every process boundary we know of. It is also the one network right an Audio Unit can declare in its `resourceUsage` (`network.client`), and JUCE declares it by default (D [8][10]). Loopback traffic should not trigger macOS Local Network privacy (I [13]).
3. Listening is the open risk. There is no `network.server` key for Audio Units (D [8]), and developers report network failures in Logic on Apple Silicon only (R [3][4]). Whether a master plugin can listen inside Logic or GarageBand needs a live test.
4. No shipping product documents cross-instance links that survive per-plugin process isolation. Products built on in-process shared state (FabFilter, iZotope, Melda) break under it (R [25][26][27]). Products built on sockets (Sonible, Blue Cat, FLUX) survive it, but Sonible does not support fully sandboxed hosts (D [15]).
5. Track name is the only track field most hosts deliver. Colour, index, a bus or master flag, and loop points are each patchy. The plugins need a user-editable name and a role picker in every host.
6. The current MCP spec (2026-07-28) makes Streamable HTTP stateless: one POST endpoint, no sessions, no GET stream (D [40]). Claude Code connects to `http://127.0.0.1:<port>/mcp` directly (D [42]). Claude Desktop cannot reach a localhost URL as a connector, so it needs a stdio bridge (D [43][44]).

## Recommendation

**Primary: localhost TCP, with every link opened by the track plugin.** The master plugin listens on `127.0.0.1` only. It serves MCP at `/mcp` and accepts track plugin connections on the same or a second port. Each track plugin connects out, registers, and keeps the connection open, and the master pushes commands back down that connection. TCP data flows both ways once a connection exists, even when the process holds only the client right (D [11]). Use newline-delimited JSON-RPC on the plugin link, which is what the MCP spec suggests for custom transports over TCP (D [40]). Use a fixed default port with a short fallback range that track plugins scan.

Why this choice:

- It works across Bitwig's "Individually" mode and REAPER's dedicated processes, where in-process state fails (I, from M and R [25][26]).
- The track side needs only `network.client`, which sandboxed AU hosts can grant (D [8][10]).
- Binding to `127.0.0.1` is what the MCP spec asks for anyway (D [40]). It also keeps traffic off any broadcast-capable interface, so Local Network privacy does not apply (I [13]).

**Fallback: a small broker process outside the DAW.** If live tests show the master cannot listen in Logic or GarageBand, move the listening socket into a helper app that the installer registers as a login item or launch agent. The master plugin and the track plugins then both connect out to the helper, and the helper also serves `/mcp`. The wire protocol stays the same. Only the process that listens changes. Design the code so the listener is a deployment choice from day one.

**Avoid as the main path:**

- In-process singletons. They fail across processes, and two different plugin bundles do not share statics even in one process (R [5][26], I).
- POSIX shared memory, Unix domain sockets and Mach ports. Inside a sandbox each needs an app-group name the plugin does not control, or a global-name exception (D [12]). JUCE notes that Unix domain sockets cannot be declared in `resourceUsage` at all (D [9]).
- UDP multicast discovery. Multicast is a local network operation and triggers the macOS Local Network prompt (D [13]). Sonible's multicast group mode carries firewall and VPN troubleshooting pages (D [15]).

## A. Process model per host

### Process model and sandbox

| Host | Formats | Process model on macOS | Windows difference | OS sandbox | Label | Sources |
|---|---|---|---|---|---|---|
| Logic Pro, Apple Silicon native | AUv2, AUv3 | All third-party AUs run out of process in `AUHostingServiceXPC_arrow`. The in-process option was removed. Instances reportedly share one hosting process. AUv3 instances of one extension share a process, and an out-of-process AUv3 cannot list other AUv3s. | No Windows version | Reported yes, on Apple Silicon only. Network entitlements reported to fail there. | R, M | [2][3][4][5][6][7] |
| Logic Pro, Rosetta or Intel | AUv2, AUv3 | Intel builds had an in-process option. Rosetta mode reportedly has no plugin sandbox. | n/a | Reported no | R | [2][4] |
| GarageBand | AUv2, AUv3 | Mac App Store app. Out-of-process loading on Apple Silicon is likely but undocumented. | n/a | Yes. Sonible calls it "fully sandboxed". | D (sandbox), I | [14][15] |
| Ableton Live 12 | VST3, AUv2 | In-process. No sandbox option. Users still request one in 2026. | Same | No | R | [22] |
| Bitwig Studio | VST3, CLAP | Five modes: Within Bitwig, Together (default), By manufacturer, By plug-in, Individually. Per-plugin override to Individually. | Same | No (M) | D, M | [17][18] |
| REAPER | VST3, AU, CLAP | In-process by default ("Automatic bridging, when required"). Per plugin "Run as": separate process (one shared bridge) or dedicated process (one each). | Same | No (M) | R, M | [19] |
| Cubase, Nuendo | VST3 | In-process. Only the plugin scan runs in a separate process. | Same | No | R | [21] |
| FL Studio | VST3, AU, CLAP | In-process by default. "Make bridged" runs a VST in a separate process. The manual does not say whether bridging exists on macOS. | Bridging documented, and also bit-bridging | No | D, R | [20] |
| Studio One / Fender Studio Pro 8 | VST3, AU, CLAP | In-process. No plugin sandboxing in version 8 (January 2026). | Same | No | R | [23] |
| Pro Tools | AAX | In-process. One faulty plugin crashes Pro Tools. | Same | No | I from R | [24] |

Measurements behind the M labels:

- `codesign -d --entitlements -` on `REAPER.app`, `reaper_host_arm64.app` and `Bitwig Plug-in Host ARM64-NEON.app` shows no `com.apple.security.app-sandbox` key (M). Bitwig's "sandbox" means process isolation, not the App Sandbox.
- `lipo -archs` shows `AUHostingServiceXPC_arrow` is arm64e and `AUHostingServiceXPC` is x86_64 (M). So `_arrow` is the native Apple Silicon host. Apple's debugging article states the opposite mapping (D [1]), so search for both names when you attach a debugger.
- The same two services carry no `app-sandbox` entitlement but do carry `com.apple.security.temporary-exception.audio-unit-host` (M). TN2247 says that entitlement lets a sandboxed host drop its sandbox when it opens a component that is not sandbox safe (D [8]). JUCE AUs are not sandbox safe by default (D [9]). One reading: the hosting service sandboxes a plugin only when the plugin declares itself sandbox safe (I). Only a live test can confirm it.

### Expected IPC result per host

"Shared state" means statics or `SharedResourcePointer` inside one binary. Master and track plugins as separate bundles do not share statics even in one process (I).

| Host or mode | Shared state | shm, Unix socket | TCP connect to 127.0.0.1 | TCP listen inside a plugin | Label | Sources |
|---|---|---|---|---|---|---|
| Logic, Apple Silicon | Only inside one hosting process | Likely fails if sandboxed | Likely works | Unknown. Key test. | I | [3][5][8][10][12] |
| Logic, Rosetta | Works | Works | Works | Works | I | [4] |
| GarageBand | Only inside one process | Fails without the host's app group | Unknown | Likely fails | I, R | [14][15] |
| Live 12, Cubase, Studio One, Pro Tools | Works | Works | Works | Works | I | [21][22][23][24] |
| Bitwig: Within Bitwig, Together, By manufacturer | Works | Works | Works | Works | I | [17] |
| Bitwig: By plug-in, Individually | Fails | Works | Works | Works | R, I | [17][25][26] |
| REAPER default | Works | Works | Works | Works | I | [19] |
| REAPER separate or dedicated process | Fails across processes | Works | Works | Works | R, I | [19][27] |
| FL Studio bridged | Fails | Works | Works | Works | R, I | [20][26] |

### Sandbox rules that affect IPC

- `com.apple.security.network.server` allows listening and `network.client` allows connecting. For TCP they restrict only who opens the connection. Data flows both ways after that. For UDP they restrict data flow too, so UDP usually needs both (D [11]).
- An AU declares what it needs in the `resourceUsage` dictionary of its `Info.plist`. The only keys are `iokit.user-client`, `mach-lookup.global-name`, `network.client` and `temporary-exception.files.all.read-write`. There is no server key (D [8]).
- JUCE writes `network.client` and `temporary-exception.files.all.read-write` into every AUv2 by default. `AU_SANDBOX_SAFE` defaults to `FALSE`. `SUPPRESS_AU_PLIST_RESOURCE_USAGE` removes the block "for AU plugins that must access resources which cannot be declared in the resourceUsage block, such as UNIX domain sockets" (D [9][10]).
- Inside a sandbox, POSIX shm and semaphore names must start with an app-group identifier, Mach service names likewise, and Unix sockets must live in the group container (D [12]). A plugin runs under the host's identity, so it cannot claim its own group (I). A 2015 Core Audio list reply reached the same conclusion for GarageBand (R [14]).
- Local Network privacy (macOS 15 and later) covers addresses on broadcast-capable interfaces, plus all multicast and broadcast addresses. Making an outgoing TCP connection to such an address needs permission. Listening and accepting does not (D [13]). TN3179 does not mention loopback, but `lo0` is not broadcast-capable, so 127.0.0.1 traffic should be exempt (I [13]). A VEP user in Logic did need the Local Network permission for the VEP server (R [36]), so confirm loopback live.
- AUv3 extensions are sandboxed by definition and carry their own entitlements, so an AUv3 can request `network.server` (I [6][11]).
- Windows desktop DAWs have no app sandbox. The Windows Firewall prompt appears for programs that accept inbound connections. Binding to 127.0.0.1 instead of all addresses reportedly avoids blocks (R [46]). Confirm live.

## B. Prior art

| Product | Mechanism | Documented host limits | Label | Sources |
|---|---|---|---|---|
| iZotope inter-plugin communication (Neutron, Nectar, Ozone, Relay, Visual Mixer) | Not published | Users report instances "not aware of each other if being run in separate processes" in Bitwig | D (feature), R (Bitwig) | [25][35] |
| Sonible smart: group mode | UDP multicast to 226.0.0.1:5670 | Not supported in fully sandboxed DAWs such as GarageBand. AU and VST3 instances cannot share a group. Firewalls and VPNs break it. | D | [15][16] |
| FabFilter Pro-Q instance list | Not published. Likely in-process statics. | Empty in Bitwig "Individually". Bridged FL Studio instances cannot see each other. VST and VST3 instances do not see each other. | R, I | [26] |
| MeldaProduction MMultiAnalyzer | Not published. Instances "find each other". | Bridged plugins in separate processes cannot see each other | D, R | [27] |
| Blue Cat's Connector | TCP-style client and server. Receiver listens on a port. LOCAL HOST and NETWORK modes. | Firewall ports for NETWORK mode | D | [28] |
| FLUX:: Analyzer, SampleGrabber | UDP on ports 46000 to 46064 | Firewall must allow the ports | D | [29] |
| Waves (Tune Real-Time key sharing) | Not published | Fourier transform.engine sandboxes each chain, so instances in different chains cannot see each other | R (host vendor) | [30] |
| NUGEN VisLM 3 | Not published. Stem instances "link automatically". | None found | R | [31] |
| TBProAudio AB_LM | Not published. Instances pair by Link ID. | One link worked only on a bus insert | R | [32] |
| Vienna Ensemble Pro | Plugin connects over TCP to a separate server app, 127.0.0.1 for local | Logic users needed the Local Network permission for the server | D, R | [36] |
| TwelveTake REAPER MCP | JSFX writes REAPER `gmem` shared memory. A Lua bridge reads it and swaps JSON files with the Python MCP server. HTTP was removed in v1.7.2. | REAPER only. `gmem` is for JSFX and ReaScript, not VST3. | D | [33] |
| JUCE `SharedResourcePointer` | In-process only | JUCE's author says there is "no way to know whether a host is going to load one instance per process" | R | [5][34] |

Takeaways:

- Shipping products split into two camps. One shares state in-process (FabFilter, Melda, probably iZotope), and it breaks under per-plugin isolation. The other uses sockets (Sonible, Blue Cat, FLUX, VEP), and it survives process isolation but pays in firewall support (R, D).
- Nobody documents surviving a fully sandboxed host (D [15]).
- Bitwig itself names "By manufacturer" as the mode for plugins that talk to each other (D [17]). With TCP we do not need it, but it is a useful support answer.

## C. Track info and transport

### Per format

| Format | Track name | Colour | Index, group, role | Loop points | JUCE 9.0.6 support |
|---|---|---|---|---|---|
| VST3 | `IInfoListener::setChannelContextInfos`, `kChannelNameKey` (D [T1]) | `kChannelColorKey`, ARGB (D [T1]) | `kChannelIndexKey`, `kChannelIndexNamespaceKey`, `kChannelPluginLocationKey`. No master or bus flag. (D [T1]) | `ProcessContext`: `kCycleActive`, `cycleStartMusic`, `cycleEndMusic`, `barPositionMusic` (D [T2]) | Name and colour. Loop points only when `kCycleValid` is set. (D [T7]) |
| CLAP | `clap_host_track_info.get()` after `changed()`, with `CLAP_TRACK_INFO_HAS_TRACK_NAME` (D [T3]) | `HAS_TRACK_COLOR` (D [T3]) | `IS_FOR_RETURN_TRACK`, `IS_FOR_BUS`, `IS_FOR_MASTER`. No index. (D [T3]) | `clap_event_transport`: `loop_start_beats`, `loop_end_beats`, `CLAP_TRANSPORT_IS_LOOP_ACTIVE`, `bar_start` (D [T4]) | No CLAP wrapper in JUCE (M: `gh api` listing of `modules/juce_audio_plugin_client`). clap-juce-extensions maps name and colour and drops role flags. (D [T8]) |
| AUv2, AUv3 | `kAudioUnitProperty_ContextName` / `AUAudioUnit.contextName`, a free-form string (D [T5]) | None found | None | `transportStateProc2` / `transportStateBlock` gives cycle start and end (D [T5]) | Name only. Loop points set whenever the callback succeeds, looping or not. (D [T7]) |
| AAX | `AAX_eNotificationEvent_TrackNameChanged`, Pro Tools 11.2 and later. UID and position events "not currently sent". (D [T6]) | None | None | `AAX_ITransport::GetCurrentLoopPosition`, which means "configured to loop" (D [T6]) | Name only. Loop points from `GetCurrentLoopPosition`. (D [T7]) |

JUCE's `AudioProcessor::TrackProperties` holds only `name` and `colourARGB` (D [T7]). To read VST3 index or plugin location, add our own `IInfoListener` through `VST3ClientExtensions` (I [T7]).

### Per host

| Host | Track name delivered | Loop points delivered | Label | Sources |
|---|---|---|---|---|
| REAPER | VST3 since 5.962 (name, GUID, colour, index). AU since 7.17. CLAP since 7.29. | Yes, playing or stopped, even with repeat off, since 5.97 | D | [T9] |
| Bitwig | VST3 name and colour. CLAP track-info since 5.1 beta 5. | Unknown | R, D | [T10][T11][T16] |
| Cubase, Nuendo | VST3 name and colour. A 2017 Nuendo test saw no call. | Unknown | R | [T11][T16][T20] |
| Studio One | Not through `IInfoListener`. PreSonus `IContextInfoProvider` exists, but JUCE does not use it. | Unknown | R | [T18][T21] |
| Ableton Live 11, 12 | VST3, in partial updates that carry name or colour, not both. AU only on track creation in Live 10 and 11. | Unknown | R | [T12][T13][T14][T22] |
| Logic Pro | AU context name. Audio effects update on rename. MIDI effects get it at init only. No colour. | Cycle start and end through the transport-state callback | R | [T11][T15][T19] |
| GarageBand | Name yes, colour no | Unknown | R | [T11] |
| FL Studio | VST3: conflicting reports. CLAP and AU: no. | Unknown | R | [T16][T17] |
| Pro Tools | AAX name since 11.2. No colour or index. | API exists. Whether Pro Tools fills it is unknown. | D (API) | [T6] |

Fallbacks:

- Role (track, bus, master) comes only from CLAP flags, and only Bitwig and REAPER send CLAP track info. Ship a role picker, pre-filled from the CLAP flag when present (I).
- Names arrive late, partially or never. Merge fields as they arrive, keep the last good value, store the name in plugin state, and let a user-entered name win (I).
- Treat a missing or zero-length loop as "unknown", not "no loop". JUCE's AU and AAX wrappers report loop points that may not reflect an active loop (I [T7]).

## D. MCP server in a plugin

Transport:

- The current MCP revision is 2026-07-28 (D [40]). Its Streamable HTTP binding has one endpoint that accepts POST. Each request gets a JSON reply or a request-scoped SSE stream. Sessions and the GET stream are gone, and the server answers GET or DELETE with 405 (D [40]).
- The spec requires `Origin` validation, says local servers should bind to 127.0.0.1, and recommends authentication (D [40]).
- Clients on 2025-11-25 still use `initialize`, `MCP-Session-Id` and an optional GET stream (D [41]). Supporting both revisions is cheap for a tool-only server (I).
- A stateless server suits a plugin. A reload or a project switch loses no session state on the client side (I [40]).

Clients:

- Claude Code: `claude mcp add --transport http sonic-portal http://127.0.0.1:<port>/mcp`. It tries HTTP first and falls back to SSE (D [42]).
- Claude Desktop: `claude_desktop_config.json` launches stdio servers (D [43]). Remote connectors are brokered from Anthropic's servers, so a localhost URL is unreachable as a connector (D [44]). Bridge with `mcp-remote` pointed at the local URL (R [45]), or ship a tiny stdio shim of our own (I).

Precedent for servers inside plugins:

- Hexcast runs an HTTP and WebSocket server inside a VST3, AU and AAX plugin and hunts for a free port (R, vendor [37]).
- ConjureDSP, an AUv3 effect, is listed with an embedded MCP server of 9 tools (R, product listing [38]). If true, that is an AUv3 serving MCP from inside Logic's sandbox. Verify before relying on it.
- consul serves a LAN web UI from a CLAP, VST3 and VST2 plugin (D [39]).
- Blue Cat's Connector listens on a port inside a plugin (D [28]).
- TwelveTake dropped its HTTP transport and talks through files instead (D [33]). The changelog does not say why.

## What only live testing can settle

For every host:

1. Master listens on 127.0.0.1. Track plugins connect, register and answer a ping. Record PIDs to see which plugins share a process.
2. Note any Local Network or firewall prompt.
3. Log track name, colour, index or role, tempo, bar position, play state and loop points, both playing and stopped.

Per host:

- **Logic Pro, Apple Silicon.** Can the master listen inside `AUHostingServiceXPC_arrow`? Can tracks connect? Repeat with `sandboxSafe` set, with JUCE's default `resourceUsage`, and with it suppressed. Compare Rosetta mode and an AUv3 build. Check whether all instances share one process.
- **Logic proxy on the dev Mac.** Logic is not installed, but a 50-line Swift host that loads the probe AU with `.loadOutOfProcess` runs it in the same `AUHostingServiceXPC_arrow` service (I [1], M). That approximates Logic before anyone has Logic. Logic may still configure the service differently.
- **GarageBand.** It is free on the Mac App Store, so it can be tested on the dev Mac. Expect the harshest case: listen, connect and Local Network behaviour.
- **Bitwig.** All five hosting modes, VST3 and CLAP. CLAP track-info flags. Loop points.
- **REAPER.** Default, separate process and dedicated process. VST3, AU and CLAP. Loop points with repeat off.
- **Ableton Live 12.** VST3 and AU. Partial `IInfoListener` updates. Loop points.
- **Cubase, Nuendo.** `IInfoListener` content and cycle points.
- **FL Studio.** The conflicting VST3 track-name reports. Bridged mode. CLAP. macOS and Windows.
- **Studio One / Studio Pro 8.** Confirm no `IInfoListener` call. Check AU context name and CLAP.
- **Pro Tools (AAX, later).** Track-name notification, loop position, Windows Firewall.
- **Windows.** Does a loopback-only listener raise a Firewall prompt in each host?
- **Two masters.** Two projects or two DAWs open at once. Which master does a track plugin pick when it scans the port range?

## Sources

1. https://developer.apple.com/documentation/audiotoolbox/debugging-out-of-process-audio-units-on-apple-silicon
2. https://developer.apple.com/forums/thread/766503
3. https://forum.juce.com/t/logic-pro-10-6-1-entitlements/44280
4. https://forum.juce.com/t/testing-in-logic-pro/63755
5. https://forum.juce.com/t/two-instances-of-my-plugin-communicating-with-each-other-in-a-daw-project-whats-a-good-approach/62913
6. https://developer.apple.com/forums/thread/65909
7. https://developer.apple.com/forums/thread/728404
8. https://developer.apple.com/library/archive/technotes/tn2247/_index.html
9. https://github.com/juce-framework/JUCE/blob/master/docs/CMake%20API.md (`AU_SANDBOX_SAFE`, `SUPPRESS_AU_PLIST_RESOURCE_USAGE`)
10. https://github.com/juce-framework/JUCE/blob/master/extras/Build/juce_build_tools/utils/juce_PlistOptions.cpp (lines 346-353)
11. https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.network.server
12. https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.application-groups
13. https://developer.apple.com/documentation/technotes/tn3179-understanding-local-network-privacy
14. https://lists.apple.com/archives/coreaudio-api/2015/Apr/msg00017.html
15. https://help.sonible.com/hc/en-us/articles/4439826032274, https://help.sonible.com/hc/en-us/articles/11848540070300, https://help.sonible.com/hc/en-us/articles/11847437553180
16. https://help.sonible.com/hc/en-us/articles/360021493179
17. https://bitwig.com/userguide/latest/vst_plug-in_handling_and_options
18. https://www.bitwig.com/en/19/plugin-hosting-video.html
19. https://www.soundonsound.com/techniques/running-multiple-plug-ins and https://reaper.blog/2012/02/run-plugin-as-dedicated-process/
20. https://www.image-line.com/fl-studio-learning/fl-studio-online-manual/html/plugins/wrapper.htm
21. https://forums.steinberg.net/t/solution-to-crashes-by-plugins-sandboxing-crash-protection/786463
22. https://forum.ableton.com/viewtopic.php?p=1818161
23. https://www.kvraudio.com/forum/viewtopic.php?p=9226807
24. https://synchroarts.zendesk.com/hc/en-us/articles/4408136515607-PRO-TOOLS-Activating-VocALign-Project-crashes-Pro-Tools
25. https://answers.bitwig.com/questions/16150/izotope-neutron-2-visual-mixer-problems and https://forum.scalermusic.com/t/izotope-neutron-visual-mixer-not-working-in-bitwig-studio-4/12382
26. https://fabfilter.com/help/pro-q/using/instance-list and https://prod.fabfilter.com/forum/add-comment/5991
27. https://www.scribd.com/document/445012053/MMultiAnalyzer-pdf and https://www.kvraudio.com/forum/viewtopic.php?p=7474610
28. https://www.bluecataudio.com/Doc/Product_Connector/
29. https://www.flux.audio/knowledge-base/connection-problems-samplegrabber-and-pure-analyzer-studio-session-analyzer/
30. https://discourse.fourieraudio.com/t/waves-tune-not-receiving-keys-from-other-instances/225
31. https://www.production-expert.com/production-expert-1/nugen-vislm-3-adds-stem-monitoring-ldr-measurement-and-qc-reports
32. https://www.kvraudio.com/forum/viewtopic.php?p=7946917
33. https://pypi.org/project/twelvetake-reaper-mcp/ and https://github.com/TwelveTake-Studios/reaper-mcp/blob/HEAD/twelvetake_mcp_analyzer.jsfx
34. https://forum.juce.com/t/sharedresourcepointer-in-au-v3/17237
35. https://www.izotope.com/community/blog/developing-inter-plugin-communication-at-izotope
36. https://www.vsl.co.at/manuals/vep7/vep-plugin and https://forum.vsl.co.at/post/324807
37. https://www.kvraudio.com/forum/viewtopic.php?p=9086503 and https://hexmarkrecords.com/store/plugin/hexcast/help
38. https://gearspace.com/gear/conjuredsp.70528/
39. https://github.com/lucianoiam/consul
40. https://modelcontextprotocol.io/specification/versioning, https://modelcontextprotocol.io/specification/2026-07-28/basic/transports, https://modelcontextprotocol.io/specification/2026-07-28/basic/transports/streamable-http
41. https://modelcontextprotocol.io/specification/2025-11-25/basic/transports
42. https://code.claude.com/docs/en/mcp
43. https://modelcontextprotocol.io/docs/2026-07-28/develop/connect-local-servers
44. https://support.claude.com/en/articles/11175166-get-started-with-custom-connectors-using-remote-mcp
45. https://github.com/geelen/mcp-remote
46. https://stackoverflow.com/questions/21230691

Track-info sources:

- T1. https://github.com/steinbergmedia/vst3_pluginterfaces/blob/master/vst/ivstchannelcontextinfo.h
- T2. https://github.com/steinbergmedia/vst3_pluginterfaces/blob/master/vst/ivstprocesscontext.h
- T3. https://github.com/free-audio/clap/blob/main/include/clap/ext/track-info.h
- T4. https://github.com/free-audio/clap/blob/main/include/clap/events.h
- T5. https://developer.apple.com/documentation/audiotoolbox/auaudiounit/contextname and https://developer.apple.com/documentation/audiotoolbox/auaudiounit/transportstateblock
- T6. https://github.com/juce-framework/JUCE/blob/develop/modules/juce_audio_plugin_client/AAX/SDK/Interfaces/AAX_Enums.h and `AAX_ITransport.h` in the same folder
- T7. JUCE at commit f5c77b5, `modules/juce_audio_plugin_client/`: `juce_audio_plugin_client_VST3.cpp` L1141-1171 and L3126-3138, `juce_audio_plugin_client_AU_1.mm` L2659-2665 and L1303-1312, `juce_audio_plugin_client_AUv3.mm` L464-471 and L747-754, `juce_audio_plugin_client_AAX.cpp` L1179-1182 and L1340-1347, and `juce_audio_processors_headless/processors/juce_AudioProcessor.h` L1360-1383
- T8. https://github.com/free-audio/clap-juce-extensions/blob/3837f4a6ed2ab0ba46aba69ae5b7041c7c64ce74/src/wrapper/clap-juce-wrapper.cpp (L878-902, L1218-1238)
- T9. https://www.reaper.fm/whatsnew.txt
- T10. https://downloads.bitwig.com/5.1%20Beta%209/Release-Notes-5.1%20Beta%209.html
- T11. https://forum.juce.com/t/obtaining-the-daw-track-colour/47888
- T12. https://forum.juce.com/t/audioprocessor-add-mechanism-to-be-able-to-distinguish-between-empty-track-name-and-not-reported-name/59428
- T13. https://forum.juce.com/t/updatetrackproperties-au-live-10-11-issues/46313
- T14. https://forum.juce.com/t/get-trackproperties-at-plugin-load/55235
- T15. https://developer.apple.com/forums/thread/744380
- T16. https://codeberg.org/RustAudio/nice-plug/pulls/57
- T17. https://forum.image-line.com/viewtopic.php?p=1982602
- T18. https://forum.juce.com/t/vst3-wrapper-not-getting-info-in-studio-one/49789
- T19. https://forum.juce.com/t/ppqloopstart-end-not-provided-by-au-wrapper/16192
- T20. https://forum.juce.com/t/anyway-for-a-juce-plugin-to-detect-get-track-name-color-from-host-daw/17504?page=2
- T21. https://github.com/juce-framework/JUCE/blob/develop/modules/juce_audio_processors_headless/format_types/pslextensions/ipslcontextinfo.h
- T22. https://forum.ableton.com/viewtopic.php?p=1823301
