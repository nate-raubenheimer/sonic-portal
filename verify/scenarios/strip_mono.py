"""P28's mono check: SP Track on a mono bus in REAPER (VST3), where the strip runs its Mono layout.

REAPER's VST3 channel_config "1" makes the instance mono in and mono out; REAPER feeds it the left
channel and passes the right one around it. Stereo pink noise is rendered with SP Track at level
+6 dB, pan R100 and width +6 dB. On a mono output pan is held at centre and the Mono layout has no
side signal, so the left of the render must be exactly the source's left at +6 dB, and the right must
null against the source's right. The mono to stereo pan law (constant power, unity per side at
centre) needs a mono to stereo bus, which REAPER's channel_config cannot make; the juce.track unit
test covers it.

AU and CLAP report no channel_config in REAPER, so this runs for VST3 only. `mono=0` skips the
channel_config step: the stereo instance then pans hard right, the left goes silent, and the level
check must fail.

Host: REAPER, VST3 only. Needs numpy. Run: verify/reaper/run.sh strip_mono [mono=0]
"""
import math

import numpy as np

from checks import Check, Scenario, Track, constructed, pink_noise, prepared
from scenarios.strip_render import SPEC, automated_names, frames, param_steps, within

VARIANTS = [{"fmt": "vst3"}]


def scenario(fmt: str = "vst3", mono: int = 1) -> Scenario:
    source = pink_noise()
    values = {"level": 6.0, "pan": 1.0, "width": 6.0}
    config = [{"act": "fx_config", "track": 0, "slot": 0, "key": "channel_config", "value": "1"}] if mono else []
    steps = config + param_steps(fmt, 0, values) + [{"act": "render", "after": 1}]

    def checks(run):
        cfg = [e for e in run.driver if e.get("act") == "fx_config"]
        io = f"{cfg[-1].get('inputs')} in, {cfg[-1].get('outputs')} out" if cfg else "no fx_config step"
        out = [constructed(run, "track", fmt, 1), prepared(run, 48000, 512),
               Check("REAPER made the instance mono in and out", bool(cfg) and cfg[-1].get("inputs") == 1 and cfg[-1].get("outputs") == 1, io),
               automated_names(run, [SPEC[pid][1] for pid in values])]
        try:
            x, y = frames(source), frames(run.path("render.wav"))
        except (OSError, ValueError) as e:
            return out + [Check("render readable", False, str(e))]
        skip = 24000  # 0.5 s: past the first 20 ms ramp from the defaults, with margin
        xl, yl = x[skip:, 0], y[skip:len(x), 0]
        g = float(np.dot(yl, xl) / np.dot(xl, xl))
        residual = float(np.max(np.abs(yl - g * xl)))
        out.append(within("left level, pan and width without effect", 20 * math.log10(abs(g)) if g else -math.inf, 6.0, 0.01))
        out.append(Check("left is the source's left times one gain (residual <= -100 dBFS)", residual <= 1e-5,
                         f"residual peak {20 * math.log10(residual) if residual else -math.inf:.1f} dBFS"))
        out.append(nulls_channel(y[:len(x), 1], x[:, 1]))
        return out

    return Scenario([Track("Mono", fx=["VST3:SP Track"], media=source)], steps=steps, checks=checks)


def nulls_channel(render: np.ndarray, source: np.ndarray) -> Check:
    peak = float(np.max(np.abs(render - source)))
    db = 20 * math.log10(peak) if peak else -math.inf
    return Check("right passes around the mono instance (<= -120 dBFS)", db <= -120, f"diff peak {db:.2f} dBFS")
