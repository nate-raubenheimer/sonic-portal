#!/bin/bash
# Logic stand-in: load the probe AUs out of process (AUHostingService) with a tiny Swift host,
# sweeping the AU plist flags that decide whether the service sandboxes the plugin. THROWAWAY.
# Run after run-reaper-matrix.sh has installed the plugins. Restores the default plist at the end.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"
LOGS="$HOME/Library/Logs/SonicPortalProbe"
CACHE="$HOME/Library/Caches/SonicPortalProbe"
COMP="$HOME/Library/Audio/Plug-Ins/Components"
mkdir -p build runs
swiftc -O ../../verify/auhost/auhost.swift -o build/auhost 2>/dev/null || { echo "swiftc failed"; exit 1; }

set_plist() { # set_plist <sandboxSafe true|false> <resourceUsage keep|drop>
  for R in Master Track; do
    P="$COMP/SP Probe $R.component/Contents/Info.plist"
    /usr/libexec/PlistBuddy -c "Delete :AudioComponents:0:sandboxSafe" "$P" 2>/dev/null
    /usr/libexec/PlistBuddy -c "Delete :AudioComponents:0:resourceUsage" "$P" 2>/dev/null
    [ "$1" = true ] && /usr/libexec/PlistBuddy -c "Add :AudioComponents:0:sandboxSafe bool true" "$P"
    if [ "$2" = keep ]; then
      /usr/libexec/PlistBuddy -c "Add :AudioComponents:0:resourceUsage dict" \
        -c "Add :AudioComponents:0:resourceUsage:network.client bool true" \
        -c "Add :AudioComponents:0:resourceUsage:temporary-exception.files.all.read-write bool true" "$P"
    fi
    codesign --force -s - "$COMP/SP Probe $R.component" 2>/dev/null
  done
  killall -9 AudioComponentRegistrar 2>/dev/null
  sleep 2
}

run() { # run <label> <auhost args...> ; second host for tracks when SPLIT=1
  local label=$1; shift
  local OUT="runs/auhost-$label"
  rm -rf "$OUT" "$LOGS" "$CACHE/uds" "$CACHE/mcp"; mkdir -p "$OUT" "$LOGS"
  if [ "${MIXED:-0}" = 1 ]; then
    # master in an unsandboxed in-process host, tracks out of process (sandboxed when sandboxSafe=true)
    build/auhost --render --seconds 10 m > "$OUT/host-a.txt" 2>&1 &
    sleep 3
    build/auhost "$@" "t:Lead Vocal" "t:Bass" > "$OUT/host-b.txt" 2>&1 &
  elif [ "${SPLIT:-0}" = 1 ]; then
    build/auhost "$@" m > "$OUT/host-a.txt" 2>&1 &
    sleep 3
    build/auhost "$@" "t:Lead Vocal" "t:Bass" > "$OUT/host-b.txt" 2>&1 &
  else
    build/auhost "$@" m "t:Lead Vocal" "t:Bass" > "$OUT/host-a.txt" 2>&1 &
  fi
  sleep 7
  # external client reaching the listener inside the hosting service
  local port; port=$(cat "$LOGS"/*.jsonl 2>/dev/null | grep '"mcp_listen"' | tail -1 | python3 -c 'import sys,json; print(json.loads(sys.stdin.read())["port"])' 2>/dev/null)
  if [ -n "$port" ]; then
    curl -s -m 3 -X POST "http://127.0.0.1:$port/mcp" -H 'Content-Type: application/json' \
      -d '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"get_mix_telemetry","arguments":{}}}' > "$OUT/telemetry.json"
  fi
  ps -axo pid,ppid,comm | grep -E "AUHostingService|auhost" | grep -v grep > "$OUT/ps.txt"
  wait
  sleep 1
  mv "$LOGS"/*.jsonl "$OUT/" 2>/dev/null
  python3 - "$OUT" "$label" <<'PY'
import glob,json,os,sys
d,label=sys.argv[1],sys.argv[2]
ev=[json.loads(l) for f in glob.glob(d+"/*.jsonl") for l in open(f)]
cons=[e for e in ev if e["ev"]=="construct"]
procs=sorted({(e["pid"],os.path.basename(e["proc"]),bool(e["sandbox"]),e["home"].replace(os.path.expanduser("~"),"~")) for e in cons})
tracks={e["id"] for e in cons if e["role"]=="track"}
def reg(v): return len({e["peer"] for e in ev if e["ev"]=="ipc_register" and e.get("variant")==v and e["peer"] in tracks})
errs=sorted({(e.get("variant"),e.get("op",""),str(e.get("errno",e.get("error","")))) for e in ev if e["ev"]=="ipc_error"})
listen=[e.get("variant") for e in ev if e["ev"]=="ipc_listen"]
mcp=[e["port"] for e in ev if e["ev"]=="mcp_listen"]
mcperr=[e for e in ev if e["ev"]=="mcp_error"]
tel=open(d+"/telemetry.json").read() if os.path.exists(d+"/telemetry.json") else ""
names=sorted({e["name"] for e in ev if e["ev"]=="track_properties" and e.get("name")})
ph=[e["ph"] for e in ev if e["ev"]=="playhead"]
loops=sorted({(p.get("loopStart"),p.get("loopEnd")) for p in ph})
telok='tracks' in tel
print(f"{label:<34} procs={procs}")
print(f"{'':<34} masters listening on {listen}; mcp ports {mcp} {mcperr[:1]}; external curl tools/call ok={telok}")
print(f"{'':<34} registered tcp {reg('tcp')}/{len(tracks)}, uds {reg('uds')}/{len(tracks)}, shm {reg('shm')}/{len(tracks)}; errors {errs}")
print(f"{'':<34} contextName -> {names}; playhead playing={any(p['playing'] for p in ph)} looping={any(p['looping'] for p in ph)} bpm={sorted({p.get('bpm') for p in ph})} loops={loops[:3]}")
PY
}

if [ -n "${ONLY_MIXED:-}" ]; then
  for combo in "true keep" "true drop" "false keep"; do
    set -- $combo
    echo "== master in-process, tracks out-of-process, sandboxSafe=$1 resourceUsage=$2"
    set_plist "$1" "$2"
    MIXED=1 run "mixed-safe$1-ru$2" --oop --render --seconds 10
  done
  set_plist false keep
  exit 0
fi
echo "== in-process baseline (default plist)"
set_plist false keep
run inproc --render --seconds 10
for combo in "false keep" "true keep" "true drop" "false drop"; do
  set -- $combo
  echo "== out-of-process, sandboxSafe=$1 resourceUsage=$2"
  set_plist "$1" "$2"
  run "oop-safe$1-ru$2" --oop --render --seconds 10
  SPLIT=1 run "oop-split-safe$1-ru$2" --oop --render --seconds 10
  MIXED=1 run "mixed-safe$1-ru$2" --oop --render --seconds 10
done
echo "== restoring default plist"
set_plist false keep
