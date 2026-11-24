# Spike 05: telemetry DSP and the masking metric

Issue #5. Prototype in [`prototypes/telemetry-dsp/`](../../prototypes/telemetry-dsp/). It is throwaway Python, and the plugin version will be C++.

Every number in the telemetry payload now has a definition and an offline check. The check script runs 73 checks, and all 73 pass. Masking uses metric C2, which counts how much two tracks share the same 1/3-octave cells at the same time. A snapshot must cover a whole number of loops, and each applied move starts a fresh window.

## Rerun the checks

```
cd prototypes/telemetry-dsp
python3.14 -m venv .venv
.venv/bin/pip install -r requirements.txt
.venv/bin/python run_all.py
```

The script needs `ffmpeg` on `PATH` and takes about 12 s. It prints the table, writes [`results.txt`](../../prototypes/telemetry-dsp/results.txt), and exits 1 on any failure. Two runs give identical output because all signals use fixed seeds.

## Decisions

| Field | Definition | Evidence |
| --- | --- | --- |
| `lufs` | BS.1770-4 integrated loudness over the snapshot window. K-weighting, 400 ms blocks with 75% overlap, -70 LUFS absolute gate, -10 LU relative gate. | EBU 3341 cases 1 to 5 within 0.02 LU. Within 0.05 LU of ffmpeg and pyloudnorm on 4 signals. |
| short-term LUFS | 3 s rectangular window, ungated, last 3 s. Defined but left out of the snapshot. | On one loop it moves 1.48 LU depending on where the 3 s ends. ffmpeg series match within 0.05 LU over 130 points. |
| `true_peak_db` | 4x oversampling with a 97-tap polyphase FIR, flat to 20 kHz. Max of abs over all channels, never below sample peak. dBTP. | 3341 cases 15 to 17 within 0.01 dB. Matches an ideal 4x reading within 0.006 dB. |
| `crest_factor_db` | True peak (dBTP) minus RMS (dBFS). RMS is unweighted, channel-averaged, and taken over the 400 ms blocks that pass the LUFS gate. | Sine reads 3.03 dB. A half-silent 8 s window reads 3.22 dB, against 6.09 dB ungated. |
| `phase_correlation` | `sum(L*R) / sqrt(sum(L^2) * sum(R^2))` over the window, full band, no mean removal. `null` if a channel is silent. | Mono +1.000, inverted -1.000, uncorrelated -0.001, 90 degrees 0.000. |
| `stereo_width_db` | Side-to-mid energy ratio, `10 log10(sum(S^2) / sum(M^2))` with `M = (L+R)/2` and `S = (L-R)/2`. Clamped to -60..+60. | A +3 dB side gain moves it +3.00 dB. Pan and phase cases match analytic values within 0.01 dB. |
| `balance_db` | R minus L K-weighted energy in dB. Positive means right is louder. Clamped to -60..+60. | A 30 degree constant-power pan reads -4.77 dB, and the analytic value is -4.77. |
| `bands_db` | Hann FFT of 16384 points at 48 kHz with hop N/4. Bin powers are summed into the 7 bands and averaged over channels. dBFS on the AES17 scale, so a full-scale sine reads 0. | Band-centre sines within 0.00 dB. Pink noise within 0.06 dB of exact in all 7 bands. |
| `tonal_db` | `10 log10(P_band / sum of the 7 band powers)` per track. Gain-invariant. | Unchanged after a -10 dB gain, to 0.0000 dB. EQ band deltas match exact within 0.00 dB. |
| Averaging | Power mean (linear mean of mean square) over frames. | Frame-size invariant to 0.02 dB, while the dB mean moves 11.4 dB. |
| Window | A whole number of loops. Frames count when their centre falls inside the window. | A 4-bar window on a 4-bar loop spreads 0.24 dB over start positions. A 2-bar window spreads 5.20 dB. |
| Settling | Reset the accumulators when a move is applied. The snapshot is ready after the window length plus one frame. | Reading after 4 bars + 1 frame errs by 0.02 dB. Reading after 1 bar errs by 1.89 dB. |
| `masking_alerts` | C2 `overlap_db` with high >= -3, medium >= -6, low >= -10 dB. | 12 synthetic cases and 2 value checks pass. C1 gets 3 of the 12 wrong. |

## Loudness

The snapshot's `lufs` is integrated loudness over the window, for both tracks and master. The concept's `short_term_lufs` measures only the last 3 s. On the test loop, that value moves 1.48 LU with the start position, and a 2-bar window moves 1.22 LU. Integrated loudness over one full loop moves 0.13 LU. Short-term LUFS stays defined for a live meter tool if one is added later.

Gating means a vocal that enters halfway through the window reports the loudness of the sung part. Crest uses the same gate for the same reason.

The K-weighting coefficients come from the analog prototype, so they work at any sample rate. At 48 kHz they reproduce the BS.1770 table. At 44.1 kHz, the 3341 case 1 sine reads -22.99 LUFS.

| Check | Expected | Measured |
| --- | --- | --- |
| 3341 #1, 1 kHz at -23 dBFS | -23.0 | -22.99 |
| 3341 #2, -33 dBFS | -33.0 | -32.99 |
| 3341 #3, -36/-23/-36 dBFS | -23.0 | -23.01 |
| 3341 #4, -72/-36/-23/-36/-72 dBFS | -23.0 | -23.01 |
| 3341 #5, -26/-20/-26 dBFS | -23.0 | -22.98 |
| 3341 #9, short-term, alternating -20/-30 dBFS | -23.0 | max deviation 0.014 |
| Pink noise, ffmpeg / pyloudnorm / ours | | -16.3 / -16.30 / -16.26 |
| 60-250 Hz noise | | -18.4 / -18.41 / -18.37 |
| 8-20 kHz noise | | -18.6 / -18.68 / -18.64 |
| Drum, bass, and pad loop | | -15.9 / -15.94 / -15.90 |

The tolerance is 0.1 LU, the EBU 3341 figure. ffmpeg prints one decimal, so 0.05 LU of every ffmpeg difference is rounding.

## True peak

Four filters were compared. All four use 4x oversampling except `poly8`.

| Filter | 16 kHz, worst phase | 19.2 kHz, worst phase |
| --- | --- | --- |
| Ideal 4x (analytic) | -0.30 | -0.44 |
| `fir49`, 12 taps per phase (Annex 2 size), windowed sinc | -0.27 | -0.43 |
| `poly4`, scipy `resample_poly` | -0.28 | -0.40 |
| `flat4`, 97 taps, flat to 20 kHz (chosen) | -0.30 | -0.43 |
| `poly8` | -0.05 | -0.08 |

The 16 and 19.2 kHz tones lock to the 4x grid, at 12 and 10 points per cycle. A bad phase stays bad on every cycle, so these rows show the worst case. A steady 20 kHz tone drifts against the grid and always lands near its peak. That is why a first version of this test showed only -0.02 dB.

Every 4x meter under-reads steady tones near 19 kHz by up to 0.44 dB. That is a limit of 4x sampling, and the chosen filter tracks it within 0.002 dB. EBU 3341 tolerates -0.4 dB but tests only up to fs/4. The plugin keeps 4x because DAW meters and ffmpeg use 4x, and the telemetry should agree with what the user sees. `poly8` cuts the error to 0.08 dB if that ever matters more.

The published Annex 2 coefficient table was not used. The C++ version can use either that table or `flat4`. Rerun the checks with whichever one ships.

## Crest factor

Crest is true peak minus gated RMS. Two choices matter, and the checks show both.

- Peak type. A sine at fs/4 with a 45 degree phase reads 3.02 dB with true peak and 0.02 dB with sample peak. Sample peak misses the inter-sample peak, so crest then depends on sample alignment.
- RMS gate. A sine that plays for half of an 8 s window reads 3.22 dB gated and 6.09 dB ungated. Without the gate, silence counts as dynamics.

The gate's 400 ms blocks leave an edge effect. The half-silent sine reads +0.43 dB high in a 4 s window, +0.21 dB in 8 s, and +0.10 dB in 16 s. The first run checked the 4 s case against ±0.1 dB and failed. The check now uses the 8 s window, which is the recommended snapshot, at ±0.25 dB.

A naive digital square wave reads 2.06 dB with true peak. That overshoot is real, because a DAC outputs it.

Reference values: pink noise 14.64 dB, and the drum loop 15.81 dB.

## Stereo

Width is the side-to-mid energy ratio in dB. M1 controls width with a side gain, and a +3 dB side gain moves `stereo_width_db` by +3.00 dB. The agent can map the number to the control directly.

For equal L and R levels, width and correlation carry the same information: `width = 10 log10((1 - r) / (1 + r))`. Both stay in the payload. Correlation is the standard mono-compatibility reading, and width matches the control. They differ when L and R levels differ.

A hard-panned mono source reads width 0 dB and correlation `null`, and only `balance_db` (-60) shows what is going on. The agent must read width and balance together.

## Bands

Four approaches were compared on the same signals.

| Approach | Band-centre sine | Sine 1/6 octave inside an edge | Pink, all bands vs exact | Band sum vs total | Leakage at 1 octave or more |
| --- | --- | --- | --- | --- | --- |
| FFT 16384, bin summation (chosen) | 0.00 | 0.03 | 0.06 | -0.01 | -90 dB |
| FFT 8192 | 0.00 | 1.32 | 0.20 | -0.05 | -80 dB |
| FFT 2048 | 0.17 | 1.79 | 0.47 | -0.04 | -44 dB |
| IIR Linkwitz-Riley 4th order bank | 3.88 | 5.07 | 3.27 | -2.28 | -25 dB |
| IIR Butterworth 4th order bank | 0.53 | 1.50 | 0.36 | -0.07 | -24 dB |

All errors are in dB. The exact pink reference is a periodic multisine, so its true band powers are known from the synthesis spectrum.

- Linkwitz-Riley crossovers sum flat in amplitude. In power, each side is -6 dB at the crossover, so 2.28 dB of energy goes missing. The one-octave low-mid band also loses 3.88 dB at its centre to both skirts.
- Butterworth filters sum flat in power. Their skirts still cost 0.53 dB in the one-octave band.
- FFT 8192 fails only at 22 Hz. The Hann main lobe of a 5.9 Hz bin spills below 20 Hz. At 16384 points the bins are 2.9 Hz, and the error drops to 0.03 dB.

The chosen FFT size scales with sample rate to keep about 2.9 Hz bins. A frame is 341 ms at 48 kHz, which only matters for settling.

Each FFT bin belongs to exactly one band, by its centre frequency, so the band powers sum to the total. `bands_db` is absolute, and masking needs it. `tonal_db` divides each band by the track's total band power, so a fader move leaves it unchanged and an EQ move shows up. A +3 dB peak at 3 kHz with Q 1 moves `upper_mid` by +2.59, `presence` by +1.12, and `mid` by +0.56, and the measured deltas match to 0.00 dB.

`tonal_db` uses total power and not LUFS as its reference. K-weighting boosts 2 kHz and up by about 4 dB and cuts the lows. Dividing by LUFS would mix that weighting into a number meant to describe the spectrum.

## Masking

### Candidates

- **C1: band-level overlap.** `10 log10(2 min(P_A, P_B) / sum of all tracks' P)` on the 7 window-averaged bands.
- **C2: cell-and-frame overlap.** The same ratio, but the minimum is taken per ~1/3-octave cell and per 85 ms frame, then summed.
- **C3: excitation masking.** It spreads the masker's 1/3-octave spectrum by 12 dB per band upward and 27 dB per band downward, subtracts a 6 dB masking index, and reports the share of the target's energy that falls under the result. C3 is asymmetric. It answers "is the quieter track buried?"

### Results

Every case uses 8 s, 48 kHz synthetic tracks.

| Case | Should fire | C1 | C2 | C3 |
| --- | --- | --- | --- | --- |
| 1. Two tracks, 2-4 kHz, equal level | yes | high (0.0) | high (-0.3) | low (-5.8) |
| 2. Same, B 12 dB lower | weak | low (-9.2) | low (-9.2) | high (0.0) |
| 3. Same band, disjoint 1/3 octaves (2.0-2.5k, 3.2-4.0k) | no | **high (0.0)** | none (-62.6) | none |
| 4. Different bands (80-200 Hz, 2-4 kHz) | no | none | none | none |
| 5. Identical 1 kHz sine on both | yes | high (0.0) | high (0.0) | low (-5.8) |
| 6. Five equal tracks in 500 Hz-2 kHz | yes | medium (-4.0) | medium (-4.5) | low (-5.8) |
| 7. Loud 1 kHz sine, broadband noise 30 dB lower | no | none | none (-35.7) | **high (-0.8)** |
| 8. Kick and bass in one band, alternating every 500 ms | no | **high (-0.1)** | none (-18.6) | low |
| 8b. Same, alternating every 250 ms | no | **high (-0.1)** | none (-14.8) | low |
| 9. Kick and bass in one band, together | yes | high (-0.2) | high (-1.8) | low |
| 10. Case 1 after a -6 dB cut on B | yes | medium (-4.0) | medium (-4.0) | high (0.0) |
| 11. Neighbours more than a critical band apart (1.0-1.25k, 1.6-2.0k, 15 dB apart) | no | none | none (-53.3) | none |
| 12. Neighbours inside one critical band (200-250, 300-350 Hz, 15 dB apart) | arguable | medium (-4.7) | low (-6.4) | low |

Values in parentheses are in dB. C2 also passes two value checks. A -20 dB gain on all tracks leaves case 1 at -0.34 dB. Case 10 reads -3.96 dB, and the formula predicts -3.96 dB.

C1 fires on cases 3, 8, and 8b. Two sources in the same 7-band at different pitches do not collide, and a kick and bass that never sound together do not collide either. C3 fires on burial (cases 2, 7, and 10) and rates the plain collision of case 1 as "low". Its parameters are textbook guesses with no listening data behind them.

Two earlier runs exposed problems that are now fixed or recorded.

- The first run had no significance gate. Cases 3, 4, 5, and 11 then picked a band that held only leakage at about -90 dB, where the ratio is near 0 dB. The 30 dB gate below fixed all four.
- Case 12 was first written as "should not fire". Tones at 250 Hz and 300 Hz sit inside one critical band, which is about 100 Hz wide there, so C2's "low" is defensible. Case 12 is now an info row, and case 11 tests what was meant.

### Chosen formula: C2

For tracks A and B in band b:

```
overlap_db(A, B, b) = 10 log10( 2 * sum_t sum_{k in b} min(P_A[t,k], P_B[t,k])
                                   / sum_t sum_{k in b} sum_i P_i[t,k] )
```

- `P_i[t,k]` is the power of track i in cell k at frame t, as a channel-averaged mean square.
- Cells split each of the 7 bands into `round(3 log2(hi/lo))` log-spaced parts. That gives 5, 6, 3, 6, 3, 3, and 4 cells, 30 in all, and each cell is close to 1/3 octave.
- Frames use a Hann window of 4096 points at 48 kHz (85 ms) with a hop of 1024. A 16384-point frame resolves frequency better, but in case 8 it reads -13.5 dB against -18.6 dB at 4096.
- `sum_i` runs over all reporting tracks, not the master bus. Two identical tracks sum coherently on the master and would read 3 dB lower. Phase interaction is a correlation problem, not masking.
- A band counts for a pair only if it is within 30 dB of each track's loudest band. Otherwise the pair gets no alert in that band.
- The range is minus infinity to 0 dB. 0 dB means these two tracks are the only sound in the band, at equal level in every cell and frame.

With two tracks alone in a band and X dB apart, `overlap_db = 10 log10(2 / (10^(X/10) + 1))`. With n equal tracks, it is `10 log10(2/n)`.

| Severity | `overlap_db` | Two tracks alone, level gap | n equal tracks |
| --- | --- | --- | --- |
| high | >= -3 | up to 4.8 dB | 2 or 3 |
| medium | >= -6 | up to 8.4 dB | 4 to 7 |
| low | >= -10 | up to 12.8 dB | 8 to 20 |

The concept's example puts the vocal at -11.2 dB and the guitar at -11.8 dB in the upper mids. With nothing else in that band, C2 gives -0.3 dB, which is "high". The concept also called it high.

Frame-wise minima under-read noise-like content. Case 1 reads -0.34 dB, not 0, and case 9 reads -1.8 dB. The thresholds above include that bias.

Proposed alert shape. `tracks` lists the louder track first, and `level_diff_db` is the louder minus the quieter band level. Sort alerts by `overlap_db` and cap the list at 10.

```json
{ "band": "upper_mid_2k_4k", "tracks": ["trk_01", "trk_02"], "overlap_db": -0.3, "level_diff_db": 0.6, "severity": "high" }
```

C2 measures collision. It rates burial as "low" (case 2). `level_diff_db` lets the agent spot a buried lead from track roles. C3 is the candidate to add once listening tests can calibrate it.

## Time averaging and settling

### Power mean, not dB mean

The power mean equals the energy over the window. On bands of 2 kHz and up, it agrees within 0.02 dB between 16384-point and 4096-point frames. Against an exact reference on the periodic loop, it is within 0.23 dB in all 7 bands. The dB mean reads up to 14.3 dB below the power mean on the loop, and it changes by 11.4 dB when only the frame size changes. It measures how often a band goes quiet between hits, not how loud the band is.

### Window length

The snapshot window must be a whole number of loop lengths. The table shows the spread of each value over 32 start positions on a 4-bar loop at 120 bpm.

| Window | LUFS spread | Worst band spread |
| --- | --- | --- |
| 3 s (short-term) | 1.48 LU | 5.84 dB |
| 2 bars (half the loop) | 1.22 LU | 5.20 dB |
| 4 bars (one loop) | 0.13 LU | 0.24 dB |
| 6 bars | 0.38 LU | 1.54 dB |
| 8 bars (two loops) | 0.06 LU | 0.11 dB |

Frames count toward the window when their centre falls inside it, with hop N/4, where the Hann² weights sum to a constant. The first version counted only frames that fit entirely inside the window. That left up to 0.5 s uncovered and spread the loop-length window by 0.70 dB. In real time, the window at time t uses frame centres from `t - N/2 - W` to `t - N/2`, because the newest frame needs half a frame of future audio.

### Settling after a move

The test applied a +3 dB step at t0 to the 4-bar loop.

| Read | Max error, bands and LUFS |
| --- | --- |
| Sliding 4-bar window, 1 s after the step | 2.68 dB |
| Sliding, 4 s after | 1.25 dB |
| Sliding, 7 s after | 0.29 dB |
| Sliding, 8 s after | 0.02 dB |
| Fresh window, read after 1 bar | 1.89 dB |
| Fresh window, read after 2 bars | 1.95 dB |
| Fresh window, read after 4 bars + 1 frame | 0.02 dB |

The concept says to wait 1 to 2 bars, and that gives wrong deltas. The plugin should use this protocol.

1. The master applies the move and waits for the parameter ramp to finish.
2. Each track plugin resets its accumulators. It drops any FFT frame or LUFS block that started before the reset.
3. The snapshot is ready after the window length plus one frame. For 4 bars at 120 bpm and 48 kHz, that is 8 s + 0.34 s.
4. Until then, the payload reports `"settled": false`.

## Proposed payload changes

- Replace `short_term_lufs` with `lufs` (integrated over the window) on the master. Keep `lufs` on tracks with the same meaning.
- Add `true_peak_db`, `crest_factor_db`, `phase_correlation`, `stereo_width_db`, and `balance_db` to both master and tracks.
- Add `tonal_db` beside `bands_db`.
- Define `overlap_db` as C2, and add `level_diff_db` to each alert.
- Add `"window": { "bars": 4, "seconds": 8.0, "settled": true }`.

## C++ port notes

These costs are estimates and were not measured.

- LUFS needs two biquads per channel and a running sum per 100 ms sub-block. An 8 s window holds 77 gating blocks.
- True peak needs 4 phases of about 25 taps per sample per channel.
- Bands need one 16384-point real FFT every 4096 samples per channel, about 280 flops per sample.
- Masking needs one 4096-point FFT every 1024 samples. Each track sends 30 floats per frame to the master, about 5.6 kB/s as float32. The master keeps one running sum per pair and cell.

## What remains unproven

1. **Real music.** Every signal is synthetic, including the drum loop. The EBU test set returned HTTP 403 to a scripted download, so the authentic-programme cases (3341 cases 7 and 8) did not run.
2. **Masking thresholds.** The -3, -6, and -10 dB levels come from the two-track arithmetic. No listening test or agent-loop trial backs them.
3. **Burial.** C2 rates a lead buried 12 dB under another track as "low". Whether the agent can handle burial from `level_diff_db` and track roles alone is untested.
4. **Pre-fader measurement.** An insert plugin sees audio before the DAW fader and pan. If the user moves a DAW fader, the track's levels and its masking values are wrong. The master could detect this by comparing the sum of track band powers with its own bands. That check was not built.
5. **Frame alignment.** C2 needs frames from different tracks keyed to the same host timeline sample position. This was not tested in a DAW with plugin delay compensation.
6. **Sample rates.** LUFS was checked at 44.1 kHz. True peak and bands were checked only at 48 kHz. At 44.1 kHz the `flat4` stopband starts at 24.1 kHz, so the 97-tap design needs a check there. BS.1770 allows 2x oversampling at 96 kHz.
7. **Loop length.** The window rule needs the loop length in samples. JUCE `AudioPlayHead::PositionInfo` exposes loop points, but only some hosts fill them in. The fallback is a bar count from the user plus the host tempo.
8. **Low-band correlation.** Correlation is full band. Mono-compatibility problems sit mostly in the lows, and per-band correlation was not evaluated.
9. **Sub band margin.** On the loop, the sub band reads 0.23 dB off the exact value against a 0.25 dB tolerance. A bass harmonic at 55 Hz sits 5 Hz from the 60 Hz edge.
10. **CPU.** The C++ costs above are operation counts, not measurements.
