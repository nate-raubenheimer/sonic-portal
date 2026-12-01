# Add a test

Every test runs through ctest, so CI and `ci/local.sh` pick it up with no workflow change. The build globs its test directories, so you add a test by adding a file. To see which directory builds which test, read the [repository layout](../reference/repo-layout.md#how-the-build-finds-code).

## Pick the kind of test

| You are testing | Add | ctest name |
|---|---|---|
| Pure logic in `sp-core` | `core/tests/<module>/<name>_test.cpp` | `<module>` |
| Sockets, HTTP, discovery, or the token in `sp-net` | `net/tests/<name>_test.cpp` | `net.unit` |
| Plug-in code in `juce/track/` or `juce/common/` | `juce/tests/track/<name>_test.cpp` | `juce.track` |
| The hub with real sockets and fake tracks | a script in `verify/scenarios/`, registered in [`tools/sp-hubd/CMakeLists.txt`](../../tools/sp-hubd/CMakeLists.txt) | your choice, labelled `live` |
| A plug-in in a real DAW | a REAPER scenario. See [Run a verification scenario in REAPER](run-a-reaper-scenario.md#add-a-scenario). | not in ctest |

The plug-in tests build only with `SP_PLUGINS=ON`, which is the default on macOS.

## Add a Catch2 test to sp-core

1. Create the file. The tests use Catch2 v3:

   ```cpp
   #include <catch2/catch_test_macros.hpp>
   #include "sp/ids.h"

   TEST_CASE("TrackId::parse rejects an empty string") {
       CHECK_FALSE(sp::TrackId::parse("").has_value());
   }
   ```

   Save it as `core/tests/ids/empty_test.cpp`. Every `*_test.cpp` in `core/tests/ids/` links into one executable, `test-ids`.

2. Build and run that module's test:

   ```sh
   cmake --build build --parallel 4
   ctest --test-dir build -R '^ids$' --output-on-failure
   ```

   The build picks up the new file by itself. ctest prints `100% tests passed, 0 tests failed out of 1`.

3. Break the behaviour on purpose once, and check that the test fails. A test that cannot fail proves nothing.

A new directory under `core/tests/` makes a new module and a new ctest test with the directory's name.

## Name the test by behaviour

Write the `TEST_CASE` name as the behaviour a caller sees, such as `"TrackId::parse accepts only trk_ and 6 lowercase hex chars"`. Assert on outputs and observable state, not on private fields.

## Tag loop transitions

A `step()` test that covers a transition of the loop's state diagram carries the tag `[edge:From->To]`. The ctest test `loop.edges` ([`core/tests/loop/edge_coverage.py`](../../core/tests/loop/edge_coverage.py)) reads the `stateDiagram-v2` in [architecture section 7](../architecture/README.md#7-the-closed-loop) and fails when an edge has no tagged test and is not listed in `core/tests/loop/pending_edges.txt`.

## Add test properties

To give tests in a module a label, a resource lock, or a fixture, add `core/tests/<module>/tests.cmake`. The build includes it after it registers the module's test. Examples:

- [`core/tests/hub/tests.cmake`](../../core/tests/hub/tests.cmake) validates the replies that the `hub` test writes against the output schemas.
- [`core/tests/golden/tests.cmake`](../../core/tests/golden/tests.cmake) builds the oracle's venv and skips when Python 3.12 or ffmpeg is missing.

Use these labels and locks:

| Property | When |
|---|---|
| `LABELS perf` | The test fails when code takes longer or uses more CPU than a budget. The core CI jobs leave these out. |
| `LABELS live` | The test binds real ports or starts processes. |
| `LABELS static` | The test only compiles or greps. The Windows job runs only these. |
| `RESOURCE_LOCK sp-ports` | The test binds ports 47900 to 47909. |
| `RESOURCE_LOCK npx` | The test runs `schemas/validate.sh`. |

## Add a live scenario with sp-hubd

A live scenario starts `sp-hubd`, connects fake tracks with [`verify/faketrack.py`](../../verify/faketrack.py), and checks what a client sees. Copy the structure of [`verify/scenarios/mcp_status.py`](../../verify/scenarios/mcp_status.py):

- Take `--hubd <path>` as an argument.
- Write evidence to `verify/runs/<scenario>/<UTC time>/`, or under `$SP_VERIFY_RUNS`.
- Print one `PASS` or `FAIL` line per check, and exit 1 on any failure.

Register it next to `mcp.live` in `tools/sp-hubd/CMakeLists.txt`, with `LABELS live` and `RESOURCE_LOCK sp-ports`. Run it on its own with:

```sh
python3 verify/scenarios/mcp_status.py --hubd build/tools/sp-hubd/sp-hubd
```

## Run the suite before you push

```sh
ctest --test-dir build --output-on-failure -LE perf
```

On macOS, also run `ci/local.sh`. See [Run CI on your Mac](run-local-ci.md).
