"""P31's live check: SP Track in REAPER takes agent layers from verify/wirehub.py, refuses one out of
reach, keeps the committed layer through a save and a render with no hub, and drops a trial the hub
abandons.

One REAPER run per format, with pink noise through one SP Track, driven by wirehub --stdin:

1. A trial of +4 dB level (the step limit is 3 dB) is acked ok:false with layer_outside_limits, and
   the dry render made after it nulls against the source, so the sound did not change.
2. A trial of +3 dB, then its commit, each acked ok. Undo_CanUndo2 reads the same before the trial and
   after the commit, so the agent made no host undo step. The save step writes the project with
   Main_SaveProjectEx.
3. A second trial of +1 dB on top, then wirehub is killed. 12 s later a restarted wirehub (same
   session) gets a hello with no trial to resume and a track_state with no trial and the +3 dB
   committed layer, and the plug-in's own log says it dropped the trial 10 s after it lost the hub.
4. After REAPER quits and no hub is running, `REAPER -renderproject` renders the saved project in a
   new REAPER. That render reads +3.00 +/- 0.05 dB against the dry render.

`level=<dB>` changes the trial that step 2 commits but not the +3 dB the render is checked against:
`level=2.9` must fail step 4, which proves the check resolves 0.1 dB.

wirehub writes the user's discovery directory and its every message to <variant>/wirehub-<n>.jsonl.
Needs numpy.

Host: REAPER, one launch per format, with wirehub started from the hooks. Step 4 launches a second
REAPER from the checks, so `checks.py evaluate` on a finished run launches REAPER again. The schema
checks run ajv through npx. Run: verify/reaper/run.sh agent_layer [fmt=vst3|au|clap] [level=2.9]
"""
from __future__ import annotations

import glob
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
import uuid

import numpy as np

from checks import LOG_DIR, Check, Scenario, Track, constructed, destructed, nulls, pink_noise, read_wav
from scenarios.track_connect import PREFIX, SCHEMAS, WIREHUB, messages, read_jsonl, schema_valid

VARIANTS = [{"fmt": "vst3"}, {"fmt": "au"}, {"fmt": "clap"}]
COMMITTED_DB = 3.0
REFUSED_DB = 4.0
SECOND_DB = 1.0  # on top of the committed layer, for the dead-man step
TOLERANCE_DB = 0.05
DEAD_MAN_S = 10.0  # Limits::disconnect_dead_man in core/include/sp/guardrails.h
DEAD_MAN_SLACK_S = 1.0  # the net thread turns every 250 ms, and a kill takes a moment to be noticed
STATE_WAIT_S = 1.0  # four of the track's 250 ms state polls
SETTLE_S = 0.5  # render audio before this is left out of the level reading, in case a load ramps in
REAPER = os.environ.get("SP_REAPER", "/Applications/REAPER.app/Contents/MacOS/REAPER")
CFG = os.path.join(os.environ.get("SP_VERIFY_CFG", os.path.expanduser("~/Library/Caches/SonicPortal/reaper-cfg")), "reaper.ini")


def layer(level_db: float = 0.0) -> dict:
    return {"level_db": level_db, "pan": 0, "width_db": 0, "makeup_db": 0,
            "eq": [{"band": b, "gain_db": 0, "freq_oct": 0, "q_log2": 0} for b in range(1, 6)]}


def layer_set(trial: int, op: str, rev: int, level_db: float = 0.0) -> dict:
    return {"t": "layer_set", "trial": trial, "op": op, "layer": layer(level_db), "ramp_ms": 50, "layer_rev": rev}


def hub_log(run, n: int) -> list[dict]:
    return read_jsonl(run.path(f"wirehub-{n}.jsonl"))


def mark(run, name: str, **fields) -> None:
    with open(run.path(f"{name}-mark.json"), "w") as f:
        json.dump({"ms": int(time.time() * 1000), **fields}, f)


def read_mark(run, name: str) -> dict | None:
    path = run.path(f"{name}-mark.json")
    if not os.path.exists(path):
        return None
    with open(path) as f:
        return json.load(f)


class Hub:
    """wirehub --stdin processes for one variant. They live in the hooks process."""

    def __init__(self):
        self.session = str(uuid.uuid4())
        self.proc: subprocess.Popen | None = None
        self.n = 0

    def start(self, run) -> Check:
        self.n += 1
        log = run.path(f"wirehub-{self.n}.jsonl")
        argv = [sys.executable, WIREHUB, "--stdin", "--session", self.session, "--label", "agent_layer"]
        self.proc = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=open(log, "w"), stderr=open(log + ".err", "w"))
        up = self.wait(run, lambda lines: [l for l in lines if l.get("ev") == "listening"], 5)
        return Check(f"wirehub {self.n} listening", bool(up), f"port {up[0]['port']}" if up else "no listening line within 5 s")

    def stop(self, sig=signal.SIGTERM) -> None:
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(sig)
            self.proc.wait(timeout=5)

    def wait(self, run, found, timeout: float):
        """Polls this hub's log until found(lines) is truthy or the timeout passes, and returns its last value."""
        deadline = time.monotonic() + timeout
        while True:
            hit = found(hub_log(run, self.n))
            if hit or time.monotonic() > deadline:
                return hit
            time.sleep(0.05)

    def send(self, run, body: dict, timeout: float = 3) -> tuple[dict | None, dict | None]:
        """Sends one command and returns the layer_ack that answers it and the track's state after it: the
        first track_state after the ack, or, when none comes within STATE_WAIT_S because nothing changed,
        the last one before it. The track sends track_state only on a change, and polls every 250 ms."""
        before = len(hub_log(run, self.n))
        self.proc.stdin.write((json.dumps(body) + "\n").encode())
        self.proc.stdin.flush()

        def acked(lines):
            out = next((l["msg"] for l in messages(lines[before:], "out", body["t"])), None)
            return out and next((l for l in messages(lines[before:], "in", "layer_ack") if l["msg"].get("re") == out["id"]), None)

        ack = self.wait(run, acked, timeout)
        if not ack:
            return None, None
        after = self.wait(run, lambda lines: [l for l in messages(lines, "in", "track_state") if l["ts"] >= ack["ts"]], STATE_WAIT_S)
        if after:
            return ack["msg"], after[0]["msg"]
        earlier = messages(hub_log(run, self.n), "in", "track_state")
        return ack["msg"], earlier[-1]["msg"] if earlier else None


def offset(state: dict | None, key: str) -> float | None:
    """The level offset of a track_state's committed layer, or of its trial (None when there is none)."""
    if not state:
        return None
    agent = state["agent"]
    if key == "trial":
        return agent["trial"]["layer"]["level_db"] if agent.get("trial") else None
    return agent["committed"]["level_db"]


def describe(ack: dict | None, state: dict | None) -> str:
    if ack is None:
        return "no layer_ack and track_state within 3 s"
    a = f"ok {ack['ok']}" + (f", error {ack['error']}" if "error" in ack else "") + f", layer_rev {ack['layer_rev']}"
    return f"{a}; track_state committed {offset(state, 'committed')} dB, trial {offset(state, 'trial')} dB"


def rms_db(path: str) -> tuple[float, float]:
    """RMS level of a render in dBFS: after SETTLE_S, and over the whole file."""
    w = read_wav(path)
    x = np.asarray(w.samples, dtype=np.float64)
    settled = x[int(SETTLE_S * w.rate) * w.channels:]
    return 10 * np.log10(np.mean(settled ** 2)), 10 * np.log10(np.mean(x ** 2))


def live_hubs() -> list[str]:
    """Discovery records in the user's directory whose process is alive."""
    out = []
    for path in glob.glob(os.path.expanduser("~/Library/Caches/SonicPortal/hubs/*.json")):
        try:
            with open(path) as f:
                pid = json.load(f)["pid"]
            os.kill(pid, 0)
            out.append(os.path.basename(path))
        except (OSError, ValueError, KeyError):
            pass
    return out


def render_project(run) -> list[Check]:
    """Renders the project saved after the commit in a new REAPER, with -renderproject and no hub."""
    project, render = run.path("committed.RPP"), run.path("reload.wav")
    name = f"-renderproject with no hub reads +{COMMITTED_DB:.2f} +/- {TOLERANCE_DB} dB against the dry render"
    if not os.path.exists(project):
        return [Check(name, False, "no committed.RPP: the save step did not run")]
    hubs = live_hubs()
    if os.path.exists(render):
        os.remove(render)
    start = time.time()
    # Its own session, so the kill on timeout reaches REAPER's scanner children too, as in run.sh.
    proc = subprocess.Popen([REAPER, "-cfgfile", CFG, "-nosplash", "-newinst", "-ignoreerrors", "-renderproject", project],
                            stdout=open(run.path("reload-output.txt"), "w"), stderr=subprocess.STDOUT, start_new_session=True)
    try:
        proc.wait(timeout=120)
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, signal.SIGKILL)
        proc.wait()
    logs = run.path("logs-reload")
    os.makedirs(logs, exist_ok=True)
    for f in glob.glob(os.path.join(LOG_DIR, f"{proc.pid}-*.jsonl")):
        shutil.move(f, logs)
    events = [json.loads(l) for f in glob.glob(os.path.join(logs, "*.jsonl")) for l in open(f) if l.strip()]
    registered = [e for e in events if e.get("ev") == "net_link" and e.get("phase") == "registered"]
    checks = [Check("the reload render ran with no hub: no live discovery record, and SP Track never registered",
                    not hubs and not registered and any(e.get("ev") == "construct" for e in events),
                    f"live records {hubs}, registered lines {len(registered)}, {len(events)} plug-in events, "
                    f"REAPER exit {proc.returncode} after {time.time() - start:.1f} s")]
    if not os.path.exists(render) or not os.path.exists(run.path("render.wav")):
        return checks + [Check(name, False, f"reload.wav {os.path.exists(render)}, render.wav {os.path.exists(run.path('render.wav'))}")]
    (reload_db, reload_all), (dry_db, dry_all) = rms_db(render), rms_db(run.path("render.wav"))
    gain = reload_db - dry_db
    return checks + [Check(name, bool(abs(gain - COMMITTED_DB) <= TOLERANCE_DB),
                           f"{gain:+.4f} dB after {SETTLE_S} s, {reload_all - dry_all:+.4f} dB over the whole file")]


def scenario(fmt: str = "vst3", level: float = COMMITTED_DB) -> Scenario:
    hub = Hub()
    source = pink_noise()
    tracks = [Track("Lead Vocal", fx=[PREFIX[fmt] + "SP Track"], media=source)]

    def started(run):
        return [hub.start(run)]

    def registered(run):
        state = hub.wait(run, lambda lines: messages(lines, "in", "track_state"), 5)
        return [Check("SP Track registered and sent track_state", bool(state), f"{len(state or [])} track_state")]

    def refused(run):
        ack, state = hub.send(run, layer_set(1, "trial", 1, REFUSED_DB))
        ok = bool(ack) and ack["ok"] is False and ack.get("error") == "layer_outside_limits" and offset(state, "trial") is None
        return [Check(f"a +{REFUSED_DB:g} dB trial is acked ok:false, layer_outside_limits, and plays nothing", ok, describe(ack, state))]

    def trial(run):
        ack, state = hub.send(run, layer_set(2, "trial", 2, level))
        ok = bool(ack) and ack["ok"] and ack["layer_rev"] == 2 and offset(state, "trial") == level
        return [Check(f"a +{level:g} dB trial is acked ok and reported as the trial", ok, describe(ack, state))]

    def commit(run):
        ack, state = hub.send(run, layer_set(2, "commit", 3, level))
        ok = bool(ack) and ack["ok"] and ack["layer_rev"] == 3 and offset(state, "committed") == level and offset(state, "trial") is None
        return [Check("the commit is acked ok and the trial becomes the committed layer", ok, describe(ack, state))]

    def saved(run):
        # Keep the project as saved after the commit, rendering to its own file, before anything else saves over it.
        with open(run.path("saved.RPP")) as f:
            text = f.read()
        text, n = re.subn(r'RENDER_FILE "[^"]*"', f'RENDER_FILE "{run.path("reload.wav")}"', text)
        with open(run.path("committed.RPP"), "w") as f:
            f.write(text)
        return [Check("kept the saved project for -renderproject", n == 1, f"{n} RENDER_FILE lines")]

    def abandon(run):
        ack, state = hub.send(run, layer_set(3, "trial", 4, level + SECOND_DB))
        checks = [Check(f"a second trial of +{SECOND_DB:g} dB on top is acked ok", bool(ack) and ack["ok"] and offset(state, "trial") == level + SECOND_DB,
                        describe(ack, state))]
        mark(run, "kill")
        hub.stop(signal.SIGKILL)
        time.sleep(DEAD_MAN_S + 2)
        checks.append(hub.start(run))
        state = hub.wait(run, lambda lines: messages(lines, "in", "track_state"), 5)
        hellos = messages(hub_log(run, hub.n), "in", "hello")
        first = state[0]["msg"] if state else None
        resumed = [h["msg"]["resume"].get("trial") for h in hellos]
        ok = bool(first) and offset(first, "trial") is None and offset(first, "committed") == level and resumed and not any(resumed)
        checks.append(Check(f"{DEAD_MAN_S + 2:g} s after wirehub was killed mid-trial, track_state shows no trial and the committed layer",
                            ok, f"resume.trial {resumed}; " + describe({"ok": True, "layer_rev": first["layer_rev"]} if first else None, first)))
        return checks

    def stopped(run):
        hub.stop()
        return [Check("wirehub stopped", hub.proc is not None and hub.proc.returncode == 0, f"exit {hub.proc.returncode if hub.proc else None}")]

    steps = [
        {"act": "handshake", "name": "hub_up"},
        {"act": "play", "after": 0.5},
        {"act": "handshake", "name": "registered", "after": 1},
        {"act": "handshake", "name": "refused"},
        {"act": "stop", "after": 0.5},
        {"act": "render", "after": 0.5},
        {"act": "play", "after": 0.5},
        {"act": "undo_state", "after": 0.5},
        {"act": "handshake", "name": "trial"},
        {"act": "handshake", "name": "commit", "after": 1},
        {"act": "undo_state", "after": 0.5},
        {"act": "save"},
        {"act": "handshake", "name": "saved"},
        {"act": "handshake", "name": "abandon", "after": 0.5},
        {"act": "stop", "after": 0.5},
        {"act": "handshake", "name": "hub_down"},
    ]

    def checks(run):
        undo = [e.get("can_undo") for e in run.driver if e.get("act") == "undo_state"]
        trace = [l["msg"] for n in (1, 2) for l in hub_log(run, n) if l.get("ev") == "in" and l["msg"].get("t") in ("layer_ack", "track_state")]
        acks_ok, acks_detail = schema_valid(run, "layer_ack", os.path.join(SCHEMAS, "wire", "layer_ack.json"),
                                            [m for m in trace if m["t"] == "layer_ack"])
        states_ok, states_detail = schema_valid(run, "track_state", os.path.join(SCHEMAS, "wire", "track_state.json"),
                                                [m for m in trace if m["t"] == "track_state"])
        kill = read_mark(run, "kill")
        dropped = [e for evs in run.instances("track", fmt).values() for e in evs if e["ev"] == "trial_dropped"]
        after = (dropped[0]["ts"] - kill["ms"]) / 1000 if kill and dropped else None
        return [
            constructed(run, "track", fmt, 1),
            Check("every layer_ack is schema-valid", acks_ok, acks_detail),
            Check("every track_state is schema-valid", states_ok, states_detail),
            nulls(run.path("render.wav"), source),
            Check("Undo_CanUndo2 is the same before the trial and after the commit", len(undo) == 2 and undo[0] == undo[1],
                  f"{undo}"),
            Check(f"SP Track logged trial_dropped {DEAD_MAN_S:g} to {DEAD_MAN_S + DEAD_MAN_SLACK_S:g} s after wirehub was killed",
                  after is not None and len(dropped) == 1 and DEAD_MAN_S <= after <= DEAD_MAN_S + DEAD_MAN_SLACK_S,
                  f"{len(dropped)} trial_dropped, {after} s after the kill"),
            *render_project(run),
            destructed(run),
        ]

    hooks = {"hub_up": started, "registered": registered, "refused": refused, "trial": trial, "commit": commit,
             "saved": saved, "abandon": abandon, "hub_down": stopped}
    return Scenario(tracks, steps=steps, checks=checks, hooks=hooks, timeout=150)
