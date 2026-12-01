"""Writes the golden fixtures that the C++ Analyzer must match: one entry per PASS row of results.txt.
ctest runs it as golden.export (core/tests/golden/tests.cmake), and the golden tests read its output.

Run: .venv/bin/python export_golden.py OUT_DIR      (exit code 1 if a fixture does not hold)

run_all.py attaches a fixture to every PASS row. This script reruns the oracle, writes each signal once
to OUT_DIR/signals/<sha256 prefix>.f32 (float32, little endian, channels interleaved), and writes
OUT_DIR/expected.json. It then proves the files on disk. It measures every signal file again through
METRICS, checks every entry with those values, and reruns ffmpeg and pyloudnorm on the files.

An entry in expected.json:
  id            "<section>/<check>", the row in results.txt. printed holds the row's other columns.
  measurements  [{metric, signals, fs, span, params, oracle}]. The oracle measured METRICS[metric] on the
                signal files, each cut to the samples [span[0], span[1]) when span is not null, with
                params as keyword arguments. oracle is a number, a list of numbers, or null.
  check         {kind, reference, source, lo, hi} plus the fields its kind needs:
                  each      measurement i against reference[i].
                  delta     for pairs[k] = [i, j], measurement j minus measurement i against reference[k].
                  spread    max minus min over all measurements, per element, against reference[0].
                  severity  measurement i, graded by thresholds (high, medium, low), is in reference[i].
                            null grades as none.
                A value passes when lo <= value - reference <= hi for every element (only the indices in
                elements, when present). A scalar reference applies to every element. null matches only
                null. source is analytic, ffmpeg, pyloudnorm, design (the spike's expected severity), or
                invariance (two oracle readings that must agree).
"""
import hashlib
import json
import math
import os
import shutil
import sys
import tempfile
import time

import numpy as np
import soundfile as sf

import dsp
import run_all

EDGES = [(lo, hi) for _, lo, hi in dsp.BANDS]
SAME = 1e-3        # largest change allowed between the float64 signal and its float32 file
_frames = {}


def band_frames(x, fs, n_fft):
    key = (id(x), fs, n_fft)
    if key not in _frames:
        _frames[key] = dsp.fft_band_frames(x, fs, EDGES, n_fft)
    return _frames[key]


def band_db(xs, fs, band=None):
    v = dsp.band_db(dsp.band_powers_fft(xs[0], fs))
    return v if band is None else v[band]


def band_db_window(xs, fs, n_fft, start, end):
    frames, starts, n = band_frames(xs[0], fs, n_fft)
    return dsp.band_db(dsp.window_mean(frames, starts, n, start, end))


def short_term_series(xs, fs, t_end_s=None):
    t, S = dsp.short_term_series(xs[0], fs)
    return S if t_end_s is None else S[[int(np.argmin(np.abs(t - te))) for te in t_end_s]]


METRICS = {
    "integrated_lufs": lambda xs, fs: dsp.integrated_lufs(xs[0], fs),
    "short_term_lufs": lambda xs, fs: dsp.short_term_lufs(xs[0], fs),
    "short_term_series": short_term_series,
    "true_peak_db": lambda xs, fs: dsp.true_peak_db(xs[0], fs, "flat4"),
    "crest_factor_db": lambda xs, fs: dsp.crest_factor_db(xs[0], fs),
    "phase_correlation": lambda xs, fs: dsp.phase_correlation(xs[0]),
    "stereo_width_db": lambda xs, fs: dsp.stereo_width_db(xs[0]),
    "balance_db": lambda xs, fs: dsp.balance_db(xs[0], fs),
    "band_db": band_db,
    "band_total_db": lambda xs, fs: dsp.band_db(dsp.band_powers_fft(xs[0], fs).sum()),
    "tonal_db": lambda xs, fs: dsp.tonal_db(dsp.band_powers_fft(xs[0], fs)),
    "band_db_window": band_db_window,
    "masking_c2": lambda xs, fs: run_all.masking_scores(xs)["C2"][0],
}


def plain(v):
    """JSON-ready copy: arrays become lists, and infinities and NaN become null."""
    if isinstance(v, (list, tuple, np.ndarray)):
        return [plain(e) for e in v]
    if v is None or isinstance(v, str):
        return v
    if isinstance(v, (int, np.integer)):
        return int(v)
    v = float(v)
    return v if math.isfinite(v) else None


def differs(a, b):
    """Largest absolute difference between two plain values. inf when their shapes or nulls differ."""
    if isinstance(a, list) or isinstance(b, list):
        if not (isinstance(a, list) and isinstance(b, list) and len(a) == len(b)):
            return math.inf
        return max((differs(x, y) for x, y in zip(a, b)), default=0.0)
    if a is None or b is None:
        return 0.0 if a is b else math.inf
    return abs(a - b)


def within(value, reference, lo, hi, elements=None):
    if value is None or reference is None:
        return value is reference
    v = np.atleast_1d(np.asarray(value, float))
    r = np.broadcast_to(np.asarray(reference, float), v.shape)
    if elements is not None:
        v, r = v[elements], r[elements]
    return bool(np.all((lo <= v - r) & (v - r <= hi)))


def holds(check, values):
    kind, refs = check["kind"], check["reference"]
    if kind == "severity":
        return all(dsp.severity(-math.inf if v is None else v, *check["thresholds"]) in allowed
                   for v, allowed in zip(values, refs))
    if kind == "each":
        quantities = values
    elif kind == "delta":
        quantities = [np.subtract(values[j], values[i]) for i, j in check["pairs"]]
    elif kind == "spread":
        quantities = [np.ptp(np.array(values, float), axis=0)]
    else:
        raise ValueError(kind)
    assert len(quantities) == len(refs), check
    return all(within(q, r, check["lo"], check["hi"], check.get("elements")) for q, r in zip(quantities, refs))


def committed_pass_ids():
    """(section, check) of each PASS row in the committed results.txt, in order."""
    with open(run_all.RESULTS) as fh:
        lines = fh.read().splitlines()
    widths = [len(d) for d in lines[1].split("  ")]
    ids = []
    for line in lines[2:]:
        if line.rstrip().endswith("PASS"):
            ids.append((line[:widths[0]].rstrip(), line[widths[0] + 2:widths[0] + 2 + widths[1]].rstrip()))
    return ids


class Signals:
    """Writes each distinct signal once and loads it back as the C++ test will read it."""

    def __init__(self, out):
        self.dir = os.path.join(out, "signals")
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.loaded = {}

    def write(self, x):
        data = np.ascontiguousarray(x, dtype="<f4")
        name = hashlib.sha256(data.tobytes()).hexdigest()[:16] + ".f32"
        if name not in self.loaded:
            data.tofile(os.path.join(self.dir, name))
            back = np.fromfile(os.path.join(self.dir, name), dtype="<f4").astype(np.float64)
            self.loaded[name] = back.reshape(data.shape)
        return {"file": "signals/" + name, "channels": data.shape[1], "frames": data.shape[0]}

    def load(self, ref):
        return self.loaded[os.path.basename(ref["file"])]


def export(out):
    run_all.OUT = os.path.join(out, "wav")
    run_all.GOLDEN = []
    run_all.run()
    signals = Signals(out)
    entries, problems, worst = [], [], 0.0
    for (section, check, expected, measured, tol, status), fx in run_all.GOLDEN:
        rid = f"{section}/{check}"
        if (status == "PASS") != (fx is not None):
            problems.append(f"{rid}: status {status} but fixture {'present' if fx else 'missing'}")
            continue
        if fx is None:
            continue
        ms, values = [], []
        for meas in fx["measurements"]:
            refs = [signals.write(x) for x in meas["signals"]]
            span = meas["span"]
            xs = [signals.load(r) if span is None else signals.load(r)[span[0]:span[1]] for r in refs]
            value = plain(METRICS[meas["metric"]](xs, meas["fs"], **meas["params"]))
            d = differs(value, plain(meas["value"]))
            worst = max(worst, d)
            if d > SAME:
                problems.append(f"{rid}: {meas['metric']} reads {d:.2g} apart on the float32 file")
            ms.append({"metric": meas["metric"], "signals": refs, "fs": meas["fs"], "span": plain(span),
                       "params": {k: plain(v) for k, v in meas["params"].items()}, "oracle": value})
            values.append(value)
        chk = {k: (v if k in ("kind", "source", "pairs", "elements") else plain(v)) for k, v in fx["check"].items()}
        problems += rederive(rid, chk, ms, signals)
        if not holds(chk, values):
            problems.append(f"{rid}: the oracle fails its own check on the float32 files")
        entries.append({"id": rid, "printed": {"expected": expected, "measured": measured, "tol": tol},
                        "measurements": ms, "check": chk})
    got = [tuple(e["id"].split("/", 1)) for e in entries]
    if got != committed_pass_ids():
        problems.append(f"entries do not match the PASS rows of {run_all.RESULTS}")
    with open(os.path.join(out, "expected.json"), "w") as fh:
        json.dump({"generator": "tools/dsp-oracle/export_golden.py",
                   "signal_format": "float32 little endian, channels interleaved",
                   "entries": entries}, fh, indent=1, allow_nan=False)
    return entries, signals, problems, worst


def rederive(rid, chk, ms, signals):
    """Measures each external reference again on the signal file and replaces it with that value."""
    if chk["source"] not in ("ffmpeg", "pyloudnorm"):
        return []
    x = signals.load(ms[0]["signals"][0])
    fs = ms[0]["fs"]
    if chk["source"] == "pyloudnorm":
        new = run_all.pyloudnorm_I(x, fs)
        ok = abs(new - chk["reference"][0]) <= SAME
    else:
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "x.wav")
            sf.write(path, x.astype(np.float32), fs, subtype="FLOAT")
            ff = run_all.ffmpeg_ebur128(path)
        if chk["ffmpeg"] == "S":
            new = [float(ff["S"][list(ff["t"]).index(t)]) for t in chk.pop("ffmpeg_t")]
        else:
            new = ff[chk["ffmpeg"]]
        ok = new == chk["reference"][0]
    chk["reference"] = [plain(new)]
    return [] if ok else [f"{rid}: {chk['source']} reads differently on the signal file"]


def main():
    out = os.path.abspath(sys.argv[1])
    os.makedirs(out, exist_ok=True)
    t0 = time.monotonic()
    entries, signals, problems, worst = export(out)
    size = sum(os.path.getsize(os.path.join(signals.dir, f)) for f in os.listdir(signals.dir))
    print(f"{len(entries)} entries, {len(signals.loaded)} signal files ({size / 1e6:.0f} MB) in {out}")
    print(f"largest float64 to float32 change in an oracle value: {worst:.2g}")
    print(f"export took {time.monotonic() - t0:.1f} s")
    for p in problems:
        print("FAIL", p)
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
