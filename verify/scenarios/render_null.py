"""P02's live check: SP Track on 4 tracks and SP Master on the master pass audio through unchanged.

One pink-noise item on the first track is rendered offline and must null against its source at or
below -120 dBFS. Every instance must log construct and a prepare at 48 kHz with 512-sample blocks.
gain=0.5 halves the item's volume: the null check must then fail, which proves it can.

Host: REAPER, one launch per format. Run: verify/reaper/run.sh render_null [fmt=vst3|au|clap] [gain=0.5]
"""
from checks import Scenario, Track, constructed, nulls, pink_noise, prepared

VARIANTS = [{"fmt": "vst3"}, {"fmt": "au"}, {"fmt": "clap"}]
PREFIX = {"vst3": "VST3:", "au": "AU:", "clap": "CLAP:"}
NAMES = ["Lead Vocal", "Rhythm Guitar", "Bass", "Drums Bus"]


def scenario(fmt: str = "vst3", gain: float = 1.0) -> Scenario:
    source = pink_noise()
    tracks = [Track(name, fx=[PREFIX[fmt] + "SP Track"]) for name in NAMES]
    tracks[0].media, tracks[0].gain = source, gain

    def checks(run):
        return [constructed(run, "track", fmt, 4), constructed(run, "master", fmt, 1), prepared(run, 48000, 512),
                nulls(run.path("render.wav"), source)]

    # The 3 s settle before rendering matches P02's hand check.
    return Scenario(tracks, master_fx=[PREFIX[fmt] + "SP Master"], steps=[{"act": "render", "after": 3}], checks=checks)
