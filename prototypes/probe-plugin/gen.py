#!/usr/bin/env python3
"""Generate a REAPER project (.RPP) and a Lua driver for one matrix case. THROWAWAY.

usage: gen.py <case> <outdir>
Writes <outdir>/<case>.RPP and <outdir>/<case>.lua (and for xproc: -a/-b pairs).
"""
import os, sys

VST_TRACK = '''<VST "VST3: SP Probe {role} (Sonic Portal)" "SP Probe {role}.vst3" 0 "" {uid}{{ABCDEF019182FAEB535072745370{code}30}} ""
  {state}
  PAAAAAEAAAAAAAAAAAAAAEpVQ0VQcml2YXRlRGF0YQABAUJ5cGFzcwABAQMAHQAAAAAAAABKVUNFUHJpdmF0ZURhdGEAAAAAAAAAAA==
  AAAAAAAA
>'''
VST = {
    "Master": dict(uid="1120569830", code="6D", state="5onKQu5e7f4CAAAAAQAAAAAAAAACAAAAAAAAAAIAAAABAAAAAAAAAAIAAAAAAAAATAAAAAEAAAD//wAA"),
    "Track": dict(uid="1493767495", code="74", state="RxUJWe5e7f4CAAAAAQAAAAAAAAACAAAAAAAAAAIAAAABAAAAAAAAAAIAAAAAAAAATAAAAAEAAAD//wAA"),
}
AU = {"Master": "1399876912", "Track": "1399878704"}


def fx(fmt, role):
    if fmt == "vst3":
        return VST_TRACK.format(role=role, **VST[role])
    # AU with no state blob: REAPER instantiates with defaults
    return f'<AU "AU: SP Probe {role} (Sonic Portal)" "Sonic Portal: SP Probe {role}" "" 1635083896 {AU[role]} 1397781108\n>'


def chain(tag, fxs):
    body = ""
    for f in fxs:
        body += "BYPASS 0 0 0\n" + f + "\nFLOATPOS 0 0 0 0\nWAK 0 0\n"
    ind = "    "
    return f"  <{tag}\n    SHOW 0\n    LASTSEL 0\n    DOCKED 0\n" + "".join(ind + l + "\n" for l in body.splitlines()) + "  >\n"


TRACKS = [("Lead Vocal", 0x1FF0000), ("Rhythm Guitar", 0x100FF00), ("Bass", 0x10000FF), ("Drums Bus", 0x1808080)]


def rpp(master_fxs, tracks, extra=""):
    out = '<REAPER_PROJECT 0.1 "7.86/macOS-arm64" 0 0\n  TEMPO 128 3 4 0\n  LOOP 1\n  SELECTION 0 0\n' + extra
    if master_fxs:
        out += "  MASTER_FX 1\n" + chain("MASTERFXLIST", master_fxs)
    for name, col, fxs in tracks:
        # REAPER PEAKCOL is 0x01BBGGRR
        r, g, b = (col >> 16) & 255, (col >> 8) & 255, col & 255
        peak = 0x1000000 | (b << 16) | (g << 8) | r
        out += f'  <TRACK\n    NAME "{name}"\n    PEAKCOL {peak}\n' + (chain("FXCHAIN", fxs) if fxs else "") + "  >\n"
    return out + ">\n"


LUA_HEAD = r'''
local CASE = "%s"
local STEPS = %s
local logdir = os.getenv("HOME") .. "/Library/Logs/SonicPortalProbe/"
local ctldir = os.getenv("HOME") .. "/Library/Caches/SonicPortalProbe/ctl/"
local function log(ev, extra)
  local f = io.open(logdir .. "driver.jsonl", "a")
  f:write(string.format('{"ts": %%d, "id": "driver", "ev": "%%s", "case": "%%s"%%s}\n', math.floor(reaper.time_precise() * 0 + os.time() * 1000), ev, CASE, extra or ""))
  f:close()
end
local function exists(p) local f = io.open(p, "r") if f then f:close() return true end return false end
local master = reaper.GetMasterTrack(0)
local function act(s)
  local a = s.act
  if a == "loop" then
    -- loop bars 2..4 (3/4 at 128 bpm: one bar = 1.40625 s)
    local bar = 60 / 128 * 3
    reaper.GetSet_LoopTimeRange2(0, true, true, bar, bar * 4, false)
    reaper.GetSetRepeat(1)
    reaper.SetEditCurPos(bar, false, false)
  elseif a == "play" then reaper.OnPlayButton()
  elseif a == "stop" then reaper.OnStopButton()
  elseif a == "tempo" then reaper.SetCurrentBPM(0, s.bpm, false)
  elseif a == "rename" then
    local tr = reaper.GetTrack(0, s.track)
    reaper.GetSetMediaTrackInfo_String(tr, "P_NAME", s.name, true)
    reaper.SetTrackColor(tr, reaper.ColorToNative(255, 128, 0))
  elseif a == "remove_master" then reaper.TrackFX_Delete(master, 0)
  elseif a == "add_master" then reaper.TrackFX_AddByName(master, s.fx, false, -1)
  elseif a == "add_track_fx" then reaper.TrackFX_AddByName(reaper.GetTrack(0, s.track), s.fx, false, -1)
  elseif a == "remove_track_fx" then reaper.TrackFX_Delete(reaper.GetTrack(0, s.track), 0)
  elseif a == "quit" then
    reaper.Main_SaveProjectEx(0, s.save, 0)
    -- an AU re-added late can mark the project dirty again; save in place so quit never prompts
    reaper.Main_SaveProject(0, false)
    log("quit")
    local t = reaper.time_precise()
    local function q() if reaper.time_precise() - t > 0.5 then reaper.Main_SaveProject(0, false) reaper.Main_OnCommand(40004, 0) return end reaper.defer(q) end
    q()
    return
  end
  log(a)
end
local i, tStep = 1, reaper.time_precise()
log("start")
local function loop()
  local s = STEPS[i]
  if not s then return end
  local ready = reaper.time_precise() - tStep >= (s.after or 0)
  if ready and s.wait then ready = exists(ctldir .. s.wait) end
  if ready then act(s) i = i + 1 tStep = reaper.time_precise() if s.act == "quit" then return end end
  reaper.defer(loop)
end
loop()
'''


def lua(case, steps):
    def val(v):
        return '"%s"' % v if isinstance(v, str) else str(v)
    tbl = "{\n" + "".join("  {" + ", ".join(f"{k}={val(v)}" for k, v in s.items()) + "},\n" for s in steps) + "}"
    return LUA_HEAD % (case, tbl)


def main():
    case, outdir = sys.argv[1], sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    save = os.path.join(outdir, case + "-saved.RPP")
    files = {}
    if case in ("vst3", "au"):
        fmt = case
        fxname = "VST3:SP Probe Master" if fmt == "vst3" else "AU:SP Probe Master"
        files[case] = (rpp([fx(fmt, "Master")], [(n, c, [fx(fmt, "Track")]) for n, c in TRACKS]), [
            dict(act="loop", after=3),
            dict(act="play", after=1),
            dict(act="tempo", bpm=100, after=4),
            dict(act="rename", track=0, name="Lead Vox (renamed)", after=2),
            dict(act="stop", after=4),
            dict(act="mcp_window", wait="mcp_done", after=0),
            dict(act="remove_track_fx", track=3, after=1),
            dict(act="remove_master", after=3),
            dict(act="removed", wait="removed_checked", after=0),
            dict(act="add_master", fx=fxname, after=1),
            dict(act="readded", wait="readd_checked", after=3),
            dict(act="quit", save=save, after=1),
        ])
    elif case == "clap":
        # REAPER-written CLAP chunks are not hand-authored here: the driver inserts the FX by name
        steps = [dict(act="add_master", fx="CLAP:SP Probe Master", after=2)]
        steps += [dict(act="add_track_fx", track=i, fx="CLAP:SP Probe Track", after=0.2) for i in range(len(TRACKS))]
        steps += [dict(act="loop", after=2), dict(act="play", after=1), dict(act="tempo", bpm=100, after=4),
                  dict(act="rename", track=0, name="Lead Vox (renamed)", after=2), dict(act="stop", after=4),
                  dict(act="mcp_window", wait="mcp_done", after=0), dict(act="quit", save=save, after=1)]
        files[case] = (rpp([], [(n, c, []) for n, c in TRACKS]), steps)
    elif case == "two-masters":
        files[case] = (rpp([fx("vst3", "Master")], [("Second Master", 0x1FFFF00, [fx("vst3", "Master")])] +
                           [(n, c, [fx("vst3", "Track")]) for n, c in TRACKS[:2]]), [
            dict(act="mcp_window", wait="mcp_done", after=4),
            dict(act="quit", save=save, after=1),
        ])
    elif case == "xproc":
        # two REAPER processes: A has only the master, B has only track probes
        files["xproc-a"] = (rpp([fx("vst3", "Master")], [("Empty", 0x1000000, [])]), [
            dict(act="mcp_window", wait="mcp_done", after=2),
            dict(act="quit", save=os.path.join(outdir, "xproc-a-saved.RPP"), after=1)])
        files["xproc-b"] = (rpp([], [(n, c, [fx("au" if i % 2 else "vst3", "Track")]) for i, (n, c) in enumerate(TRACKS)]), [
            dict(act="play", after=2),
            dict(act="b_done", wait="mcp_done", after=0),
            dict(act="quit", save=os.path.join(outdir, "xproc-b-saved.RPP"), after=1)])
    elif case == "render":
        extra = (f'  RENDER_FILE "{os.path.join(outdir, "render.wav")}"\n  RENDER_PATTERN ""\n  RENDER_FMT 0 2 0\n'
                 '  RENDER_RANGE 2 0 0 0 1000\n  SELECTION 0 120\n  SELECTION2 0 120\n  <RENDER_CFG\n    ZXZhdxgAAQ==\n  >\n')
        files[case] = (rpp([fx("vst3", "Master")], [(n, c, [fx("vst3", "Track")]) for n, c in TRACKS[:2]], extra), None)
    else:
        sys.exit("unknown case " + case)
    for name, (proj, steps) in files.items():
        open(os.path.join(outdir, name + ".RPP"), "w").write(proj)
        if steps:
            open(os.path.join(outdir, name + ".lua"), "w").write(lua(name, steps))
        print(name)


main()
