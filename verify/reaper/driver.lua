-- Sonic Portal verification driver. REAPER runs it through a per-variant run.lua written by gen.py,
-- which sets SP_RUN_DIR (ending in "/") and dofiles this file.
--
-- It runs the steps in SP_RUN_DIR/steps.lua in order, each after its "after" seconds, inside
-- reaper.defer so REAPER keeps processing audio between steps. Every step logs one JSON line to
-- SP_RUN_DIR/driver.jsonl with ok = its own readback agreeing with the request. A failed step does
-- not stop the run: the driver always reaches quit, so REAPER exits and the evidence is complete.

local DIR = SP_RUN_DIR
local STEPS = dofile(DIR .. "steps.lua")
local T0 = reaper.time_precise()

local function encode(v)
  local t = type(v)
  if t == "number" then
    if v ~= v or v == math.huge or v == -math.huge then return "null" end
    return string.format("%.10g", v)
  elseif t == "boolean" then return tostring(v)
  elseif t == "string" then
    return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"'
  elseif v == nil then return "null"
  end
  return encode(tostring(v))
end

local function log(fields)
  local parts = { string.format('"t": %.3f', reaper.time_precise() - T0) }
  for k, v in pairs(fields) do parts[#parts + 1] = encode(k) .. ": " .. encode(v) end
  local f = io.open(DIR .. "driver.jsonl", "a")
  f:write("{" .. table.concat(parts, ", ") .. "}\n")
  f:close()
end

local function exists(path)
  local f = io.open(path, "r")
  if f then f:close() return true end
  return false
end

local function track(ref)
  if ref == "master" then return reaper.GetMasterTrack(0) end
  return assert(reaper.GetTrack(0, ref), "no track " .. tostring(ref))
end

-- Tolerance for seconds and bpm read back as doubles.
local function near(a, b) return math.abs(a - b) < 1e-6 end

-- REAPER started in the background sometimes leaves an item's media offline, and a render is then
-- silent (P02: 8 of 20 runs, with no plugin loaded too). Reload any source whose rate reads 0.
local function media_online()
  for i = 0, reaper.CountMediaItems(0) - 1 do
    local take = reaper.GetActiveTake(reaper.GetMediaItem(0, i))
    local src = take and reaper.GetMediaItemTake_Source(take)
    if src and reaper.GetMediaSourceSampleRate(src) == 0 then
      local file = reaper.GetMediaSourceFileName(src, "")
      reaper.SetMediaItemTake_Source(take, reaper.PCM_Source_CreateFromFile(file))
      log({ ev = "media_reloaded", file = file })
    end
  end
  reaper.UpdateArrange()
end

-- Each action does its work and returns its readback fields, including ok.
local ACT = {}

-- TrackFX_AddByName takes -1000 - slot to insert at a chain position, and -1 to append.
function ACT.insert_fx(s)
  local tr = track(s.track)
  local index = reaper.TrackFX_AddByName(tr, s.fx, false, s.slot and (-1000 - s.slot) or -1)
  local _, name = reaper.TrackFX_GetFXName(tr, index, "")
  return { ok = index >= 0 and (s.slot == nil or index == s.slot), index = index, name = name, count = reaper.TrackFX_GetCount(tr) }
end

function ACT.delete_fx(s)
  local tr = track(s.track)
  local before = reaper.TrackFX_GetCount(tr)
  local deleted = reaper.TrackFX_Delete(tr, s.slot)
  local count = reaper.TrackFX_GetCount(tr)
  return { ok = deleted and count == before - 1, count = count }
end

function ACT.play()
  media_online()
  reaper.OnPlayButton()
  local state = reaper.GetPlayState()
  return { ok = state & 1 == 1, play_state = state }
end

function ACT.stop()
  reaper.OnStopButton()
  local state = reaper.GetPlayState()
  return { ok = state == 0, play_state = state }
end

function ACT.loop(s)
  reaper.GetSet_LoopTimeRange2(0, true, true, s.start, s["end"], false)
  reaper.GetSetRepeat(1)
  local a, b = reaper.GetSet_LoopTimeRange2(0, false, true, 0, 0, false)
  local rep = reaper.GetSetRepeat(-1)
  return { ok = near(a, s.start) and near(b, s["end"]) and rep == 1, start = a, ["end"] = b, ["repeat"] = rep }
end

function ACT.tempo(s)
  reaper.SetCurrentBPM(0, s.bpm, false)
  local bpm = reaper.Master_GetTempo()
  return { ok = near(bpm, s.bpm), bpm = bpm }
end

function ACT.rename(s)
  local tr = track(s.track)
  reaper.GetSetMediaTrackInfo_String(tr, "P_NAME", s.name, true)
  local _, name = reaper.GetSetMediaTrackInfo_String(tr, "P_NAME", "", false)
  return { ok = name == s.name, name = name }
end

function ACT.recolour(s)
  local tr = track(s.track)
  local want = reaper.ColorToNative(s.rgb[1], s.rgb[2], s.rgb[3])
  reaper.SetTrackColor(tr, want)
  -- GetTrackColor sets 0x1000000 to say a custom colour is in use. Mask it off to compare.
  local got = reaper.GetTrackColor(tr) & 0xFFFFFF
  return { ok = got == want, native = got }
end

function ACT.automate(s)
  local env = assert(reaper.GetFXEnvelope(track(s.track), s.slot, s.param, true), "no envelope for that FX parameter")
  for _, p in ipairs(s.points) do reaper.InsertEnvelopePoint(env, p[1], p[2], 0, 0, false, true) end
  reaper.Envelope_SortPoints(env)
  local count = reaper.CountEnvelopePoints(env)
  local _, value = reaper.Envelope_Evaluate(env, s.points[1][1], 48000, 0)
  local _, name = reaper.TrackFX_GetParamName(track(s.track), s.slot, s.param, "")
  return { ok = count >= #s.points, points = count, first_value = value, name = name }
end

-- TrackFX_SetNamedConfigParm, such as channel_config "1", which makes a VST3 instance mono in and out.
-- ok when the value read back starts with the one requested (channel_config reads "1 -1 2").
function ACT.fx_config(s)
  local tr = track(s.track)
  local set = reaper.TrackFX_SetNamedConfigParm(tr, s.slot, s.key, s.value)
  local _, value = reaper.TrackFX_GetNamedConfigParm(tr, s.slot, s.key)
  local _, inputs, outputs = reaper.TrackFX_GetIOSize(tr, s.slot)
  return { ok = set and value:sub(1, #s.value) == s.value, value = value, inputs = inputs, outputs = outputs }
end

function ACT.save(s)
  local path = s.path or (DIR .. "saved.RPP")
  os.remove(path)
  reaper.Main_SaveProjectEx(0, path, 0)
  return { ok = exists(path), path = path }
end

function ACT.render()
  local path = DIR .. "render.wav"
  os.remove(path) -- a stale render must never pass for this one
  media_online()
  local t = reaper.time_precise()
  reaper.Main_OnCommand(42230, 0) -- File: Render project, using the most recent render settings, auto-close render dialog
  return { ok = exists(path), path = path, render_seconds = reaper.time_precise() - t }
end

function ACT.undo_state()
  local undo = reaper.Undo_CanUndo2(0)
  return { ok = true, can_undo = undo or "" }
end

-- handshake runs across several defer ticks, so the loop below treats it specially.
local function handshake_open(s)
  local f = io.open(DIR .. "ctl/" .. s.name .. ".ready", "w")
  f:close()
end

local function quit()
  log({ ev = "quit" })
  -- Save in place so quitting never raises the unsaved-changes prompt.
  reaper.Main_SaveProject(0, false)
  local t = reaper.time_precise()
  local function later()
    if reaper.time_precise() - t < 0.5 then reaper.defer(later) return end
    reaper.Main_SaveProject(0, false) -- an FX that loads late can mark the project dirty again
    reaper.Main_OnCommand(40004, 0) -- File: Quit REAPER
  end
  later()
end

local i, since, waiting = 1, reaper.time_precise(), nil
log({ ev = "start", steps = #STEPS })
local function tick()
  local s = STEPS[i]
  if not s then quit() return end
  if waiting then
    if exists(DIR .. "ctl/" .. s.name .. ".done") then
      log({ ev = "act", i = i, act = s.act, ok = true, name = s.name, waited = reaper.time_precise() - waiting })
      waiting, i, since = nil, i + 1, reaper.time_precise()
    end
  elseif reaper.time_precise() - since >= (s.after or 0) then
    if s.act == "handshake" then
      handshake_open(s)
      waiting = reaper.time_precise()
    else
      local ran, result = pcall(ACT[s.act], s)
      if not ran then result = { ok = false, error = tostring(result) } end
      result.ev, result.i, result.act = "act", i, s.act
      log(result)
      i, since = i + 1, reaper.time_precise()
    end
  end
  reaper.defer(tick)
end
tick()
