# Contributing

Thank you for helping. This page covers the licence of your contribution, how to set up, and how a pull request gets from your branch to `main`. Everyone who takes part follows the [code of conduct](CODE_OF_CONDUCT.md). To report a vulnerability, follow [SECURITY.md](SECURITY.md) and do not open a public issue.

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

```sh
git commit -s
```

The line uses the name and email in your git config. To sign off the last commit after the fact, run `git commit --amend -s --no-edit`. To sign off every commit on your branch, run `git rebase --signoff main`, then force-push your branch.

## Set up

You need CMake 3.25 or later, a C++20 compiler, bash, Node (for `npx`, which runs ajv), and Python 3. The golden tests also need Python 3.12 and ffmpeg, and skip without them. The plug-ins build on macOS only.

Follow [Build and test Sonic Portal](docs/tutorials/build-and-test.md) for the exact commands on macOS and Linux and what each one prints. The [docs index](docs/README.md) lists every guide.

## Find something to work on

Open issues are the work list. The [M1 plan](docs/plan/m1.md) gives the order the remaining parts land in and which files each part owns. Before you start a large change, comment on its issue or open one, so two people do not build the same thing.

## Make a change

1. Fork the repository and create a branch from `main`.
2. Keep one change per pull request. A pull request that also refactors nearby code is harder to review and to revert.
3. Match the style of the files you edit. The build compiles this repository's code with `-Wall -Wextra -Werror`, or `/W4 /WX` on MSVC.
4. Add or update tests for the behaviour you change. See [Add a test](docs/how-to/add-a-test.md).
5. Update the docs that describe what you changed. Do not edit [`docs/architecture/README.md`](docs/architecture/README.md) in a feature pull request. If your change departs from the design, describe the departure under `## Tradeoffs` in the pull request body.

To add a module, add a directory. The CMake files glob `core/src/<module>/`, `core/tests/<module>/`, `core/bench/<module>/`, and `core/tools/<tool>/`, so you do not edit them. See [the repository layout](docs/reference/repo-layout.md#how-the-build-finds-code).

## Title the pull request

Use `type(scope): subject`, in the imperative and in lower case:

- `type` is one of `feat`, `fix`, `docs`, `test`, `refactor`, `perf`, `build`, `ci`, or `chore`.
- `scope` is the module or area you changed, such as `hub`, `track`, `loop`, `net`, `mcp`, `schemas`, `verify`, or `ci`.

For example, `fix(net): skip a port held on all addresses on macOS`. Commit messages follow the same form.

## Write the pull request body

The [pull request template](.github/PULL_REQUEST_TEMPLATE.md) has the sections: `Why`, `What changed`, and `Verification`. Add `Scope`, `Tradeoffs`, or `Blast Radius` when they apply. Put long logs and tables in a comment or a linked file, not in the body.

Some changes need the maintainer's review before merge, because a person or an agent sees them: plug-in windows, DAW-visible parameters, plug-in identity, and MCP tool lists, descriptions, replies, and prompts. SP Track's parameter IDs are permanent once a project saves them. See [SP Track parameters](docs/reference/sp-track-parameters.md).

## How a pull request is verified

GitHub Actions runs the [CI workflow](.github/workflows/ci.yml) on every pull request: `core-macos`, `core-linux`, `core-windows`, `plugins-macos`, and `rtsan-macos`. If this is your first pull request here, the workflow waits until a maintainer approves the run. The `perf` tests and the REAPER scenarios do not run in Actions, because shared runners are too noisy for time budgets and have no DAW.

Before you open the pull request, run the checks yourself and paste the result into the `Verification` section:

- On macOS, run `ci/local.sh` and paste the table it prints. See [Run CI on your Mac](docs/how-to/run-local-ci.md).
- On Linux, run the build and `ctest --test-dir build --output-on-failure -LE perf`, and paste the summary line, which ends `100% tests passed, 0 tests failed out of N`.
- If you changed the audio thread, also run `ci/local.sh --jobs plugins-macos,rtsan-macos` on macOS. If you changed a plug-in's behaviour in a DAW, run the matching REAPER scenario and paste its pass table. See [Run a verification scenario in REAPER](docs/how-to/run-a-reaper-scenario.md).
- If you changed a time or CPU budget, or code a `perf` test covers, run `ci/local.sh --perf` on an idle machine and paste the rows.

A maintainer merges when every CI check is green. For a change to timing, the audio thread, or DAW behaviour, the maintainer may also run `ci/local.sh --perf` or a REAPER scenario on the pull request's head, and `ci/local.sh --post` records those results as `local/<job>` commit statuses.

Actions builds and tests only `sp-core` on Windows. The full Windows build is tracked in [issue #51](https://github.com/nate-raubenheimer/sonic-portal/issues/51).
