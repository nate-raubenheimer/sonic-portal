#!/usr/bin/env python3
"""Write the REAPER inputs for every variant of a scenario.

usage: gen.py <scenario> <run-dir> [key=value ...]
Each key=value overrides that parameter in every variant of the scenario's VARIANTS. Variants that
become equal run once. For each variant, writes <run-dir>/<variant>/ with project.RPP, steps.lua,
run.lua (the script REAPER is started with) and variant.json, and prints "<variant> <timeout> <hooks>",
where <hooks> is 1 when the scenario has handshake hooks.
"""
from __future__ import annotations

import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from checks import Scenario, load_scenario, read_wav  # noqa: E402

# Driver actions: name -> (required keys, optional keys). Every step may also carry "after", the
# seconds to wait before it runs. "track" is a 0-based track index or "master"; "slot" is a 0-based
# FX chain position. driver.lua implements each one and logs its readback.
ACTIONS: dict[str, tuple[set, set]] = {
    "insert_fx": ({"track", "fx"}, {"slot"}),  # by REAPER FX name: "VST3:SP Track", "JS: Volume Adjustment"
    "delete_fx": ({"track", "slot"}, set()),
    "play": (set(), set()),
    "stop": (set(), set()),
    "loop": ({"start", "end"}, set()),  # seconds; also turns repeat on
    "tempo": ({"bpm"}, set()),
    "rename": ({"track", "name"}, set()),
    "recolour": ({"track", "rgb"}, set()),  # rgb = [r, g, b], 0-255
    "automate": ({"track", "slot", "param", "points"}, set()),  # points = [[seconds, value], ...]; reads back the name
    "fx_config": ({"track", "slot", "key", "value"}, set()),  # TrackFX_SetNamedConfigParm, e.g. channel_config "1"
    "save": (set(), {"path"}),  # default <variant>/saved.RPP
    "render": (set(), set()),  # the project's render settings, to <variant>/render.wav
    "undo_state": (set(), set()),  # logs Undo_CanUndo2
    "handshake": ({"name"}, set()),  # waits until the scenario's hook named <name> has run
}

# Offline render of the whole project to a 32-bit float stereo WAV at the project rate. P02 proved
# these lines bit-identical against the source. RENDER_CFG is REAPER's base64 sink config: the WAV
# sink ("evaw") at 32 bits.
RENDER = '''  RENDER_FILE "{path}"
  RENDER_PATTERN ""
  RENDER_FMT 0 2 48000
  RENDER_1X 0
  RENDER_RANGE 1 0 0 0 0
  RENDER_RESAMPLE 3 0 1
  RENDER_ADDTOPROJ 0
  RENDER_STEMS 0
  RENDER_DITHER 0
  <RENDER_CFG
    ZXZhdyAAAQ==
  >
'''

# The script REAPER starts with. A Lua error would open a modal dialog and hang REAPER until the
# kit's timeout, so a driver that fails to load logs the error and quits instead. Action 40004 is
# File: Quit REAPER.
RUN_LUA = """SP_RUN_DIR = {dir}
local ok, err = pcall(dofile, {driver})
if not ok then
  local f = io.open(SP_RUN_DIR .. "driver.jsonl", "a")
  local msg = tostring(err):gsub('[%c"\\\\]', "'")
  f:write('{{"ev": "driver_error", "error": "' .. msg .. '"}}\\n')
  f:close()
  reaper.Main_OnCommand(40004, 0)
end
"""


def validate(steps: list[dict]) -> None:
    for i, s in enumerate(steps):
        act = s.get("act")
        if act not in ACTIONS:
            raise SystemExit(f"step {i}: unknown action {act!r}; known: {', '.join(ACTIONS)}")
        required, optional = ACTIONS[act]
        keys = set(s) - {"act", "after"}
        if required - keys or keys - required - optional:
            raise SystemExit(f"step {i} ({act}): needs {sorted(required)}, may have {sorted(optional)}, got {sorted(keys)}")


def lua(v) -> str:
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, (int, float)):
        return repr(v)
    if isinstance(v, str):
        return json.dumps(v, ensure_ascii=False)  # with UTF-8 kept literal, a JSON string is a Lua string
    if isinstance(v, (list, tuple)):
        return "{" + ", ".join(lua(x) for x in v) + "}"
    if isinstance(v, dict):
        return "{" + ", ".join(f"[{lua(k)}]={lua(x)}" for k, x in v.items()) + "}"  # quoted: "end" is a Lua keyword
    raise TypeError(f"no Lua literal for {v!r}")


def project(sc: Scenario, out: str) -> str:
    """The project as RPP text: 48 kHz, unity master and track faders, one WAV item per track with media.

    The project rate is fixed at 48 kHz to match the device rate run.sh seeds, so REAPER never
    resamples a render or a fixture."""
    rpp = f'<REAPER_PROJECT 0.1 "7.86/macOS-arm64" 0 0\n  TEMPO {sc.bpm:g} {sc.beats} 4 0\n  PANLAW 1\n  SAMPLERATE 48000 1 0\n'
    rpp += RENDER.format(path=os.path.join(out, "render.wav")) + "  MASTER_VOLUME 1 0 -1 -1 1\n"
    for t in sc.tracks:
        rpp += f'  <TRACK\n    NAME {json.dumps(t.name)}\n    VOLPAN 1 0 -1 -1 1\n    MUTESOLO 0 0 0\n'
        if t.rgb:
            r, g, b = t.rgb
            rpp += f"    PEAKCOL {0x1000000 | b << 16 | g << 8 | r}\n"  # REAPER stores 0x01BBGGRR
        if t.media:
            wav = read_wav(t.media)
            rpp += (f"    <ITEM\n      POSITION 0\n      LENGTH {wav.frames / wav.rate:g}\n      LOOP 0\n      FADEIN 1 0 0 1 0 0 0\n"
                    f"      FADEOUT 1 0 0 1 0 0 0\n      VOLPAN {t.gain:g} 0 1 -1\n"
                    f"      <SOURCE WAVE\n        FILE {json.dumps(t.media)}\n      >\n    >\n")
        rpp += "  >\n"
    return rpp + ">\n"


def steps(sc: Scenario) -> list[dict]:
    """FX insertion first (master, then tracks in order), then the scenario's steps."""
    inserts = [{"act": "insert_fx", "track": "master", "fx": fx} for fx in sc.master_fx]
    inserts += [{"act": "insert_fx", "track": i, "fx": fx} for i, t in enumerate(sc.tracks) for fx in t.fx]
    return inserts + sc.steps


def variants(module, overrides: dict) -> list[dict]:
    out = []
    for v in getattr(module, "VARIANTS", [{}]):
        merged = {**v, **overrides}
        if merged not in out:
            out.append(merged)
    return out


def parse(value: str):
    for kind in (int, float):
        try:
            return kind(value)
        except ValueError:
            pass
    return value


def main() -> None:
    if len(sys.argv) < 3 or any("=" not in a for a in sys.argv[3:]):
        sys.exit(__doc__)
    name, run_dir = sys.argv[1], os.path.abspath(sys.argv[2])
    overrides = {k: parse(v) for k, v in (a.split("=", 1) for a in sys.argv[3:])}
    module = load_scenario(name)
    for params in variants(module, overrides):
        sc = module.scenario(**params)
        all_steps = steps(sc)
        validate(all_steps)
        label = ",".join(f"{k}={v}" for k, v in params.items()) or "default"
        out = os.path.join(run_dir, label)
        os.makedirs(os.path.join(out, "ctl"), exist_ok=True)
        open(os.path.join(out, "project.RPP"), "w").write(project(sc, out))
        open(os.path.join(out, "steps.lua"), "w").write("return " + lua(all_steps) + "\n")
        open(os.path.join(out, "run.lua"), "w").write(RUN_LUA.format(dir=lua(out + "/"), driver=lua(os.path.join(HERE, "driver.lua"))))
        json.dump({"scenario": name, "params": params, "timeout": sc.timeout}, open(os.path.join(out, "variant.json"), "w"), indent=1)
        print(label, int(sc.timeout), int(bool(sc.hooks)))


if __name__ == "__main__":
    main()
