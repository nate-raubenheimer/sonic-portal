"""P21's live check: REAPER renders the two stems of spike #5 masking case 1, and `sp-analyze --masking` on the two
renders gives the oracle's C2 `overlap_db` on the same files.

Case 1 is two independent 2-4 kHz noises at equal level, from the oracle's own signals (snapshot.masking_cases
writes them). Each variant renders one stem, one item on one track with no FX. The checks run on the stem=b
variants and pair each with the stem=a render. Pass means the same bands count on both sides and every band's
overlap is within 0.05 dB of the oracle. gain=0.5 renders stem b 6.02 dB down, which must turn case 1's high
alert (-0.34 dB) into case 10's medium one (-3.96 dB), so the overlap follows the render, not the source file.

SP_WT names the checkout whose build/ holds sp-analyze, the golden venv and build/golden/masking (ctest -R golden).

Host: REAPER with no plug-in loaded. Run every variant in one run, because the stem=b checks read the
stem=a,gain=1.0 render by its directory name. A key=value override renames that directory and fails
"both stems rendered".

  SP_WT=$PWD verify/reaper/run.sh masking_stems
"""
import json
import os
import subprocess

from checks import Check, Scenario, Track

WT = os.environ["SP_WT"]
SP_ANALYZE = os.path.join(WT, "build/core/sp-analyze")
VENV_PY = os.path.join(WT, "build/golden/venv/bin/python")
ORACLE = os.path.join(WT, "tools/dsp-oracle")
CASES = os.path.join(WT, "build/golden/masking")

# Writes case 1's two float32 signals as float WAV files for REAPER to place as media.
TO_WAV = """
import json, sys
import numpy as np, soundfile as sf
cases = json.load(open(sys.argv[1] + "/masking.json"))["cases"]
for ref, out in zip(cases[0]["tracks"], sys.argv[2:]):
    x = np.fromfile(sys.argv[1] + "/" + ref["file"], dtype="<f4").reshape(-1, ref["channels"])
    sf.write(out, x, cases[0]["fs"], subtype="FLOAT")
"""

# dsp.overlap_c2 per band on two files, with only these two tracks in the denominator. null where it is -inf.
ORACLE_OVERLAP = """
import json, sys
import numpy as np, soundfile as sf
sys.path.insert(0, sys.argv[1])
import dsp
fa, fb = (dsp.fine_frames(sf.read(p, dtype="float64", always_2d=True)[0], 48000) for p in sys.argv[2:4])
n = min(len(fa), len(fb))
_, parent = dsp.fine_edges()
v = dsp.overlap_c2(fa[:n], fb[:n], fa[:n] + fb[:n], parent)
print(json.dumps({"frames": n, "overlap_db": {b[0]: (float(x) if np.isfinite(x) else None) for b, x in zip(dsp.BANDS, v)}}))
"""

STEMS = {"a": os.path.join(CASES, "case1-a.wav"), "b": os.path.join(CASES, "case1-b.wav")}
VARIANTS = [{"stem": "a", "gain": 1.0}, {"stem": "b", "gain": 1.0}, {"stem": "b", "gain": 0.5}]


def scenario(stem: str = "a", gain: float = 1.0) -> Scenario:
    if not all(os.path.exists(p) for p in STEMS.values()):
        subprocess.run([VENV_PY, "-c", TO_WAV, CASES, STEMS["a"], STEMS["b"]], check=True)

    def checks(run):
        if stem == "a":
            return [Check("render exists", os.path.exists(run.path("render.wav")), run.path("render.wav"))]
        a = os.path.join(os.path.dirname(run.dir), "stem=a,gain=1.0", "render.wav")
        b = run.path("render.wav")
        if not (os.path.exists(a) and os.path.exists(b)):
            return [Check("both stems rendered", False, f"{a} {b}")]
        cpp = json.loads(subprocess.run([SP_ANALYZE, "--masking", a, b], capture_output=True, text=True,
                                        check=True).stdout)
        ora = json.loads(subprocess.run([VENV_PY, "-c", ORACLE_OVERLAP, ORACLE, a, b], capture_output=True,
                                        text=True, check=True).stdout)
        with open(run.path("sp-analyze-masking.json"), "w") as f:
            json.dump(cpp, f, indent=1)
        with open(run.path("oracle-masking.json"), "w") as f:
            json.dump(ora, f, indent=1)
        mine, theirs = cpp["pairs"][0]["overlap_db"], ora["overlap_db"]
        counted = [k for k, v in theirs.items() if v is not None]
        out = [Check("same cell frames as the oracle", cpp["frames"] == ora["frames"],
                     f"sp-analyze {cpp['frames']}, oracle {ora['frames']}"),
               Check("the same bands count for the pair", [k for k, v in mine.items() if v is not None] == counted,
                     f"{counted}")]
        if out[-1].ok and counted:
            gaps = {k: abs(mine[k] - theirs[k]) for k in counted}
            worst = max(gaps, key=gaps.get)
            out.append(Check("every counted band within 0.05 dB of the oracle", gaps[worst] <= 0.05,
                             f"upper_mid {mine['upper_mid_2k_4k']:.4f} dB vs oracle {theirs['upper_mid_2k_4k']:.4f}, "
                             f"worst {gaps[worst]:.2e} dB in {worst}"))
        # The noise starts at the 2 kHz band edge, so window leakage also gives mid_500_2k a weaker alert.
        alerts = cpp["alerts"]
        want, near = ("high", -0.34) if gain == 1.0 else ("medium", -3.96)
        top = alerts[0] if alerts else {}
        out.append(Check(f"the strongest alert is {want}, in upper_mid_2k_4k, near {near} dB",
                         top.get("band") == "upper_mid_2k_4k" and top.get("severity") == want
                         and abs(top.get("overlap_db", 0.0) - near) <= 0.05,
                         ", ".join(f"{a['band']} {a['severity']} {a['overlap_db']:.3f}" for a in alerts)))
        return out

    return Scenario([Track(f"Case 1 {stem}", media=STEMS[stem], gain=gain)], steps=[{"act": "render", "after": 1}],
                    checks=checks)
