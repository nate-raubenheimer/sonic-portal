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

Status: planning. See [`docs/concept.md`](docs/concept.md) for the original concept, and GitHub Issues for the work.
