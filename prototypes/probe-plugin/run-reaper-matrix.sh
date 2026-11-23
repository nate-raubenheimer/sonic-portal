#!/bin/bash
# Build, install, run the REAPER matrix, print a pass/fail table. THROWAWAY spike lever.
#   ./run-reaper-matrix.sh                 # all cases
#   CASES="vst3 xproc" ./run-reaper-matrix.sh
#   SP_SKIP_BUILD=1 SP_CLAUDE=0 ./run-reaper-matrix.sh
# Uses an isolated REAPER resource dir (reaper-cfg/) so the user's REAPER config is untouched.
# First run of REAPER with a fresh reaper-cfg scans every installed plug-in (several minutes).
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"
REAPER=/Applications/REAPER.app/Contents/MacOS/REAPER
CFG="$HERE/reaper-cfg/reaper.ini"
LOGS="$HOME/Library/Logs/SonicPortalProbe"
CACHE="$HOME/Library/Caches/SonicPortalProbe"
CTL="$CACHE/ctl"
CASES="${CASES-vst3 au clap xproc two-masters render}"
SP_CLAUDE="${SP_CLAUDE:-1}"
mkdir -p "$HERE/reaper-cfg" runs
touch "$CFG"

if [ -z "${SP_SKIP_BUILD:-}" ]; then
  ./patch-juce.sh
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DJUCE_PATCHED_DIR="$HERE/juce-patched" >/dev/null || exit 1
  cmake --build build >/dev/null || { echo "build failed"; exit 1; }
  for R in Master Track; do
    rm -rf "$HOME/Library/Audio/Plug-Ins/VST3/SP Probe $R.vst3" "$HOME/Library/Audio/Plug-Ins/Components/SP Probe $R.component" "$HOME/Library/Audio/Plug-Ins/CLAP/SP Probe $R.clap"
    mkdir -p "$HOME/Library/Audio/Plug-Ins/CLAP"
    cp -R "build/SPProbe${R}_artefacts/Release/CLAP/SP Probe $R.clap" "$HOME/Library/Audio/Plug-Ins/CLAP/"
    cp -R "build/SPProbe${R}_artefacts/Release/VST3/SP Probe $R.vst3" "$HOME/Library/Audio/Plug-Ins/VST3/"
    cp -R "build/SPProbe${R}_artefacts/Release/AU/SP Probe $R.component" "$HOME/Library/Audio/Plug-Ins/Components/"
  done
  killall -9 AudioComponentRegistrar 2>/dev/null
  echo "built and installed"
fi

reaper_running() { pgrep -f "REAPER -cfgfile $CFG" >/dev/null; }
wait_for() { # wait_for <seconds> <grep-pattern> <file-glob...>
  local secs=$1 pat=$2; shift 2
  for _ in $(seq 1 $((secs * 4))); do
    cat "$@" 2>/dev/null | grep -q -- "$pat" && return 0
    sleep 0.25
  done
  return 1
}
check() { echo "{\"check\": \"$1\", \"ok\": $2, \"detail\": $(python3 -c 'import json,sys; print(json.dumps(sys.argv[1]))' "${3:-}")}" >> "$OUT/checks.jsonl"; echo "  [$([ "$2" = true ] && echo PASS || echo FAIL)] $1 ${3:0:120}"; }
mcp_port() { cat "$LOGS"/*.jsonl 2>/dev/null | grep '"mcp_listen"' | tail -1 | python3 -c 'import sys,json; print(json.loads(sys.stdin.read())["port"])'; }

rpc() { # rpc <port> <json> [session]
  curl -s -m 3 -X POST "http://127.0.0.1:$1/mcp" -H 'Content-Type: application/json' \
    -H 'Accept: application/json, text/event-stream' ${3:+-H "Mcp-Session-Id: $3"} -d "$2"
}

mcp_checks() { # mcp_checks <port> <expected-min-tracks>
  local port=$1 want=$2
  local init; init=$(rpc "$port" '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"curl","version":"0"}}}')
  echo "$init" | grep -q '"protocolVersion"' && check "mcp curl initialize" true "$init" || check "mcp curl initialize" false "$init"
  rpc "$port" '{"jsonrpc":"2.0","method":"notifications/initialized"}' >/dev/null
  local call; call=$(rpc "$port" '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"get_mix_telemetry","arguments":{}}}')
  local n; n=$(echo "$call" | python3 -c 'import sys,json; r=json.load(sys.stdin); t=json.loads(r["result"]["content"][0]["text"]); print(len({x["track_id"] for x in t["tracks"]}))' 2>/dev/null || echo 0)
  [ "${n:-0}" -ge "$want" ] && check "mcp curl tools/call get_mix_telemetry (distinct tracks=$n, want>=$want)" true "${call:0:300}" || check "mcp curl tools/call get_mix_telemetry (distinct tracks=$n, want>=$want)" false "${call:0:300}"
  echo "$call" > "$OUT/telemetry-$port.json"
  local insp; insp=$(cd "$OUT" && timeout 60 npx -y @modelcontextprotocol/inspector --cli "http://127.0.0.1:$port/mcp" --transport http --method tools/call --tool-name get_mix_telemetry 2>&1)
  echo "$insp" > "$OUT/inspector-$port.txt"
  echo "$insp" | grep -q 'track_id' && check "mcp inspector-cli tools/call" true "${insp:0:200}" || check "mcp inspector-cli tools/call" false "${insp:0:300}"
  if [ "$SP_CLAUDE" = 1 ]; then
    # Real Claude Code client, config passed per-invocation: no change to the user's MCP config.
    echo "{\"mcpServers\":{\"spprobe\":{\"type\":\"http\",\"url\":\"http://127.0.0.1:$port/mcp\"}}}" > "$OUT/mcp-config.json"
    local cl; cl=$(cd "$OUT" && timeout 180 claude -p --strict-mcp-config --mcp-config "$OUT/mcp-config.json" \
      --allowedTools "mcp__spprobe__get_mix_telemetry" --model haiku \
      "Call the get_mix_telemetry tool once. Reply with only the number of distinct track_id values in its result, then a comma-separated list of the track names." 2>&1)
    echo "$cl" > "$OUT/claude-$port.txt"
    cat "$LOGS"/*.jsonl | grep '"mcp_initialize"' | grep -qi 'claude' && cat "$LOGS"/*.jsonl | grep '"mcp_tool_call"' >/dev/null \
      && check "mcp claude-code client (-p --mcp-config) tools/call" true "$cl" || check "mcp claude-code client (-p --mcp-config) tools/call" false "$cl"
  fi
}

start_case() { # start_case <name>
  "$REAPER" -cfgfile "$CFG" -nosplash -newinst -ignoreerrors "$OUT/$1.RPP" "$OUT/$1.lua" >/dev/null 2>&1 &
}

finish_case() {
  for _ in $(seq 1 60); do reaper_running || break; sleep 0.5; done
  if reaper_running; then check "reaper quit cleanly" false "killed"; pkill -9 -f "REAPER -cfgfile $CFG"; else check "reaper quit cleanly" true ""; fi
  sleep 0.5
  mv "$LOGS"/*.jsonl "$OUT/" 2>/dev/null
  ls "$CACHE/uds" 2>/dev/null | grep -q sock && check "no stale uds sockets after quit" false "$(ls "$CACHE/uds")" || check "no stale uds sockets after quit" true ""
  ls "$CACHE/mcp" 2>/dev/null | grep -q json && check "no stale mcp discovery files after quit" false "$(ls "$CACHE/mcp")" || check "no stale mcp discovery files after quit" true ""
}

for CASE in $CASES; do
  OUT="$HERE/runs/$CASE"
  rm -rf "$OUT" "$LOGS" "$CTL" "$CACHE/uds" "$CACHE/mcp"
  mkdir -p "$OUT" "$LOGS" "$CTL"
  if reaper_running; then pkill -9 -f "REAPER -cfgfile $CFG"; sleep 1; fi
  python3 gen.py "$CASE" "$OUT" >/dev/null
  echo "== case $CASE"
  case "$CASE" in
    vst3|au)
      start_case "$CASE"
      wait_for 120 '"ev": "stop"' "$LOGS/driver.jsonl" || check "driver reached stop" false ""
      PORT=$(mcp_port)
      mcp_checks "$PORT" 4
      touch "$CTL/mcp_done"
      wait_for 30 '"ev": "removed"' "$LOGS/driver.jsonl"
      sleep 0.5
      if curl -s -m 2 -o /dev/null "http://127.0.0.1:$PORT/mcp"; then check "mcp port $PORT closed after master FX removed" false ""; else check "mcp port $PORT closed after master FX removed" true ""; fi
      touch "$CTL/removed_checked"
      wait_for 30 '"ev": "add_master"' "$LOGS/driver.jsonl"
      sleep 3
      PORT2=$(mcp_port)
      call=$(rpc "$PORT2" '{"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"get_mix_telemetry","arguments":{}}}')
      n=$(echo "$call" | python3 -c 'import sys,json; r=json.load(sys.stdin); t=json.loads(r["result"]["content"][0]["text"]); print(len({x["track_id"] for x in t["tracks"]}))' 2>/dev/null || echo 0)
      [ "$PORT2" = "$PORT" ] && [ "${n:-0}" -ge 3 ] && check "mcp restart on re-added master: same port $PORT2, tracks re-registered=$n (want>=3)" true "" || check "mcp restart on re-added master: port $PORT2, tracks=$n" false "${call:0:200}"
      touch "$CTL/readd_checked"
      finish_case ;;
    clap)
      start_case "$CASE"
      wait_for 120 '"ev": "stop"' "$LOGS/driver.jsonl" || check "driver reached stop" false ""
      SP_CLAUDE_SAVE=$SP_CLAUDE; SP_CLAUDE=0; mcp_checks "$(mcp_port)" 4; SP_CLAUDE=$SP_CLAUDE_SAVE
      touch "$CTL/mcp_done"
      finish_case ;;
    two-masters)
      start_case "$CASE"
      wait_for 60 '"mcp_listen"' "$LOGS"/*.jsonl; sleep 4
      ports=$(cat "$LOGS"/*.jsonl | grep '"mcp_listen"' | python3 -c 'import sys,json; print(" ".join(sorted(str(json.loads(l)["port"]) for l in sys.stdin)))')
      [ "$(echo $ports | wc -w)" -eq 2 ] && check "two masters bound distinct MCP ports: $ports" true "" || check "two masters MCP ports: $ports" false ""
      for p in $ports; do SP_CLAUDE_SAVE=$SP_CLAUDE; SP_CLAUDE=0; mcp_checks "$p" 0; SP_CLAUDE=$SP_CLAUDE_SAVE; done
      touch "$CTL/mcp_done"
      finish_case ;;
    xproc)
      start_case xproc-a
      wait_for 60 '"mcp_listen"' "$LOGS"/*.jsonl
      sleep 1
      start_case xproc-b
      wait_for 60 '"ev": "play"' "$LOGS/driver.jsonl"; sleep 6
      pids=$(cat "$LOGS"/*.jsonl | grep '"construct"' | python3 -c 'import sys,json; print(len({json.loads(l)["pid"] for l in sys.stdin}))')
      [ "$pids" -ge 2 ] && check "probes span $pids host processes" true "" || check "probes span $pids host processes" false ""
      mcp_checks "$(mcp_port)" 4
      touch "$CTL/mcp_done"
      finish_case ;;
    render)
      timeout 120 "$REAPER" -cfgfile "$CFG" -nosplash -newinst -renderproject "$OUT/render.RPP" >/dev/null 2>&1
      [ -f "$OUT/render.wav" ] && check "offline render produced wav" true "$(ls -la "$OUT/render.wav")" || check "offline render produced wav" false ""
      finish_case ;;
  esac
done

python3 "$HERE/analyze.py" "$HERE/runs" $CASES
