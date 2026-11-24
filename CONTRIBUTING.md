# Contributing

## Licence of your contribution

The repository is licensed under AGPL-3.0-or-later ([`LICENSE`](LICENSE)). These directories are also offered under MIT:

- `core/` (`sp-core`)
- `net/` (`sp-net`)
- `bridge/` (the `sonic-portal-mcp` stdio bridge)
- `schemas/`

Each of these directories carries a `LICENSE-MIT` file once it exists.

A contribution to an MIT-offered directory is accepted under both AGPL-3.0-or-later and MIT. A contribution anywhere else is accepted under AGPL-3.0-or-later. If you do not want to grant MIT, contribute only outside those directories.

Code in an MIT-offered directory never includes a JUCE header or copies JUCE code. The `boundaries.no_juce` test enforces the include rule.

## Sign off every commit

The project uses the [Developer Certificate of Origin](https://developercertificate.org/) (DCO), not a CLA. Add a `Signed-off-by:` line to each commit to certify that you wrote the change or have the right to submit it under the licences above:

```
git commit -s
```

## Build and test

You need CMake 3.25 or later, a C++20 compiler, bash and Node (for `npx`, which runs ajv).

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

A test that fails when the code takes longer or uses more CPU than a budget gets the ctest label `perf`, as `net.perf` and `hub.perf` do. A busy machine fails these tests, so the CI jobs below run them only on request.

To add a module, add a directory. The CMake files glob `core/src/<module>/`, `core/tests/<module>/`, `core/bench/<module>/` and `core/tools/<tool>/`, so you do not edit them. See [File ownership](docs/plan/m1.md#file-ownership).

## Run CI on your Mac

GitHub Actions is off for this repository. `ci/local.sh` runs the CI jobs on your Mac and prints a pass or fail row per job:

```
ci/local.sh                    # core-macos and core-linux, and the plug-in jobs when the change touches them
ci/local.sh --jobs core-linux  # only the jobs you name
ci/local.sh --post             # also set a local/<job> commit status on HEAD
ci/local.sh --perf             # only the perf tests, natively and on Linux
```

- `core-linux` runs in an Ubuntu container on colima, so it needs `colima` and `docker`.
- `--post` needs a clean tree and a HEAD that you have pushed.
- The core jobs leave out the `perf` tests. Run `--perf` on an idle machine. Its statuses, `local/perf-macos` and `local/perf-linux`, end with the load average.
- Runs from several worktrees wait for each other where they share colima, the installed plug-ins or the CPU. A waiting run prints the pid, branch and worktree it waits for. It gives up after `SP_LOCAL_LOCK_TIMEOUT` seconds (default 3600).

The comment at the top of [`ci/local.sh`](ci/local.sh) lists the jobs.
