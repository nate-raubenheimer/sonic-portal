# Connect an MCP client to a test hub

The master plug-in does not host the hub yet (P34). To call the MCP tools today, run the hub as its own process, `sp-hubd`, and feed it fake tracks. This is the setup that [`verify/scenarios/mcp_status.py`](../../verify/scenarios/mcp_status.py) and [`verify/scenarios/mcp_measure.py`](../../verify/scenarios/mcp_measure.py) use.

You need a core build in `build/` (see [the tutorial](../tutorials/build-and-test.md)) and Python 3. Run every command from the repository root. The guide works on macOS and Linux. Claude Desktop is not covered: it needs the stdio bridge `sonic-portal-mcp`, which arrives with P37.

## Start the hub

1. Make a directory for the test hub's files, and write a token into it. `sp-hubd` and the fake tracks read the token from this file.

   ```sh
   mkdir -p build/demo
   python3 -c "import secrets; print(secrets.token_hex(32))" > build/demo/token
   chmod 600 build/demo/token
   ```

2. Start `sp-hubd` with a fake transport that plays a 4-bar loop at 120 bpm:

   ```sh
   build/tools/sp-hubd/sp-hubd --dir build/demo/discovery --token build/demo/token --transport playing
   ```

   The first line it prints names the port:

   ```
   {"ev":"listening","host":"sp-hubd","instance":"73124-hubd","loop_bars":4,"masking_verified":false,"port":47900,...}
   ```

   The hub binds the first free port from 47900 to 47909. If the port is not 47900, use that port in every command below. Without `--dir` and `--token`, `sp-hubd` uses your real discovery directory and token file.

3. In a second terminal, start two fake tracks. Each one answers a measurement window with the example result in `schemas/examples/`:

   ```sh
   python3 verify/faketrack.py --port 47900 --token-file build/demo/token --count 2 --name Track --replay schemas/examples/wire.window_result.json
   ```

   It prints one `welcome` line per track, such as `{"ev": "welcome", "i": 0, "track_id": "trk_cb5e7c", "bind_to_hub": true, ...}`.

4. In a third terminal, start a fake master bus. A window completes only when a track with role `master` reports.

   ```sh
   python3 verify/faketrack.py --port 47900 --token-file build/demo/token --name Master --role master --replay schemas/examples/wire.window_result.json
   ```

## Check the endpoint with curl

List the tools:

```sh
curl -s http://127.0.0.1:47900/mcp -H "Authorization: Bearer $(cat build/demo/token)" -H "Content-Type: application/json" -d '{"jsonrpc":"2.0","id":1,"method":"tools/list"}'
```

The reply lists `sp_status` and `sp_measure`. Without the `Authorization` header, the hub answers HTTP 401.

## Connect Claude Code for one session

This route reads a config file from the run directory and leaves your Claude Code configuration alone.

1. Write the config from the template [`verify/mcp/config.json.tmpl`](../../verify/mcp/config.json.tmpl):

   ```sh
   sed -e "s|\${url}|http://127.0.0.1:47900/mcp|" -e "s|\${token}|$(cat build/demo/token)|" verify/mcp/config.json.tmpl > build/demo/mcp.json
   ```

2. Run Claude Code with only that server:

   ```sh
   claude -p --strict-mcp-config --mcp-config build/demo/mcp.json --allowedTools mcp__sp__sp_status,mcp__sp__sp_measure -- "Call sp_measure until it returns a snapshot. Then list each track's name and LUFS, and the snapshot id."
   ```

   The measurement takes about 10 seconds, and the whole run about 30. Claude reports `snap_001` and the same LUFS for every track, -16.2 with the example result. Every fake replays the same file, so the numbers match by design. Claude also reports that masking is off, because `sp-hubd` is not a verified host.

## Register the hub with Claude Code

To keep the server across sessions, add it to your local Claude Code config for this directory. Put the name and URL before `--header`, because `--header` takes every argument after it.

```sh
claude mcp add --transport http sonic-portal http://127.0.0.1:47900/mcp --header "Authorization: Bearer $(cat build/demo/token)"
claude mcp list
```

`claude mcp list` shows `sonic-portal: http://127.0.0.1:47900/mcp (HTTP) - ✔ Connected` while the hub runs. The tools are then `mcp__sonic-portal__sp_status` and `mcp__sonic-portal__sp_measure`. To remove the server:

```sh
claude mcp remove sonic-portal
```

## Use MCP Inspector instead

The Inspector CLI needs Node:

```sh
npx -y @modelcontextprotocol/inspector@2.14.0 --cli http://127.0.0.1:47900/mcp --transport http --method tools/list --header "Authorization: Bearer $(cat build/demo/token)"
```

It prints the tool list as JSON.

## Try other hub states

Stop `sp-hubd` with Ctrl-C. It withdraws its discovery record. The fake tracks exit when their connection closes. Then restart it with other flags:

- Without `--transport playing`, the transport is stopped. `sp_measure` returns `waiting_for_playback`, `ask_user_to_play_loop`, and a `user_prompt`.
- `--tempo <bpm>` and `--loop-bars <bars>` change the loop.
- `--masking on` keeps masking alerts whatever the host.

The full flag list is at the top of [`tools/sp-hubd/main.cpp`](../../tools/sp-hubd/main.cpp). The tool fields are in the [MCP tools reference](../reference/mcp-tools.md).
