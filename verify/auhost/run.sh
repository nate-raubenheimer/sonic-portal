#!/bin/bash
# Load the SP Master and SP Track AUs in the tiny AU host and print a pass table.
#
#   verify/auhost/run.sh [--inproc] [--seconds N] [spec ...]   default specs: m "t:Lead Vocal" "t:Bass"
#
# By default the units load out of process, inside Apple's AUHostingService, as Logic loads them on
# Apple Silicon. --inproc loads them into the host process. Each unit renders silence at 48 kHz in
# 512-frame blocks for N seconds (default 5). Evidence goes to verify/runs/auhost/<UTC time>/.
# Exit status: 0 when every check passes, 1 when one fails, 2 when the run could not start.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
VERIFY="$(dirname "$HERE")"
CACHE="$HOME/Library/Caches/SonicPortal"
LOGS="$HOME/Library/Logs/SonicPortal"
SWITCH="$CACHE/debug-log"
LOCK="$CACHE/verify.lock"
RUNS="${SP_VERIFY_RUNS:-$VERIFY/runs}"
die() { echo "auhost/run.sh: $*" >&2; exit 2; }

oop=--oop seconds=5 specs=()
while [ $# -gt 0 ]; do
	case "$1" in
		--inproc) oop= ;;
		--seconds) seconds=$2; shift ;;
		-h | --help) sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
		*) specs+=("$1") ;;
	esac
	shift
done
[ ${#specs[@]} -gt 0 ] || specs=(m "t:Lead Vocal" "t:Bass")

# The same machine-wide lock as verify/reaper/run.sh: both share the debug-log switch and the logs.
mkdir -p "$CACHE"
if ! mkdir "$LOCK" 2>/dev/null; then
	owner=$(cat "$LOCK/pid" 2>/dev/null)
	if [ -n "$owner" ] && kill -0 "$owner" 2>/dev/null; then die "another verify run (pid $owner) holds $LOCK"; fi
	rm -rf "$LOCK"; mkdir "$LOCK" || die "cannot take $LOCK"
fi
echo $$ > "$LOCK/pid"
if [ ! -e "$SWITCH" ]; then touch "$SWITCH"; touch "$LOCK/made-switch"; fi
trap '[ -e "$LOCK/made-switch" ] && rm -f "$SWITCH"; rm -rf "$LOCK"' EXIT

# Needs swiftc. The AUs come from ~/Library/Audio/Plug-Ins/Components, where the build installs them.
# The binary is rebuilt when auhost.swift is newer.
BIN="$HERE/build/auhost"
if [ ! -x "$BIN" ] || [ "$HERE/auhost.swift" -nt "$BIN" ]; then
	mkdir -p "$HERE/build"
	swiftc -O "$HERE/auhost.swift" -o "$BIN" || die "swiftc failed"
fi

RUN="$RUNS/auhost/$(date -u +%Y%m%dT%H%M%SZ)"
mkdir -p "$RUN/logs" "$LOGS"
ln -sfn "$RUN" "$RUNS/auhost/latest"
touch "$RUN/started"
# The render time plus 30 s of headroom for loading and tearing down the units.
limit=$(( seconds + 30 )) timed_out=false
# The codes are the shipping plug-ins' AU codes from juce/CMakeLists.txt.
"$BIN" $oop --render --seconds "$seconds" --codes Sonp:Mstr:Trck "${specs[@]}" > "$RUN/auhost-output.txt" 2>&1 &
pid=$!
for _ in $(seq 1 $(( limit * 2 ))); do kill -0 $pid 2>/dev/null || break; sleep 0.5; done
if kill -0 $pid 2>/dev/null; then timed_out=true; kill -9 $pid; fi
wait $pid 2>/dev/null; code=$?
sleep 2 # AUHostingService tears units down after the host lets go
# The hosting service is Apple's and may hold units for other hosts, so collect by time, not by pid.
find "$LOGS" -name '*.jsonl' -newer "$RUN/started" -exec mv {} "$RUN/logs/" \;
python3 - "$RUN/auhost.json" "$pid" "$code" "$timed_out" "${oop:+1}" "${specs[@]}" <<'PY'
import json, sys
out, pid, code, timed_out, oop, *specs = sys.argv[1:]
json.dump({"pid": int(pid), "exit": int(code), "timed_out": timed_out == "true", "oop": oop == "1", "specs": specs}, open(out, "w"))
PY
cat "$RUN/auhost-output.txt"
python3 "$VERIFY/checks.py" auhost "$RUN"
