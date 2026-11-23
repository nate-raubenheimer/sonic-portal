#!/usr/bin/env python3
"""Summarize probe JSONL logs per case into a pass/fail table. THROWAWAY.
usage: analyze.py <runsdir> <case...>"""
import glob, json, os, sys
from collections import defaultdict

EXPECT_TRACKS = {"clap": 4, "vst3": 4, "au": 4, "xproc": 4, "two-masters": 2, "render": 2}


def load(d):
    evs = []
    for f in glob.glob(os.path.join(d, "*.jsonl")):
        if os.path.basename(f) in ("checks.jsonl",):
            continue
        for l in open(f):
            try:
                evs.append(json.loads(l))
            except Exception:
                pass
    return sorted(evs, key=lambda e: e.get("ts", 0))


def summarize(case, d):
    evs = load(d)
    rows = []
    def row(name, ok, detail=""):
        rows.append((case, name, "PASS" if ok else ("INFO" if ok is None else "FAIL"), detail))

    cons = [e for e in evs if e["ev"] == "construct"]
    role = {e["id"]: e["role"] for e in cons}
    procs = sorted({(e["pid"], os.path.basename(e["proc"]), e["wrapper"]) for e in cons})
    row("instances", None, f"{sum(r=='master' for r in role.values())} master, {sum(r=='track' for r in role.values())} track; procs={procs}")
    want = EXPECT_TRACKS.get(case, int(os.environ.get("SP_EXPECT", "4")))
    tracks = {i for i, r in role.items() if r == "track"}

    # IPC: per variant, which track ids did any master register
    for v in ("tcp", "uds", "shm"):
        reg = {e["peer"] for e in evs if e["ev"] == "ipc_register" and e.get("variant") == v and e["peer"] in tracks}
        pong = {e["peer"] for e in evs if e["ev"] == "ipc_pong" and e.get("variant") == v and e["peer"] in tracks}
        acks = {e["id"] for e in evs if e["ev"] == "ipc_ack" and e.get("variant") == v}
        if v == "shm":
            acks = reg
        ok = len(reg) >= want and len(pong) >= want
        if case == "render": ok = None  # offline render is shorter than the 1 s ping/scan cadence
        rtts = [e["rttMs"] for e in evs if e["ev"] == "ipc_pong" and e.get("variant") == v and "rttMs" in e]
        row(f"ipc {v}: register+ping", ok, f"registered {len(reg)}/{want}, ponged {len(pong)}, acked {len(acks)}" + (f", rtt max {max(rtts):.0f}ms" if rtts else ""))
    errs = [e for e in evs if e["ev"] == "ipc_error"]
    if errs:
        row("ipc errors", False, str(errs[:3]))

    # Track info
    tp = defaultdict(set)
    cols = defaultdict(set)
    for e in evs:
        if e["ev"] == "track_properties":
            if e.get("name"): tp[e["id"]].add(e["name"])
            if e.get("colourARGB"): cols[e["id"]].add(e["colourARGB"])
    named = [i for i in tracks if tp.get(i)]
    if case != "render" or tracks:
        row("track name via updateTrackProperties", len(named) >= want if case not in ("render",) else None,
            f"{len(named)}/{len(tracks)} named: {sorted({n for s in tp.values() for n in s})}")
        row("track colour via updateTrackProperties", None, f"{sum(1 for i in tracks if cols.get(i))}/{len(tracks)} with colour: {sorted({c for s in cols.values() for c in s})[:6]}")
    cc = [e for e in evs if e["ev"] == "vst3_channel_context"]
    if cc:
        keys = defaultdict(set)
        for e in cc:
            for k in ("index", "namespace", "namespaceOrder", "pluginLocation", "uid"):
                if e.get(k) is not None: keys[k].add(str(e[k]))
        row("vst3 IInfoListener extra keys", None, "; ".join(f"{k}={sorted(v)[:6]}" for k, v in keys.items()) or "none provided")
    ct = [e for e in evs if e["ev"] == "clap_track_info"]
    if ct:
        row("clap track-info flags", None, str(sorted({(e["name"], e["isMaster"], e["isBus"], e["isReturn"], e["hasColour"]) for e in ct})[:300]) + " (name,isMaster,isBus,isReturn,hasColour)")
    if any(e["ev"] == "track_properties" and e.get("name") == "Lead Vox (renamed)" for e in evs):
        row("live rename propagated", True, "Lead Vox (renamed)")
    elif case in ("vst3", "au", "clap"):
        row("live rename propagated", False, "")

    # Transport / playhead
    ph = [e["ph"] for e in evs if e["ev"] == "playhead"]
    if ph:
        bpms = sorted({round(p["bpm"], 2) for p in ph if p.get("bpm") is not None})
        sigs = sorted({p["sig"] for p in ph if p.get("sig")})
        loops = sorted({(round(p["loopStart"], 3), round(p["loopEnd"], 3)) for p in ph if p.get("loopStart") is not None})
        row("playhead bpm", bool(bpms), f"seen {bpms}")
        row("playhead time signature", bool(sigs), f"{sigs}")
        row("playhead isPlaying seen true", any(p["playing"] for p in ph) if case not in ("two-masters",) else None, "")
        row("playhead isLooping seen true", any(p["looping"] for p in ph) if case in ("vst3", "au", "clap") else None, "")
        row("playhead loop points (ppq)", bool(loops) if case in ("vst3", "au", "clap") else None, f"{loops[:4]}")
        row("playhead ppq + bar start", any(p.get("ppq") is not None and p.get("barStart") is not None for p in ph),
            f"e.g. {[(round(p['ppq'],3), p['barStart']) for p in ph if p.get('ppq') is not None][-1:]}")
        row("playhead barCount / hostTime", None, f"barCount {sorted({p['barCount'] for p in ph})[:5]}, hostTime {sorted({p['hostTime'] for p in ph})}")
    prep = [e for e in evs if e["ev"] == "prepare"]
    if prep:
        row("prepare (sr/maxBlock/nonRealtime)", None, str(sorted({(e["sampleRate"], e["maxBlock"], e["nonRealtime"]) for e in prep})))
    blk = [(e["minBlock"], e["maxBlock"]) for e in evs if e["ev"] == "playhead" and e.get("maxBlock")]
    if blk:
        row("actual block sizes min/max", None, f"{min(b[0] for b in blk if b[0])}/{max(b[1] for b in blk)}")

    # MCP lifecycle
    ml = [e for e in evs if e["ev"] == "mcp_listen"]
    if ml:
        row("mcp listen events", None, f"ports {[e['port'] for e in ml]}, busy {[e['port'] for e in evs if e['ev']=='mcp_port_busy']}")
        stops = [e for e in evs if e["ev"] == "mcp_stopped"]
        row("mcp server stopped for every master destroyed", len(stops) == len(ml), f"{len(stops)} stopped / {len(ml)} started")
        sd = [e["shutdownMs"] for e in evs if e["ev"] == "destruct" and role.get(e["id"]) == "master"]
        if sd: row("master destructor time", None, f"{sd} ms")
        inits = [e for e in evs if e["ev"] == "mcp_initialize"]
        if inits:
            row("mcp clients seen", None, str(sorted({(json.dumps(e.get("client")), e["negotiated"]) for e in inits})))

    # bash-side checks
    cf = os.path.join(d, "checks.jsonl")
    if os.path.exists(cf):
        for l in open(cf):
            c = json.loads(l)
            row("check: " + c["check"], c["ok"], c["detail"][:80].replace("\n", " "))
    return rows


def main():
    runs, cases = sys.argv[1], sys.argv[2:]
    allrows = []
    for c in cases:
        d = os.path.join(runs, c)
        if os.path.isdir(d):
            allrows += summarize(c, d)
    w = max(len(r[1]) for r in allrows) if allrows else 10
    print(f"\n{'case':<12} {'item':<{w}} result  detail")
    for c, n, s, d in allrows:
        print(f"{c:<12} {n:<{w}} {s:<6}  {d[:150]}")
    fails = sum(1 for r in allrows if r[2] == "FAIL")
    print(f"\n{sum(1 for r in allrows if r[2]=='PASS')} pass, {fails} fail, {sum(1 for r in allrows if r[2]=='INFO')} info")


main()
