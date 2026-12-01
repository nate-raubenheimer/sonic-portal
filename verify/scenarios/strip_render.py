"""P28's live check: SP Track's strip, read back from an offline render in REAPER.

Stereo pink noise with independent channels is rendered through SP Track at level +6 dB, pan R50,
width +3 dB and band 3 at 1 kHz, +6 dB, Q 1, set by one-point automation envelopes. The checks
estimate the 2x2 transfer matrix from the source to the render in each 5 Hz bin from 40 Hz to 16 kHz,
and read the settings back from it. The strip is EQ, then M/S side gain s, then pan gains pl and pr,
then level g, so at a frequency where the EQ is E:

    left out  = g pl E ((1 + s) / 2 L + (1 - s) / 2 R)
    right out = g pr E ((1 - s) / 2 L + (1 + s) / 2 R)

The row sums give g pl E and g pr E, and each row's difference over its sum gives s. E is the RBJ
cookbook bell, which the band check compares against at 1 kHz. Stereo pan is balance: R50 leaves the
right at unity and scales the left by cos(pi / 4).

`instances=8` puts SP Track on 8 tracks of the same noise, for P28's render-speed check. `skew` adds
that many dB to the level SP Track gets but not to the expected one: `skew=0.1` must fail the level
check, which proves the check resolves 0.1 dB.

Needs numpy. automation.py and strip_mono.py import its parameter table and helpers.

Host: REAPER, one launch per format. Run: verify/reaper/run.sh strip_render [fmt=vst3|au|clap] [instances=8] [skew=0.1]
"""
import json
import math

import numpy as np

from checks import Check, Scenario, Track, constructed, pink_noise, prepared, read_wav

VARIANTS = [{"fmt": "vst3"}, {"fmt": "au"}, {"fmt": "clap"}]
PREFIX = {"vst3": "VST3:", "au": "AU:", "clap": "CLAP:"}
RATE = 48000

# SP Track's parameters in host order (juce/track/TrackParams.cpp): (id, name, lo, hi, log scaled).
PARAMS = [("level", "Level", -60, 12, False), ("pan", "Pan", -1, 1, False), ("width", "Width", -24, 6, False)]
for _b in range(1, 6):
    PARAMS += [(f"band{_b}_freq", f"Band {_b} Freq", 20, 20000, True), (f"band{_b}_gain", f"Band {_b} Gain", -15, 15, False),
               (f"band{_b}_q", f"Band {_b} Q", 0.2, 10, True)]
PARAMS += [("bypass", "Bypass", 0, 1, False)]
SPEC = {p[0]: p for p in PARAMS}

# JUCE lists AU parameters sorted by the hash of their ID (juce_audio_plugin_client_AU_1.mm), and
# REAPER shows them in that order. VST3 and CLAP keep host order.
AU_ORDER = (["pan", "level", "width", "bypass"] + [f"band{b}_{k}" for b in range(1, 6) for k in ("freq", "gain")]
            + [f"band{b}_q" for b in range(1, 6)])


def index(fmt: str, pid: str) -> int:
    return AU_ORDER.index(pid) if fmt == "au" else [p[0] for p in PARAMS].index(pid)


def normalise(pid: str, value: float) -> float:
    _, _, lo, hi, log = SPEC[pid]
    return math.log(value / lo) / math.log(hi / lo) if log else (value - lo) / (hi - lo)


def param_steps(fmt: str, track: int, values: dict[str, float]) -> list[dict]:
    """One-point automation envelopes that hold each parameter at its value for the whole project."""
    return [{"act": "automate", "track": track, "slot": 0, "param": index(fmt, pid), "points": [[0.0, normalise(pid, v)]]}
            for pid, v in values.items()]


def automated_names(run, expected: list[str]) -> Check:
    """Each automate step, in order, landed on the parameter it meant: REAPER's name for its index."""
    names = [e.get("name") for e in run.driver if e.get("act") == "automate"]
    return Check("automated parameters are the intended ones", names == expected,
                 f"{len(names)} envelopes" + ("" if names == expected else f", got {names}, expected {expected}"))


def frames(path: str) -> np.ndarray:
    w = read_wav(path)
    return np.frombuffer(w.samples, dtype=np.float32).reshape(-1, w.channels).astype(np.float64)


def transfer(x: np.ndarray, y: np.ndarray, nfft: int = 9600) -> tuple[np.ndarray, np.ndarray]:
    """Per-bin transfer matrix H (bins, outputs, inputs) with y = H x, from Hann-windowed cross spectra.

    Solving H = Syx Sxx^-1 per bin, rather than dividing one cross spectrum by one auto spectrum, keeps
    the two inputs' leakage into each other's estimate out of the result."""
    win = np.hanning(nfft)[:, None]
    sxx = syx = 0
    for start in range(0, len(x) - nfft, nfft // 2):
        xf = np.fft.rfft(x[start:start + nfft] * win, axis=0)
        yf = np.fft.rfft(y[start:start + nfft] * win, axis=0)
        sxx = sxx + np.einsum("fi,fj->fij", xf, xf.conj())
        syx = syx + np.einsum("fo,fj->foj", yf, xf.conj())
    return np.fft.rfftfreq(nfft, 1 / RATE), syx @ np.linalg.inv(sxx)


def bell_db(freqs: np.ndarray, f0: float, gain_db: float, q: float) -> np.ndarray:
    """RBJ cookbook peaking EQ magnitude in dB at 48 kHz."""
    a, w0 = 10 ** (gain_db / 40), 2 * math.pi * f0 / RATE
    alpha = math.sin(w0) / (2 * q)
    b = [1 + alpha * a, -2 * math.cos(w0), 1 - alpha * a]
    den = [1 + alpha / a, -2 * math.cos(w0), 1 - alpha / a]
    z = np.exp(-1j * 2 * np.pi * freqs / RATE)
    return 20 * np.log10(np.abs((b[0] + b[1] * z + b[2] * z * z) / (den[0] + den[1] * z + den[2] * z * z)))


def within(name: str, got: float, want: float, tol: float, unit: str = "dB") -> Check:
    return Check(f"{name} {want:+.2f} {unit} +/- {tol:g}", abs(got - want) <= tol, f"measured {got:+.4f} {unit}")


def scenario(fmt: str = "vst3", instances: int = 1, skew: float = 0.0) -> Scenario:
    source = pink_noise()
    want = {"level": 6.0, "pan": 0.5, "width": 3.0, "band3_freq": 1000.0, "band3_gain": 6.0, "band3_q": 1.0}
    sent = {**want, "level": want["level"] + skew}
    tracks = [Track(f"Strip {i + 1}", fx=[PREFIX[fmt] + "SP Track"], media=source) for i in range(instances)]
    steps = [s for i in range(instances) for s in param_steps(fmt, i, sent)]

    def checks(run):
        out = [constructed(run, "track", fmt, instances), prepared(run, RATE, 512),
               automated_names(run, [SPEC[pid][1] for _ in range(instances) for pid in sent])]
        try:
            # Every track plays the same noise through the same settings, so the master sum is instances times one strip.
            x, y = frames(source), frames(run.path("render.wav")) / instances
        except (OSError, ValueError) as e:
            return out + [Check("render readable", False, str(e))]
        skip = RATE // 2  # the first 20 ms ramp from the defaults, with margin
        freqs, h = transfer(x[skip:], y[skip:len(x)])
        band = (freqs >= 40) & (freqs <= 16000)
        sum_l, sum_r = h[:, 0, 0] + h[:, 0, 1], h[:, 1, 0] + h[:, 1, 1]
        width_l, width_r = (h[:, 0, 0] - h[:, 0, 1]) / sum_l, (h[:, 1, 1] - h[:, 1, 0]) / sum_r
        eq_db = bell_db(freqs, want["band3_freq"], want["band3_gain"], want["band3_q"])
        # Right is unity under R50 balance, so its row sum over the predicted EQ is the level.
        level_db = float(np.median(20 * np.log10(np.abs(sum_r[band])) - eq_db[band]))
        pan_db = float(np.median(20 * np.log10(np.abs(sum_l[band] / sum_r[band]))))
        width_db = float(np.median(20 * np.log10(np.abs(np.concatenate([width_l[band], width_r[band]])))))
        k = int(np.argmin(np.abs(freqs - want["band3_freq"])))
        band_db = float(20 * np.log10(abs(sum_r[k]))) - level_db
        spread = float(np.ptp(20 * np.log10(np.abs(sum_r[band])) - eq_db[band]))
        summary = {"level_db": level_db, "pan_db": pan_db, "width_db": width_db, "band3_db": band_db, "level_spread_db": spread}
        with open(run.path("strip.json"), "w") as f:
            json.dump(summary, f, indent=1)
        return out + [
            within("level", level_db, want["level"], 0.05),
            within("pan R50 balance, left vs right", pan_db, 20 * math.log10(math.cos(math.pi / 4)), 0.05),
            within("width", width_db, want["width"], 0.05),
            within("band 3 at 1 kHz vs RBJ", band_db, float(eq_db[k]), 0.1),
        ]

    return Scenario(tracks, steps=steps + [{"act": "render", "after": 1}], checks=checks, timeout=180)
