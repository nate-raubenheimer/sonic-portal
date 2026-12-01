#!/usr/bin/env python3
"""The scenario contract and pass predicates of the Sonic Portal verification kit.

A scenario is a module in verify/scenarios/ that defines VARIANTS (a list of parameter dicts) and
scenario(**params) -> Scenario. verify/reaper/gen.py turns a Scenario into a REAPER project and a
driver step list. After REAPER quits, this module loads each variant's evidence into a Run and
evaluates the scenario's checks plus the kit's own. "Pnn" in a scenario's docstring names the phase
of docs/plan/m1.md whose box it ticks.

verify/reaper/run.sh starts `checks.py hooks` beside REAPER and `checks.py evaluate` after it.
Scenario hooks therefore run in the hooks process, and state they share, such as a wirehub process,
lives there and not in the evaluate process.

usage:
  checks.py evaluate <run-dir>               print the pass table, write checks.jsonl, exit 1 on a failure
  checks.py hooks <variant-dir> <reaper-pid> answer the driver's handshakes while REAPER runs
  checks.py auhost <run-dir>                 evaluate an AU host run written by verify/auhost/run.sh
"""
from __future__ import annotations

import array
import glob
import importlib.util
import json
import math
import os
import struct
import subprocess
import sys
import time
from dataclasses import dataclass, field
from typing import Callable

VERIFY = os.path.dirname(os.path.abspath(__file__))
RUNS = os.environ.get("SP_VERIFY_RUNS", os.path.join(VERIFY, "runs"))
# The plug-ins write <pid>-<role>-<format>-<n>.jsonl here, but only while
# ~/Library/Caches/SonicPortal/debug-log exists. run.sh creates that switch for the run.
LOG_DIR = os.path.expanduser("~/Library/Logs/SonicPortal")


@dataclass(frozen=True)
class Check:
    name: str
    ok: bool
    detail: str = ""


@dataclass
class Track:
    name: str
    fx: list[str] = field(default_factory=list)  # REAPER FX names, inserted in order once the project loads
    media: str | None = None  # absolute path of a WAV item placed at 0 s
    gain: float = 1.0  # the item's linear volume
    rgb: tuple[int, int, int] | None = None


@dataclass
class Scenario:
    tracks: list[Track]
    master_fx: list[str] = field(default_factory=list)
    steps: list[dict] = field(default_factory=list)  # driver actions, see ACTIONS in verify/reaper/gen.py
    checks: Callable[[Run], list[Check]] = lambda run: []
    hooks: dict[str, Callable[[Run], list[Check]]] = field(default_factory=dict)  # handshake name -> checks
    bpm: float = 120.0
    beats: int = 4  # beats per bar, in quarter notes: 3 for 3/4
    timeout: float = 120.0  # seconds REAPER may run before the kit kills it


@dataclass
class Run:
    """The evidence of one variant: plugin event logs, driver log, and how REAPER exited."""

    dir: str
    events: list[dict]
    driver: list[dict]
    reaper: dict

    @classmethod
    def load(cls, variant_dir: str, live_pid: int | None = None) -> Run:
        # A live run reads the logs where the plugins are still writing them. Afterwards run.sh moves
        # them into logs/.
        pattern = os.path.join(LOG_DIR, f"{live_pid}-*.jsonl") if live_pid else os.path.join(variant_dir, "logs", "*.jsonl")
        return cls(variant_dir, _jsonl(sorted(glob.glob(pattern))), _jsonl([os.path.join(variant_dir, "driver.jsonl")]),
                   _json(os.path.join(variant_dir, "reaper.json")))

    def path(self, name: str) -> str:
        return os.path.join(self.dir, name)

    def instances(self, role: str | None = None, fmt: str | None = None) -> dict[str, list[dict]]:
        """Events per plugin instance id. An id is <role>-<format>-<n>, unique within one process."""
        out: dict[str, list[dict]] = {}
        for e in self.events:
            key = f"{e.get('pid', '')}:{e['id']}"
            r, f, _ = (e["id"].split("-") + ["", ""])[:3]
            if (role is None or r == role) and (fmt is None or f == fmt):
                out.setdefault(key, []).append(e)
        return out


def _jsonl(paths: list[str]) -> list[dict]:
    out = []
    for p in paths:
        if not os.path.exists(p):
            continue
        pid = os.path.basename(p).split("-", 1)[0]
        with open(p) as f:
            lines = f.read().splitlines()
        for line in lines:
            if line.strip():
                e = json.loads(line)
                e.setdefault("pid", pid)
                out.append(e)
    return out


def _json(path: str) -> dict:
    if not os.path.exists(path):
        return {}
    with open(path) as f:
        return json.load(f)


# Predicates. Each returns one Check, named for what a reader of the pass table needs to see.

def constructed(run: Run, role: str, fmt: str, count: int) -> Check:
    found = [i for i, evs in run.instances(role, fmt).items() if any(e["ev"] == "construct" for e in evs)]
    return Check(f"{count} {role} {fmt} constructed", len(found) == count, f"found {len(found)}: {sorted(found)}")


def prepared(run: Run, rate: float, block: int) -> Check:
    """Every constructed instance logged at least one prepare at this rate and maximum block size."""
    insts = run.instances()
    missing = sorted(i for i, evs in insts.items()
                     if not any(e["ev"] == "prepare" and e.get("rate") == rate and e.get("block") == block for e in evs))
    return Check(f"every instance prepared at {rate:g} Hz, {block}", bool(insts) and not missing,
                 f"{len(insts) - len(missing)}/{len(insts)} prepared; missing {missing}" if missing else f"{len(insts)} instances")


def destructed(run: Run) -> Check:
    insts = run.instances()
    leaked = sorted(i for i, evs in insts.items() if not any(e["ev"] == "destruct" for e in evs))
    return Check("every instance destructed", bool(insts) and not leaked, f"leaked {leaked}" if leaked else f"{len(insts)} instances")


def quit_cleanly(run: Run) -> Check:
    r = run.reaper
    # A missing reaper.json reads as timed out, so a run that never wrote one fails.
    ok = r.get("exit") == 0 and not r.get("timed_out", True)
    return Check("reaper quit cleanly", ok, f"exit {r.get('exit')}, timed out {r.get('timed_out')}, wall {r.get('wall_s')} s")


def driver_completed(run: Run) -> Check:
    """The driver ran every step, each step's own readback agreed, and it reached quit."""
    acts = [e for e in run.driver if e.get("ev") == "act"]
    failed = [f"{e.get('i')}:{e.get('act')} {e.get('error', '')}".strip() for e in acts if not e.get("ok")]
    quit_seen = any(e.get("ev") == "quit" for e in run.driver)
    failed += [f"driver error: {e.get('error')}" for e in run.driver if e.get("ev") == "driver_error"]
    return Check("driver ran every step", bool(acts) and not failed and quit_seen,
                 f"{len(acts)} steps, failed {failed}, quit {quit_seen}")


def nulls(render: str, reference: str, ceiling_db: float = -120.0) -> Check:
    """The render equals the reference: same length, peak difference at or below ceiling_db dBFS."""
    name = f"render nulls against source (<= {ceiling_db:g} dBFS)"
    if not os.path.exists(render):
        return Check(name, False, f"no render at {render}")
    a, b = read_wav(render), read_wav(reference)
    if (a.rate, a.channels, len(a.samples)) != (b.rate, b.channels, len(b.samples)):
        return Check(name, False, f"shape differs: render {a.rate} Hz x{a.channels} {a.frames} frames, "
                                  f"source {b.rate} Hz x{b.channels} {b.frames} frames")
    peak = max((abs(x - y) for x, y in zip(a.samples, b.samples)), default=0.0)
    db = dbfs(peak)
    return Check(name, db <= ceiling_db, f"diff peak {db:.2f} dBFS, source peak {dbfs(max(map(abs, b.samples), default=0.0)):.2f} dBFS, "
                                         f"{a.frames} frames")


def dbfs(x: float) -> float:
    return -math.inf if x == 0 else 20 * math.log10(x)


# WAV. REAPER renders 32-bit float here, and the fixtures are 32-bit float. 16-bit PCM is read too.

@dataclass
class Wav:
    rate: int
    channels: int
    samples: array.array  # interleaved, full scale 1.0

    @property
    def frames(self) -> int:
        return len(self.samples) // self.channels


def read_wav(path: str) -> Wav:
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError(f"{path}: not a RIFF WAVE file")
    fmt, body, pos = None, None, 12
    while pos + 8 <= len(data):
        cid, size = data[pos:pos + 4], struct.unpack("<I", data[pos + 4:pos + 8])[0]
        chunk = data[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            tag, channels, rate = struct.unpack("<HHI", chunk[:8])
            bits = struct.unpack("<H", chunk[14:16])[0]
            if tag == 0xFFFE:  # WAVE_FORMAT_EXTENSIBLE: the real tag opens the subformat GUID
                tag = struct.unpack("<H", chunk[24:26])[0]
            fmt = (tag, channels, rate, bits)
        elif cid == b"data":
            body = chunk
        pos += 8 + size + (size & 1)
    if fmt is None or body is None:
        raise ValueError(f"{path}: missing fmt or data chunk")
    tag, channels, rate, bits = fmt
    if (tag, bits) == (3, 32):
        samples = array.array("f")
        samples.frombytes(body)
    elif (tag, bits) == (1, 16):
        pcm = array.array("h")
        pcm.frombytes(body)
        samples = array.array("f", (s / 32768.0 for s in pcm))
    else:
        raise ValueError(f"{path}: unsupported WAV format tag {tag}, {bits} bit")
    return Wav(rate, channels, samples)


def pink_noise(seconds: int = 20) -> str:
    """A stereo 48 kHz 32-bit float pink-noise fixture, made once with ffmpeg. The same signal as P02's check."""
    path = os.path.join(RUNS, "fixtures", f"pink-48k-{seconds}s.wav")
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        # Write to a pid-named file and rename, so a concurrent maker never reads a half-written fixture.
        tmp = path + f".{os.getpid()}.tmp.wav"
        # Two seeds give independent left and right channels, which strip_render needs to solve its 2x2 matrix.
        src = "anoisesrc=color=pink:sample_rate=48000:amplitude=0.25:seed={}:duration=" + str(seconds)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", src.format(1), "-f", "lavfi", "-i", src.format(2),
                        "-filter_complex", "[0][1]join=inputs=2:channel_layout=stereo", "-c:a", "pcm_f32le", tmp], check=True)
        os.replace(tmp, path)
    return path


# Scenarios and evaluation.

def load_scenario(name: str):
    path = os.path.join(VERIFY, "scenarios", name + ".py")
    if not os.path.exists(path):
        known = sorted(os.path.splitext(f)[0] for f in os.listdir(os.path.join(VERIFY, "scenarios")) if f.endswith(".py"))
        raise SystemExit(f"unknown scenario {name!r}; known: {', '.join(known)}")
    if VERIFY not in sys.path:
        sys.path.insert(0, VERIFY)
    spec = importlib.util.spec_from_file_location(f"scenarios.{name}", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(variant_dir: str) -> Scenario:
    meta = _json(os.path.join(variant_dir, "variant.json"))
    return load_scenario(meta["scenario"]).scenario(**meta["params"])


def evaluate_variant(variant_dir: str) -> list[Check]:
    run = Run.load(variant_dir)
    hooked = [Check(c["name"], c["ok"], c["detail"]) for c in _jsonl([os.path.join(variant_dir, "hook-checks.jsonl")])]
    return [quit_cleanly(run), driver_completed(run)] + hooked + build(variant_dir).checks(run)


def print_table(rows: list[tuple[str, Check]]) -> None:
    w = max([len("variant")] + [len(v) for v, _ in rows])
    n = max([len("check")] + [len(c.name) for _, c in rows])
    print(f"{'variant':<{w}}  {'check':<{n}}  result  detail")
    for v, c in rows:
        print(f"{v:<{w}}  {c.name:<{n}}  {'PASS' if c.ok else 'FAIL':<6}  {c.detail[:160]}")
    fails = sum(not c.ok for _, c in rows)
    print(f"\n{len(rows) - fails} pass, {fails} fail")


def evaluate(run_dir: str) -> int:
    rows = []
    for variant in sorted(d for d in os.listdir(run_dir) if os.path.isfile(os.path.join(run_dir, d, "variant.json"))):
        rows += [(variant, c) for c in evaluate_variant(os.path.join(run_dir, variant))]
    with open(os.path.join(run_dir, "checks.jsonl"), "w") as f:
        for v, c in rows:
            f.write(json.dumps({"variant": v, "check": c.name, "ok": c.ok, "detail": c.detail}) + "\n")
    print_table(rows)
    print(f"evidence: {run_dir}")
    return 0 if rows and all(c.ok for _, c in rows) else 1


def hooks(variant_dir: str, reaper_pid: int) -> None:
    """Answer each handshake the driver opens: run the scenario's hook, record its checks, release the driver."""
    pending = dict(build(variant_dir).hooks)
    ctl = os.path.join(variant_dir, "ctl")
    while pending:
        for name in [n for n in pending if os.path.exists(os.path.join(ctl, n + ".ready"))]:
            try:
                checks = pending.pop(name)(Run.load(variant_dir, live_pid=reaper_pid))
            except Exception as e:  # a broken hook fails its check and still releases the driver, so REAPER still quits
                checks = [Check("hook raised", False, repr(e))]
            with open(os.path.join(variant_dir, "hook-checks.jsonl"), "a") as f:
                for c in checks:
                    f.write(json.dumps({"name": f"{name}: {c.name}", "ok": c.ok, "detail": c.detail}) + "\n")
            open(os.path.join(ctl, name + ".done"), "w").close()
        time.sleep(0.1)


def auhost(run_dir: str) -> int:
    """Checks for verify/auhost/run.sh: every requested instance constructed and prepared, out of process when asked."""
    meta = _json(os.path.join(run_dir, "auhost.json"))
    run = Run(run_dir, _jsonl(sorted(glob.glob(os.path.join(run_dir, "logs", "*.jsonl")))), [], {})
    tracks = sum(s.startswith("t:") for s in meta["specs"])
    masters = sum(s == "m" for s in meta["specs"])
    pids = sorted({str(e["pid"]) for e in run.events})
    checks = [constructed(run, "track", "au", tracks), constructed(run, "master", "au", masters), prepared(run, 48000, 512),
              destructed(run),
              Check("auhost exited cleanly", meta.get("exit") == 0 and not meta.get("timed_out"),
                    f"exit {meta.get('exit')}, timed out {meta.get('timed_out')}")]
    if meta.get("oop"):
        checks.append(Check("instances ran outside the host process", bool(pids) and str(meta["pid"]) not in pids,
                            f"auhost pid {meta['pid']}, plugin pids {pids}"))
    rows = [("auhost", c) for c in checks]
    with open(os.path.join(run_dir, "checks.jsonl"), "w") as f:
        for v, c in rows:
            f.write(json.dumps({"variant": v, "check": c.name, "ok": c.ok, "detail": c.detail}) + "\n")
    print_table(rows)
    print(f"evidence: {run_dir}")
    return 0 if all(c.ok for c in checks) else 1


if __name__ == "__main__":
    cmd, args = (sys.argv[1], sys.argv[2:]) if len(sys.argv) > 1 else ("", [])
    if cmd == "evaluate" and len(args) == 1:
        sys.exit(evaluate(args[0]))
    elif cmd == "hooks" and len(args) == 2:
        hooks(args[0], int(args[1]))
    elif cmd == "auhost" and len(args) == 1:
        sys.exit(auhost(args[0]))
    else:
        sys.exit(__doc__)
