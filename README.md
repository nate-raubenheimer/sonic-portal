# Sonic Portal

Sonic Portal is an open-source research project. It is a cross-DAW audio plug-in suite (VST3, AU, and CLAP) that turns a mix into an MCP server, so your own AI agent can balance it.

- **SP Track** goes on each track. It owns the sound (level, pan, stereo width, and a 5-band EQ), measures its own audio, and applies the agent's moves within fixed limits.
- **SP Master** goes on the master bus. It will host the hub, which is the MCP server that your agent talks to. The hub also gathers the tracks' measurements and flags masking between tracks.

You bring the agent, such as Claude Code. Sonic Portal has no chat of its own. You set up a loop and press play when the agent asks. The plug-ins never drive the DAW transport.

## Status

M1 is in progress. **No agent can balance a mix in a DAW yet.** The closed loop needs two parts that are not merged: P27, which adds the `sp_apply` and `sp_resolve` tools, and P34, which makes SP Master host the hub.

What works today, with tests:

- The portable core, `sp-core`: the guardrails, the loop state machine, the trial verdict, the analyzer (loudness, true peak, stereo, bands, masking cells), masking detection, the strip DSP, and the wire and MCP codecs.
- The network layer, `sp-net`: the localhost listener, MCP over HTTP, discovery records, and the install token.
- The hub, with the `sp_status` and `sp_measure` tools. It runs as `sp-hubd`, a test process that you can feed with fake tracks and call from Claude Code.
- SP Track on macOS, in all three formats. Its host parameters drive the strip, it reads track info from the host, it connects to a hub, it applies and saves the agent layer, and it measures the windows the hub asks for.
- SP Master on macOS, in all three formats. Today it only passes audio through.
- The verification kit, which drives the real plug-ins in REAPER and in an out-of-process AU host.

Not built yet, in the order of the [M1 plan](docs/plan/m1.md#landing-order):

- `sp_apply` and `sp_resolve`, so the agent can make moves (P27).
- The plug-in delay compensation check that turns masking alerts on, first in REAPER (P33). Until then every snapshot has an empty masking list.
- SP Master hosting the hub (P34), and windows for both plug-ins (P35, P36).
- The stdio bridge `sonic-portal-mcp` for Claude Desktop and several projects (P37).
- The closed loop in REAPER with Claude Code (P38), and the Windows build (P39, [issue #51](https://github.com/nate-raubenheimer/sonic-portal/issues/51)).

M1 covers level, pan, width, EQ, and masking. Compression, creative effects, and hosting third-party plug-ins are out of scope.

## Quick start

You need CMake 3.25 or later, a C++20 compiler, Node, and Python 3. On macOS or Linux:

```sh
git clone https://github.com/nate-raubenheimer/sonic-portal.git
cd sonic-portal
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=OFF
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure -LE perf
```

The last command ends with `100% tests passed, 0 tests failed out of N`, where N grows as tests are added. The [tutorial](docs/tutorials/build-and-test.md) explains each step and adds the plug-in build on macOS. To call the MCP tools from Claude Code, follow [Connect an MCP client to a test hub](docs/how-to/connect-an-mcp-client.md).

## Documentation

- [Documentation index](docs/README.md): every guide, by type.
- [How Sonic Portal fits together](docs/explanation/how-it-fits-together.md): a short tour of the design.
- [M1 architecture](docs/architecture/README.md): the full design.
- [MCP tools](docs/reference/mcp-tools.md): what the agent can call today.

## Contributing

Read [CONTRIBUTING.md](CONTRIBUTING.md). Every commit needs a DCO sign-off (`git commit -s`). Report vulnerabilities as described in [SECURITY.md](SECURITY.md). Everyone who takes part follows the [code of conduct](CODE_OF_CONDUCT.md).

## Licence

AGPL-3.0-or-later ([`LICENSE`](LICENSE)). `core/`, `net/`, `schemas/`, and the future `bridge/` are also offered under MIT. See [CONTRIBUTING.md](CONTRIBUTING.md#licence-of-your-contribution).
