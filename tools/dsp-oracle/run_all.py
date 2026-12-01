"""Spike 05 harness: generate signals, measure, compare with references, print a pass/fail table.
ctest runs it as golden.oracle (core/tests/golden/tests.cmake), and export_golden.py reruns it to
attach a fixture to every PASS row.

Run: .venv/bin/python run_all.py      (exit code 1 if any check fails)
     --check    compare the table with results.txt instead of writing it (exit code 1 on any difference)
     --out DIR  write the generated WAV files to DIR instead of out/
"""
import argparse
import difflib
import os
import re
import subprocess
import sys

import numpy as np
import soundfile as sf
from scipy import signal

import dsp

FS = 48000
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")
RESULTS = os.path.join(HERE, "results.txt")
ROWS = []        # (section, check, expected, measured, tol, status)
NOTES = []       # free-form evidence lines
GOLDEN = None    # export_golden.py sets a list, and each row then appends (row, its fixture)


def row(section, check, expected, measured, tol, ok=None, golden=None):
    status = "info" if ok is None else ("PASS" if ok else "FAIL")
    ROWS.append((section, check, expected, measured, tol, status))
    if GOLDEN is not None:
        GOLDEN.append((ROWS[-1], golden))


def m(metric, signals, value, fs=FS, span=None, **params):
    """One measurement behind a golden fixture: metric(signals[span], **params) gave value."""
    return dict(metric=metric, signals=signals if isinstance(signals, list) else [signals],
                fs=fs, span=span, params=params, value=value)


def fixture(kind, measurements, reference, source, lo=None, hi=None, **extra):
    """The golden fixture of a PASS row. export_golden.py defines the kinds."""
    return dict(measurements=measurements,
                check=dict(kind=kind, reference=reference, source=source, lo=lo, hi=hi, **extra))


def fmt(v, d=2):
    if v is None:
        return "None"
    if isinstance(v, str):
        return v
    return f"{v:+.{d}f}"


# ---------------------------------------------------------------- signals

def fade(x, fs, t=0.05):
    n = int(t * fs)
    w = 0.5 - 0.5 * np.cos(np.pi * np.arange(n) / n)
    x = x.copy()
    x[:n] *= w[:, None]
    x[-n:] *= w[::-1, None]
    return x


def sine(f, dbfs, dur, fs=FS, phase=0.0, ch=2, do_fade=True):
    t = np.arange(int(round(dur * fs))) / fs
    x = 10 ** (dbfs / 20) * np.sin(2 * np.pi * f * t + phase)
    x = np.repeat(x[:, None], ch, axis=1)
    return fade(x, fs) if do_fade else x


def sine_sequence(levels_durs, f=1000, fs=FS):
    """Gap-free stereo 1 kHz sine with stepped level (EBU Tech 3341 style)."""
    parts, t0 = [], 0.0
    for lvl, dur in levels_durs:
        n = int(round(dur * fs))
        t = (np.arange(n) + int(round(t0 * fs))) / fs
        parts.append(10 ** (lvl / 20) * np.sin(2 * np.pi * f * t))
        t0 += dur
    x = np.concatenate(parts)
    return np.repeat(x[:, None], 2, axis=1)


def multisine(lo, hi, ms_db, dur, fs=FS, slope=-0.5, ch=2, seed=0, rng=None):
    """Periodic random-phase multisine with |X| ~ f^slope in [lo, hi) (slope -0.5 = pink).
    Returns signal and exact per-band mean square (channel-averaged) for dsp.BANDS."""
    rng = rng or np.random.default_rng(seed)
    n = int(round(dur * fs))
    f = np.fft.rfftfreq(n, 1 / fs)
    mag = np.zeros_like(f)
    sel = (f >= lo) & (f < hi) & (f > 0)
    mag[sel] = f[sel] ** slope
    x = np.stack([np.fft.irfft(mag * np.exp(2j * np.pi * rng.random(len(f))), n) for _ in range(ch)], 1)
    g = np.sqrt(10 ** (ms_db / 10) / np.mean(x ** 2))
    x *= g
    binpow = 2 * (mag * g) ** 2 / n ** 2          # mean-square contribution per bin
    exact = np.array([binpow[(f >= blo) & (f < bhi)].sum() for _, blo, bhi in dsp.BANDS])
    return x, exact


def write(name, x, fs=FS):
    os.makedirs(OUT, exist_ok=True)
    p = os.path.join(OUT, name + ".wav")
    sf.write(p, x.astype(np.float32), fs, subtype="FLOAT")
    return p


# ---------------------------------------------------------------- references

def ffmpeg_ebur128(path):
    r = subprocess.run(["ffmpeg", "-nostats", "-hide_banner", "-i", path, "-af",
                        "ebur128=peak=true:framelog=info", "-f", "null", "-"],
                       capture_output=True, text=True)
    err = r.stderr
    summary = err[err.rfind("Summary:"):]
    I = float(re.search(r"I:\s+(-?[\d.]+) LUFS", summary).group(1))
    m = re.search(r"Peak:\s+(-?[\d.]+|-inf) dBFS", summary)
    tp = float(m.group(1)) if m else None
    frames = re.findall(r"t:\s*([\d.]+)\s+TARGET.*?M:\s*(-?[\d.]+)\s+S:\s*(-?[\d.]+)", err)
    t = np.array([float(a) for a, _, _ in frames])
    S = np.array([float(c) for _, _, c in frames])
    return {"I": I, "TP": tp, "t": t, "S": S}


def pyloudnorm_I(x, fs):
    import pyloudnorm as pyln
    return float(pyln.Meter(fs).integrated_loudness(x))


# ---------------------------------------------------------------- loop signal (drum/bass/pad)

def make_loop(fs=FS, bpm=120, bars=4, seed=1):
    rng = np.random.default_rng(seed)
    beat = 60 / bpm
    n = int(round(bars * 4 * beat * fs))
    x = np.zeros((n, 2))
    t_beat = np.arange(int(beat * fs)) / fs

    def add(start_s, mono, gl=1.0, gr=1.0, stereo=None):
        i = int(round(start_s * fs))
        seg = (mono if stereo is None else stereo)[: n - i]
        if stereo is not None:
            x[i:i + len(seg)] += stereo[: len(seg)]
        else:
            x[i:i + len(seg), 0] += gl * seg
            x[i:i + len(seg), 1] += gr * seg

    ph = 2 * np.pi * np.cumsum(50 + 70 * np.exp(-t_beat / 0.03)) / fs
    kick = 0.6 * np.sin(ph) * np.exp(-t_beat / 0.15)
    sn_noise = signal.sosfilt(signal.butter(2, [200, 5000], "bandpass", fs=fs, output="sos"),
                              rng.standard_normal(len(t_beat)))
    snare = (0.3 * sn_noise + 0.2 * np.sin(2 * np.pi * 180 * t_beat)) * np.exp(-t_beat / 0.12)
    hp = signal.butter(4, 7000, "highpass", fs=fs, output="sos")
    for b in range(bars * 4):
        add(b * beat, kick)
        if b % 2 == 1:
            add(b * beat, snare)
    for e in range(bars * 8):
        dec = 0.2 if (e // 8 == bars - 1 and e % 2 == 1) else 0.03
        tt = np.arange(int(0.5 * beat * fs)) / fs
        hat = 0.12 * signal.sosfilt(hp, rng.standard_normal(len(tt))) * np.exp(-tt / dec)
        add(e * beat / 2, hat, 0.7, 1.0)
    notes = [55.0, 73.42, 82.41, 65.41]
    for e in range(bars * 8):
        f0 = notes[(e // 8) % 4]
        tt = np.arange(int(0.5 * beat * fs)) / fs
        env = np.minimum(1, tt / 0.005) * np.exp(-tt / 0.4)
        saw = sum(np.sin(2 * np.pi * k * f0 * tt) / k for k in range(1, 7))
        add(e * beat / 2, 0.15 * saw * env)
    for bar in range(2, bars):
        tt = np.arange(int(4 * beat * fs)) / fs
        pad = np.stack([sum(0.03 * np.sin(2 * np.pi * f * tt + rng.random() * 6.3)
                            for f in (329.6, 392.0, 493.9, 659.3)) for _ in range(2)], 1)
        add(bar * 4 * beat, None, stereo=pad * np.minimum(1, tt / 0.2)[:, None])
    return x * (10 ** (-1 / 20) / np.max(np.abs(x)))


# ---------------------------------------------------------------- section: loudness

def section_loudness(loop):
    sec = "LUFS"
    cases = [
        ("3341#1 sine -23 dBFS 20s", sine_sequence([(-23, 20)]), -23.0),
        ("3341#2 sine -33 dBFS 20s", sine_sequence([(-33, 20)]), -33.0),
        ("3341#3 -36/-23/-36 (10/60/10s)", sine_sequence([(-36, 10), (-23, 60), (-36, 10)]), -23.0),
        ("3341#4 -72/-36/-23/-36/-72", sine_sequence([(-72, 10), (-36, 10), (-23, 60), (-36, 10), (-72, 10)]), -23.0),
        ("3341#5 -26/-20/-26 (20/20.1/20s)", sine_sequence([(-26, 20), (-20, 20.1), (-26, 20)]), -23.0),
    ]
    for name, x, exp in cases:
        I = dsp.integrated_lufs(x, FS)
        row(sec, f"I {name}", fmt(exp, 1), fmt(I), "+/-0.1 LU", abs(I - exp) <= 0.1,
            fixture("each", [m("integrated_lufs", x, I)], [exp], "analytic", -0.1, 0.1))
    x = sine_sequence([(-23, 20)])
    S = dsp.short_term_lufs(x, FS)
    row(sec, "S 3341#1 sine -23 dBFS", "-23.0", fmt(S), "+/-0.1 LU", abs(S + 23) <= 0.1,
        fixture("each", [m("short_term_lufs", x, S)], [-23.0], "analytic", -0.1, 0.1))
    # 3341 case 9: 1.34 s at -20 dBFS, 1.66 s at -30 dBFS, repeated. S must be constant -23.
    x = sine_sequence([(-20, 1.34), (-30, 1.66)] * 5)
    t, S = dsp.short_term_series(x, FS)
    dev = np.max(np.abs(S - (-23.0)))
    row(sec, "S 3341#9 alternating -20/-30 dBFS", "-23.0 const", f"max dev {dev:.3f}", "+/-0.1 LU", dev <= 0.1,
        fixture("each", [m("short_term_series", x, S)], [-23.0], "analytic", -0.1, 0.1))
    x = sine_sequence([(-23, 20)], fs=44100)
    I = dsp.integrated_lufs(x, 44100)
    row(sec, "I sine -23 dBFS at 44.1 kHz", "-23.0", fmt(I), "+/-0.1 LU", abs(I + 23) <= 0.1,
        fixture("each", [m("integrated_lufs", x, I, fs=44100)], [-23.0], "analytic", -0.1, 0.1))

    refs = [
        ("pink noise 20-20k -20 dB", multisine(20, 20000, -20, 10, seed=2)[0]),
        ("noise 60-250 Hz -20 dB", multisine(60, 250, -20, 10, slope=0, seed=3)[0]),
        ("noise 8-20 kHz -25 dB", multisine(8000, 20000, -25, 10, slope=0, seed=4)[0]),
        ("drum/bass/pad loop 8s x2", np.tile(loop, (2, 1))),
    ]
    for name, x in refs:
        p = write("lufs_" + re.sub(r"\W+", "_", name), x)
        I = dsp.integrated_lufs(x, FS)
        ff = ffmpeg_ebur128(p)
        pl = pyloudnorm_I(x, FS)
        row(sec, f"I {name} vs ffmpeg", fmt(ff["I"], 1), fmt(I), "+/-0.1 LU", abs(I - ff["I"]) <= 0.1,
            fixture("each", [m("integrated_lufs", x, I)], [ff["I"]], "ffmpeg", -0.1, 0.1, ffmpeg="I"))
        row(sec, f"I {name} vs pyloudnorm", fmt(pl), fmt(I), "+/-0.1 LU", abs(I - pl) <= 0.1,
            fixture("each", [m("integrated_lufs", x, I)], [pl], "pyloudnorm", -0.1, 0.1))
    # Short-term series against ffmpeg on the loop (ffmpeg prints 1 decimal).
    x = np.tile(loop, (2, 1))
    ff = ffmpeg_ebur128(write("lufs_loop_series", x))
    t, S = dsp.short_term_series(x, FS)
    best = None
    for off in (-0.1, 0.0, 0.1):
        idx = [np.argmin(np.abs(t - (tf + off))) for tf in ff["t"] if tf + off >= 3.0 and tf + off <= t[-1]]
        tf_sel = [tf for tf in ff["t"] if tf + off >= 3.0 and tf + off <= t[-1]]
        ffS = np.array([ff["S"][list(ff["t"]).index(tf)] for tf in tf_sel])
        d = np.max(np.abs(S[idx] - ffS))
        if best is None or d < best[0]:
            best = (d, off, len(idx), idx, tf_sel, ffS)
    d, _, n, idx, tf_sel, ffS = best
    row(sec, f"S series loop vs ffmpeg ({n} pts)", "same", f"max |d| {d:.3f}", "+/-0.1 LU", d <= 0.1,
        fixture("each", [m("short_term_series", x, S[idx], t_end_s=t[idx])], [ffS], "ffmpeg", -0.1, 0.1,
                ffmpeg="S", ffmpeg_t=tf_sel))
    NOTES.append(f"ffmpeg S time alignment offset that matched best: {best[1]:+.1f} s")


# ---------------------------------------------------------------- section: true peak

def section_true_peak(loop):
    sec = "TruePeak"
    kinds = ["fir49", "poly4", "flat4", "poly8"]
    cases = [
        ("3341#15 fs/4, 45deg, A=-6.02", FS / 4, np.pi / 4),
        ("3341#16 fs/6, 60deg, A=-6.02", FS / 6, np.pi / 3),
        ("3341#17 fs/8, 67.5deg, A=-6.02", FS / 8, 3 * np.pi / 8),
        ("1 kHz, A=-6.02", 1000, 0.3),
    ]
    A = 20 * np.log10(0.5)
    for name, f, ph in cases:
        x = sine(f, A, 1.0, phase=ph)
        sp = dsp.true_peak_db(x, FS, "sample")
        ff = ffmpeg_ebur128(write("tp_" + re.sub(r"\W+", "_", name), x))["TP"]
        for k in kinds:
            v = dsp.true_peak_db(x, FS, k)
            ok = (-0.4 <= v - A <= 0.2) if k == "flat4" else None
            row(sec, f"{name} [{k}]", fmt(A), fmt(v), "+0.2/-0.4 dB", ok,
                fixture("each", [m("true_peak_db", x, v)], [A], "analytic", -0.4, 0.2) if k == "flat4" else None)
        row(sec, f"{name} [ffmpeg]", fmt(A), fmt(ff, 1), "+0.2/-0.4 dB", None)
        row(sec, f"{name} [sample peak]", fmt(A), fmt(sp), "-", None)
    # High-frequency worst case. 16 and 19.2 kHz lock to the 4x grid (12 and 10 points per
    # cycle at 192 kHz), so a bad phase is never rescued by drift. ideal4 = the sine evaluated
    # exactly at the 4x instants: the best any 4x meter can read.
    for f in (16000, 19200):
        errs = {k: [] for k in kinds}
        ideal, impl_vs_ideal = [], []
        flat4, i4s = [], []
        for ph in np.linspace(0, 2 * np.pi / (4 * FS / f), 16, endpoint=False):
            x = sine(f, A, 0.25, phase=ph)
            t4 = np.arange(int(0.1 * FS * 4)) / (4 * FS)
            i4 = 20 * np.log10(np.max(np.abs(0.5 * np.sin(2 * np.pi * f * t4 + ph))))
            ideal.append(i4 - A)
            for k in kinds:
                v = dsp.true_peak_db(x, FS, k)
                errs[k].append(v - A)
                if k == "flat4":
                    impl_vs_ideal.append(v - i4)
                    flat4.append(m("true_peak_db", x, v))
                    i4s.append(i4)
        row(sec, f"{f/1000:g} kHz worst phase [ideal 4x]", "0 err", f"{min(ideal):+.2f}", "+0.2/-0.4 dB", None)
        for k in kinds:
            row(sec, f"{f/1000:g} kHz worst phase [{k}]", "0 err", f"{min(errs[k]):+.2f}..{max(errs[k]):+.2f}",
                "+0.2/-0.4 dB", None)
        d = max(abs(v) for v in impl_vs_ideal)
        row(sec, f"{f/1000:g} kHz flat4 vs ideal 4x, 16 phases", "0", f"max |d| {d:.3f}", "+/-0.05 dB", d <= 0.05,
            fixture("each", flat4, i4s, "analytic", -0.05, 0.05))
    x = np.tile(loop, (2, 1))
    ff = ffmpeg_ebur128(write("tp_loop", x))["TP"]
    v = dsp.true_peak_db(x, FS, "flat4")
    row(sec, "loop flat4 vs ffmpeg", fmt(ff, 1), fmt(v), "+/-0.2 dB", abs(v - ff) <= 0.2,
        fixture("each", [m("true_peak_db", x, v)], [ff], "ffmpeg", -0.2, 0.2, ffmpeg="TP"))


def section_dynamics_stereo(loop):
    sec = "Crest"
    x = sine(1000, -6, 4)
    v = dsp.crest_factor_db(x, FS)
    row(sec, "sine 1 kHz", "+3.01", fmt(v), "+/-0.05 dB", abs(v - 3.01) <= 0.05,
        fixture("each", [m("crest_factor_db", x, v)], [3.01], "analytic", -0.05, 0.05))
    # 8 s window (4 bars at 120 bpm), sine active for the last 4 s. Gate-block edges add a
    # few tenths: measured +0.43 at a 4 s window, +0.21 at 8 s, +0.10 at 16 s.
    half = np.vstack([np.zeros((4 * FS, 2)), sine(1000, -6, 4)])
    v = dsp.crest_factor_db(half, FS)
    row(sec, "sine, half of 8 s window silent (gated)", "+3.01", fmt(v), "+/-0.25 dB", abs(v - 3.01) <= 0.25,
        fixture("each", [m("crest_factor_db", half, v)], [3.01], "analytic", -0.25, 0.25))
    row(sec, "sine, half silent, ungated RMS", "+3.01", fmt(dsp.crest_factor_db(half, FS, gated=False)), "-", None)
    x = sine(FS / 4, -6, 4, phase=np.pi / 4)
    v = dsp.crest_factor_db(x, FS)
    row(sec, "sine fs/4 45deg (true peak)", "+3.01", fmt(v), "+/-0.2 dB", abs(v - 3.01) <= 0.2,
        fixture("each", [m("crest_factor_db", x, v)], [3.01], "analytic", -0.2, 0.2))
    row(sec, "sine fs/4 45deg (sample peak)", "+3.01", fmt(dsp.crest_factor_db(x, FS, peak="sample")), "-", None)
    sq = np.repeat(np.where(np.arange(4 * FS) % 48 < 24, 0.5, -0.5)[:, None], 2, 1)
    row(sec, "naive square 1 kHz (true peak)", "+0.00", fmt(dsp.crest_factor_db(sq, FS)), "-", None)
    row(sec, "naive square 1 kHz (sample peak)", "+0.00", fmt(dsp.crest_factor_db(sq, FS, peak="sample")), "-", None)
    pink = multisine(20, 20000, -20, 8, seed=5)[0]
    row(sec, "pink noise", "-", fmt(dsp.crest_factor_db(pink, FS)), "-", None)
    row(sec, "drum/bass/pad loop", "-", fmt(dsp.crest_factor_db(loop, FS)), "-", None)

    sec = "Stereo"
    mono = sine(1000, -12, 4)
    inv = mono * np.array([1, -1])
    rng = np.random.default_rng(6)
    unc = multisine(20, 20000, -20, 8, rng=rng)[0]
    left = mono * np.array([1, 0])
    th = np.deg2rad(30)
    pan = mono * np.array([np.cos(th), np.sin(th)])
    t = np.arange(4 * FS) / FS
    quad = np.stack([np.sin(2 * np.pi * 1000 * t), np.cos(2 * np.pi * 1000 * t)], 1) * 0.25
    exp_w_pan = 20 * np.log10((np.cos(th) - np.sin(th)) / (np.cos(th) + np.sin(th)))
    exp_b_pan = 20 * np.log10(np.tan(th))
    cases = [  # name, signal, corr, width, balance, corr tol
        ("mono (L=R)", mono, 1.0, -60.0, 0.0, 1e-3),
        ("polarity inverted (L=-R)", inv, -1.0, 60.0, 0.0, 1e-3),
        ("uncorrelated pink, equal level", unc, 0.0, 0.0, 0.0, 0.02),
        ("hard left", left, None, 0.0, -60.0, 0),
        ("constant-power pan 30deg", pan, 1.0, exp_w_pan, exp_b_pan, 1e-3),
        ("90deg phase (sin/cos)", quad, 0.0, 0.0, 0.0, 1e-3),
    ]
    for name, x, c, wd, b, ctol in cases:
        cm, wm, bm = dsp.phase_correlation(x), dsp.stereo_width_db(x), dsp.balance_db(x, FS)
        okc = (cm is None) if c is None else abs(cm - c) <= ctol
        row(sec, f"corr {name}", fmt(c), fmt(cm, 3), f"+/-{ctol}", okc,
            fixture("each", [m("phase_correlation", x, cm)], [c], "analytic", -ctol, ctol))
        wtol = 0.25 if "pink" in name else 0.1
        row(sec, f"width {name}", fmt(wd), fmt(wm), f"+/-{wtol} dB", abs(wm - wd) <= wtol,
            fixture("each", [m("stereo_width_db", x, wm)], [wd], "analytic", -wtol, wtol))
        row(sec, f"balance {name}", fmt(b), fmt(bm), f"+/-{wtol} dB", abs(bm - b) <= wtol,
            fixture("each", [m("balance_db", x, bm)], [b], "analytic", -wtol, wtol))
    # A +3 dB side gain (the M1 width control) must move width by exactly +3 dB.
    part = 0.6 * unc + 0.4 * unc[:, ::-1]
    mid, s = (part[:, 0] + part[:, 1]) / 2, (part[:, 0] - part[:, 1]) / 2
    s = s * 10 ** (3 / 20)
    wider = np.stack([mid + s, mid - s], 1)
    w0, w1 = dsp.stereo_width_db(part), dsp.stereo_width_db(wider)
    d = w1 - w0
    row(sec, "width delta after +3 dB side gain", "+3.00", fmt(d), "+/-0.01 dB", abs(d - 3) <= 0.01,
        fixture("delta", [m("stereo_width_db", part, w0), m("stereo_width_db", wider, w1)], [3.0], "analytic",
                -0.01, 0.01, pairs=[[0, 1]]))
    row(sec, "loop corr / width / balance", "-",
        f"{dsp.phase_correlation(loop):.2f} / {dsp.stereo_width_db(loop):+.1f} / {dsp.balance_db(loop, FS):+.1f}",
        "-", None)


def rbj_peak(f0, gain_db, q, fs=FS):
    A = 10 ** (gain_db / 40)
    w = 2 * np.pi * f0 / fs
    al = np.sin(w) / (2 * q)
    b = np.array([1 + al * A, -2 * np.cos(w), 1 - al * A])
    a = np.array([1 + al / A, -2 * np.cos(w), 1 - al / A])
    return b / a[0], a / a[0]


def section_bands(loop):
    sec = "Bands"
    approaches = {
        "fft16384": lambda x: dsp.band_powers_fft(x, FS),
        "fft8192": lambda x: dsp.band_powers_fft(x, FS, 8192),
        "fft2048": lambda x: dsp.band_powers_fft(x, FS, 2048),
        "iir_lr4": lambda x: dsp.band_powers_iir(x, FS, "lr4"),
        "iir_bw4": lambda x: dsp.band_powers_iir(x, FS, "bw4"),
    }
    chosen = "fft16384"
    names = [b[0] for b in dsp.BANDS]
    # Signals are periodic multisines or long sines; IIR outputs drop the first second (warm-up).
    def steady(x):
        return np.vstack([x[-FS:], x])  # one second of pre-roll from the periodic tail

    def measure(fn, x):
        if fn is approaches["iir_lr4"] or fn is approaches["iir_bw4"]:
            y = steady(x)
            return fn(y)  # pre-roll is 1 s of 9 s; bias from it is checked by the pink row
        return fn(x)

    for key, fn in approaches.items():
        ok = (lambda c: c) if key == chosen else (lambda c: None)
        gold = fixture if key == chosen else (lambda *a, **k: None)
        # B1: sine at each band's geometric centre, -12 dBFS.
        errs = []
        leak = []
        ms = []
        for i, (_, lo, hi) in enumerate(dsp.BANDS):
            f = np.sqrt(lo * hi)
            x = sine(f, -12, 8, do_fade=False)
            p = dsp.band_db(measure(fn, x))
            errs.append(p[i] + 12)
            ms.append(m("band_db", x, p[i], band=i))
            for j, (_, lo2, hi2) in enumerate(dsp.BANDS):
                if hi2 * 2 <= f or lo2 / 2 >= f:       # band edge at least an octave away
                    leak.append(p[j] + 12)
        e = max(abs(v) for v in errs)
        row(sec, f"[{key}] sine at band centres -12 dBFS", "-12.00", f"max err {e:.2f}", "+/-0.1 dB", ok(e <= 0.1),
            gold("each", ms, [-12.0] * len(ms), "analytic", -0.1, 0.1))
        row(sec, f"[{key}] leakage into bands >=1 oct away", "<= -40", f"max {max(leak):+.1f}", "-", None)
        # B2: sines 1/6 octave inside each edge.
        errs = []
        ms = []
        for i, (_, lo, hi) in enumerate(dsp.BANDS):
            for f in (lo * 2 ** (1 / 6), hi * 2 ** (-1 / 6)):
                x = sine(f, -12, 8, do_fade=False)
                p = dsp.band_db(measure(fn, x))
                errs.append(p[i] + 12)
                ms.append(m("band_db", x, p[i], band=i))
        e = max(abs(v) for v in errs)
        row(sec, f"[{key}] sine 1/6 oct inside edges", "-12.00", f"max err {e:.2f}", "+/-0.5 dB", ok(e <= 0.5),
            gold("each", ms, [-12.0] * len(ms), "analytic", -0.5, 0.5))
        # B3: exact pink multisine: every band against its synthesised power.
        x, exact = multisine(20, 20000, -20, 8, seed=7)
        p = measure(fn, x)
        e = np.max(np.abs(dsp.band_db(p) - dsp.band_db(exact)))
        row(sec, f"[{key}] pink, all 7 bands vs exact", "0", f"max err {e:.2f}", "+/-0.25 dB", ok(e <= 0.25),
            gold("each", [m("band_db", x, dsp.band_db(p))], [dsp.band_db(exact)], "analytic", -0.25, 0.25))
        es = dsp.db10(p.sum()) - dsp.db10(exact.sum())
        row(sec, f"[{key}] pink, band sum vs total", "0", fmt(es), "+/-0.1 dB", ok(abs(es) <= 0.1),
            gold("each", [m("band_total_db", x, dsp.band_db(p.sum()))], [dsp.band_db(exact.sum())], "analytic",
                 -0.1, 0.1))
        # B4: +3 dB peaking EQ at 3 kHz, Q 1 on pink: change in each band vs exact from |H|^2.
        b, a = rbj_peak(3000, 3, 1.0)
        y = signal.lfilter(b, a, np.vstack([x, x]), axis=0)[len(x):]
        n = len(x)
        fr = np.fft.rfftfreq(n, 1 / FS)
        H2 = np.abs(signal.freqz(b, a, worN=fr, fs=FS)[1]) ** 2
        X = np.mean([np.abs(np.fft.rfft(x[:, c])) ** 2 for c in range(2)], axis=0)
        exact_eq = np.array([(2 * X * H2 / n ** 2)[(fr >= lo) & (fr < hi)].sum() for _, lo, hi in dsp.BANDS])
        py = measure(fn, y)
        d_meas = dsp.db10(py) - dsp.db10(p)
        d_exact = dsp.db10(exact_eq) - dsp.db10(exact)
        e = np.max(np.abs(d_meas - d_exact))
        row(sec, f"[{key}] EQ +3 dB @3k: band deltas vs exact", "0", f"max err {e:.2f}", "+/-0.2 dB", ok(e <= 0.2),
            gold("delta", [m("band_db", x, dsp.band_db(p)), m("band_db", y, dsp.band_db(py))], [d_exact],
                 "analytic", -0.2, 0.2, pairs=[[0, 1]]))
        if key == chosen:
            NOTES.append("EQ +3 dB @3k Q1 band deltas (exact): " +
                         ", ".join(f"{nm}={v:+.2f}" for nm, v in zip(names, d_exact)))
            # B5: gain invariance of tonal_db.
            quiet = x * 10 ** (-10 / 20)
            t1 = dsp.tonal_db(p)
            t2 = dsp.tonal_db(measure(fn, quiet))
            e = np.max(np.abs(t1 - t2))
            row(sec, f"[{key}] tonal_db after -10 dB gain", "unchanged", f"max d {e:.4f}", "+/-0.01 dB", e <= 0.01,
                fixture("delta", [m("tonal_db", x, t1), m("tonal_db", quiet, t2)], [0.0], "invariance", -0.01, 0.01,
                        pairs=[[0, 1]]))
            bd = dsp.band_db(measure(fn, loop))
            NOTES.append("loop bands_db: " + ", ".join(f"{nm}={v:+.1f}" for nm, v in zip(names, bd)))
            NOTES.append("loop tonal_db: " + ", ".join(
                f"{nm}={v:+.1f}" for nm, v in zip(names, dsp.tonal_db(measure(fn, loop)))))


def gate_env(n, on_segments, fs=FS, ramp=0.01):
    env = np.zeros(n)
    r = int(ramp * fs)
    for a, b in on_segments:
        i, j = int(a * fs), min(n, int(b * fs))
        e = np.ones(j - i)
        e[:r] = np.linspace(0, 1, r)
        e[-r:] = np.linspace(1, 0, r)
        env[i:j] = e
    return env[:, None]


def masking_scores(tracks):
    """Max score and band over all pairs for C1, C2, C3. tracks: list of (samples, 2) arrays."""
    _, parent = dsp.fine_edges()
    coarse = [dsp.band_powers_fft(x, FS) for x in tracks]
    fine = [dsp.fine_frames(x, FS) for x in tracks]
    fine_mean = [f.mean(axis=0) for f in fine]
    c_all = np.sum(coarse, axis=0)
    f_all = np.sum(fine, axis=0)
    names = [b[0] for b in dsp.BANDS]
    best = {"C1": (-np.inf, None), "C2": (-np.inf, None), "C3": (-np.inf, None)}
    for i in range(len(tracks)):
        for j in range(i + 1, len(tracks)):
            vals = {
                "C1": dsp.overlap_c1(coarse[i], coarse[j], c_all),
                "C2": dsp.overlap_c2(fine[i], fine[j], f_all, parent),
                "C3": np.maximum(dsp.masked_c3(fine_mean[i], fine_mean[j], parent),
                                 dsp.masked_c3(fine_mean[j], fine_mean[i], parent)),
            }
            for k, v in vals.items():
                b = int(np.argmax(v))
                if v[b] > best[k][0]:
                    best[k] = (float(v[b]), names[b])
    thr = {"C1": dsp.C1_THRESHOLDS, "C2": dsp.C2_THRESHOLDS, "C3": dsp.C3_THRESHOLDS}
    return {k: (v, b, dsp.severity(v, *thr[k])) for k, (v, b) in best.items()}


def section_masking(loop):
    sec = "Masking"
    D = 8.0
    n = int(D * FS)
    rng = np.random.default_rng(11)

    def noise(lo, hi, ms_db):
        return multisine(lo, hi, ms_db, D, rng=rng)[0]

    beats = [(k * 1.0, k * 1.0 + 0.5) for k in range(8)]
    offbeats = [(k * 1.0 + 0.5, k * 1.0 + 1.0) for k in range(8)]
    a_eq, b_eq = noise(2000, 4000, -20), noise(2000, 4000, -20)
    kick_a, kick_b = noise(50, 120, -20), noise(50, 120, -20)
    cases = [  # name, tracks, should fire?, expected C2 severities
        ("1 same band 2-4k, equal level", [a_eq, b_eq], "yes", {"high"}),
        ("2 same band, B 12 dB lower", [a_eq, b_eq * 10 ** (-12 / 20)], "weak", {"low"}),
        ("3 same 7-band, disjoint 1/3 oct (2.0-2.5k vs 3.2-4.0k)",
         [noise(2000, 2500, -20), noise(3200, 4000, -20)], "no", {"none"}),
        ("4 different bands (80-200 vs 2-4k)", [noise(80, 200, -20), noise(2000, 4000, -20)], "no", {"none"}),
        ("5 identical 1 kHz sine on both", [sine(1000, -20, D), sine(1000, -20, D)], "yes", {"high"}),
        ("6 five equal tracks in 500-2k", [noise(500, 2000, -20) for _ in range(5)], "yes", {"medium"}),
        ("7 loud 1k sine vs quiet broadband -30 dB", [sine(1000, -10, D), noise(20, 20000, -40)], "no", {"none"}),
        ("8 kick/bass same band, alternate in time",
         [kick_a * gate_env(n, beats), kick_b * gate_env(n, offbeats)], "no", {"none", "low"}),
        ("8b kick/bass alternate on 8th notes (250 ms)",
         [kick_a * gate_env(n, [(k * 0.5, k * 0.5 + 0.25) for k in range(16)]),
          kick_b * gate_env(n, [(k * 0.5 + 0.25, k * 0.5 + 0.5) for k in range(16)])], "no", {"none", "low"}),
        ("9 kick/bass same band, simultaneous",
         [kick_a * gate_env(n, beats), kick_b * gate_env(n, beats)], "yes", {"high"}),
        ("10 case 1 after -6 dB cut on B", [a_eq, b_eq * 10 ** (-6 / 20)], "yes", {"medium"}),
        ("11 neighbours >1 critical band apart: 1.0-1.25k vs 1.6-2.0k (-15 dB)",
         [noise(1000, 1250, -10), noise(1600, 2000, -25)], "no (C2 by design)", {"none"}),
        ("12 neighbours in one critical band: 200-250 vs 300-350 (-15 dB)",
         [noise(200, 250, -10), noise(300, 350, -25)], "arguable", None),
    ]
    results, tracks_of = {}, {}
    for name, tracks, should, exp in cases:
        r = masking_scores(tracks)
        results[name], tracks_of[name] = r, tracks
        v, b, s = r["C2"]
        row(sec, f"C2 {name}", "/".join(sorted(exp)) if exp else "-", f"{s} ({v:+.1f} dB, {b})",
            "severity" if exp else "-", (s in exp) if exp else None,
            fixture("severity", [m("masking_c2", tracks, v)], [sorted(exp)], "design",
                    thresholds=list(dsp.C2_THRESHOLDS)) if exp else None)
        for k in ("C1", "C3"):
            vk, bk, sk = r[k]
            row(sec, f"{k} {name} [should: {should}]", "-", f"{sk} ({vk:+.1f} dB, {bk})", "-", None)
    # Gain invariance: scale every track by -20 dB.
    case1, case10 = "1 same band 2-4k, equal level", "10 case 1 after -6 dB cut on B"
    v1 = results[case1]["C2"][0]
    quiet = [a_eq * 0.1, b_eq * 0.1]
    v2 = masking_scores(quiet)["C2"][0]
    row(sec, "C2 case 1 after -20 dB on all tracks", fmt(v1), fmt(v2), "+/-0.05 dB", abs(v1 - v2) <= 0.05,
        fixture("delta", [m("masking_c2", tracks_of[case1], v1), m("masking_c2", quiet, v2)], [0.0], "invariance",
                -0.05, 0.05, pairs=[[0, 1]]))
    exp10 = 10 * np.log10(2 / (10 ** 0.6 + 1))
    v10 = results[case10]["C2"][0]
    row(sec, "C2 case 10 value vs 10log10(2/(10^0.6+1))", fmt(exp10), fmt(v10), "+/-0.5 dB", abs(v10 - exp10) <= 0.5,
        fixture("each", [m("masking_c2", tracks_of[case10], v10)], [exp10], "analytic", -0.5, 0.5))
    NOTES.append(f"C2 bias on case 1 (ideal 0.0 dB): {v1:+.2f} dB")


def section_averaging(loop):
    sec = "Averaging"
    names = [b[0] for b in dsp.BANDS]
    edges = [(lo, hi) for _, lo, hi in dsp.BANDS]
    three = np.tile(loop, (3, 1))
    L = len(loop)
    # A) power mean vs dB mean, two frame sizes, over the middle loop (centre rule).
    out = {}
    for N in (16384, 4096):
        fr, st, _ = dsp.fft_band_frames(three, FS, edges, N)
        c = st + N // 2
        fr = fr[(c >= L) & (c < 2 * L)]
        out[("pow", N)] = dsp.band_db(fr.mean(axis=0))
        out[("db", N)] = dsp.band_db(10 ** (np.mean(dsp.db10(fr), axis=0) / 10))
    # Exact reference: the loop is periodic, so a full-period FFT gives exact band powers.
    X = np.fft.rfft(loop, axis=0)
    fq = np.fft.rfftfreq(L, 1 / FS)
    exact = np.array([np.sum(np.abs(X[(fq >= lo) & (fq < hi)]) ** 2) / L ** 2 for lo, hi in edges])
    e = np.max(np.abs(out[("pow", 16384)] - dsp.band_db(exact)))
    middle = [m("band_db_window", three, out[("pow", N)], n_fft=N, start=L, end=2 * L) for N in (4096, 16384)]
    row(sec, "loop power mean (N=16384) vs exact, 7 bands", "0", f"max err {e:.2f}", "+/-0.25 dB", e <= 0.25,
        fixture("each", middle[1:], [dsp.band_db(exact)], "analytic", -0.25, 0.25))
    e4 = np.max(np.abs(out[("pow", 4096)] - dsp.band_db(exact)))
    row(sec, "loop power mean (N=4096) vs exact, 7 bands", "0", f"max err {e4:.2f}", "-", None)
    # Bands >= 2 kHz hold no steady tones near an edge, so both frame sizes resolve them.
    d_pow = np.max(np.abs(out[("pow", 16384)] - out[("pow", 4096)])[4:])
    d_db = np.max(np.abs(out[("db", 16384)] - out[("db", 4096)])[4:])
    row(sec, "power mean: frame 16384 vs 4096 (>=2 kHz)", "same", f"max d {d_pow:.2f} dB", "+/-0.1 dB", d_pow <= 0.1,
        fixture("delta", middle, [0.0], "invariance", -0.1, 0.1, pairs=[[0, 1]], elements=[4, 5, 6]))
    row(sec, "dB mean: frame 16384 vs 4096 (>=2 kHz)", "same", f"max d {d_db:.2f} dB", "-", None)
    gap = np.max(out[("pow", 16384)] - out[("db", 16384)])
    row(sec, "power mean minus dB mean (loop, worst band)", "-", f"{gap:+.2f} dB", "-", None)
    NOTES.append("loop power-mean minus dB-mean per band (N=4096): " + ", ".join(
        f"{nm}={a - b:+.1f}" for nm, a, b in zip(names, out[("pow", 4096)], out[("db", 4096)])))

    # B) window phase: spread over start offsets.
    sig = np.tile(loop, (4, 1))
    fr, starts, N = dsp.fft_band_frames(sig, FS, edges)
    loop_s = len(loop) / FS

    def bands_window(a, b):
        return dsp.band_db(dsp.window_mean(fr, starts, N, a * FS, b * FS))

    for W, label in ((3.0, "3 s (short-term)"), (4.0, "2 bars"), (8.0, "4 bars = loop"),
                     (12.0, "6 bars"), (16.0, "8 bars = 2 loops")):
        Ls, Bs, Lm, Bm = [], [], [], []
        for s0 in np.arange(0, loop_s, 0.25):
            span = [int(s0 * FS), int((s0 + W) * FS)]
            Ls.append(dsp.integrated_lufs(sig[span[0]:span[1]], FS))
            Bs.append(bands_window(s0, s0 + W))
            Lm.append(m("integrated_lufs", sig, Ls[-1], span=span))
            Bm.append(m("band_db_window", sig, Bs[-1], n_fft=N, start=s0 * FS, end=(s0 + W) * FS))
        Bs = np.array(Bs)
        ls = max(Ls) - min(Ls)
        bs = np.max(Bs.max(axis=0) - Bs.min(axis=0))
        whole = abs(W / loop_s - round(W / loop_s)) < 1e-9
        row(sec, f"window {label}: LUFS spread over start", "~0" if whole else "-", f"{ls:.2f} LU",
            "<=0.2" if whole else "-", (ls <= 0.2) if whole else None,
            fixture("spread", Lm, [0.0], "invariance", 0.0, 0.2) if whole else None)
        row(sec, f"window {label}: worst band spread over start", "~0" if whole else "-", f"{bs:.2f} dB",
            "<=0.5" if whole else "-", (bs <= 0.5) if whole else None,
            fixture("spread", Bm, [0.0], "invariance", 0.0, 0.5) if whole else None)

    # C) settling after a +3 dB gain step at t0.
    t0 = 12.0
    g = np.ones((len(sig), 1))
    g[int(t0 * FS):] = 10 ** (3 / 20)
    sig2 = sig * g
    fr2, starts2, N = dsp.fft_band_frames(sig2, FS, edges)
    h = N / 2 / FS                                     # frames lag real time by N/2
    pre_w = [(t0 - h - loop_s) * FS, (t0 - h) * FS]
    pre_span = [int((t0 - loop_s) * FS), int(t0 * FS)]
    pre_b = dsp.band_db(dsp.window_mean(fr2, starts2, N, *pre_w))
    pre_l = dsp.integrated_lufs(sig2[pre_span[0]:pre_span[1]], FS)
    W = loop_s

    def window_at(t, fresh):
        a = t0 + h if fresh else t - h - W               # fresh: no frame may start before t0
        w = [a * FS, (t - h) * FS]
        span = [int((t0 if fresh else t - W) * FS), int(t * FS)]
        b = dsp.band_db(dsp.window_mean(fr2, starts2, N, *w))
        lu = dsp.integrated_lufs(sig2[span[0]:span[1]], FS)
        return b, lu, w, span

    def err_at(t, fresh):
        b, lu, _, _ = window_at(t, fresh)
        return max(np.max(np.abs(b - pre_b - 3)), abs(lu - pre_l - 3))

    settle = None
    for t in np.arange(t0 + 0.1, t0 + 12, 0.05):
        if err_at(t, False) <= 0.2 and settle is None:
            settle = t - t0
        elif err_at(t, False) > 0.2:
            settle = None
    row(sec, "sliding 4-bar window: time to settle within 0.2 dB", f"~{W + N / FS:.2f} s",
        "never" if settle is None else f"{settle:.2f} s", "-", None)
    NOTES.append("sliding-window error after step (t-t0: dB): " + ", ".join(
        f"{t - t0:.1f}:{err_at(t, False):.2f}" for t in np.arange(t0 + 1, t0 + 12, 1.0)))
    for bars in (1, 2, 4):
        t = t0 + bars * 2.0 + (2 * h if bars == 4 else h)
        e = err_at(t, True)
        ok = (e <= 0.1) if bars == 4 else None
        b, lu, w, span = window_at(t, True)
        ms = [m("band_db_window", sig2, pre_b, n_fft=N, start=pre_w[0], end=pre_w[1]),
              m("band_db_window", sig2, b, n_fft=N, start=w[0], end=w[1]),
              m("integrated_lufs", sig2, pre_l, span=pre_span), m("integrated_lufs", sig2, lu, span=span)]
        row(sec, f"reset window, read after {bars} bar(s){' + 1 frame' if bars == 4 else ''}",
            "0 err" if bars == 4 else "-", f"max err {e:.2f} dB", "<=0.1 dB" if bars == 4 else "-", ok,
            fixture("delta", ms, [3.0, 3.0], "analytic", -0.1, 0.1, pairs=[[0, 1], [2, 3]]) if bars == 4 else None)


SECTIONS = [section_dynamics_stereo, section_bands, section_masking, section_averaging]


def run():
    loop = make_loop()
    write("loop", np.tile(loop, (4, 1)))
    section_loudness(loop)
    section_true_peak(loop)
    for fn in SECTIONS:
        fn(loop)


def main():
    global OUT
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--out", default=OUT)
    args = ap.parse_args()
    OUT = args.out
    run()
    report(args.check)


def report(check=False):
    w = [max(len(str(r[i])) for r in ROWS + [("Section", "Check", "Expected", "Measured", "Tol", "Status")])
         for i in range(6)]
    hdr = ("Section", "Check", "Expected", "Measured", "Tol", "Status")
    lines = ["  ".join(str(h).ljust(w[i]) for i, h in enumerate(hdr))]
    lines.append("  ".join("-" * w[i] for i in range(6)))
    for r in ROWS:
        lines.append("  ".join(str(c).ljust(w[i]) for i, c in enumerate(r)))
    n_pass = sum(r[5] == "PASS" for r in ROWS)
    n_fail = sum(r[5] == "FAIL" for r in ROWS)
    lines.append("")
    lines.append(f"PASS {n_pass}  FAIL {n_fail}  info {sum(r[5] == 'info' for r in ROWS)}")
    lines += [""] + NOTES
    text = "\n".join(lines)
    print(text)
    if check:
        with open(RESULTS) as fh:
            diff = list(difflib.unified_diff(fh.read().splitlines(), lines, RESULTS, "this run", lineterm=""))
        print("\n".join(diff) if diff else f"same as {RESULTS}")
        sys.exit(1 if n_fail or diff else 0)
    with open(RESULTS, "w") as fh:
        fh.write(text + "\n")
    sys.exit(1 if n_fail else 0)


if __name__ == "__main__":
    main()
