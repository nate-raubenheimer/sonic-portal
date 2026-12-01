# Sonic Portal documentation

Each page has one job. Tutorials teach by doing, how-to guides solve one task, reference pages list facts, and explanations give the reasons. Pick the section that matches what you need.

## Tutorials

- [Build and test Sonic Portal](tutorials/build-and-test.md): clone, build, and run the tests on macOS and Linux, and build the plug-ins on macOS.

## How-to guides

- [Run CI on your Mac](how-to/run-local-ci.md): run `ci/local.sh`, choose jobs, read the table, and post statuses.
- [Run a verification scenario in REAPER](how-to/run-a-reaper-scenario.md): drive the real plug-ins in REAPER and read the evidence.
- [Connect an MCP client to a test hub](how-to/connect-an-mcp-client.md): run `sp-hubd` with fake tracks and call it from Claude Code, curl, or MCP Inspector.
- [Add or change a wire or MCP schema](how-to/change-a-schema.md): edit a schema, add examples, validate, and update the codecs.
- [Add a test](how-to/add-a-test.md): add a Catch2 test, a live scenario, or test properties.

## Reference

- [MCP tools](reference/mcp-tools.md): the endpoint, and the inputs and outputs of `sp_status` and `sp_measure`.
- [SP Track parameters and plug-in identity](reference/sp-track-parameters.md): the permanent parameter IDs, ranges, and plug-in codes.
- [Repository layout and module boundaries](reference/repo-layout.md): directories, licences, boundary rules, CMake options, and ctest labels.
- [Track to hub wire protocol](reference/wire-protocol.md): framing, message types, versioning, and authentication.

## Explanation

- [How Sonic Portal fits together](explanation/how-it-fits-together.md): the parts, the two layers per control, the measure and trial loop, and the guardrails.
- [M1 architecture](architecture/README.md): the full design, with every state, rule, and number. This is the design of record.

## Project records

These pages record decisions and plans. They describe the project as it was when each was written.

- [M1 implementation plan](plan/m1.md): the pull requests that build M1, their order, and their verification rules.
- [Concept](concept.md): the original concept and feasibility notes.
- Spikes, the experiments behind the architecture:
  - [Spike 1: how track plugins reach the master plugin](spikes/01-ipc.md)
  - [Spike 2: an MCP server inside the master plugin](spikes/02-mcp-in-plugin.md)
  - [Spike 3: track info and transport per format](spikes/03-track-info-transport.md)
  - [Spike 5: telemetry DSP and the masking metric](spikes/05-telemetry-dsp.md)
  - [Host process models](spikes/host-process-models.md): desk research on hosts the spikes could not run
  - [Manual host tests](spikes/manual-host-tests.md): steps for the hosts the scripts cannot drive
  - [O1: Bitwig results](spikes/o1-bitwig-results.md)

## Elsewhere in the repository

- [CONTRIBUTING.md](../CONTRIBUTING.md): licence, sign-off, and the pull request flow.
- [SECURITY.md](../SECURITY.md): how to report a vulnerability, and the attack surface.
- [`tools/dsp-oracle/README.md`](../tools/dsp-oracle/README.md): the Python oracle for the analyzer.
- [`.claude/skills/verify-sonic-portal/`](../.claude/skills/verify-sonic-portal/SKILL.md): the agent skill for the verification kit.
