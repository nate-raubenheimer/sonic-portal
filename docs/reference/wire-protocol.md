# Track to hub wire protocol

Each SP Track opens one TCP connection to its hub on `127.0.0.1` and exchanges JSON lines with it. The schemas in [`schemas/wire/`](../../schemas/wire/) are the contract. The C++ types are in [`core/include/sp/wire.h`](../../core/include/sp/wire.h), and the codec is in [`core/src/codec/wire_codec.cpp`](../../core/src/codec/wire_codec.cpp). The reasons behind each rule are in [architecture section 4](../architecture/README.md#4-track-to-hub-wire-protocol).

## Framing

- UTF-8 JSON, one object per line, ended by `\n`. A line is at most 4 MiB.
- Every message has `v` (the protocol major, now 1), `id` (the sender's counter), and `t` (the message type). A reply carries `re`, the `id` it answers. A heartbeat never carries `re`.
- The hub listens on the first free port in 47900 to 47909. It serves the wire protocol and MCP over HTTP on the same port. The first byte decides the protocol. `{` starts the wire protocol, and an uppercase ASCII letter starts HTTP.

## Messages

| `t` | Direction | Schema | Purpose |
|---|---|---|---|
| `hello` | track to hub | [`hello.json`](../../schemas/wire/hello.json) | Opens the link: protocol range, install `token`, track `uid`, process ids, plug-in `format`, and `resume` state. |
| `track_state` | track to hub | [`track_state.json`](../../schemas/wire/track_state.json) | Name, role, user parameters, `user_rev`, the agent layer, `layer_rev`, latency, and suspended state. Sent after `welcome` and on every change. |
| `layer_ack` | track to hub | [`layer_ack.json`](../../schemas/wire/layer_ack.json) | Answers `layer_set` with `ok` and the resulting `layer_rev`. |
| `window_result` | track to hub | [`window_result.json`](../../schemas/wire/window_result.json) | Metrics for one measurement window, plus the masking cells as base64 float32. |
| `window_abort` | track to hub | [`window_abort.json`](../../schemas/wire/window_abort.json) | Ends a window early. `reason` is one of `transport_stopped`, `transport_jumped`, `host_suspended`, `overrun`, `sample_rate_changed`, `missed`. |
| `welcome` | hub to track | [`welcome.json`](../../schemas/wire/welcome.json) | Accepts the track: chosen protocol, hub identity, `track_id`, `bind_to_hub`, and the heartbeat interval. |
| `reject` | hub to track | [`reject.json`](../../schemas/wire/reject.json) | Refuses the track. `code` is one of `proto_unsupported`, `bad_token`, `session_mismatch`, `duplicate_track`, `hub_shutting_down`, `malformed`. |
| `layer_set` | hub to track | [`layer_set.json`](../../schemas/wire/layer_set.json) | Replaces the agent layer. `op` is one of `trial`, `commit`, `rollback`, `restore`. |
| `window_arm` | hub to track | [`window_arm.json`](../../schemas/wire/window_arm.json) | Starts a measurement window at `start_sample` on the host timeline. |
| `window_cancel` | hub to track | [`window_cancel.json`](../../schemas/wire/window_cancel.json) | Drops an armed window. |
| `agent_enable` | hub to track | [`agent_enable.json`](../../schemas/wire/agent_enable.json) | Switches the agent layer on or off for A/B listening. |
| `bye` | hub to track | [`bye.json`](../../schemas/wire/bye.json) | Closes the link in order, with a reason in `why`. |
| `ping`, `pong` | both | [`heartbeat.json`](../../schemas/wire/heartbeat.json) | Heartbeat. |

[`to_hub.json`](../../schemas/wire/to_hub.json) and [`to_track.json`](../../schemas/wire/to_track.json) are the unions of each direction's messages.

## Versioning

- `hello.proto` gives the range `{min, max}` the track speaks. The hub answers with the highest shared major in `welcome.proto`, or sends `reject` with `proto_unsupported`.
- A new optional field or a new message type does not bump the major.
- A reader ignores unknown fields. It ignores and logs an unknown `t`.

## Authentication and discovery

- `hello.token` must match the per-user install token, or the hub sends `reject` with `bad_token`.
- The token file is `~/Library/Caches/SonicPortal/token` on macOS and `$XDG_CONFIG_HOME/sonic-portal/token` on Linux (default `~/.config/sonic-portal/token`). It is created with mode 0600.
- Each hub writes a discovery record, `<dir>/hubs/<instance>.json`, described by [`schemas/discovery/hub_record.json`](../../schemas/discovery/hub_record.json). `<dir>` is `~/Library/Caches/SonicPortal` on macOS. A record never holds the token.

## Examples

[`schemas/examples/`](../../schemas/examples/) holds one valid example per message, named `wire.<type>.json`, and invalid ones in `schemas/examples/invalid/`. [`schemas/validate.sh`](../../schemas/validate.sh) checks them all. To talk to a hub by hand, see [`verify/faketrack.py`](../../verify/faketrack.py), which implements the track side.
