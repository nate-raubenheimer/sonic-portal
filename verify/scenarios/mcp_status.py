#!/usr/bin/env python3
"""P25's live box: an MCP client reads sp-hubd's mix with sp_status. No DAW, so this is not a REAPER scenario.

Starts sp-hubd with a fresh token file and 4 fake tracks (Kick, Snare, Bass, Vocal), each with its fader
close enough to the +12 dB ceiling that its level reach differs from the others', then checks the
endpoint over HTTP: 401 without the token, 403 for a foreign Origin, 405 for GET, 404 off /mcp,
server/discover answered, initialize echoing each version, 202 for a notification, tools/list holding
sp_status and sp_measure (P26), and sp_status listing the 4 tracks.

With --clients it also runs two real clients against the same hub, each with a config file in the run
directory, so no user MCP config is read or changed:
  - Claude Code: claude -p --strict-mcp-config --mcp-config <generated> --allowedTools mcp__sp__sp_status.
    Pass: its reply names the 4 tracks and the level reach of the track sp_status lists first, which no
    other track shares, the hub log shows server/discover answered, not -32601, and sp_status was called
    exactly once.
  - MCP Inspector CLI --method tools/list. Pass: sp_status and sp_measure, in that order.
Both need the network and Claude Code needs a login, so ctest runs the scenario without --clients.

Evidence goes to verify/runs/mcp_status/<UTC time>/, or under $SP_VERIFY_RUNS. Exits 1 on any failed check.

Host: none. The tracks are verify/faketrack.py processes. ctest runs it as mcp.live
(tools/sp-hubd/CMakeLists.txt). By hand, from the repo root:

  python3 verify/scenarios/mcp_status.py --hubd build/tools/sp-hubd/sp-hubd [--clients]

The client config comes from verify/mcp/config.json.tmpl. It is plain JSON, so it carries no comment.

usage: mcp_status.py --hubd <path to sp-hubd> [--clients]
"""
from __future__ import annotations

import argparse
import http.client
import json
import os
import re
import secrets
import string
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hub_registry import RUNS, VERIFY, Proc, faketrack  # noqa: E402

# Level reach hi is 12 dB minus the fader, so each track's is its own: 2.5, 2, 1.5 and 1 dB.
TRACKS = {"Kick": 9.5, "Snare": 10.0, "Bass": 10.5, "Vocal": 11.0}
NAMES = list(TRACKS)
VERSIONS = ["2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26"]
INSPECTOR = "@modelcontextprotocol/inspector@2.14.0"
PROMPT = "Call sp_status once. Reply with the track names and the level reach of the first track."
TOOLS = ["sp_status", "sp_measure"]   # every tool the hub serves, in tools/list order


def post(port: int, body: str, headers: dict[str, str] | None = None, method: str = "POST",
         path: str = "/mcp", timeout: float = 10) -> tuple[int, dict[str, str], bytes]:
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    conn.request(method, path, body=body.encode(), headers={"Content-Type": "application/json", **(headers or {})})
    res = conn.getresponse()
    data = res.read()
    conn.close()
    return res.status, {k.lower(): v for k, v in res.getheaders()}, data


def rpc(port: int, token: str, method: str, params: dict | None = None, timeout: float = 10) -> dict:
    msg = {"jsonrpc": "2.0", "id": 1, "method": method, "params": params or {}}
    status, _, data = post(port, json.dumps(msg), {"Authorization": f"Bearer {token}"}, timeout=timeout)
    if status != 200:
        raise RuntimeError(f"{method} answered HTTP {status}")
    return json.loads(data)


def sp_status(port: int, token: str) -> dict:
    return rpc(port, token, "tools/call", {"name": "sp_status", "arguments": {}})["result"]["structuredContent"]


def start_hub(hubd: str, run_dir: str, label: str) -> tuple[Proc, int | None, str, str]:
    """sp-hubd with a fresh token file in run_dir. Returns the process, its port, the token and the token file."""
    token = secrets.token_hex(32)
    token_file = os.path.join(run_dir, "token")
    with open(os.open(token_file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
        f.write(token + "\n")
    hub = Proc("hubd", [hubd, "--dir", os.path.join(run_dir, "discovery"), "--token", token_file, "--label", label], run_dir)
    up = hub.wait_for(lambda l: l.get("ev") == "listening", 10)
    return hub, (up[1]["port"] if up else None), token, token_file


def wait_tracks(port: int, token: str, n: int, timeout: float = 10) -> dict | None:
    """The first sp_status that lists n tracks."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status = sp_status(port, token)
        if len(status["tracks"]) == n:
            return status
        time.sleep(0.1)
    return None


def http_checks(port: int, token: str, hub: Proc) -> list[tuple[str, bool, str]]:
    checks = []
    auth = {"Authorization": f"Bearer {token}"}
    ping = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "ping"})

    status, headers, _ = post(port, ping)
    checks.append(("401 without the token", status == 401 and headers.get("www-authenticate") == "Bearer",
                   f"HTTP {status}, WWW-Authenticate {headers.get('www-authenticate')}"))
    status, _, _ = post(port, ping, {"Authorization": f"Bearer {secrets.token_hex(32)}"})
    checks.append(("401 with a wrong token", status == 401, f"HTTP {status}"))
    status, _, _ = post(port, ping, {**auth, "Origin": "http://evil.example"})
    checks.append(("403 for a foreign Origin", status == 403, f"HTTP {status}"))
    status, headers, _ = post(port, "", auth, method="GET")
    checks.append(("405 for GET", status == 405 and headers.get("allow") == "POST", f"HTTP {status}, Allow {headers.get('allow')}"))
    status, _, _ = post(port, ping, auth, path="/other")
    checks.append(("404 off /mcp", status == 404, f"HTTP {status}"))

    discover = rpc(port, token, "server/discover")
    answered = hub.wait_for(lambda l: l.get("ev") == "mcp" and l.get("method") == "server/discover", 2)
    checks.append(("server/discover answered, not -32601",
                   discover.get("result", {}).get("supportedVersions") == VERSIONS and answered is not None
                   and "error" not in answered[1],
                   f"result {discover.get('result')}, hub logged {answered[1] if answered else 'nothing'}"))
    echoed = {v: rpc(port, token, "initialize", {"protocolVersion": v})["result"]["protocolVersion"] for v in VERSIONS}
    other = rpc(port, token, "initialize", {"protocolVersion": "2024-11-05"})["result"]["protocolVersion"]
    checks.append(("initialize echoes each supported version", all(echoed[v] == v for v in VERSIONS) and other == "2025-11-25",
                   f"echoed {echoed}, 2024-11-05 got {other}"))
    status, _, body = post(port, json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}), auth)
    checks.append(("202 for a notification", status == 202 and body == b"", f"HTTP {status}, {len(body)} body bytes"))
    tools = rpc(port, token, "tools/list")["result"]["tools"]
    checks.append(("tools/list holds sp_status and sp_measure", [t["name"] for t in tools] == TOOLS, f"{[t['name'] for t in tools]}"))
    return checks


def claude_check(port: int, token: str, run_dir: str, hub: Proc, expected: dict) -> tuple[str, bool, str]:
    with open(os.path.join(VERIFY, "mcp", "config.json.tmpl")) as f:
        config = string.Template(f.read()).substitute(url=f"http://127.0.0.1:{port}/mcp", token=token)
    config_file = os.path.join(run_dir, "mcp.json")
    with open(config_file, "w") as f:
        f.write(config)
    since = len(hub.lines)
    argv = ["claude", "-p", "--strict-mcp-config", "--mcp-config", config_file, "--allowedTools", "mcp__sp__sp_status", "--", PROMPT]
    out = subprocess.run(argv, capture_output=True, text=True, timeout=300, cwd=run_dir)
    with open(os.path.join(run_dir, "claude.txt"), "w") as f:
        f.write(f"$ {' '.join(argv)}\n\n{out.stdout}\n--- stderr ---\n{out.stderr}")
    # A model may write a negative number with U+2212 MINUS SIGN, which the number regex would miss.
    reply = out.stdout.replace("−", "-")
    numbers = {float(n) for n in re.findall(r"(?<![\w.])[-+]?\d+(?:\.\d+)?", reply)}
    lo, hi = expected["tracks"][0]["reach"]["level_db"]["lo"], expected["tracks"][0]["reach"]["level_db"]["hi"]
    names = [t["name"] for t in expected["tracks"]]
    calls = [l for _, l in hub.lines[since:] if l.get("ev") == "mcp"]
    discover = [l for l in calls if l.get("method") == "server/discover"]
    called = [l for l in calls if l.get("tool") == "sp_status"]
    ok = (out.returncode == 0 and all(n in reply for n in names) and lo in numbers and hi in numbers
          and discover and all("error" not in l for l in discover) and len(called) == 1)
    return ("Claude Code reports the 4 tracks and the first track's level reach", bool(ok),
            f"exit {out.returncode}, reply {reply.strip()!r}, expected names {names} and level reach "
            f"[{lo:g}, {hi:g}], hub logged {[(l.get('method'), l.get('tool'), l.get('error')) for l in calls]}")


def inspector_check(port: int, token: str, run_dir: str) -> tuple[str, bool, str]:
    argv = ["npx", "-y", INSPECTOR, "--cli", f"http://127.0.0.1:{port}/mcp", "--transport", "http",
            "--method", "tools/list", "--header", f"Authorization: Bearer {token}"]
    env = {**os.environ, "MCP_CATALOG_PATH": os.path.join(run_dir, "inspector-catalog.json")}   # never the user's catalog
    out = subprocess.run(argv, capture_output=True, text=True, timeout=300, cwd=run_dir, env=env)
    with open(os.path.join(run_dir, "inspector.txt"), "w") as f:
        f.write(f"$ {' '.join(argv)}\n\n{out.stdout}\n--- stderr ---\n{out.stderr}")
    try:
        tools = [t["name"] for t in json.loads(out.stdout)["tools"]]
    except (json.JSONDecodeError, KeyError, TypeError):
        tools = None
    return ("MCP Inspector CLI tools/list shows sp_status and sp_measure", out.returncode == 0 and tools == TOOLS,
            f"exit {out.returncode}, tools {tools}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--hubd", required=True)
    ap.add_argument("--clients", action="store_true", help="also run Claude Code and MCP Inspector CLI")
    args = ap.parse_args()

    run_dir = os.path.join(RUNS, "mcp_status", time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()))
    os.makedirs(run_dir)
    hub, port, token, _ = start_hub(args.hubd, run_dir, "mcp_status")
    children: list[Proc] = []
    checks = []
    try:
        if port is None:
            checks.append(("sp-hubd listening", False, "no listening line within 10 s"))
        else:
            children += [faketrack(run_dir, name.lower(), port, token, "--name", name, "--level-db", str(level))
                         for name, level in TRACKS.items()]
            status = wait_tracks(port, token, len(NAMES))
            names = [t["name"] for t in status["tracks"]] if status else []
            his = [t["reach"]["level_db"]["hi"] for t in status["tracks"]] if status else []
            checks.append(("sp_status lists the 4 fake tracks, each with its own level reach",
                           sorted(names) == sorted(f"{n} 1" for n in NAMES) and len(set(his)) == len(NAMES),
                           f"{names}, level reach hi {his}"))
            if status:
                with open(os.path.join(run_dir, "sp_status.json"), "w") as f:
                    json.dump(status, f, indent=2)
                checks += http_checks(port, token, hub)
                if args.clients:
                    checks.append(claude_check(port, token, run_dir, hub, status))
                    checks.append(inspector_check(port, token, run_dir))
    finally:
        for c in children:
            c.stop()
        hub.stop()

    with open(os.path.join(run_dir, "checks.jsonl"), "w") as f:
        for name, ok, detail in checks:
            f.write(json.dumps({"check": name, "ok": ok, "detail": detail}) + "\n")
    for name, ok, detail in checks:
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}")
    print(f"evidence: {run_dir}")
    return 0 if checks and all(ok for _, ok, _ in checks) else 1


if __name__ == "__main__":
    sys.exit(main())
