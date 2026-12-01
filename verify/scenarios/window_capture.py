"""P32's live check: four SP Track instances in REAPER measure the windows verify/wirehub.py arms, each from
the same timeline sample, off the audio thread.

The spike #5 oracle's drum, bass and pad loop (4 bars at 120 bpm, tiled to 32 s) is the media on 4 tracks,
each with SP Track, looping 8 s from 0.25 s, which is off REAPER's 512-sample block grid. wirehub --stdin sends
window_arm to all 4 at once. One REAPER run:

1. For 60 s, windows of one loop (384 000 samples) alternate between starting at sample 12 288 and at 204 800
   (about 4 s later, so the window runs over the loop wrap). Every window must get a window_result from all 4
   tracks, every track's own log must name the same start sample, and the 4 cell matrices must be identical.
   Each track's LUFS must be within 0.1 LU of ffmpeg ebur128 on the matching 8 s of the source file, which is
   the same audio because the file is the loop tiled. Each
   track's analysis thread, from its per-window CPU log over the 60 s, must stay at or below 3% of one core.
2. A window armed to start at 204 800, with the transport stopped about 2 s into it, must give window_abort
   transport_stopped from all 4.
3. A window armed at 12 288 with the transport stopped, then an offline render: all 4 render results must be
   within 0.05 dB of the first real-time window at 12 288 on every dB metric.

`gain=<linear>` sets every item's volume but not the file ffmpeg reads: gain=0.98 (-0.18 dB) must fail the
LUFS check, which proves the check resolves 0.1 LU. wirehub writes the user's discovery directory and its every
message to <variant>/wirehub-1.jsonl. The loop is <checkout>/build/golden/wav/loop.wav (SP_WT names the
checkout, and defaults to the one holding this file). Make it with the venv that ctest -R golden.venv builds
in <build>/golden/venv:

    <build>/golden/venv/bin/python -c "import sys; sys.path.insert(0, 'tools/dsp-oracle'); import numpy as np, \
run_all; run_all.OUT = 'build/golden/wav'; run_all.write('loop', np.tile(run_all.make_loop(), (4, 1)))"

Host: REAPER, one launch per format, with wirehub started from the hooks. Needs ffmpeg, and npx for the
schema checks. Run: verify/reaper/run.sh window_capture [fmt=vst3|au|clap] [gain=0.98]
"""
from __future__ import annotations

import array
import base64
import json
import os
import re
import subprocess
import sys
import time
import uuid

from checks import Check, Scenario, Track, constructed, destructed
from scenarios.track_connect import PREFIX, SCHEMAS, WIREHUB, messages, read_jsonl, schema_valid

VARIANTS = [{"fmt": "vst3"}, {"fmt": "au"}, {"fmt": "clap"}]
WT = os.environ.get("SP_WT", os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
LOOP = os.path.join(WT, "build/golden/wav/loop.wav")
RATE = 48000
LOOP_SAMPLES = 8 * RATE
# The loop runs from 0.25 s, off REAPER's 512-sample block grid. REAPER keeps its blocks on that grid and
# splits them at the loop edges (its plug-ins log blocks of 224 samples), so windows on the 1024-sample grid
# still open on a block edge here: the unit test covers a start inside a block. One starts near the loop start,
# the other about half a loop later, so its window runs over the wrap.
LOOP_START = RATE // 4
FIRST = 12 * 1024
SECOND = 200 * 1024
SETTLE_S = 16384 / RATE  # a window reports one band frame after it ends
TRACKS = 4
MEASURE_S = 60.0
WINDOW_WAIT_S = 20.0  # one loop to come round, the window, the frame that settles it, and slack
LUFS_TOLERANCE = 0.1
RENDER_TOLERANCE_DB = 0.05
CORE_PCT = 3.0
STOP_INTO_S = 2.0  # how far into the stop window the transport stops
NAMES = ["Kit A", "Kit B", "Kit C", "Kit D"]


def spec(window: int, start: int) -> dict:
    return {"t": "window_arm", "window": window, "start_sample": start, "length_samples": LOOP_SAMPLES, "loops": 1,
            "sample_rate": RATE, "fft_n": 16384, "cell_n": 4096, "cell_hop": 1024}


def hub_lines(run) -> list[dict]:
    return read_jsonl(run.path("wirehub-1.jsonl"))


def replies(lines: list[dict], window: int) -> dict[int, dict]:
    """The window_result or window_abort for `window` from each connection."""
    out = {}
    for l in lines:
        m = l.get("msg", {})
        if l.get("ev") == "in" and m.get("t") in ("window_result", "window_abort") and m.get("window") == window:
            out.setdefault(l["conn"], {**m, "ts": l["ts"]})
    return out


def plugin_lines(run, fmt: str, ev: str) -> list[dict]:
    return [e for evs in run.instances("track", fmt).values() for e in evs if e["ev"] == ev]


def cells(msg: dict) -> array.array:
    a = array.array("f")
    a.frombytes(base64.b64decode(msg["cells_f32le_b64"]))
    if sys.byteorder != "little":
        a.byteswap()
    return a


def ffmpeg_lufs(start: int) -> float | None:
    """Integrated loudness of loop.wav [start, start + 8 s) by ffmpeg ebur128, to 3 decimals."""
    af = f"atrim=start_sample={start}:end_sample={start + LOOP_SAMPLES},ebur128=metadata=1,ametadata=mode=print:key=lavfi.r128.I"
    err = subprocess.run(["ffmpeg", "-nostats", "-hide_banner", "-i", LOOP, "-af", af, "-f", "null", "-"],
                         capture_output=True, text=True).stderr
    values = re.findall(r"lavfi\.r128\.I=(-?[\d.]+)", err)
    return float(values[-1]) if values else None


def db_metrics(m: dict) -> dict[str, float]:
    out = {k: m[k] for k in ("lufs", "true_peak_db", "crest_factor_db", "stereo_width_db", "balance_db")}
    for k in ("bands_db", "tonal_db"):
        out.update({f"{k}.{name}": v for name, v in m[k].items()} if isinstance(m[k], dict) else
                   {f"{k}[{i}]": v for i, v in enumerate(m[k])})
    return out


class Hub:
    def __init__(self):
        self.session = str(uuid.uuid4())
        self.proc: subprocess.Popen | None = None
        self.next_window = 1

    def start(self, run) -> Check:
        log = run.path("wirehub-1.jsonl")
        argv = [sys.executable, WIREHUB, "--stdin", "--session", self.session, "--label", "window_capture"]
        self.proc = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=open(log, "w"), stderr=open(log + ".err", "w"))
        up = self.wait(run, lambda lines: [l for l in lines if l.get("ev") == "listening"], 5)
        return Check("wirehub listening", bool(up), f"port {up[0]['port']}" if up else "no listening line within 5 s")

    def stop(self) -> Check:
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        return Check("wirehub stopped", self.proc is not None and self.proc.returncode == 0,
                     f"exit {self.proc.returncode if self.proc else None}")

    def wait(self, run, found, timeout: float):
        deadline = time.monotonic() + timeout
        while True:
            hit = found(hub_lines(run))
            if hit or time.monotonic() > deadline:
                return hit
            time.sleep(0.05)

    def arm(self, run, start: int, phase: str) -> int:
        """Arms a window on every track, and notes it in windows.jsonl for the checks, which run in another process."""
        window = self.next_window
        self.next_window += 1
        with open(run.path("windows.jsonl"), "a") as f:
            f.write(json.dumps({"window": window, "start": start, "phase": phase, "armed_ts": int(time.time() * 1000)}) + "\n")
        self.proc.stdin.write((json.dumps(spec(window, start)) + "\n").encode())
        self.proc.stdin.flush()
        return window

    def await_all(self, run, window: int, timeout: float = WINDOW_WAIT_S) -> dict[int, dict]:
        return self.wait(run, lambda lines: (r := replies(lines, window)) and len(r) >= TRACKS and r, timeout) or replies(hub_lines(run), window)



def armed(run, phase: str) -> list[dict]:
    """The windows armed in `phase`, in order."""
    return [w for w in read_jsonl(run.path("windows.jsonl")) if w["phase"] == phase]


def describe(got: dict[int, dict]) -> str:
    return ", ".join(f"conn {c}: {m['t']}" + (f" {m['reason']}" if m["t"] == "window_abort" else f" {m['metrics']['lufs']:.3f} LUFS")
                     for c, m in sorted(got.items())) or "nothing"


def scenario(fmt: str = "vst3", gain: float = 1.0) -> Scenario:
    hub = Hub()
    tracks = [Track(n, fx=[PREFIX[fmt] + "SP Track"], media=LOOP, gain=gain) for n in NAMES]

    def hub_up(run):
        return [Check("loop.wav exists", os.path.exists(LOOP), LOOP), hub.start(run)]

    def registered(run):
        states = hub.wait(run, lambda lines: len({l["conn"] for l in messages(lines, "in", "track_state")}) >= TRACKS
                          and messages(lines, "in", "track_state"), 8)
        conns = {l["conn"] for l in states or []}
        return [Check(f"{TRACKS} SP Tracks registered and sent track_state", len(conns) >= TRACKS, f"{len(conns)} connections")]

    def measure(run):
        """Windows back to back for MEASURE_S, alternating FIRST and SECOND, ending on FIRST."""
        began = time.monotonic()
        checks = []
        at = FIRST
        while True:
            window = hub.arm(run, at, "measure")
            got = hub.await_all(run, window)
            ok = len(got) == TRACKS and all(m["t"] == "window_result" for m in got.values())
            checks.append(Check(f"window {window} at sample {at}: a window_result from all {TRACKS} tracks", ok, describe(got)))
            if not ok or (time.monotonic() - began >= MEASURE_S and at == FIRST):
                return checks
            at = SECOND if at == FIRST else FIRST

    def stop_mid(run):
        # The last window started at FIRST and reported one band frame after it ended, a loop later, so the
        # playhead is about SETTLE_S past FIRST.
        hub.arm(run, SECOND, "stop")
        time.sleep((SECOND - FIRST) / RATE - SETTLE_S + STOP_INTO_S)
        return []

    def stopped(run):
        window = armed(run, "stop")[-1]["window"]
        got = hub.await_all(run, window, 5)
        ok = len(got) == TRACKS and all(m.get("reason") == "transport_stopped" for m in got.values())
        return [Check(f"stopping {STOP_INTO_S:g} s into window {window} gives window_abort transport_stopped from all {TRACKS}",
                      ok, describe(got))]

    def arm_render(run):
        hub.arm(run, FIRST, "render")
        time.sleep(0.5)
        return []

    def rendered(run):
        window = armed(run, "render")[-1]["window"]
        got = hub.await_all(run, window, 10)
        ok = len(got) == TRACKS and all(m["t"] == "window_result" for m in got.values())
        return [Check(f"offline render: window {window} at sample {FIRST} gives a window_result from all {TRACKS}", ok, describe(got))]

    def hub_down(run):
        return [hub.stop()]

    steps = [
        {"act": "loop", "start": LOOP_START / RATE, "end": (LOOP_START + LOOP_SAMPLES) / RATE},
        {"act": "handshake", "name": "hub_up"},
        {"act": "play", "after": 0.5},
        {"act": "handshake", "name": "registered", "after": 1},
        {"act": "handshake", "name": "measure"},
        {"act": "handshake", "name": "stop_mid"},
        {"act": "stop"},
        {"act": "handshake", "name": "stopped", "after": 0.5},
        {"act": "handshake", "name": "arm_render"},
        {"act": "render"},
        {"act": "handshake", "name": "rendered", "after": 0.5},
        {"act": "handshake", "name": "hub_down"},
    ]

    def checks(run):
        lines = hub_lines(run)
        results = [l["msg"] for l in messages(lines, "in", "window_result")]
        aborts = [l["msg"] for l in messages(lines, "in", "window_abort")]
        out = [constructed(run, "track", fmt, TRACKS)]
        if results:
            out.append(Check("every window_result is schema-valid",
                             *schema_valid(run, "window_result", os.path.join(SCHEMAS, "wire", "window_result.json"), results)))
        if aborts:
            out.append(Check("every window_abort is schema-valid",
                             *schema_valid(run, "window_abort", os.path.join(SCHEMAS, "wire", "window_abort.json"), aborts)))
        logged = plugin_lines(run, fmt, "window_result") + plugin_lines(run, fmt, "window_abort")
        measured = armed(run, "measure") + armed(run, "render")
        if not measured:
            return out + [Check("windows were armed", False, "none")]

        # The same start sample in every track's own log, and the same cells from every track.
        starts, same_cells, lufs_rows, lufs_ok = [], True, [], True
        for w in measured:
            got = replies(lines, w["window"])
            mine = [e for e in logged if e.get("window") == w["window"]]
            starts.append((w["window"], sorted({e.get("start_sample") for e in mine}), len(mine),
                           sorted({e.get("start_offset") for e in mine})))
            matrices = [cells(m) for m in got.values() if m["t"] == "window_result"]
            same_cells &= len(matrices) == TRACKS and all(m == matrices[0] for m in matrices)
        out.append(Check(f"every track's log names the window's start sample, the same for all {TRACKS}",
                         all(len(s) == 1 and n == TRACKS and s[0] == w["start"] for (win, s, n, _), w in zip(starts, measured)),
                         "; ".join(f"window {win}: {s} from {n} logs, offset in block {o}" for win, s, n, o in starts)))
        out.append(Check(f"the {TRACKS} tracks' cell matrices are identical in every window", same_cells,
                         f"{len(measured)} windows"))

        # LUFS against ffmpeg on the slice of the file the window heard: the loop is tiled, so a window at
        # `at` hears the file from `at` on, over the wrap too.
        for w in armed(run, "measure"):
            want = ffmpeg_lufs(w["start"])
            for c, m in sorted(replies(lines, w["window"]).items()):
                if m["t"] != "window_result" or want is None:
                    lufs_ok = False
                    continue
                gap = m["metrics"]["lufs"] - want
                lufs_ok &= abs(gap) <= LUFS_TOLERANCE
                lufs_rows.append(f"w{w['window']} conn {c} {gap:+.3f}")
        out.append(Check(f"each track's LUFS is within {LUFS_TOLERANCE} LU of ffmpeg ebur128 on the matching 8 s slice",
                         lufs_ok and bool(lufs_rows), f"ffmpeg {ffmpeg_lufs(FIRST)} at {FIRST}, {ffmpeg_lufs(SECOND)} at {SECOND}; gaps " + ", ".join(lufs_rows)))

        # Offline render against the first real-time window at FIRST.
        first = next((w for w in armed(run, "measure") if w["start"] == FIRST), None)
        render = armed(run, "render")
        if first and render:
            rt, off = replies(lines, first["window"]), replies(lines, render[-1]["window"])
            worst, where, compared = 0.0, "", 0
            ok = len(rt) == TRACKS and len(off) == TRACKS
            for c in sorted(set(rt) & set(off)):
                if rt[c]["t"] != "window_result" or off[c]["t"] != "window_result":
                    ok = False
                    continue
                a, b = db_metrics(rt[c]["metrics"]), db_metrics(off[c]["metrics"])
                for k in a:
                    compared += 1
                    if abs(a[k] - b[k]) > worst:
                        worst, where = abs(a[k] - b[k]), f"{k} on conn {c}"
            out.append(Check(f"offline render metrics are within {RENDER_TOLERANCE_DB} dB of the real-time window",
                             ok and worst <= RENDER_TOLERANCE_DB, f"largest gap {worst:.6f} dB over {compared} metric readings" + (f", at {where}" if where else "")))

        # Analysis-thread CPU per track over the measure phase, from the plug-in's own per-window log.
        t0, t1 = armed(run, "measure")[0]["armed_ts"], max(m["ts"] for w in armed(run, "measure") for m in replies(lines, w["window"]).values())
        per_track = {}
        for key, evs in run.instances("track", fmt).items():
            rows = [e for e in evs if e["ev"] in ("window_result", "window_abort") and "cpu_ms" in e and t0 <= e["ts"] <= t1 + 1000]
            if rows:
                per_track[key] = (sum(e["cpu_ms"] for e in rows), sum(e["wall_ms"] for e in rows))
        pcts = {k: 100 * c / w for k, (c, w) in per_track.items() if w > 0}
        out.append(Check(f"each analysis thread used at most {CORE_PCT:g}% of one core over the {MEASURE_S:g} s of windows",
                         len(pcts) == TRACKS and max(pcts.values()) <= CORE_PCT,
                         ", ".join(f"{k.split(':')[1]} {p:.2f}% ({per_track[k][1] / 1000:.1f} s)" for k, p in sorted(pcts.items()))))
        out.append(destructed(run))
        return out

    hooks = {"hub_up": hub_up, "registered": registered, "measure": measure, "stop_mid": stop_mid, "stopped": stopped,
             "arm_render": arm_render, "rendered": rendered, "hub_down": hub_down}
    return Scenario(tracks, steps=steps, checks=checks, hooks=hooks, timeout=240)
