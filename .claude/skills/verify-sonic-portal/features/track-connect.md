# SP Track connects to its hub

A user adds SP Track to tracks while a project's hub is running, and each instance finds the hub by itself, registers, and keeps the hub told of its name and settings. When the hub goes away and comes back, the tracks reconnect without the user doing anything. When a track is refused, it says why in its log and keeps passing audio.

## Sub-features

- `connect-register` finds the hub through the discovery directory, sends a schema-valid `hello` with the install token, and sends a schema-valid `track_state` after `welcome`.
- `connect-rename` sends a new `track_state` within 1 s of a rename reaching the plug-in.
- `connect-reconnect` is welcomed again within 2.5 s after the hub is killed and restarted, and the new `hello` resumes the session it was bound to.
- `connect-refused` logs `bad_token` when the hub's token differs, sends no second `hello` while discovery is unchanged, and the render still nulls.
- `connect-cpu` keeps the net thread at or below 0.1% of one core per track while idle with heartbeats, from the plug-in's own `net_cpu` lines.

## How to get to it (user POV)

- Insert SP Track on a track in a project whose SP Master (for now, `verify/wirehub.py` or `sp-hubd`) is running. There is no button: the track connects as soon as it loads.

## Driving it with verify/reaper/run.sh

Preconditions:

- `verify/reaper/run.sh --doctor` reports every row ok, with install times from your own build. Build `SPTrack_CLAP` too: `SPTrack_All` leaves the CLAP bundle out.
- No other hub publishes a record in `~/Library/Caches/SonicPortal/hubs/`. With two, the tracks see two projects and wait for the user to pick (`net_link` phase `pick_hub`).
- `npx` is on PATH, for the schema checks (ajv, as `schemas/validate.sh` uses).

- **Register, rename, reconnect.** Run `verify/reaper/run.sh track_connect token=right`. Per format, `4 valid hellos`, `every track_state is schema-valid`, `rename reached track_state within 1000 ms`, `all 4 tracks welcomed again within 2500 ms of the restart` and `net thread idle with heartbeats at most 0.1% of one core per track` PASS. `wirehub-1.jsonl` and `wirehub-2.jsonl` in each variant hold every message, in and out.
- **Refused.** Run `verify/reaper/run.sh track_connect token=wrong`. Per format, `wirehub refused 4 tracks with bad_token, and none said hello twice`, `every track logged bad_token` and `render nulls against source` PASS.
- **Both.** `verify/reaper/run.sh track_connect` runs all six variants in about 2 minutes.
- **Read a track's side.** `grep net_ verify/runs/track_connect/latest/<variant>/logs/*.jsonl` shows each instance's `net_link` phases (searching, connecting, registered, rejected with `code`), `token_error` and `net_cpu`.
- **Break it.** Copy a `token=wrong` variant directory, set `"token": "right"` in its `variant.json`, and run `verify/checks.py evaluate` on the copy. The register, rename, reconnect and CPU rows FAIL. The reverse copy fails the refused rows.

## Gotchas

- REAPER sends VST3 and AU plug-ins a rename only when an FX chain changes, so the scenario inserts a JSFX after the rename and times VST3 and AU from that insert. CLAP gets the rename at once.
- `wirehub.py` writes the user's discovery directory and reads the user's token file, as SP Track does. Another hub started with the default directory during a run makes the tracks wait for a pick instead of connecting.
- A track starts looking for a hub as soon as it loads, before the first handshake starts `wirehub.py`, so the first `net_link` line is `searching` with "No project is open."
- `net_cpu` is logged every 10 s from when the net thread starts. The scenario idles about 22 s after the reconnect so the last window is idle.
