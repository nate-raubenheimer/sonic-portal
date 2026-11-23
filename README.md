# Sonic Portal

A cross-DAW audio plugin suite (VST3 / AU / CLAP) that turns a mix into an MCP server for an AI mixing agent.

- **Master plugin** sits on the master bus, runs the MCP server, gathers mix-wide telemetry, and sends commands to track plugins.
- **Track and group plugins** register with the master, analyse their own audio, and apply clamped EQ, level, pan, and dynamics moves.

Status: planning. See [`docs/concept.md`](docs/concept.md) for the concept, and GitHub Issues for the work.
