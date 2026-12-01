"""P28's live check: SP Track ramps host automation over 20 ms, in REAPER's offline render.

A constant 0.25 signal is rendered through SP Track while a level envelope holds -12 dB, steps to
0 dB at 2 s, steps to -24 dB at 4 s, then rises linearly to +6 dB from 6 s to 8 s. With a constant
input the render is the gain curve itself. The checks:

- each plateau sits at its level, so the envelope reached the plug-in at all;
- no sample-to-sample step exceeds the step of a 20 ms linear ramp across the largest jump;
- the step at 2 s takes 960 samples (20 ms) with an equal step on every sample, so a longer ramp
  cannot pass for a 20 ms one.

`fx=js` automates REAPER's "JS: Volume Adjustment" instead, which ramps over one block (512 samples
here). It must fail the step and duration checks, which proves they can fail. Its plateaus miss too,
by 0.04 dB per 12 dB, because it scales by 2^(dB/6).

Host: REAPER, one launch per format. Needs numpy. Run: verify/reaper/run.sh automation [fmt=vst3|au|clap] [fx=js]
"""
import array
import math
import os
import struct

import numpy as np

from checks import RUNS, Check, Scenario, Track, constructed, prepared
from scenarios.strip_render import PREFIX, RATE, frames, index, normalise

VARIANTS = [{"fmt": "vst3"}, {"fmt": "au"}, {"fmt": "clap"}]
DC = 0.25
SECONDS = 10
RAMP = round(0.020 * RATE)
# (seconds, dB): two points at one time make a step.
ENVELOPE = [(0.0, -12.0), (2.0, -12.0), (2.0, 0.0), (4.0, 0.0), (4.0, -24.0), (6.0, -24.0), (8.0, 6.0)]
PLATEAUS = [(1.0, 1.9, -12.0), (3.0, 3.9, 0.0), (5.0, 5.9, -24.0), (8.5, 9.5, 6.0)]


def dc_fixture() -> str:
    """A stereo 48 kHz 32-bit float WAV holding DC for SECONDS."""
    path = os.path.join(RUNS, "fixtures", f"dc-{DC:g}-48k-{SECONDS}s.wav")
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        body = array.array("f", [DC] * (2 * RATE * SECONDS)).tobytes()
        fmt = struct.pack("<HHIIHH", 3, 2, RATE, RATE * 8, 8, 32)
        tmp = path + f".{os.getpid()}.tmp"
        with open(tmp, "wb") as f:
            f.write(b"RIFF" + struct.pack("<I", 4 + 8 + len(fmt) + 8 + len(body)) + b"WAVE")
            f.write(b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(body)) + body)
        os.replace(tmp, path)
    return path


def gain(db: float) -> float:
    return 10 ** (db / 20)


def scenario(fmt: str = "vst3", fx: str = "sp") -> Scenario:
    if fx == "js":
        # REAPER envelopes on a JSFX slider hold the slider value itself, here dB.
        plugin, param, to_norm = "JS: Volume Adjustment", 0, lambda db: db
    else:
        plugin, param, to_norm = PREFIX[fmt] + "SP Track", index(fmt, "level"), lambda db: normalise("level", db)
    steps = [{"act": "automate", "track": 0, "slot": 0, "param": param, "points": [[t, to_norm(db)] for t, db in ENVELOPE]},
             {"act": "render", "after": 1}]
    jumps = [abs(gain(b) - gain(a)) for (ta, a), (tb, b) in zip(ENVELOPE, ENVELOPE[1:]) if ta == tb]
    max_step = DC * max(jumps) / RAMP

    def checks(run):
        out = [constructed(run, "track", fmt, 1 if fx == "sp" else 0)]
        if fx == "sp":
            out.append(prepared(run, RATE, 512))
        try:
            y = frames(run.path("render.wav"))[:, 0]
        except (OSError, ValueError) as e:
            return out + [Check("render readable", False, str(e))]
        for start, end, db in PLATEAUS:
            got = 20 * math.log10(float(np.mean(y[int(start * RATE):int(end * RATE)])) / DC)
            out.append(Check(f"plateau {start:g}-{end:g} s at {db:+g} dB +/- 0.01", abs(got - db) <= 0.01, f"measured {got:+.4f} dB"))

        # Skip the first 0.1 s, where the plug-in ramps from its default to the envelope's first value.
        steps_abs = np.abs(np.diff(y[RATE // 10:]))
        # 0.1% over max_step allows for float32 rounding in the render.
        out.append(Check(f"no step above a 20 ms ramp's ({max_step:.3e})", float(steps_abs.max()) <= max_step * 1.001,
                         f"largest step {float(steps_abs.max()):.3e} at {(int(np.argmax(steps_abs)) + RATE // 10 + 1) / RATE:.4f} s"))

        # The step at 2 s: from the last sample at the old level to the first at the new one.
        seg = y[int(1.9 * RATE):int(2.2 * RATE)]
        lo, hi = DC * gain(-12), DC * gain(0)
        moving = np.nonzero((np.abs(seg - lo) > 1e-6) & (np.abs(seg - hi) > 1e-6))[0]
        if len(moving) == 0:
            return out + [Check("step at 2 s ramps over 960 samples", False, "no transition found")]
        first, last = int(moving[0]), int(moving[-1])
        length = last - first + 2  # samples from leaving lo to landing on hi, inclusive of the landing
        d = np.diff(seg[max(first - 1, 0):last + 2])
        even = len(d) > 0 and float(d.max() - d.min()) <= 1e-3 * float(d.mean())  # equal up to float32 rounding
        out.append(Check(f"step at 2 s ramps over {RAMP} samples, evenly", length == RAMP and even,
                         f"{length} samples, step {float(d.min()):.4e} to {float(d.max()):.4e}"))
        return out

    return Scenario([Track("Automated", fx=[plugin], media=dc_fixture())], steps=steps, checks=checks)
