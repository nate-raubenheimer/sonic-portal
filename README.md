# Sonic Portal

An open-source research project: a cross-DAW audio plugin suite (VST3 / AU / CLAP) that turns a mix into an MCP server, so the user's own AI agent can balance it.

- **Master plugin** sits on the master bus, runs the MCP server, gathers mix-wide telemetry, flags masking between tracks, and sends commands to track plugins.
- **Track and group plugins** register with the master, analyse their own audio, and apply clamped moves.

## Scope (M1)

- Level, pan, stereo width (dual pan or M/S), and a 4–5 band parametric EQ per track.
- Masking and overlap detection across tracks.
- The user's own MCP client (Claude Desktop, Claude Code, etc.) connects to the master plugin. No built-in chat.
- The user sets up a loop and presses play when the agent asks. The plugins never drive the DAW transport.

Out of scope: compression (maybe later), creative tools (reverb, saturation, automation), and 3rd-party plugin hosting (M2). Matching a mix to a reference track is a later goal.

Status: M1 in progress. The design is in [`docs/architecture/README.md`](docs/architecture/README.md) and the work plan in [`docs/plan/m1.md`](docs/plan/m1.md). See [`docs/concept.md`](docs/concept.md) for the original concept, and GitHub Issues for the work.

## Layout

- `core/` is `sp-core`, the portable C++20 core. Its types are in `core/include/sp/`. It includes no JUCE and no OS header.
- `schemas/` holds the JSON Schemas for the MCP tools, the track-to-hub wire protocol and discovery, with examples that `schemas/validate.sh` checks.
- `ci/` holds the checks that CI runs through ctest.
- `prototypes/` holds the spike code. It is not part of the build.

## Build and test

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

[`CONTRIBUTING.md`](CONTRIBUTING.md) lists the requirements.

## Licence

AGPL-3.0-or-later ([`LICENSE`](LICENSE)). `core/`, `schemas/`, and later `net/` and the stdio bridge, are also offered under MIT. See [`CONTRIBUTING.md`](CONTRIBUTING.md).
