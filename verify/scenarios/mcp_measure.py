#!/usr/bin/env python3
"""P26's live and perf boxes: sp_measure on sp-hubd with a fake transport and fake tracks. No DAW, so this is
not a REAPER scenario.

Live (default): two hubs.
  - Stopped transport, 2 fake tracks and a fake master bus. sp_measure answers at once with waiting_for_playback,
    ask_user_to_play_loop and the user_prompt, sp_status relays the same prompt, and no window is armed.
  - Transport playing a loop of 4 bars at 120 bpm, the same fakes replaying window results. A first sp_measure with
    wait_s 3 comes back measuring, with progress. A second one collects the snapshot: snap_001 with both tracks,
    the masking_unverified_host warning and no masking alerts, since sp-hubd is not a verified host. Every fake
    was armed on the same start sample, the snapshot came within 1 s of the 9.3 s design time from the first call,
    the hub logged its reply 100 ms or less after the snapshot, and a third call returns snap_001 at once.
  The fakes replay the example window_result from schemas/examples, unless --case1 is given.

--case1 replays spike #5 masking case 1 instead: two independent 2-4 kHz noises at equal level, 8 s at 48 kHz,
and the master bus as their sum. The oracle's own code makes the signals in the venv given by --venv, sp-analyze
(--analyze) measures them for the replay, and the oracle measures their loudness. Pass also needs both tracks'
and the master's LUFS within 0.1 LU of the oracle, and mix_check ok.

--clients (needs --case1) also runs Claude Code, with a config file in the run directory, so no user MCP config is
read or changed: claude -p --strict-mcp-config --mcp-config <generated> --allowedTools mcp__sp__sp_measure.
  - On a third hub, playing: it calls sp_measure until it has a snapshot and reports the snapshot id, both tracks'
    LUFS and the warning code. Pass: the id the hub logged, both LUFS within 0.1 LU of the oracle, the warning.
  - On the stopped hub: it relays user_prompt as written.

Perf (--perf): sp-hubd with masking on and 32 fake tracks plus a master, each replaying 45 kB of cells (375 frames
of 30 float32), 1 s after each window_arm. Five windows, each started with sp_measure fresh: true. For each, the
hub logs the thread time it spent on the 33 results (ingest_cpu_ms, parse and snapshot included) and how long after
the snapshot it replied (reply_after_snapshot_ms). The scenario also times, from outside, the last fake's result to
the HTTP reply. Fails if any window's ingest exceeds 30 ms or any reply comes more than 100 ms after the last result.

Evidence goes to verify/runs/mcp_measure/<UTC time>/ (<UTC time>-perf/ with --perf), or under $SP_VERIFY_RUNS.
Exits 1 on any failed check.

Host: none. sp-hubd's --transport, --tempo and --loop-bars flags fake the DAW transport, and
verify/faketrack.py processes play the tracks. ctest runs the live box without --case1 and --clients as
measure.live, and the perf box as measure.perf (tools/sp-hubd/CMakeLists.txt). By hand, from the repo root:

  python3 verify/scenarios/mcp_measure.py --hubd build/tools/sp-hubd/sp-hubd [--perf]

For case 1, add --case1 --analyze build/core/sp-analyze --venv build/golden/venv.

usage: mcp_measure.py --hubd <sp-hubd> [--case1 --analyze <sp-analyze> --venv <oracle venv>] [--clients] [--perf]
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import random
import re
import secrets
import statistics
import string
import struct
import subprocess
import sys
import time
import uuid

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hub_registry import RUNS, VERIFY, Proc, faketrack  # noqa: E402
from mcp_status import rpc  # noqa: E402

ROOT = os.path.dirname(VERIFY)
ORACLE = os.path.join(ROOT, "tools", "dsp-oracle")
EXAMPLE = os.path.join(ROOT, "schemas", "examples", "wire.window_result.json")
PLAY_PROMPT = "Set a loop on the section to balance and press play."
DESIGN_S = 9.3                 # docs/architecture/README.md section 6: sp_measure at 4 bars, 120 bpm
CASE1_TRACKS = {"Noise A": "a", "Noise B": "b"}

# Spike #5 masking case 1, made by the oracle's own code in section_masking's order, written as float32 WAV.
# The oracle's LUFS is measured on the float32 files, which is what sp-analyze reads.
CASE1 = """
import json, os, sys
import numpy as np, soundfile as sf
sys.path.insert(0, sys.argv[1])
import dsp, run_all
rng = np.random.default_rng(11)
a = run_all.multisine(2000, 4000, -20, 8.0, rng=rng)[0]
b = run_all.multisine(2000, 4000, -20, 8.0, rng=rng)[0]
lufs = {}
for name, x in (("a", a), ("b", b), ("master", a + b)):
    path = os.path.join(sys.argv[2], name + ".wav")
    sf.write(path, x.astype(np.float32), run_all.FS, subtype="FLOAT")
    y, fs = sf.read(path, dtype="float64", always_2d=True)
    lufs[name] = float(dsp.integrated_lufs(y, fs))
print(json.dumps(lufs))
"""


def tools_call(port: int, token: str, name: str, arguments: dict) -> tuple[dict, float]:
    """structuredContent of one tools/call, and its wall time in seconds."""
    t = time.monotonic()
    result = rpc(port, token, "tools/call", {"name": name, "arguments": arguments}, timeout=40)["result"]
    return result["structuredContent"], time.monotonic() - t


def start_hub(hubd: str, run_dir: str, label: str, *flags: str) -> tuple[Proc, int | None, str]:
    """sp-hubd with a fresh token file in its own directory under run_dir."""
    hub_dir = os.path.join(run_dir, label)
    os.makedirs(hub_dir)
    token = secrets.token_hex(32)
    token_file = os.path.join(hub_dir, "token")
    with open(os.open(token_file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
        f.write(token + "\n")
    hub = Proc(label, [hubd, "--dir", os.path.join(hub_dir, "discovery"), "--token", token_file, "--label", label,
                       *flags], run_dir)
    up = hub.wait_for(lambda l: l.get("ev") == "listening", 10)
    return hub, (up[1]["port"] if up else None), token


def wait_reporters(port: int, token: str, n: int, timeout: float = 10) -> bool:
    """True once sp_status lists n tracks, the master included."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if len(tools_call(port, token, "sp_status", {})[0]["tracks"]) == n:
            return True
        time.sleep(0.1)
    return False


def replay_from_example(path: str) -> None:
    with open(EXAMPLE) as f:
        msg = json.load(f)
    with open(path, "w") as f:
        json.dump({k: msg[k] for k in ("metrics", "frames", "cells_f32le_b64")}, f)


def replay_from_wav(analyze: str, wav: str, path: str) -> dict:
    """sp-analyze's metrics and cells for `wav`, as a replay file. Cells come back on the bands_db scale."""
    out = json.loads(subprocess.run([analyze, "--cells", wav], capture_output=True, text=True, check=True).stdout)
    # bands_db is AES17 dB, where a full-scale sine reads 0 dB at mean square 0.5. Halving undoes that,
    # since window_result cells carry mean square.
    powers = [10 ** (db / 10) / 2 for row in out["cells_db"] for db in row]
    metrics = {k: out[k] for k in ("lufs", "true_peak_db", "crest_factor_db", "phase_correlation", "stereo_width_db",
                                   "balance_db", "bands_db", "tonal_db")}
    with open(path, "w") as f:
        json.dump({"metrics": metrics, "frames": len(out["cells_db"]),
                   "cells_f32le_b64": base64.b64encode(struct.pack(f"<{len(powers)}f", *powers)).decode()}, f)
    return metrics


def replay_random(path: str, seed: int, frames: int = 375) -> None:
    """45 kB of cells (375 frames of 30 float32), the size of an 8 s window, with the example's metrics."""
    with open(EXAMPLE) as f:
        metrics = json.load(f)["metrics"]
    rng = random.Random(seed)
    powers = [rng.uniform(1e-6, 1e-3) for _ in range(frames * 30)]
    with open(path, "w") as f:
        json.dump({"metrics": metrics, "frames": frames,
                   "cells_f32le_b64": base64.b64encode(struct.pack(f"<{len(powers)}f", *powers)).decode()}, f)


def case1(args, run_dir: str) -> tuple[dict[str, str], dict]:
    """Replay files for both noises and the master, and the oracle's LUFS of each."""
    wav_dir = os.path.join(run_dir, "case1")
    os.makedirs(wav_dir)
    python = os.path.join(args.venv, "bin", "python")
    oracle = json.loads(subprocess.run([python, "-c", CASE1, ORACLE, wav_dir], capture_output=True, text=True,
                                       check=True).stdout)
    replays = {}
    for name in ("a", "b", "master"):
        replays[name] = os.path.join(wav_dir, name + ".replay.json")
        replay_from_wav(args.analyze, os.path.join(wav_dir, name + ".wav"), replays[name])
    with open(os.path.join(run_dir, "oracle-lufs.json"), "w") as f:
        json.dump(oracle, f, indent=1)
    return replays, oracle


def start_fakes(run_dir: str, label: str, port: int, token: str, replays: dict[str, str] | None) -> list[Proc]:
    def extra(key: str) -> list[str]:
        return ["--replay", replays[key]] if replays else []
    fakes = [faketrack(run_dir, f"{label}-{key}", port, token, "--uid", str(_uuid(label, key)), "--name", name,
                       *extra(key)) for name, key in CASE1_TRACKS.items()]
    fakes.append(faketrack(run_dir, f"{label}-master", port, token, "--name", "Master", "--role", "master",
                           *extra("master")))
    return fakes


def _uuid(label: str, key: str) -> uuid.UUID:
    return uuid.uuid5(uuid.NAMESPACE_URL, f"sp-measure/{label}/{key}")


def stopped_checks(port: int, token: str, hub: Proc) -> list[tuple[str, bool, str]]:
    got, took = tools_call(port, token, "sp_measure", {"wait_s": 20})
    status, _ = tools_call(port, token, "sp_status", {})
    with open(os.path.join(os.path.dirname(hub.log.name), "sp_measure.stopped.json"), "w") as f:
        json.dump(got, f, indent=2)
    armed = hub.count(lambda l: l.get("ev") == "window_armed")
    return [("stopped: sp_measure answers at once with waiting_for_playback, ask_user_to_play_loop and the prompt",
             got["phase"] == "waiting_for_playback" and got["next_action"] == "ask_user_to_play_loop"
             and got.get("user_prompt") == PLAY_PROMPT and took < 1.0,
             f"{took * 1000:.0f} ms, {got}"),
            ("stopped: sp_status relays the same user_prompt", status.get("user_prompt") == PLAY_PROMPT,
             f"user_prompt {status.get('user_prompt')!r}"),
            ("stopped: no window armed", armed == 0, f"{armed} window_armed lines")]


def playing_checks(port: int, token: str, hub: Proc, fakes: list[Proc], oracle: dict | None) -> list[tuple[str, bool, str]]:
    checks = []
    run_dir = os.path.dirname(hub.log.name)
    t0 = time.monotonic()
    first, took = tools_call(port, token, "sp_measure", {"wait_s": 3})
    progress = first.get("progress", {})
    checks.append(("playing: wait_s 3 comes back measuring, with wait and progress over 3 reporters",
                   first["phase"] == "measuring" and first["next_action"] == "wait" and 2.9 <= took <= 3.5
                   and progress.get("tracks_expected") == 3 and 0 < progress.get("fraction", 0) < 1,
                   f"{took:.2f} s, {first}"))
    got, _ = tools_call(port, token, "sp_measure", {"wait_s": 20})
    total = time.monotonic() - t0
    for name, reply in (("measuring", first), ("ready", got)):
        with open(os.path.join(run_dir, f"sp_measure.{name}.json"), "w") as f:
            json.dump(reply, f, indent=2)
    snap = got.get("snapshot", {})
    names = sorted(t["name"] for t in snap.get("tracks", []))
    warnings = [w["code"] for w in got.get("warnings", [])]
    checks.append(("playing: the next call collects snap_001 with both tracks, the warning and no masking alerts",
                   got["phase"] == "ready" and snap.get("snapshot_id") == "snap_001"
                   and names == sorted(f"{n} 1" for n in CASE1_TRACKS) and snap.get("masking_alerts") == []
                   and warnings == ["masking_unverified_host"],
                   f"phase {got['phase']}, next_action {got['next_action']}, snapshot {snap.get('snapshot_id')}, "
                   f"tracks {names}, masking_alerts {snap.get('masking_alerts')}, warnings {warnings}"))
    starts = {f.name: [l["start_sample"] for _, l in f.lines if l.get("ev") == "armed"] for f in fakes}
    first_starts = {s[0] for s in starts.values() if s}
    checks.append(("playing: every fake was armed once, on the same start sample",
                   len(first_starts) == 1 and all(len(s) == 1 for s in starts.values()), f"{starts}"))
    checks.append((f"playing: the snapshot came within 1 s of the {DESIGN_S} s design time",
                   total <= DESIGN_S + 1.0, f"{total:.2f} s from the first call"))
    replied = [l for _, l in hub.lines if l.get("ev") == "mcp" and l.get("snapshot") == 1 and "reply_after_snapshot_ms" in l]
    checks.append(("playing: the hub replied 100 ms or less after the snapshot",
                   bool(replied) and replied[0]["reply_after_snapshot_ms"] <= 100,
                   f"{[l['reply_after_snapshot_ms'] for l in replied]}"))
    again, took = tools_call(port, token, "sp_measure", {})
    checks.append(("playing: a third call returns snap_001 at once",
                   again.get("snapshot", {}).get("snapshot_id") == "snap_001" and took < 0.5, f"{took * 1000:.0f} ms"))
    if oracle:
        lufs = {t["name"]: t["metrics"]["lufs"] for t in snap.get("tracks", [])}
        want = {f"{n} 1": oracle[k] for n, k in CASE1_TRACKS.items()}
        want_master = oracle["master"]
        got_master = snap.get("master", {}).get("lufs")
        ok = (all(n in lufs and abs(lufs[n] - v) <= 0.1 for n, v in want.items()) and got_master is not None
              and abs(got_master - want_master) <= 0.1)
        checks.append(("case 1: both tracks' and the master's LUFS within 0.1 LU of the oracle", ok,
                       f"snapshot {lufs}, master {got_master}; oracle {want}, master {want_master:.3f}"))
        checks.append(("case 1: mix_check ok, as the master is the sum of the tracks",
                       snap.get("mix_check", {}).get("status") == "ok", f"{snap.get('mix_check')}"))
    return checks


def claude(run_dir: str, name: str, port: int, token: str, prompt: str) -> tuple[int, str]:
    with open(os.path.join(VERIFY, "mcp", "config.json.tmpl")) as f:
        config = string.Template(f.read()).substitute(url=f"http://127.0.0.1:{port}/mcp", token=token)
    config_file = os.path.join(run_dir, f"mcp-{name}.json")
    with open(config_file, "w") as f:
        f.write(config)
    argv = ["claude", "-p", "--strict-mcp-config", "--mcp-config", config_file, "--allowedTools",
            "mcp__sp__sp_measure", "--", prompt]
    out = subprocess.run(argv, capture_output=True, text=True, timeout=600, cwd=run_dir)
    with open(os.path.join(run_dir, f"claude-{name}.txt"), "w") as f:
        f.write(f"$ {' '.join(argv)}\n\n{out.stdout}\n--- stderr ---\n{out.stderr}")
    return out.returncode, out.stdout.replace("−", "-")   # U+2212 MINUS SIGN, which the number regexes would miss


def claude_checks(args, run_dir: str, replays: dict[str, str], oracle: dict, stopped: tuple[int, str]) -> list:
    checks = []
    hub, port, token = start_hub(args.hubd, run_dir, "hub-claude", "--transport", "playing")
    fakes = start_fakes(run_dir, "claude", port, token, replays)
    try:
        if not wait_reporters(port, token, 3):
            return [("Claude Code: 3 reporters connected", False, "sp_status never listed 3")]
        code, reply = claude(run_dir, "measure", port, token,
                             "Use the sp tools. Call sp_measure with wait_s 25, and call it again for as long as its "
                             "next_action is wait, until a reply holds a snapshot. Then reply with the snapshot_id, each "
                             "track's name with its lufs to two decimals, and the code of every warning.")
        snaps = [l["snapshot"] for _, l in hub.lines if l.get("ev") == "snapshot"]
        sid = f"snap_{snaps[0]:03d}" if snaps else None
        numbers = [float(n) for n in re.findall(r"[-+]?\d+\.\d+", reply)]
        lufs_ok = all(any(abs(x - oracle[k]) <= 0.1 for x in numbers) for k in CASE1_TRACKS.values())
        calls = hub.count(lambda l: l.get("ev") == "mcp" and l.get("tool") == "sp_measure")
        checks.append(("Claude Code reports the snapshot id, both tracks' LUFS within 0.1 LU of the oracle, and the warning",
                       code == 0 and sid is not None and sid in reply and lufs_ok and "masking_unverified_host" in reply
                       and all(n in reply for n in CASE1_TRACKS),
                       f"exit {code}, {calls} sp_measure calls, hub snapshot {sid}, oracle a {oracle['a']:.3f} "
                       f"b {oracle['b']:.3f}, reply {reply.strip()!r}"))
    finally:
        for f in fakes:
            f.stop()
        hub.stop()
    code, reply = stopped
    checks.append(("Claude Code relays the user_prompt with the transport stopped", code == 0 and PLAY_PROMPT in reply,
                   f"exit {code}, reply {reply.strip()!r}"))
    return checks


def live(args, run_dir: str) -> list[tuple[str, bool, str]]:
    replays, oracle = (case1(args, run_dir) if args.case1 else (None, None))
    if not replays:
        replays = {k: os.path.join(run_dir, "example.replay.json") for k in ("a", "b", "master")}
        replay_from_example(replays["a"])
    checks = []
    stopped_reply = None

    hub, port, token = start_hub(args.hubd, run_dir, "hub-stopped")
    fakes = start_fakes(run_dir, "stopped", port, token, replays)
    try:
        if port is None or not wait_reporters(port, token, 3):
            return [("stopped hub with 3 reporters", False, f"port {port}")]
        checks += stopped_checks(port, token, hub)
        if args.clients:
            stopped_reply = claude(run_dir, "stopped", port, token,
                                   "Use the sp tools. Call sp_measure once with wait_s 5. If the reply has a "
                                   "user_prompt, quote it exactly, word for word.")
    finally:
        for f in fakes:
            f.stop()
        hub.stop()

    hub, port, token = start_hub(args.hubd, run_dir, "hub-playing", "--transport", "playing", "--tempo", "120",
                                 "--loop-bars", "4")
    fakes = start_fakes(run_dir, "playing", port, token, replays)
    try:
        if port is None or not wait_reporters(port, token, 3):
            return checks + [("playing hub with 3 reporters", False, f"port {port}")]
        checks += playing_checks(port, token, hub, fakes, oracle)
    finally:
        for f in fakes:
            f.stop()
        hub.stop()

    if args.clients:
        checks += claude_checks(args, run_dir, replays, oracle, stopped_reply)
    return checks


def perf(args, run_dir: str) -> list[tuple[str, bool, str]]:
    replays = [os.path.join(run_dir, f"random{i}.replay.json") for i in range(2)]
    for i, path in enumerate(replays):
        replay_random(path, seed=i)
    hub, port, token = start_hub(args.hubd, run_dir, "hub-perf", "--transport", "playing", "--masking", "on")
    tracks = faketrack(run_dir, "tracks", port, token, "--count", "32", "--name", "Track", "--report-after-s", "1",
                       *[x for p in replays for x in ("--replay", p)])
    master = faketrack(run_dir, "master", port, token, "--name", "Master", "--role", "master", "--report-after-s", "1",
                       "--replay", replays[0])
    rows = []
    try:
        if port is None or not wait_reporters(port, token, 33):
            return [("33 reporters connected", False, f"port {port}")]
        for n in range(5):
            got, took = tools_call(port, token, "sp_measure", {"wait_s": 25, "fresh": True})
            replied_at = time.clock_gettime(time.CLOCK_MONOTONIC)   # the clock faketrack stamps "reported" with
            sid = got.get("snapshot", {}).get("snapshot_id")
            if not sid:
                rows.append({"run": n + 1, "snapshot": None, "reply": got})
                break
            number = int(sid.removeprefix("snap_"))
            window = hub.wait_for(lambda l: l.get("ev") == "snapshot" and l["snapshot"] == number, 5)[1]
            logged = hub.wait_for(lambda l: l.get("ev") == "mcp" and l.get("snapshot") == number
                                  and "reply_after_snapshot_ms" in l, 5)
            reported = []
            deadline = time.monotonic() + 5
            while len(reported) < 33 and time.monotonic() < deadline:
                reported = [l["t"] for f in (tracks, master) for _, l in list(f.lines)
                            if l.get("ev") == "reported" and l["window"] == window["window"]]
                time.sleep(0.05)
            rows.append({"run": n + 1, "snapshot": sid, "alerts": window["masking_alerts"],
                         "ingest_cpu_ms": window["ingest_cpu_ms"],
                         "reply_after_snapshot_ms": logged[1]["reply_after_snapshot_ms"] if logged else None,
                         "results_seen": len(reported),
                         "last_result_to_reply_ms": (replied_at - max(reported)) * 1000 if reported else None,
                         "call_s": took})
    finally:
        tracks.stop()
        master.stop()
        hub.stop()
    with open(os.path.join(run_dir, "perf.json"), "w") as f:
        json.dump(rows, f, indent=1)

    def spread(key: str) -> str:
        v = [r[key] for r in rows]
        return f"median {statistics.median(v):.2f}, min {min(v):.2f}, max {max(v):.2f} over {len(v)} windows"
    ok_rows = len(rows) == 5 and all(r["snapshot"] and r["results_seen"] == 33 for r in rows)
    masking = hub.wait_for(lambda l: l.get("ev") == "listening", 0)
    return [("5 windows of 33 reporters, each a snapshot, with masking on",
             ok_rows and masking is not None and masking[1]["masking_verified"] is True,
             f"{[r['snapshot'] for r in rows]}, masking_verified {masking[1].get('masking_verified') if masking else None}"),
            ("hub thread time to ingest 33 results of 45 kB stays under 30 ms",
             ok_rows and max(r["ingest_cpu_ms"] for r in rows) < 30, spread("ingest_cpu_ms") + " ms"),
            ("sp_measure replies within 100 ms of the last window result (hub log)",
             ok_rows and all(r["reply_after_snapshot_ms"] is not None and r["reply_after_snapshot_ms"] <= 100 for r in rows),
             f"{[r['reply_after_snapshot_ms'] for r in rows]} ms"),
            ("sp_measure replies within 100 ms of the last window result (fake's send to client's receipt)",
             ok_rows and max(r["last_result_to_reply_ms"] for r in rows) <= 100, spread("last_result_to_reply_ms") + " ms")]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--hubd", required=True)
    ap.add_argument("--case1", action="store_true", help="replay spike #5 masking case 1 and check LUFS against the oracle")
    ap.add_argument("--analyze", help="sp-analyze, for --case1")
    ap.add_argument("--venv", help="the oracle's venv (tools/dsp-oracle/make_venv.py), for --case1")
    ap.add_argument("--clients", action="store_true", help="also run Claude Code. Needs --case1")
    ap.add_argument("--perf", action="store_true")
    args = ap.parse_args()
    if args.case1 and not (args.analyze and args.venv):
        ap.error("--case1 needs --analyze and --venv")
    if args.clients and not args.case1:
        ap.error("--clients needs --case1")

    run_dir = os.path.join(RUNS, "mcp_measure", time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()) + ("-perf" if args.perf else ""))
    os.makedirs(run_dir)
    checks = perf(args, run_dir) if args.perf else live(args, run_dir)

    with open(os.path.join(run_dir, "checks.jsonl"), "w") as f:
        for name, ok, detail in checks:
            f.write(json.dumps({"check": name, "ok": ok, "detail": detail}) + "\n")
    for name, ok, detail in checks:
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}")
    print(f"evidence: {run_dir}")
    return 0 if checks and all(ok for _, ok, _ in checks) else 1


if __name__ == "__main__":
    sys.exit(main())
