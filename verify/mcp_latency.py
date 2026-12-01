#!/usr/bin/env python3
"""P25's perf box: sp_status latency on sp-hubd with 32 fake tracks connected.

Sends --calls sequential sp_status calls, each on a new connection as the hub closes every HTTP
connection after its response, and times each from connect to the last byte of the reply. Then it sends
the same number of tools/list calls, whose reply is a fixed 3 kB, as a floor: what the transport and
this client cost without building a status. Fails if the sp_status p99 is above --limit-ms.

Evidence (latencies.json, the hub's log, checks.jsonl) goes to verify/runs/mcp_latency/<UTC time>/, or
under $SP_VERIFY_RUNS. Exits 1 on a failed check.

No DAW: the tracks are verify/faketrack.py processes. ctest runs it as mcp.perf
(tools/sp-hubd/CMakeLists.txt). By hand, from the repo root after a build:

  python3 verify/mcp_latency.py --hubd build/tools/sp-hubd/sp-hubd

usage: mcp_latency.py --hubd <path to sp-hubd> [--tracks 32] [--calls 200] [--limit-ms 20]
"""
from __future__ import annotations

import argparse
import http.client
import json
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "scenarios"))
from hub_registry import RUNS, Proc, faketrack  # noqa: E402
from mcp_status import start_hub, wait_tracks  # noqa: E402


def timed_calls(port: int, token: str, body: bytes, n: int) -> tuple[list[float], list[bytes]]:
    """Wall time in ms per call, and every reply body."""
    headers = {"Authorization": f"Bearer {token}", "Content-Type": "application/json"}
    times, replies = [], []
    for _ in range(n):
        t0 = time.perf_counter()
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        conn.request("POST", "/mcp", body=body, headers=headers)
        res = conn.getresponse()
        data = res.read()
        t1 = time.perf_counter()
        conn.close()
        if res.status != 200:
            raise RuntimeError(f"HTTP {res.status}")
        times.append((t1 - t0) * 1000.0)
        replies.append(data)
    return times, replies


def summary(times: list[float]) -> dict:
    s = sorted(times)
    pick = lambda q: s[min(len(s) - 1, int(q * len(s)))]   # nearest rank: p99 of 200 is the 199th fastest
    return {"n": len(s), "min": s[0], "p50": statistics.median(s), "p90": pick(0.90), "p99": pick(0.99),
            "max": s[-1], "mean": statistics.fmean(s), "stdev": statistics.stdev(s)}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--hubd", required=True)
    ap.add_argument("--tracks", type=int, default=32)
    ap.add_argument("--calls", type=int, default=200)
    ap.add_argument("--limit-ms", type=float, default=20.0)
    args = ap.parse_args()

    run_dir = os.path.join(RUNS, "mcp_latency", time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()))
    os.makedirs(run_dir)
    hub, port, token, _ = start_hub(args.hubd, run_dir, "mcp_latency")
    children: list[Proc] = []
    checks = []
    try:
        if port is None:
            checks.append(("sp-hubd listening", False, "no listening line within 10 s"))
        else:
            children.append(faketrack(run_dir, f"tracks{args.tracks}", port, token, "--count", str(args.tracks)))
            if not wait_tracks(port, token, args.tracks):
                checks.append((f"sp_status lists {args.tracks} tracks", False, "not within 10 s"))
            else:
                # The load average goes into the detail so a slow p99 on a busy machine reads as such.
                load_before = os.getloadavg()
                status_body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                                          "params": {"name": "sp_status", "arguments": {}}}).encode()
                status_ms, replies = timed_calls(port, token, status_body, args.calls)
                list_body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"}).encode()
                list_ms, list_replies = timed_calls(port, token, list_body, args.calls)
                load_after = os.getloadavg()

                counts = {len(json.loads(r)["result"]["structuredContent"]["tracks"]) for r in replies}
                status_sum, list_sum = summary(status_ms), summary(list_ms)
                result = {"tracks": args.tracks, "calls": args.calls, "sp_status_ms": status_sum, "tools_list_ms": list_sum,
                          "sp_status_reply_bytes": len(replies[0]), "tools_list_reply_bytes": len(list_replies[0]),
                          "loadavg_before": load_before, "loadavg_after": load_after, "cpus": os.cpu_count(),
                          "sp_status_samples_ms": status_ms, "tools_list_samples_ms": list_ms}
                with open(os.path.join(run_dir, "latencies.json"), "w") as f:
                    json.dump(result, f, indent=2)
                fmt = lambda s: (f"p50 {s['p50']:.2f} ms, p90 {s['p90']:.2f}, p99 {s['p99']:.2f}, max {s['max']:.2f}, "
                                 f"mean {s['mean']:.2f} +- {s['stdev']:.2f}")
                checks.append((f"every reply lists {args.tracks} tracks", counts == {args.tracks}, f"track counts seen {sorted(counts)}"))
                checks.append((f"sp_status p99 at most {args.limit_ms:g} ms with {args.tracks} tracks",
                               status_sum["p99"] <= args.limit_ms,
                               f"{args.calls} calls: {fmt(status_sum)}; reply {len(replies[0])} bytes. "
                               f"Floor, tools/list ({len(list_replies[0])} bytes): {fmt(list_sum)}. "
                               f"Load average {load_before[0]:.2f} before, {load_after[0]:.2f} after, {os.cpu_count()} CPUs"))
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
