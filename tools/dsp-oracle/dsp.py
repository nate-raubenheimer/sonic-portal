"""Telemetry metric definitions from spike 05 (docs/spikes/05-telemetry-dsp.md), kept as the reference
oracle for the C++ Analyzer. run_all.py, export_golden.py and some verify/ scenarios import it. It is
never run on its own and never ships.

Signals are float arrays shaped (samples, channels), full scale = 1.0.
Every metric takes the whole snapshot window and returns one number.
"""
import numpy as np
from scipy import signal

BANDS = [
    ("sub_20_60", 20, 60),
    ("bass_60_250", 60, 250),
    ("low_mid_250_500", 250, 500),
    ("mid_500_2k", 500, 2000),
    ("upper_mid_2k_4k", 2000, 4000),
    ("presence_4k_8k", 4000, 8000),
    ("air_8k_20k", 8000, 20000),
]
CLAMP_DB = 60.0
TINY = 1e-30


def db10(p):
    return 10 * np.log10(np.maximum(p, TINY))


def clamp(v):
    return float(np.clip(v, -CLAMP_DB, CLAMP_DB))


# ---------------------------------------------------------------- loudness (BS.1770-4)

def k_filter(x, fs):
    """K-weighting for any sample rate (libebur128 analog-prototype design). At 48 kHz it
    reproduces the BS.1770 coefficient table."""
    f0, G, Q = 1681.974450955533, 3.999843853973347, 0.7071752369554196
    K = np.tan(np.pi * f0 / fs)
    Vh = 10 ** (G / 20)
    Vb = Vh ** 0.4996667741545416
    a0 = 1 + K / Q + K * K
    b1 = [(Vh + Vb * K / Q + K * K) / a0, 2 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0]
    a1 = [1, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0]
    f0, Q = 38.13547087602444, 0.5003270373238773
    K = np.tan(np.pi * f0 / fs)
    a0 = 1 + K / Q + K * K
    b2 = [1, -2, 1]
    a2 = [1, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0]
    return signal.lfilter(b2, a2, signal.lfilter(b1, a1, x, axis=0), axis=0)


def _window_ms(y, fs, length_s, step_s, start=0):
    """Mean square per channel for windows of length_s every step_s. Returns (n, ch), starts."""
    n = int(round(length_s * fs))
    s = int(round(step_s * fs))
    c = np.vstack([np.zeros((1, y.shape[1])), np.cumsum(y.astype(np.float64) ** 2, axis=0)])
    starts = np.arange(start, len(y) - n + 1, s)
    return (c[starts + n] - c[starts]) / n, starts


def _loudness(ms_per_channel):
    # Channel weights are 1.0 for L and R (BS.1770 Table 3).
    return -0.691 + db10(np.sum(ms_per_channel, axis=-1))


def gate_mask(x, fs, z=None):
    """BS.1770-4 gating on 400 ms blocks with 75% overlap. Returns blocks' mean squares and
    the boolean mask of blocks that pass the -70 LUFS absolute and -10 LU relative gates."""
    z = k_filter(x, fs) if z is None else z
    ms, starts = _window_ms(z, fs, 0.4, 0.1)
    lk = _loudness(ms)
    passed = lk > -70.0
    if not passed.any():
        return ms, passed, starts
    rel = _loudness(ms[passed].mean(axis=0)) - 10.0
    return ms, passed & (lk > rel), starts


def integrated_lufs(x, fs):
    ms, mask, _ = gate_mask(x, fs)
    if not mask.any():
        return -np.inf
    return float(_loudness(ms[mask].mean(axis=0)))


def short_term_series(x, fs):
    """Short-term loudness (3 s rectangular window, ungated) every 100 ms.
    Returns (t_end_seconds, lufs)."""
    ms, starts = _window_ms(k_filter(x, fs), fs, 3.0, 0.1)
    return (starts + int(round(3.0 * fs))) / fs, _loudness(ms)


def short_term_lufs(x, fs):
    """Short-term loudness of the last 3 s of the window."""
    z = k_filter(x, fs)[-int(round(3.0 * fs)):]
    return float(_loudness(np.mean(z ** 2, axis=0)))


# ---------------------------------------------------------------- true peak (BS.1770-4 Annex 2)

def _tp_filter(kind, fs):
    if kind == "fir49":       # 12 taps per phase, the Annex 2 size; windowed sinc
        return signal.firwin(49, 0.25, window=("kaiser", 5.0)) * 4, 4
    if kind == "flat4":       # 4x, passband flat to 20 kHz, images rejected from fs-20k
        h = signal.remez(97, [0, 20000, fs - 20000, 2 * fs], [1, 0], fs=4 * fs)
        return h * 4, 4
    raise ValueError(kind)


def true_peak_db(x, fs, kind="flat4"):
    """True peak in dBTP: max |x| after 4x (or 8x) oversampling, never below sample peak."""
    sp = np.max(np.abs(x))
    if kind == "sample":
        return float(20 * np.log10(max(sp, TINY)))
    peaks = [sp]
    for c in range(x.shape[1]):
        if kind == "poly4":
            y = signal.resample_poly(x[:, c], 4, 1)
        elif kind == "poly8":
            y = signal.resample_poly(x[:, c], 8, 1)
        else:
            h, up = _tp_filter(kind, fs)
            y = signal.upfirdn(h, x[:, c], up=up)
        peaks.append(np.max(np.abs(y)))
    return float(20 * np.log10(max(max(peaks), TINY)))


# ---------------------------------------------------------------- dynamics and stereo

def crest_factor_db(x, fs, peak="flat4", gated=True):
    """Crest = true peak (dBTP) minus RMS (dBFS, channel-averaged, unweighted).
    gated=True averages RMS only over the 400 ms blocks that pass the BS.1770 loudness gate,
    so silence in the window does not inflate crest."""
    pk = true_peak_db(x, fs, peak)
    if gated:
        ms_unweighted, _ = _window_ms(x, fs, 0.4, 0.1)
        _, mask, _ = gate_mask(x, fs)
        if not mask.any():
            return None
        ms = ms_unweighted[mask].mean()
    else:
        ms = np.mean(x ** 2)
    return float(pk - db10(ms))


def phase_correlation(x):
    """Pearson correlation of L and R without mean removal, over the whole window. -1..+1."""
    l, r = x[:, 0], x[:, 1]
    d = np.sqrt(np.sum(l * l) * np.sum(r * r))
    return None if d == 0 else float(np.sum(l * r) / d)


def stereo_width_db(x):
    """Side-to-mid energy ratio in dB. M=(L+R)/2, S=(L-R)/2. Mono = -60 (clamp floor),
    uncorrelated equal L/R = 0, polarity-inverted = +60. A side gain of g dB moves it g dB."""
    m = (x[:, 0] + x[:, 1]) / 2
    s = (x[:, 0] - x[:, 1]) / 2
    return clamp(db10(np.sum(s * s)) - db10(np.sum(m * m)))


def balance_db(x, fs):
    """R minus L loudness in dB (K-weighted energy). Positive = right is louder."""
    z = k_filter(x, fs)
    return clamp(db10(np.sum(z[:, 1] ** 2)) - db10(np.sum(z[:, 0] ** 2)))


# ---------------------------------------------------------------- bands

def fft_size(fs, n48=16384):
    return int(2 ** round(np.log2(n48 * fs / 48000)))


def stft_power(x, fs, n_fft, hop=None):
    """One-sided power spectrum per frame, channel-averaged, scaled so that summing bins gives
    the frame's mean square (Parseval with Hann window-energy normalisation).
    Returns P (frames, bins), freqs, frame start samples."""
    hop = hop or n_fft // 4
    w = signal.windows.hann(n_fft, sym=False)
    nfr = 1 + (len(x) - n_fft) // hop
    starts = hop * np.arange(nfr)
    idx = np.arange(n_fft)[None, :] + starts[:, None]
    P = 0
    for c in range(x.shape[1]):
        P = P + np.abs(np.fft.rfft(x[idx, c] * w, axis=1)) ** 2
    scale = np.full(n_fft // 2 + 1, 2.0)
    scale[0] = scale[-1] = 1.0
    P = P * scale / (x.shape[1] * n_fft * np.sum(w ** 2))
    return P, np.fft.rfftfreq(n_fft, 1 / fs), starts


def bin_bands(freqs, edges):
    """Each FFT bin belongs to exactly one band: lo <= f < hi."""
    return [np.where((freqs >= lo) & (freqs < hi))[0] for lo, hi in edges]


def fft_band_frames(x, fs, edges, n_fft=None, hop=None):
    n_fft = n_fft or fft_size(fs)
    P, f, starts = stft_power(x, fs, n_fft, hop)
    return np.stack([P[:, b].sum(axis=1) for b in bin_bands(f, edges)], axis=1), starts, n_fft


def window_mean(frames, starts, n_fft, a, b):
    """Power mean of the frames whose centre lies in [a, b) (samples). With hop = N/4 the
    Hann^2 weights sum to a constant, so every sample in [a, b) gets equal weight apart from
    soft edges of N/2 on each side. Real time: at time t use [t - N/2 - W, t - N/2)."""
    c = starts + n_fft // 2
    sel = (c >= a) & (c < b)
    return frames[sel].mean(axis=0)


def band_powers_fft(x, fs, n_fft=None):
    """Snapshot band power = power mean over frames (linear mean square, channel-averaged)."""
    frames, _, _ = fft_band_frames(x, fs, [(lo, hi) for _, lo, hi in BANDS], n_fft)
    return frames.mean(axis=0)


def band_powers_iir(x, fs, kind="lr4"):
    """Parallel band-pass bank: highpass(lo) then lowpass(hi), mean square of the output.
    lr4 = Linkwitz-Riley 4th order (two cascaded 2nd-order Butterworth), bw4 = 4th-order Butterworth."""
    out = []
    for _, lo, hi in BANDS:
        if kind == "lr4":
            hp = signal.butter(2, lo, "highpass", fs=fs, output="sos")
            lp = signal.butter(2, hi, "lowpass", fs=fs, output="sos")
            sos = np.vstack([hp, hp, lp, lp])
        else:
            sos = np.vstack([signal.butter(4, lo, "highpass", fs=fs, output="sos"),
                             signal.butter(4, hi, "lowpass", fs=fs, output="sos")])
        out.append(np.mean(signal.sosfilt(sos, x, axis=0) ** 2))
    return np.array(out)


def band_db(p):
    """dBFS on the AES17 scale: a full-scale sine reads 0 dBFS (mean square 0.5)."""
    return db10(2 * np.asarray(p))


def tonal_db(p):
    """Band power relative to the track's total power in the 7 bands. Level-independent."""
    p = np.asarray(p)
    return db10(p / max(p.sum(), TINY))


# ---------------------------------------------------------------- masking

def fine_edges():
    """~1/3-octave sub-bands nested inside the 7 bands (30 total). Returns edges, coarse index."""
    edges, parent = [], []
    for i, (_, lo, hi) in enumerate(BANDS):
        n = max(1, int(round(3 * np.log2(hi / lo))))
        e = lo * (hi / lo) ** (np.arange(n + 1) / n)
        edges += list(zip(e[:-1], e[1:]))
        parent += [i] * n
    return edges, np.array(parent)


def fine_frames(x, fs, n_fft=None, hop=None):
    edges, _ = fine_edges()
    frames, _, _ = fft_band_frames(x, fs, edges, n_fft or fft_size(fs, 4096), hop)
    return frames


SIGNIFICANCE_DB = 30.0


def eligible(coarse_a, coarse_b, floor_db=SIGNIFICANCE_DB):
    """A band counts for a pair only if it is within floor_db of each track's loudest band."""
    a, b = db10(coarse_a), db10(coarse_b)
    return (a >= a.max() - floor_db) & (b >= b.max() - floor_db)


def overlap_c1(coarse_a, coarse_b, coarse_all):
    """C1: per 7-band, window-averaged. 10log10(2 min(Pa,Pb) / sum of all tracks' P)."""
    v = db10(2 * np.minimum(coarse_a, coarse_b) / np.maximum(coarse_all, TINY))
    return np.where(eligible(coarse_a, coarse_b), v, -np.inf)


def overlap_c2(fa, fb, f_all, parent):
    """C2: per ~1/3-octave cell and per frame, take min(Pa,Pb); sum cells inside each 7-band
    and over the window; divide by the summed power of all tracks in that band.
    overlap_db = 10log10(2 * sum min / sum all). 0 dB = only these two tracks, identical level
    in every cell. Arrays are (frames, 30)."""
    num = np.minimum(fa, fb).sum(axis=0)
    den = f_all.sum(axis=0)
    n = np.bincount(parent, num, len(BANDS))
    d = np.bincount(parent, den, len(BANDS))
    ca = np.bincount(parent, fa.mean(axis=0), len(BANDS))
    cb = np.bincount(parent, fb.mean(axis=0), len(BANDS))
    return np.where(eligible(ca, cb), db10(2 * n / np.maximum(d, TINY)), -np.inf)


def spread(p, up_db=12.0, down_db=27.0):
    """Excitation pattern on the 30 sub-bands: masking spreads 12 dB/band upward, 27 dB/band down."""
    k = np.arange(len(p))
    d = k[:, None] - k[None, :]                  # target minus masker index
    att = np.where(d >= 0, -up_db * d, down_db * d)
    return (10 ** (att / 10)) @ p


def masked_c3(p_target, p_masker, parent, index_db=6.0, importance_db=15.0):
    """C3: fraction of the target's energy that lies under the masker's spread excitation
    (minus a masking index). Asymmetric. Bands that are not within importance_db of the
    target's loudest band return -inf (not important to the target)."""
    e = spread(p_masker) * 10 ** (-index_db / 10)
    num = np.bincount(parent, np.minimum(p_target, e), len(BANDS))
    den = np.bincount(parent, p_target, len(BANDS))
    out = db10(num / np.maximum(den, TINY))
    out[db10(den) < db10(den.max()) - importance_db] = -np.inf
    return out


def severity(v, high, medium, low):
    if v >= high:
        return "high"
    if v >= medium:
        return "medium"
    if v >= low:
        return "low"
    return "none"


C2_THRESHOLDS = (-3.0, -6.0, -10.0)
C1_THRESHOLDS = C2_THRESHOLDS
C3_THRESHOLDS = (-1.0, -3.0, -6.0)
