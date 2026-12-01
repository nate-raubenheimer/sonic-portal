# Repository layout and module boundaries

The design behind these modules is in [architecture section 1](../architecture/README.md#1-modules-and-boundaries).

## Directories

| Directory | Contents | Licence | May include JUCE |
|---|---|---|---|
| `core/` | `sp-core`, the portable C++20 core: guardrails, the loop reducer, the analyzer, masking, the strip DSP, the wire and MCP codecs, and the hub. Public headers in `core/include/sp/`. | AGPL-3.0-or-later or MIT | No |
| `net/` | `sp-net`: sockets, the poll loop, the HTTP server, discovery records, the token file, `HubServer`, and `TrackClient`. Headers in `net/include/sp/net/`. | AGPL-3.0-or-later or MIT | No |
| `schemas/` | JSON Schemas for the MCP tools, the wire protocol, discovery, and the snapshot, with examples. | AGPL-3.0-or-later or MIT | n/a |
| `juce/` | `sp-juce`: the SP Track and SP Master plug-ins (`juce/track/`, `juce/master/`, shared code in `juce/common/`) and their tests (`juce/tests/`). | AGPL-3.0-or-later only | Yes |
| `bench/` | `rt_bench`, which drives each plug-in's processor with no host, and `ab.sh`, which compares the audio thread against a base ref. | AGPL-3.0-or-later | Yes |
| `tools/` | `tools/sp-hubd/`: the hub in its own process, for tests. `tools/dsp-oracle/`: the spike #5 Python, the reference for the C++ analyzer. | AGPL-3.0-or-later | No |
| `verify/` | The verification kit: REAPER driver (`verify/reaper/`), out-of-process AU host (`verify/auhost/`), scenarios (`verify/scenarios/`), the fake hub `wirehub.py` and the fake tracks `faketrack.py`. | AGPL-3.0-or-later | n/a |
| `ci/` | `local.sh`, which runs the CI jobs on a Mac, and `check-boundaries.sh`. | AGPL-3.0-or-later | n/a |
| `cmake/` | Pinned third-party dependencies (`deps.cmake`, `juce.cmake`) and patches. | AGPL-3.0-or-later | n/a |
| `docs/` | This documentation, the architecture, the M1 plan, and the spike records. | AGPL-3.0-or-later | n/a |
| `prototypes/` | Spike code. Not part of the build. | AGPL-3.0-or-later | n/a |
| `.claude/skills/verify-sonic-portal/` | The agent skill that drives the verification kit. | AGPL-3.0-or-later | n/a |

`bridge/` (the `sonic-portal-mcp` stdio bridge) does not exist yet. It arrives with P37 and is MIT-offered.

Each MIT-offered directory carries a `LICENSE-MIT` file: [`core/LICENSE-MIT`](../../core/LICENSE-MIT), [`net/LICENSE-MIT`](../../net/LICENSE-MIT), and [`schemas/LICENSE-MIT`](../../schemas/LICENSE-MIT). [`juce/LICENSE`](../../juce/LICENSE) explains why `juce/` is AGPL only.

## Boundary rules

- `core/`, `net/`, and `bridge/` never include a JUCE header or copy JUCE code. The ctest test `boundaries.no_juce` ([`ci/check-boundaries.sh`](../../ci/check-boundaries.sh)) greps those directories and fails on a JUCE include.
- `sp-core` includes no OS header and uses no sockets, clock, or threads. Time, transport, and sockets enter through the interfaces in [`core/include/sp/ports.h`](../../core/include/sp/ports.h). No test enforces this rule. Review does.
- Every header in `core/include/sp/` compiles on its own. The `headers.<name>` tests check each one.
- The audio thread never allocates, locks, or does I/O. `rt_bench` counts allocations, and the `rtsan-macos` job builds with RealtimeSanitizer.

## How the build finds code

You add a module or a test by adding a directory. No CMake file changes.

| You add | CMake builds |
|---|---|
| `core/src/<module>/*.cpp` | Part of the `sp-core` library |
| `core/tests/<module>/*_test.cpp` | The Catch2 executable `test-<module>`, registered as the ctest test `<module>` |
| `core/tests/<module>/tests.cmake` | Included, for extra tests in that module |
| `core/bench/<module>/*.cpp` | The executable `bench-<module>` |
| `core/tools/<tool>/*.cpp` | The executable `<tool>` |
| `juce/tests/<dir>/*_test.cpp` | `test-juce-<dir>`, registered as `juce.<dir>` |
| `tools/<tool>/CMakeLists.txt` | Added by the root `CMakeLists.txt` |
| `<module>/CMakeLists.txt` for `core`, `net`, `juce`, `bridge`, `bench` | Added by the root `CMakeLists.txt` |

## CMake options

| Option | Default | Effect |
|---|---|---|
| `SP_PLUGINS` | `ON` on macOS, `OFF` elsewhere | Builds the JUCE plug-ins. The first configure fetches JUCE. |
| `SP_INSTALL_PLUGINS` | `ON` | Copies the plug-in bundles into `~/Library/Audio/Plug-Ins/{VST3,Components,CLAP}` after each build. |

## ctest labels

| Label | Tests | Notes |
|---|---|---|
| `static` | `boundaries.no_juce`, `headers.*` | The only tests the Windows job runs. |
| `live` | `net.live`, `hub.live`, `mcp.live`, `measure.live` | Bind the real ports 47900 to 47909. |
| `perf` | `snapshot.masking_perf`, `net.perf`, `hub.perf`, `mcp.perf`, `measure.perf` | Fail when code exceeds a time or CPU budget. Run on an idle machine. |
| `golden` | `golden.*`, `analyzer.golden`, `snapshot.golden`, `snapshot.masking_cases` | Need Python 3.12 and ffmpeg, and skip without them. |
| `bench` | `bench.*`, which run `rt_bench` | Exist only in a build with `SP_PLUGINS=ON`. |

To list the tests in a build, run `ctest --test-dir build -N`. To list one label, add `-L <label>`.
