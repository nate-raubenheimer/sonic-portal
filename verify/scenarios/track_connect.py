"""P30's live check: four SP Track instances in REAPER find verify/wirehub.py, register, keep their
state current, and survive the hub going away.

token=right (default): wirehub starts with the install's token. Pass means 4 schema-valid hellos and
a schema-valid track_state from each, a rename reaching track_state within 1 s, and all 4 tracks
welcomed again within 2.5 s after wirehub is killed with SIGKILL and restarted with the same session,
with their hellos resuming that session. The run then idles, and each instance's own net_cpu log line
for that idle stretch must stay at or below 0.1% of one core.

token=wrong: wirehub starts with a random token. Pass means every track logs bad_token, sends one hello
and no more (a reject stops retries until discovery changes), and keeps playing: the offline render
nulls against its source.

REAPER sends a CLAP plugin a rename at once, and VST3 and AU plugins only when an FX chain changes
(see standard_session.py), so for those the rename deadline starts at a JSFX insert on another track.

wirehub writes the user's discovery directory, which is where SP Track looks, and its every message to
<variant>/wirehub-<n>.jsonl.

Host: REAPER, one launch per variant, with wirehub started from the hooks. The schema checks run ajv
through npx, so they need Node and the network on first use. Run:

  verify/reaper/run.sh track_connect [fmt=vst3|au|clap] [token=right|wrong]
"""
from __future__ import annotations

import json
import os
import secrets
import signal
import subprocess
import sys
import time
import uuid

from checks import Check, Scenario, Track, constructed, destructed, nulls, pink_noise

VARIANTS = [{"fmt": f, "token": t} for t in ("right", "wrong") for f in ("vst3", "au", "clap")]
PREFIX = {"vst3": "VST3:", "au": "AU:", "clap": "CLAP:"}
NAMES = ["Lead Vocal", "Rhythm Guitar", "Bass", "Drums Bus"]
RENAMED = "Lead Vox (renamed)"
WIREHUB = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "wirehub.py")
SCHEMAS = os.path.join(os.path.dirname(WIREHUB), "..", "schemas")
RECONNECT_MS = 2500   # from the restarted wirehub's listening line to the 4th welcome
RENAME_MS = 1000
NET_CPU_PCT = 0.1   # per instance, over one of SP Track's 10 s net_cpu windows (cpuLogEvery in juce/track/TrackNet.cpp)


def read_jsonl(path: str) -> list[dict]:
    if not os.path.exists(path):
        return []
    with open(path) as f:
        return [json.loads(line) for line in f if line.strip()]


def hub_log(run, n: int) -> list[dict]:
    return read_jsonl(run.path(f"wirehub-{n}.jsonl"))


def messages(lines: list[dict], ev: str, t: str) -> list[dict]:
    """wirehub log lines of direction ev ("in" or "out") carrying a message of type t."""
    return [l for l in lines if l.get("ev") == ev and l.get("msg", {}).get("t") == t]


def uid_of(lines: list[dict]) -> dict[int, str]:
    return {l["conn"]: l["msg"]["uid"] for l in messages(lines, "in", "hello")}


def schema_valid(run, name: str, schema: str, msgs: list[dict]) -> tuple[bool, str]:
    """Validates each message against a wire schema with ajv, the validator schemas/validate.sh uses."""
    if not msgs:
        return False, "no messages"
    files = []
    for i, m in enumerate(msgs):
        files.append(run.path(f"{name}-{i}.json"))
        with open(files[-1], "w") as f:
            json.dump(m, f)
    refs = [p for d, _, fs in os.walk(SCHEMAS) if "examples" not in d for p in (os.path.join(d, f) for f in fs)
            if p.endswith(".json") and os.path.abspath(p) != os.path.abspath(schema)]
    cmd = ["npx", "--yes", "-p", "ajv-cli@5", "-p", "ajv-formats@2", "ajv", "validate", "--spec=draft2020", "-c", "ajv-formats",
           "-s", schema] + [a for r in sorted(refs) for a in ("-r", r)] + [a for f in files for a in ("-d", f)]
    out = subprocess.run(cmd, capture_output=True, text=True).stdout
    valid = [f for f in files if f"{f} valid" in out.splitlines()]
    return len(valid) == len(files), f"{len(valid)}/{len(files)} valid against {os.path.relpath(schema, SCHEMAS)}"


class Hub:
    """wirehub processes for one variant, started and stopped from the driver's handshakes."""

    def __init__(self, token: str):
        self.token = token
        self.session = str(uuid.uuid4())
        self.proc: subprocess.Popen | None = None
        self.n = 0

    def start(self, run) -> Check:
        self.n += 1
        log = run.path(f"wirehub-{self.n}.jsonl")
        argv = [sys.executable, WIREHUB, "--session", self.session, "--label", "track_connect"]
        if self.token == "wrong":
            argv += ["--token", secrets.token_hex(32)]
        self.proc = subprocess.Popen(argv, stdout=open(log, "w"), stderr=open(log + ".err", "w"))
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            up = [l for l in read_jsonl(log) if l.get("ev") == "listening"]
            if up:
                return Check(f"wirehub {self.n} listening", True, f"port {up[0]['port']}, pid {self.proc.pid}")
            time.sleep(0.05)
        return Check(f"wirehub {self.n} listening", False, "no listening line within 5 s")

    def stop(self, sig=signal.SIGTERM) -> None:
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(sig)
            self.proc.wait(timeout=5)

    def wait_welcomed(self, run, count: int, timeout: float) -> list[dict]:
        deadline = time.monotonic() + timeout
        while True:
            welcomes = messages(hub_log(run, self.n), "out", "welcome")
            if len(welcomes) >= count or time.monotonic() > deadline:
                return welcomes
            time.sleep(0.05)


def tracks_registered(run) -> Check:
    lines = hub_log(run, 1)
    uids = uid_of(lines)
    welcomed = {uids.get(l["conn"]) for l in messages(lines, "out", "welcome")} - {None}
    stated = {uids.get(l["conn"]) for l in messages(lines, "in", "track_state")} - {None}
    names = {l["msg"]["info"]["name"] for l in messages(lines, "in", "track_state")}
    ok = len(welcomed) == len(NAMES) and stated == welcomed and set(NAMES) <= names
    return Check("4 tracks welcomed, each sent track_state with its host name", ok,
                 f"{len(welcomed)} welcomed, {len(stated)} sent track_state, names {sorted(names)}")


def hellos_valid(run) -> Check:
    hellos = [l["msg"] for l in messages(hub_log(run, 1), "in", "hello")]
    ok, detail = schema_valid(run, "hello", os.path.join(SCHEMAS, "wire", "hello.json"), hellos)
    return Check("4 valid hellos", ok and len({h["uid"] for h in hellos}) == len(NAMES), f"{len(hellos)} hellos, {detail}")


def states_valid(run) -> Check:
    states = [l["msg"] for n in (1, 2) for l in messages(hub_log(run, n), "in", "track_state")]
    ok, detail = schema_valid(run, "track_state", os.path.join(SCHEMAS, "wire", "track_state.json"), states)
    return Check("every track_state is schema-valid", ok, detail)


def mark_ms(run, name: str) -> int | None:
    path = run.path(f"{name}-mark.json")
    if not os.path.exists(path):
        return None
    with open(path) as f:
        return json.load(f)["ms"]


def rename_latency(run, fmt: str) -> Check:
    sent_by = "rename" if fmt == "clap" else "nudge"
    name = f"rename reached track_state within {RENAME_MS} ms of the {sent_by}"
    mark = mark_ms(run, sent_by)
    hits = [l["ts"] for n in (1, 2) for l in messages(hub_log(run, n), "in", "track_state") if l["msg"]["info"]["name"] == RENAMED]
    if mark is None or not hits:
        return Check(name, False, f"mark {mark}, {len(hits)} track_state named {RENAMED!r}")
    latency = min(hits) - mark
    return Check(name, 0 <= latency <= RENAME_MS, f"{latency} ms")


def reconnected(run, session: str) -> Check:
    first, second = uid_of(hub_log(run, 1)), hub_log(run, 2)
    name = f"all 4 tracks welcomed again within {RECONNECT_MS} ms of the restart, resuming the session"
    up = [l["ts"] for l in second if l.get("ev") == "listening"]
    uids = uid_of(second)
    welcomes = messages(second, "out", "welcome")
    if not up or len(welcomes) < len(NAMES):
        return Check(name, False, f"listening {bool(up)}, {len(welcomes)} welcomes after the restart")
    after = max(l["ts"] for l in welcomes[:len(NAMES)]) - up[0]
    same = {uids[l["conn"]] for l in welcomes} == set(first.values())
    resumed = all(l["msg"]["resume"]["bound_session"] == session for l in messages(second, "in", "hello"))
    return Check(name, after <= RECONNECT_MS and same and resumed,
                 f"4th welcome {after} ms after listening, same uids {same}, resume.bound_session kept {resumed}")


def net_cpu(run, fmt: str) -> Check:
    insts = run.instances("track", fmt)
    worst, missing = [], []
    for key, evs in insts.items():
        lines = [e for e in evs if e["ev"] == "net_cpu" and e.get("phase") == "registered"]
        if not lines:
            missing.append(key)
        else:
            worst.append(lines[-1]["core_pct"])
    ok = bool(insts) and not missing and max(worst) <= NET_CPU_PCT
    return Check(f"net thread idle with heartbeats at most {NET_CPU_PCT}% of one core per track", ok,
                 f"last idle window per track {[round(w, 4) for w in worst]}%" + (f", none from {missing}" if missing else ""))


def rejected(run, fmt: str) -> list[Check]:
    lines = hub_log(run, 1)
    uids = uid_of(lines)
    rejects = [l for l in messages(lines, "out", "reject") if l["msg"]["code"] == "bad_token"]
    per_uid = {}
    for u in uids.values():
        per_uid[u] = per_uid.get(u, 0) + 1
    logged = [k for k, evs in run.instances("track", fmt).items()
              if any(e["ev"] == "net_link" and e.get("code") == "bad_token" for e in evs)]
    return [
        Check("wirehub refused 4 tracks with bad_token, and none said hello twice",
              len(rejects) == len(NAMES) and len(per_uid) == len(NAMES) and set(per_uid.values()) == {1},
              f"{len(rejects)} rejects, hellos per uid {sorted(per_uid.values())}"),
        Check("every track logged bad_token", len(logged) == len(NAMES), f"{len(logged)} instances: {sorted(logged)}"),
    ]


def scenario(fmt: str = "vst3", token: str = "right") -> Scenario:
    fx = PREFIX[fmt] + "SP Track"
    hub = Hub(token)
    source = pink_noise()
    tracks = [Track(name, fx=[fx]) for name in NAMES]
    tracks[0].media = source

    def started(run):
        return [hub.start(run)]

    def registered(run):
        hub.wait_welcomed(run, len(NAMES), 5)
        return [Check("tracks registered before the rename", len(messages(hub_log(run, 1), "out", "welcome")) >= len(NAMES))]

    def marker(name):
        def mark(run):
            with open(run.path(f"{name}-mark.json"), "w") as f:
                json.dump({"ms": int(time.time() * 1000)}, f)
            return [Check(f"marked the {name}", True)]
        return mark

    def restart(run):
        hub.stop(signal.SIGKILL)
        time.sleep(1.0)
        up = hub.start(run)
        hub.wait_welcomed(run, len(NAMES), 5)
        return [up]

    def stopped(run):
        hub.stop()
        return [Check("wirehub stopped", hub.proc is not None and hub.proc.returncode == 0, f"exit {hub.proc.returncode if hub.proc else None}")]

    if token == "wrong":
        steps = [
            {"act": "handshake", "name": "hub_up"},
            {"act": "play", "after": 0.5},
            {"act": "stop", "after": 5},
            {"act": "render", "after": 0.5},
            {"act": "handshake", "name": "hub_down"},
        ]

        def checks(run):
            return [constructed(run, "track", fmt, len(NAMES)), *rejected(run, fmt),
                    nulls(run.path("render.wav"), source), destructed(run)]

        hooks = {"hub_up": started, "hub_down": stopped}
    else:
        steps = [
            {"act": "handshake", "name": "hub_up"},
            {"act": "play", "after": 0.5},
            {"act": "handshake", "name": "registered", "after": 2},
            {"act": "handshake", "name": "rename", "after": 0.5},
            {"act": "rename", "track": 0, "name": RENAMED},
            {"act": "handshake", "name": "nudge", "after": 1},
            {"act": "insert_fx", "track": 2, "fx": "JS: Volume Adjustment"},  # makes REAPER resend VST3 and AU info
            {"act": "handshake", "name": "restart", "after": 1.5},
            # Idle long enough for one whole 10 s net_cpu window after the reconnect.
            {"act": "stop", "after": 22},
            {"act": "handshake", "name": "hub_down"},
        ]

        def checks(run):
            return [constructed(run, "track", fmt, len(NAMES)), tracks_registered(run), hellos_valid(run), states_valid(run),
                    rename_latency(run, fmt), reconnected(run, hub_session(run)), net_cpu(run, fmt), destructed(run)]

        hooks = {"hub_up": started, "registered": registered, "rename": marker("rename"), "nudge": marker("nudge"),
                 "restart": restart, "hub_down": stopped}
    return Scenario(tracks, steps=steps, checks=checks, hooks=hooks, timeout=150)


def hub_session(run) -> str:
    """The session wirehub 1 listened with. The Hub object lives in the hooks process, not here."""
    up = [l for l in hub_log(run, 1) if l.get("ev") == "listening"]
    return up[0]["session"] if up else ""
