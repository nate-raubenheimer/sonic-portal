"""Cases for the kit's pass predicates in verify/checks.py and the step validation in verify/reaper/gen.py.

ctest runs them as verify.checks (core/tests/verify/tests.cmake). No DAW is needed: the run.sh case
starts a fake REAPER that only sleeps. It needs bash and a POSIX process model. By hand, run either:

  cd verify && python3 -m unittest -v test_checks
  python3 -m pytest verify/test_checks.py -q
"""
import array
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import unittest

VERIFY = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [VERIFY, os.path.join(VERIFY, "reaper")]
import checks  # noqa: E402
import gen  # noqa: E402


def write_float_wav(path, samples, rate=48000, channels=2):
    body = array.array("f", samples).tobytes()
    fmt = struct.pack("<HHIIHH", 3, channels, rate, rate * channels * 4, channels * 4, 32)
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 4 + 8 + len(fmt) + 8 + len(body)) + b"WAVE")
        f.write(b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(body)) + body)


def write_logs(variant_dir, pid, events):
    os.makedirs(os.path.join(variant_dir, "logs"), exist_ok=True)
    by_id = {}
    for e in events:
        by_id.setdefault(e["id"], []).append(e)
    for iid, evs in by_id.items():
        with open(os.path.join(variant_dir, "logs", f"{pid}-{iid}.jsonl"), "w") as f:
            f.writelines(json.dumps(e) + "\n" for e in evs)


def lifecycle(iid):
    return [{"ev": "construct", "id": iid}, {"ev": "prepare", "id": iid, "rate": 48000, "block": 512, "non_realtime": False},
            {"ev": "destruct", "id": iid}]


class Construct(unittest.TestCase):
    def run_with(self, ids):
        d = tempfile.mkdtemp()
        write_logs(d, 4242, [e for i in ids for e in lifecycle(i)])
        return checks.Run.load(d)

    def test_all_four_tracks_constructed(self):
        run = self.run_with(["master-vst3-1"] + [f"track-vst3-{n}" for n in range(1, 5)])
        self.assertTrue(checks.constructed(run, "track", "vst3", 4).ok)
        self.assertTrue(checks.prepared(run, 48000, 512).ok)

    def test_missing_construct_fails(self):
        d = tempfile.mkdtemp()
        events = [e for i in ["master-vst3-1", "track-vst3-1", "track-vst3-2", "track-vst3-3"] for e in lifecycle(i)]
        events += [e for e in lifecycle("track-vst3-4") if e["ev"] != "construct"]  # prepared, never logged construct
        write_logs(d, 4242, events)
        run = checks.Run.load(d)
        self.assertFalse(checks.constructed(run, "track", "vst3", 4).ok)

    def test_other_format_does_not_count(self):
        run = self.run_with([f"track-au-{n}" for n in range(1, 5)])
        self.assertFalse(checks.constructed(run, "track", "vst3", 4).ok)

    def test_prepare_at_other_block_size_fails(self):
        d = tempfile.mkdtemp()
        write_logs(d, 4242, [{"ev": "construct", "id": "track-clap-1"},
                             {"ev": "prepare", "id": "track-clap-1", "rate": 48000, "block": 1024, "non_realtime": False}])
        self.assertFalse(checks.prepared(checks.Run.load(d), 48000, 512).ok)

    def test_instance_without_destruct_leaks(self):
        d = tempfile.mkdtemp()
        write_logs(d, 4242, lifecycle("master-au-1") + lifecycle("track-au-1")[:2])
        self.assertFalse(checks.destructed(checks.Run.load(d)).ok)


class Null(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        # 0.1 s of a stereo 1 kHz tone at -12 dBFS.
        self.signal = [0.25 * math.sin(2 * math.pi * 1000 * (n // 2) / 48000) for n in range(9600)]
        self.source = os.path.join(self.dir, "source.wav")
        write_float_wav(self.source, self.signal)

    def render(self, samples):
        path = os.path.join(self.dir, "render.wav")
        write_float_wav(path, samples)
        return path

    def test_identical_render_nulls(self):
        self.assertTrue(checks.nulls(self.render(self.signal), self.source).ok)

    def test_half_gain_render_does_not_null(self):
        check = checks.nulls(self.render([x * 0.5 for x in self.signal]), self.source)
        self.assertFalse(check.ok)
        self.assertIn("-18.06 dBFS", check.detail)  # the difference is the other half: 0.125 peak

    def test_difference_just_above_ceiling_fails(self):
        nudged = list(self.signal)
        nudged[100] += 2e-6  # about -114 dBFS
        self.assertFalse(checks.nulls(self.render(nudged), self.source).ok)

    def test_truncated_render_fails(self):
        self.assertFalse(checks.nulls(self.render(self.signal[:-2]), self.source).ok)

    def test_missing_render_fails(self):
        self.assertFalse(checks.nulls(os.path.join(self.dir, "absent.wav"), self.source).ok)


class Quit(unittest.TestCase):
    def test_exit_zero_passes(self):
        run = checks.Run(".", [], [], {"exit": 0, "timed_out": False, "wall_s": 4.2})
        self.assertTrue(checks.quit_cleanly(run).ok)

    def test_killed_after_timeout_fails(self):
        run = checks.Run(".", [], [], {"exit": 137, "timed_out": True, "wall_s": 120.1})
        self.assertFalse(checks.quit_cleanly(run).ok)

    def test_run_sh_kills_a_reaper_that_never_quits(self):
        """run.sh against a REAPER that ignores the driver: killed at the timeout, check fails, exit 1."""
        home = tempfile.mkdtemp()
        fake = os.path.join(home, "REAPER")
        with open(fake, "w") as f:
            f.write("#!/bin/bash\nexec sleep 600\n")
        os.chmod(fake, 0o755)
        cfg = os.path.join(home, "cfg")
        os.makedirs(cfg)
        with open(os.path.join(cfg, "reaper-vstplugins_arm64.ini"), "w") as f:
            f.write("[vstcache]\nSP_Track.vst3=0,0{0,SP Track (Sonic Portal)\n")  # marks the config warm
        runs = os.path.join(home, "runs")
        # A temporary HOME keeps the lock, the debug-log switch and the log directory off the real ones.
        env = dict(os.environ, HOME=home, SP_REAPER=fake, SP_VERIFY_CFG=cfg, SP_VERIFY_RUNS=runs, SP_VERIFY_TIMEOUT="2")
        proc = subprocess.run(["bash", os.path.join(VERIFY, "reaper", "run.sh"), "load", "fmt=vst3"], env=env,
                              capture_output=True, text=True, timeout=60)
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
        latest = os.path.join(runs, "load", "latest")
        with open(os.path.join(latest, "checks.jsonl")) as f:
            rows = [json.loads(line) for line in f]
        quit_row = next(r for r in rows if r["check"] == "reaper quit cleanly")
        self.assertFalse(quit_row["ok"])
        with open(os.path.join(latest, "fmt=vst3", "reaper.json")) as f:
            reaper = json.load(f)
        self.assertTrue(reaper["timed_out"])
        with self.assertRaises(ProcessLookupError):
            os.kill(reaper["pid"], 0)
        self.assertFalse(os.path.exists(os.path.join(home, "Library", "Caches", "SonicPortal", "verify.lock")))


class Gen(unittest.TestCase):
    def test_unknown_action_is_rejected_before_reaper_starts(self):
        with self.assertRaises(SystemExit):
            gen.validate([{"act": "insert_fx", "track": 0, "fx": "VST3:SP Track"}, {"act": "teleport"}])

    def test_missing_key_is_rejected(self):
        with self.assertRaises(SystemExit):
            gen.validate([{"act": "rename", "track": 0}])


if __name__ == "__main__":
    unittest.main()
