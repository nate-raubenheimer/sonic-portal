# Build and test Sonic Portal

In this tutorial you clone Sonic Portal, build the portable core and the test hub, and run the test suite. On macOS you also build the two plug-ins. It takes about 15 minutes, most of it installing tools, compiling, and testing.

The steps were run on macOS 27 (Apple Silicon, Apple clang 21, CMake 4.2) and on Ubuntu 24.04 (GCC 13, CMake 3.28). The counts and times below come from those runs.

## Install the tools

You need CMake 3.25 or later, a C++20 compiler, git, bash, Node with `npx`, and Python 3. The `golden` tests also need Python 3.12 and ffmpeg. Without them, those tests report as skipped.

On macOS, install the Xcode command-line tools, then the rest with Homebrew:

```sh
xcode-select --install
brew install cmake node python ffmpeg
```

On Ubuntu 24.04:

```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake git python3 python3-venv nodejs npm ffmpeg curl netcat-openbsd
```

`net.live` uses `curl` and `nc`, which the last two packages provide.

## Clone the repository

```sh
git clone https://github.com/nate-raubenheimer/sonic-portal.git
cd sonic-portal
```

## Configure the core build

Configure a build of the core libraries, the tests, and `sp-hubd`, without the plug-ins:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=OFF
```

The first configure downloads Catch2 and nlohmann/json, pinned by hash in `cmake/deps.cmake`. It ends with:

```
-- Build files have been written to: .../sonic-portal/build
```

If the configure stops with `Each download failed!` and an HTTP error for `json.tar.xz`, the download from GitHub failed. It happened twice in a dozen runs while this tutorial was written. Run the same configure command again.

`-DSP_PLUGINS=OFF` keeps JUCE out of this build. On macOS the plug-ins are on by default, and you build them in a separate directory at the end.

## Build

```sh
cmake --build build --parallel 4
```

The build compiles with warnings as errors. It took 34 seconds on the Mac and 2.5 minutes in the Ubuntu container. The output ends with `Built target` lines for the test executables and the hub, such as:

```
[ 98%] Built target sp-hubd
[100%] Built target test-codec
[100%] Built target test-net
```

## Run the tests

```sh
ctest --test-dir build --output-on-failure -LE perf
```

`-LE perf` leaves out the 5 tests that fail when code exceeds a time or CPU budget, because a busy machine fails them. The run ends with a summary like this one from the Mac:

```
100% tests passed, 0 tests failed out of 48

Label Time Summary:
golden    =  51.88 sec*proc (6 tests)
live      =  16.82 sec*proc (4 tests)
static    =   8.02 sec*proc (19 tests)
```

It took 97 seconds on the Mac and 6.5 minutes in the Ubuntu container. The `live` tests start `sp-hubd` on ports 47900 to 47909, so close anything else that listens there. If Python 3.12 or ffmpeg is missing, ctest lists the `golden` tests under "The following tests did not run" as skipped, and the run still passes.

If you build inside a Docker container, `rt.tsan` fails with `setarch: failed to set personality to aarch64: Operation not permitted`, with your machine's architecture in the message. Docker's default seccomp profile blocks the call that `setarch -R` makes. Start the container with `--security-opt seccomp=unconfined`, as `ci/local.sh` does.

You now have a working core build. `build/tools/sp-hubd/sp-hubd` is the hub as its own process. To call its MCP tools from Claude Code, follow [Connect an MCP client to a test hub](../how-to/connect-an-mcp-client.md).

## Run the perf tests

On an idle machine, run the perf tests on their own:

```sh
ctest --test-dir build --output-on-failure -L perf
```

The run ends with `100% tests passed, 0 tests failed out of 5`. A failure on a busy machine is not a bug. Run it again when the machine is idle.

## Build the plug-ins on macOS

SP Track and SP Master build on macOS only. Configure a second build directory, `build/plugins`, inside `build/`, which git ignores. `-DSP_INSTALL_PLUGINS=OFF` keeps the bundles in the build directory instead of copying them into `~/Library/Audio/Plug-Ins`:

```sh
cmake -S . -B build/plugins -DCMAKE_BUILD_TYPE=Release -DSP_INSTALL_PLUGINS=OFF
cmake --build build/plugins --parallel 4
```

The first configure downloads JUCE and clap-juce-extensions. The build takes several minutes. Then run the plug-in tests and the real-time bench:

```sh
ctest --test-dir build/plugins --output-on-failure -R '^(juce|bench)[.]'
```

It runs `juce.track`, `bench.SPTrack`, `bench.SPMaster`, and `bench.catches_alloc`, and ends with `100% tests passed, 0 tests failed out of 4`. The bundles are in `build/plugins/juce/SPTrack_artefacts/Release/` and `build/plugins/juce/SPMaster_artefacts/Release/`, one folder per format: `AU`, `CLAP`, and `VST3`.

To load the plug-ins in REAPER, install them and run a scenario. See [Run a verification scenario in REAPER](../how-to/run-a-reaper-scenario.md).

## Windows

Windows is not supported yet, and nothing here was run on it. The CI workflow has a `core-windows` job that builds `sp-core` and runs only the `static` tests. It runs only when a maintainer starts it by hand, and `ci/local.sh` cannot run it. It last ran on 2026-11-24 and passed, before most of today's code landed. The full Windows build, with `sp-net` and the plug-ins, is planned in [issue #51](https://github.com/nate-raubenheimer/sonic-portal/issues/51). If you try a Windows build, report what you find there.

## Next steps

- [Run CI on your Mac](../how-to/run-local-ci.md) before you open a pull request.
- Read [How Sonic Portal fits together](../explanation/how-it-fits-together.md).
- Read [CONTRIBUTING.md](../../CONTRIBUTING.md) for the pull request flow.
