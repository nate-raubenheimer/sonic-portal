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

To add a module, add a directory. The CMake files glob `core/src/<module>/`, `core/tests/<module>/`, `core/bench/<module>/` and `core/tools/<tool>/`, so you do not edit them. See [File ownership](docs/plan/m1.md#file-ownership).
