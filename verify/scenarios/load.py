"""SP Track on 4 tracks and SP Master on the master load, run, and unload cleanly, while the driver
exercises every action it supports.

While REAPER plays, a handshake checks the live logs: all 5 instances are constructed and prepared
at 48 kHz with 512-sample blocks. The driver then sets a loop, changes tempo, renames, recolours,
inserts a JSFX ahead of SP Track and automates it, deletes and re-inserts an SP Track, saves and reads
the undo state. Each action checks its own readback. After quit, every instance must have destructed.

Host: REAPER, one launch per format. Run: verify/reaper/run.sh load [fmt=vst3|au|clap]
"""
from checks import Scenario, Track, constructed, destructed, prepared

VARIANTS = [{"fmt": "vst3"}, {"fmt": "au"}, {"fmt": "clap"}]
PREFIX = {"vst3": "VST3:", "au": "AU:", "clap": "CLAP:"}
NAMES = ["Lead Vocal", "Rhythm Guitar", "Bass", "Drums Bus"]


def scenario(fmt: str = "vst3") -> Scenario:
    track_fx = PREFIX[fmt] + "SP Track"

    def running(run):
        return [constructed(run, "track", fmt, 4), constructed(run, "master", fmt, 1), prepared(run, 48000, 512)]

    def checks(run):
        # 4 SP Tracks, plus the one re-inserted on the last track.
        return [constructed(run, "track", fmt, 5), constructed(run, "master", fmt, 1), prepared(run, 48000, 512), destructed(run)]

    steps = [
        {"act": "loop", "start": 2.0, "end": 6.0},
        {"act": "play", "after": 1},
        {"act": "handshake", "name": "running", "after": 2},
        {"act": "tempo", "bpm": 100},
        {"act": "rename", "track": 0, "name": "Lead Vox (renamed)"},
        {"act": "recolour", "track": 1, "rgb": [255, 128, 0]},
        {"act": "stop", "after": 1},
        {"act": "insert_fx", "track": 2, "fx": "JS: Volume Adjustment", "slot": 0},
        {"act": "automate", "track": 2, "slot": 0, "param": 0, "points": [[0.0, 0.25], [4.0, 0.75]]},
        {"act": "delete_fx", "track": 3, "slot": 0},
        {"act": "insert_fx", "track": 3, "fx": track_fx, "after": 0.5},
        {"act": "save"},
        {"act": "undo_state"},
    ]
    return Scenario([Track(name, fx=[track_fx]) for name in NAMES], master_fx=[PREFIX[fmt] + "SP Master"], steps=steps,
                    checks=checks, hooks={"running": running})
