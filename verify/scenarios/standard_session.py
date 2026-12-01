"""SP Track learns its track's name, colour and role from REAPER, and reads the loop while playing.

The manual kit's session (docs/spikes/manual-host-tests.md): 128 bpm in 3/4, four named tracks with
SP Track, a loop over bars 2 to 5 (ppq 3 to 12), and a rename mid-play. One more SP Track sits on the
master.

REAPER 7.86 sends a CLAP plugin the new name at once. It sends VST3 and AU plugins the new channel
context only when an FX chain changes, which is also what the spike #3 logs show. So after the rename
the driver inserts a JSFX on another track, and the rename deadline for VST3 and AU starts there.

Pass means every track's name reached its instance, the rename reached the plugin within 1 s of
REAPER sending it, VST3 and CLAP gave every track a colour, the master instance knew it was the master
(VST3 namespace MASTER, CLAP IS_FOR_MASTER, AU from the name REAPER gives it), and every instance read
the loop as ppq 3 to 12 in 3/4 at 128 bpm while playing, and as unknown once stopped. AU has no
colour property, so the AU variant skips the colour check.

Host: REAPER, one launch per format. Run: verify/reaper/run.sh standard_session [fmt=vst3|au|clap]
"""
from __future__ import annotations

import json
import os
import time

from checks import Check, Scenario, Track, constructed, destructed

VARIANTS = [{"fmt": "vst3"}, {"fmt": "au"}, {"fmt": "clap"}]
PREFIX = {"vst3": "VST3:", "au": "AU:", "clap": "CLAP:"}
TRACKS = [("Lead Vocal", (255, 0, 0)), ("Rhythm Guitar", (0, 160, 0)), ("Bass", (0, 0, 255)), ("Drums Bus", (200, 200, 0))]
RENAMED = "Lead Vox (renamed)"
BPM = 128.0
BEATS = 3  # 3/4
LOOP_PPQ = (3.0, 12.0)
# Wall-clock ms just before the driver renames, and just before it changes an FX chain.
MARKS = {"rename": "rename-mark.json", "nudge": "nudge-mark.json"}


def seconds(ppq: float) -> float:
    return ppq * 60.0 / BPM


def events(evs: list[dict], name: str) -> list[dict]:
    return [e for e in evs if e["ev"] == name]


def split(run, fmt: str) -> tuple[dict, dict]:
    """Track instances (any of whose names is one of ours) and the rest, which should be the master."""
    ours = {n for n, _ in TRACKS} | {RENAMED}
    tracks, others = {}, {}
    for key, evs in run.instances("track", fmt).items():
        names = {e.get("name") for e in events(evs, "track_info")}
        (tracks if names & ours else others)[key] = evs
    return tracks, others


def names_arrived(run, fmt: str) -> Check:
    tracks, _ = split(run, fmt)
    seen = {e["name"] for evs in tracks.values() for e in events(evs, "track_info") if e.get("name_source") == "host"}
    missing = [n for n, _ in TRACKS if n not in seen]
    return Check(f"host names reached SP Track {len(TRACKS) - len(missing)}/{len(TRACKS)}", not missing,
                 f"missing {missing}" if missing else f"seen {sorted(seen)}")


def mark_ms(run, which: str) -> int | None:
    if not os.path.exists(run.path(MARKS[which])):
        return None
    with open(run.path(MARKS[which])) as f:
        return json.load(f)["ms"]


def rename_latency(run, fmt: str) -> Check:
    sent_by = "rename" if fmt == "clap" else "nudge"
    name = f"rename reached SP Track within 1 s of the {sent_by}"
    marks = {w: mark_ms(run, w) for w in MARKS}
    if None in marks.values():
        return Check(name, False, f"marks {marks}: a hook never ran")
    hits = [e["ts"] for e in run.events if e["ev"] == "track_info" and e.get("name") == RENAMED]
    if not hits:
        return Check(name, False, f"no track_info named {RENAMED!r}")
    # Upper bounds: the driver acts one defer tick or more after each mark.
    latency = min(hits) - marks[sent_by]
    return Check(name, 0 <= latency <= 1000,
                 f"{min(hits) - marks['rename']} ms after the rename, {min(hits) - marks['nudge']} ms after the nudge")


def colours(run, fmt: str) -> Check:
    tracks, _ = split(run, fmt)
    last = {k: events(evs, "track_info")[-1] for k, evs in tracks.items()}
    missing = sorted(last[k].get("name") for k in last if "colour" not in last[k])
    return Check("every track has a host colour", len(last) == len(TRACKS) and not missing,
                 f"{len(last)} tracks, missing on {missing}" if missing else
                 ", ".join(f"{v.get('name')} {v['colour']}" for v in last.values()))


def master_role(run, fmt: str) -> Check:
    _, others = split(run, fmt)
    if len(others) != 1:
        return Check("the master instance knows it is the master", False, f"{len(others)} candidates: {sorted(others)}")
    evs = next(iter(others.values()))
    infos = events(evs, "track_info")
    role = infos[-1].get("role") if infos else None
    if fmt == "vst3":
        flag = [e.get("namespace") for e in events(evs, "vst3_channel_context")]
        flag_ok, what = "MASTER" in flag, f"namespace {flag}"
    elif fmt == "clap":
        flag = [e.get("is_for_master") for e in events(evs, "clap_track_info")]
        flag_ok, what = True in flag, f"is_for_master {flag}"
    else:  # AU gives no role. REAPER names the master track MASTER, which the name guess catches.
        flag_ok, what = True, f"name {[e.get('name') for e in infos]}"
    return Check("the master instance knows it is the master", flag_ok and role == "master", f"{what}, role {role}")


def loop_while_playing(run, fmt: str) -> Check:
    insts = run.instances("track", fmt)
    bad = []
    for key, evs in insts.items():
        heads = events(evs, "playhead")
        playing = [e for e in heads if e.get("playing") and e.get("loop_known")]
        ok = any(abs(e["loop_start_ppq"] - LOOP_PPQ[0]) < 1e-3 and abs(e["loop_end_ppq"] - LOOP_PPQ[1]) < 1e-3
                 and abs(e.get("bpm", 0) - BPM) < 1e-6 and e.get("time_sig") == f"{BEATS}/4" for e in playing)
        stopped = heads and not heads[-1].get("playing") and not heads[-1].get("loop_known")
        if not (ok and stopped):
            bad.append(f"{key}: playing {[(e.get('loop_start_ppq'), e.get('loop_end_ppq'), e.get('time_sig')) for e in playing][:2]}, "
                       f"last {heads[-1] if heads else None}")
    return Check(f"loop read as ppq {LOOP_PPQ[0]:g} to {LOOP_PPQ[1]:g} in {BEATS}/4 while playing, unknown when stopped",
                 bool(insts) and not bad, "; ".join(bad) if bad else f"{len(insts)} instances")


def scenario(fmt: str = "vst3") -> Scenario:
    fx = PREFIX[fmt] + "SP Track"

    def marker(which: str):
        def mark(run):
            with open(run.path(MARKS[which]), "w") as f:
                json.dump({"ms": int(time.time() * 1000)}, f)
            return [Check(f"marked the {which}", True)]
        return mark

    def stopped(run):
        return [Check("transport stopped before quit", True)]

    def checks(run):
        out = [constructed(run, "track", fmt, len(TRACKS) + 1), names_arrived(run, fmt), rename_latency(run, fmt),
               master_role(run, fmt), loop_while_playing(run, fmt), destructed(run)]
        if fmt != "au":  # AU has no colour property
            out.insert(3, colours(run, fmt))
        return out

    steps = [
        {"act": "loop", "start": seconds(LOOP_PPQ[0]), "end": seconds(LOOP_PPQ[1])},
        {"act": "play", "after": 1},
        {"act": "handshake", "name": "rename", "after": 2},
        {"act": "rename", "track": 0, "name": RENAMED},
        {"act": "recolour", "track": 1, "rgb": [255, 128, 0], "after": 0.5},
        {"act": "handshake", "name": "nudge", "after": 1},
        {"act": "insert_fx", "track": 2, "fx": "JS: Volume Adjustment"},  # makes REAPER resend VST3 and AU info
        {"act": "stop", "after": 1},
        {"act": "handshake", "name": "stopped", "after": 1},  # lets the playhead log see the stop
    ]
    return Scenario([Track(name, fx=[fx], rgb=rgb) for name, rgb in TRACKS], master_fx=[fx], steps=steps, checks=checks,
                    hooks={"rename": marker("rename"), "nudge": marker("nudge"), "stopped": stopped}, bpm=BPM, beats=BEATS)
