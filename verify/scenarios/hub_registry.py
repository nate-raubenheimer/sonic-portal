#!/usr/bin/env python3
"""P24's live and perf boxes: sp-hubd with fake tracks. No DAW, so this is not a REAPER scenario.

Live (default): starts sp-hubd, then 4 fake tracks in 4 processes at once (the shape of Bitwig's
reconnect burst), a client with a wrong token, and a fifth process reusing track 1's uid. Then it
stops one track with SIGSTOP. Pass: 4 welcomes, 1 bad_token, 1 duplicate_track, and track_lost
logged 5 to 6 s after the SIGSTOP. The window is HubConfig::link_timeout (5 s of unanswered pings)
plus up to one HubConfig::heartbeat (1 s) before the first unanswered ping goes out.

Perf (--perf): sp-hubd with 32 fake tracks, idle until the hub's first per-minute hub_cpu line.
Fails if the hub thread used more than 0.5% of one core. The minute includes the 32 registrations.
The 75 s wait for that line is sp-hubd's default 60 s --cpu-log-s plus slack.

Evidence (the hub's log, each fake track's output, checks.jsonl) goes to
verify/runs/hub_registry/<UTC time>/, or under $SP_VERIFY_RUNS. Exits 1 on any failed check.

Host: none. The tracks are verify/faketrack.py processes. ctest runs it as hub.live and hub.perf
(tools/sp-hubd/CMakeLists.txt). Both bind the real ports 47900..47909. By hand, from the repo root:

  python3 verify/scenarios/hub_registry.py --hubd build/tools/sp-hubd/sp-hubd [--perf]

mcp_status.py, mcp_measure.py and verify/mcp_latency.py import Proc, faketrack and RUNS from here.

usage: hub_registry.py --hubd <path to sp-hubd> [--perf]
"""
from __future__ import annotations

import argparse
import json
import os
import queue
import secrets
import signal
import subprocess
import sys
import threading
import time
import uuid

VERIFY = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUNS = os.environ.get("SP_VERIFY_RUNS", os.path.join(VERIFY, "runs"))
FAKETRACK = os.path.join(VERIFY, "faketrack.py")
HUB_CPU_LIMIT_PCT = 0.5


class Proc:
    """A child process whose stdout lines are logged to a file and queued with their arrival time."""

    def __init__(self, name: str, argv: list[str], run_dir: str):
        self.name = name
        self.lines: list[tuple[float, dict]] = []
        self.q: queue.Queue[tuple[float, dict]] = queue.Queue()
        self.log = open(os.path.join(run_dir, name + ".log"), "w")
        self.p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=self.log, text=True)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self) -> None:
        for raw in self.p.stdout:
            self.log.write(raw)
            self.log.flush()
            try:
                item = (time.monotonic(), json.loads(raw))
            except json.JSONDecodeError:
                continue
            self.lines.append(item)
            self.q.put(item)

    def wait_for(self, pred, timeout: float) -> tuple[float, dict] | None:
        """The first line, already seen or still to come, that satisfies pred."""
        for item in list(self.lines):
            if pred(item[1]):
                return item
        deadline = time.monotonic() + timeout
        while (left := deadline - time.monotonic()) > 0:
            try:
                item = self.q.get(timeout=left)
            except queue.Empty:
                break
            if pred(item[1]):
                return item
        return None

    def count(self, pred) -> int:
        return sum(1 for _, line in self.lines if pred(line))

    def stop(self, sig=signal.SIGTERM) -> None:
        if self.p.poll() is None:
            self.p.send_signal(sig)
        try:
            self.p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()


def sent(t: str, code: str | None = None):
    return lambda l: l.get("ev") == "sent" and l["msg"]["t"] == t and (code is None or l["msg"].get("code") == code)


def faketrack(run_dir: str, name: str, port: int, token: str, *extra: str) -> Proc:
    return Proc(name, [sys.executable, FAKETRACK, "--port", str(port), "--token", token, *extra], run_dir)


def live(hub: Proc, port: int, token: str, run_dir: str, children: list[Proc]) -> list[tuple[str, bool, str]]:
    checks = []
    uids = [str(uuid.uuid4()) for _ in range(4)]
    tracks = [faketrack(run_dir, f"track{i + 1}", port, token, "--uid", uids[i], "--name", f"Track {i + 1}")
              for i in range(4)]
    wrong = faketrack(run_dir, "wrong_token", port, secrets.token_hex(32))
    children += tracks + [wrong]

    hub.wait_for(lambda l: l.get("ev") == "sent" and l["msg"]["t"] == "welcome" and l["tracks"] == 4, 10)
    hub.wait_for(sent("reject", "bad_token"), 10)
    welcomes = hub.count(sent("welcome"))
    checks.append(("4 welcomes", welcomes == 4, f"{welcomes} welcomes, registry at "
                   f"{max((l['tracks'] for _, l in hub.lines if 'tracks' in l), default=0)} tracks"))
    bad = hub.count(sent("reject", "bad_token"))
    seen = wrong.wait_for(lambda l: l.get("ev") == "reject", 5)
    checks.append(("1 bad_token reject", bad == 1 and seen is not None and seen[1]["code"] == "bad_token",
                   f"hub sent {bad} bad_token, the wrong-token client saw {seen[1] if seen else 'nothing'}"))

    dup = faketrack(run_dir, "duplicate", port, token, "--uid", uids[0])
    children.append(dup)
    got = dup.wait_for(lambda l: l.get("ev") == "reject", 5)
    checks.append(("a second hello with a live uid gets duplicate_track",
                   got is not None and got[1]["code"] == "duplicate_track" and hub.count(sent("welcome")) == 4,
                   f"duplicate process saw {got[1] if got else 'nothing'}"))

    victim = tracks[3]
    victim.p.send_signal(signal.SIGSTOP)
    stopped_at = time.monotonic()
    lost = hub.wait_for(lambda l: l.get("ev") == "track_lost", 10)
    if lost:
        after = lost[0] - stopped_at
        checks.append(("track lost 5 to 6 s after SIGSTOP", 5.0 <= after <= 6.0 and lost[1]["why"] == "silent",
                       f"track_lost {lost[1]['track']} why={lost[1]['why']} {after:.3f} s after SIGSTOP, "
                       f"{lost[1]['tracks']} tracks left"))
    else:
        checks.append(("track lost 5 to 6 s after SIGSTOP", False, "no track_lost within 10 s"))
    victim.p.send_signal(signal.SIGCONT)
    return checks


def perf(hub: Proc, port: int, token: str, run_dir: str, children: list[Proc]) -> list[tuple[str, bool, str]]:
    fakes = faketrack(run_dir, "tracks32", port, token, "--count", "32")
    children.append(fakes)
    registered = hub.wait_for(lambda l: l.get("ev") == "sent" and l["msg"]["t"] == "welcome" and l["tracks"] == 32, 10)
    cpu = hub.wait_for(lambda l: l.get("ev") == "hub_cpu", 75)
    if not cpu:
        return [("hub_cpu logged", False, "no hub_cpu line within 75 s")]
    line = cpu[1]
    ok = registered is not None and line["tracks"] == 32 and line["core_pct"] <= HUB_CPU_LIMIT_PCT
    return [(f"hub thread at most {HUB_CPU_LIMIT_PCT}% of one core, 32 tracks idle", ok,
             f"{line['core_pct']:.4f}% ({line['cpu_ms']:.1f} ms CPU over {line['window_ms']} ms) "
             f"with {line['tracks']} tracks")]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--hubd", required=True)
    ap.add_argument("--perf", action="store_true")
    args = ap.parse_args()

    run_dir = os.path.join(RUNS, "hub_registry" + ("-perf" if args.perf else ""),
                           time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()))
    os.makedirs(run_dir)
    discovery = os.path.join(run_dir, "discovery")
    token = secrets.token_hex(32)
    token_file = os.path.join(run_dir, "token")
    with open(os.open(token_file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
        f.write(token + "\n")

    hub = Proc("hubd", [args.hubd, "--dir", discovery, "--token", token_file, "--label", "hub_registry"], run_dir)
    children: list[Proc] = []
    checks = []
    try:
        up = hub.wait_for(lambda l: l.get("ev") == "listening", 10)
        if not up:
            checks.append(("sp-hubd listening", False, "no listening line within 10 s"))
        else:
            port = up[1]["port"]
            checks += (perf if args.perf else live)(hub, port, token, run_dir, children)
    finally:
        for c in children:
            c.p.send_signal(signal.SIGCONT)
            c.stop()
        hub.stop()
    if not args.perf:
        withdrawn = not os.listdir(os.path.join(discovery, "hubs")) if os.path.isdir(os.path.join(discovery, "hubs")) else True
        checks.append(("sp-hubd withdraws its record on SIGTERM", withdrawn and hub.count(lambda l: l.get("ev") == "stopped") == 1,
                       f"hubs/ holds {os.listdir(os.path.join(discovery, 'hubs')) if os.path.isdir(os.path.join(discovery, 'hubs')) else []}"))

    with open(os.path.join(run_dir, "checks.jsonl"), "w") as f:
        for name, ok, detail in checks:
            f.write(json.dumps({"check": name, "ok": ok, "detail": detail}) + "\n")
    for name, ok, detail in checks:
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}")
    print(f"evidence: {run_dir}")
    return 0 if checks and all(ok for _, ok, _ in checks) else 1


if __name__ == "__main__":
    sys.exit(main())
