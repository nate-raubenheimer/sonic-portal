"""P20's live check: REAPER renders the oracle's drum, bass and pad loop, and `sp-analyze --cells` gives the
spike #5 oracle's cell matrix for that render.

The loop (tools/dsp-oracle, 32 s, 48 kHz float) is one item on one track with no FX, rendered offline. Pass
means the same number of 4096-point frames on both sides, and every cell the oracle reads above -90 dB within
0.05 dB. gain=0.5 renders the item 6.02 dB down, so the cells must follow the render, not the source file.

SP_WT names the checkout whose build/ holds sp-analyze, the golden venv (ctest -R golden) and loop.wav.

Host: REAPER with no plug-in loaded. Run:

  SP_WT=$PWD verify/reaper/run.sh oracle_cells [gain=0.5]
"""
import json
import os
import subprocess

from checks import Check, Scenario, Track

WT = os.environ["SP_WT"]
SP_ANALYZE = os.path.join(WT, "build/core/sp-analyze")
VENV_PY = os.path.join(WT, "build/golden/venv/bin/python")
ORACLE = os.path.join(WT, "tools/dsp-oracle")
LOOP = os.path.join(WT, "build/golden/wav/loop.wav")

# dsp.fine_frames is the oracle's C2 cell matrix: Hann 4096 at 48 kHz, hop N/4, 30 cells, channel-averaged
# mean square. band_db puts it on sp-analyze's AES17 dB scale.
ORACLE_CELLS = """
import json, sys
import soundfile as sf
sys.path.insert(0, sys.argv[1])
import dsp
x, fs = sf.read(sys.argv[2], dtype="float64", always_2d=True)
print(json.dumps({"fs": int(fs), "frames": int(x.shape[0]), "cells_db": dsp.band_db(dsp.fine_frames(x, fs)).tolist()}))
"""

VARIANTS = [{"gain": 1.0}, {"gain": 0.5}]


def scenario(gain: float = 1.0) -> Scenario:
    def checks(run):
        render = run.path("render.wav")
        if not os.path.exists(render):
            return [Check("render exists", False, render)]
        cpp = json.loads(subprocess.run([SP_ANALYZE, "--cells", render], capture_output=True, text=True,
                                        check=True).stdout)
        ora = json.loads(subprocess.run([VENV_PY, "-c", ORACLE_CELLS, ORACLE, render], capture_output=True,
                                        text=True, check=True).stdout)
        with open(run.path("sp-analyze-cells.json"), "w") as f:
            json.dump(cpp, f)
        with open(run.path("oracle-cells.json"), "w") as f:
            json.dump(ora, f)
        a, b = cpp["cells_db"], ora["cells_db"]
        out = [Check("render is the whole loop at 48 kHz", ora["fs"] == 48000 and ora["frames"] >= 32 * 48000,
                     f"{ora['frames']} frames at {ora['fs']} Hz"),
               Check("same cell frames as the oracle, 30 cells each",
                     len(a) == len(b) and all(len(r) == 30 for r in a + b),
                     f"sp-analyze {len(a)} frames, oracle {len(b)}, hop {cpp['cell_hop']}")]
        if len(a) != len(b):
            return out
        gaps = [(abs(x - y), f, k) for f, (ra, rb) in enumerate(zip(a, b)) for k, (x, y) in enumerate(zip(ra, rb))
                if y > -90.0]
        worst = max(gaps)
        loudest = max(max(r) for r in a)
        out.append(Check("every cell above -90 dB within 0.05 dB of the oracle", worst[0] <= 0.05,
                         f"{len(gaps)} cells, worst {worst[0]:.2e} dB at frame {worst[1]} cell {worst[2]}, "
                         f"loudest {loudest:.4f} dB"))
        return out

    return Scenario([Track("Oracle loop", media=LOOP, gain=gain)], steps=[{"act": "render", "after": 1}], checks=checks)
