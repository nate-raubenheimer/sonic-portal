# Render through the plug-ins unchanged

A user bounces a mix with SP Track and SP Master in the chain and gets exactly the audio they would get without them: the plug-ins pass audio through bit for bit, in VST3, AU and CLAP.

## Sub-features

- `null-pass` renders a 20 s pink-noise item through 4 SP Tracks and SP Master. The render nulls against the source at or below -120 dBFS.
- `null-prepare` logs construct and a prepare at 48 kHz with 512-sample blocks for every instance.
- `null-catches` fails the null check when the item's gain is 0.5, which proves the check can fail.

## How to get to it (user POV)

- In REAPER, choose File, Render, with SP Track on the tracks and SP Master on the master.

## Driving it with verify/reaper/run.sh

Preconditions:

- `verify/reaper/run.sh --doctor` reports every row ok.
- `ffmpeg` is on PATH. The first run makes the fixture `verify/runs/fixtures/pink-48k-20s.wav`.

- **All formats.** Run `verify/reaper/run.sh render_null`. Per variant, `render nulls against source (<= -120 dBFS)` PASS with `diff peak -inf dBFS`, plus the construct, prepare, driver and quit rows. Exit status 0. The `wall time` line is the kit's own cost.
- **Render time.** Read the `render` line in `verify/runs/render_null/latest/fmt=<fmt>/driver.jsonl`. `render_seconds` is REAPER's offline render time for 20 s of audio.
- **Break it.** Run `verify/reaper/run.sh render_null gain=0.5`. Every variant's null row FAILs with a diff peak near -19 dBFS. The other rows still PASS. Exit status 1.

## Gotchas

- A silent render does not null, so offline media fails the check rather than passing it. The driver reloads offline media before rendering, and `media_reloaded` lines in `driver.jsonl` show when it did.
- The source and the render must have the same length and channel count. A render range other than the whole project fails on shape before any sample is compared.
- Render time spreads by over a second between runs on the same machine (P02, n=5 per format). It cannot resolve a plug-in's processing cost. The perf kit (P04) measures that.
