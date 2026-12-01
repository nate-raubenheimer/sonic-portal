# How Sonic Portal fits together

Sonic Portal lets your own AI agent balance a mix inside your DAW. The agent reads measurements and proposes small moves. The plug-ins apply each move as a trial, measure again, and keep it only if it did what the agent said it would. This page explains the parts and why they are split the way they are. The full design, with every rule and number, is in [the architecture document](../architecture/README.md).

## The four parts

**SP Track** goes on every track you want balanced. It owns the sound through a strip with level, pan, stereo width, and a 5-band EQ. It also measures its own audio in windows that the hub asks for, and it connects out to the hub over localhost TCP.

**SP Master** goes on the master bus. In the design it hosts the hub and measures the master bus. Today it passes audio through and does nothing else. Hosting the hub arrives with P34. Until then, `sp-hubd` runs the same hub code as its own process, for tests.

**The hub** is one single-threaded actor that owns the track registry, the loop state machine, and the MCP server. It serves the track protocol and MCP over HTTP on the same port, from 47900 to 47909. Running everything on one thread means the hub needs no locks around its state.

**The MCP client** is your own agent, such as Claude Code. Sonic Portal has no chat of its own. The agent calls tools, and every reply tells it what to do next in `next_action`, so the agent never has to guess the loop's state.

## Two layers per control

Each SP Track keeps two layers for every control.

- The **user layer** is the host parameters. You set them, the DAW saves and automates them, and DAW undo covers them. The IDs are listed in [SP Track parameters](../reference/sp-track-parameters.md).
- The **agent layer** is a set of offsets stored in the plug-in's own state. MCP can change only this layer.

What plays is the user layer plus the agent layer. This split is the core decision. Agent moves never touch host parameters, so they never fight your automation or fill your undo history. A committed agent layer is saved with the project, so the mix still sounds the same with no master loaded, and an offline render includes the agent's work. When you are happy, the design has a **Bake** action that folds the agent layer into your parameters. Only you can press it.

## The measure and trial loop

1. The agent calls `sp_status` and gets the mix, the limits, and `next_action: call_measure`.
2. The agent calls `sp_measure`. If the DAW is stopped, the reply asks the agent to tell you to set a loop and press play. The plug-ins never start the transport.
3. When the loop plays, the hub plans a window of whole loops and tells every track to start measuring on the same timeline sample. Each track reports loudness, peaks, stereo image, band levels, and masking cells. The hub merges them into a snapshot and works out where tracks mask each other.
4. The agent calls `sp_apply` with up to 4 moves, the snapshot it reasoned from, and what it expects to change. The tracks ramp to the trial layer. The hub measures a fresh window and compares it with the expectation.
5. An improved result commits. A regressed or untrustworthy result rolls back before the reply. A neutral result waits for the agent to decide with `sp_resolve`.

Steps 1 to 3 work today with `sp-hubd` and fake tracks. Masking alerts stay empty until a DAW passes the plug-in delay compensation check, which P33 runs for REAPER. Steps 4 and 5 arrive with P27, which adds `sp_apply` and `sp_resolve`. The loop is a pure function, `step(model, event)`, which returns the next model and a list of effects. That makes every rule testable with no DAW, and the trial path is already tested that way in `core/tests/loop/`.

## Guardrails

The agent cannot move a control far, and it cannot move it often.

- Every move passes `GuardrailEngine::admit`, which clamps it into `reach`. `reach` combines a step limit (such as 3 dB of level per move), a cumulative limit on the agent layer (6 dB of level in total), and the control's absolute range.
- `sp_status` shows the agent the same `reach`, so it can pick a delta that fits.
- Each track checks every layer it receives against the same limits. A track never trusts the hub for safety.
- A pass allows 4 moves before it pauses for you. A target already within 1.5 dB is refused, so the agent stops chasing a mix that is already balanced.
- The hub listens only on `127.0.0.1`, and every MCP request and track connection needs the per-user token. See [SECURITY.md](../../SECURITY.md).

The numbers are in [architecture section 7](../architecture/README.md#7-the-closed-loop).

## Measurement happens before the DAW fader

An insert plug-in hears its track before the DAW's fader. The design accepts that instead of hiding it. A constant fader scales the before and after measurements of a move by the same amount, so every comparison stays right. Only absolute comparisons across tracks, such as masking, depend on faders. The snapshot's `mix_check` compares the master with the sum of the tracks and warns when a fader, send, or bus effect makes them disagree.

## Where to go next

- [Architecture](../architecture/README.md): every rule, state, and number in the design.
- [MCP tools](../reference/mcp-tools.md) and [wire protocol](../reference/wire-protocol.md): the interfaces as they exist today.
- [M1 plan](../plan/m1.md): the order the remaining parts land in.
