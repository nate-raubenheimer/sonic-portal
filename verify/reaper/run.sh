#!/bin/bash
# Drive REAPER through a verification scenario and print a pass table.
#
#   verify/reaper/run.sh <scenario> [key=value ...]   run every variant; key=value overrides a parameter
#   verify/reaper/run.sh --list                       list scenarios
#   verify/reaper/run.sh --doctor                     read-only: is this machine ready to run scenarios?
#   verify/reaper/run.sh --warm                       make the isolated REAPER config scan plug-ins once
#   verify/reaper/run.sh --cleanup                    kill REAPERs on the kit's config, drop a stale lock
#
# REAPER runs with its own config ($SP_VERIFY_CFG, default ~/Library/Caches/SonicPortal/reaper-cfg),
# never the user's. Evidence goes to verify/runs/<scenario>/<UTC time>/ and verify/runs/<scenario>/latest.
# Exit status: 0 when every check passes, 1 when one fails, 2 when the run could not start.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
VERIFY="$(dirname "$HERE")"
REAPER="${SP_REAPER:-/Applications/REAPER.app/Contents/MacOS/REAPER}"
CACHE="$HOME/Library/Caches/SonicPortal"
CFG_DIR="${SP_VERIFY_CFG:-$CACHE/reaper-cfg}"
CFG="$CFG_DIR/reaper.ini"
LOGS="$HOME/Library/Logs/SonicPortal"
SWITCH="$CACHE/debug-log"
LOCK="$CACHE/verify.lock"
RUNS="${SP_VERIFY_RUNS:-$VERIFY/runs}"
export SP_VERIFY_RUNS="$RUNS"

die() { echo "run.sh: $*" >&2; exit 2; }
# Wall time in fractional seconds. macOS date has no sub-second format, and bash has no float maths.
now() { python3 -c 'import time; print(time.time())'; }

# One kit run per machine: the debug-log switch, the log directory and the installed plug-ins are
# shared by every checkout. The lock holds the owner's pid, so a lock left by a dead run is stale.
lock() {
	mkdir -p "$CACHE"
	if ! mkdir "$LOCK" 2>/dev/null; then
		local owner; owner=$(cat "$LOCK/pid" 2>/dev/null)
		if [ -n "$owner" ] && kill -0 "$owner" 2>/dev/null; then die "another verify run (pid $owner) holds $LOCK"; fi
		rm -rf "$LOCK"; mkdir "$LOCK" || die "cannot take $LOCK"
	fi
	echo $$ > "$LOCK/pid"
	if [ ! -e "$SWITCH" ]; then touch "$SWITCH"; touch "$LOCK/made-switch"; fi
	trap unlock EXIT
	# Turn a signal into an exit, so the EXIT trap releases the lock and kills REAPER.
	trap 'exit 130' INT TERM
}
# REAPER runs in its own process group, so Ctrl-C never reaches it: kill the one this run started.
unlock() {
	[ -n "${REAPER_PID:-}" ] && kill -9 -- "-$REAPER_PID" 2>/dev/null
	[ -e "$LOCK/made-switch" ] && rm -f "$SWITCH"
	rm -rf "$LOCK"
}

# launch <project> <script> <out-dir> <timeout-s> [hooks 0|1]: run one REAPER in its own process
# group, wait for it to quit or kill the whole group (REAPER spawns plug-in scanner children), then
# move the logs its plug-ins wrote into <out-dir>/logs and write <out-dir>/reaper.json. With hooks,
# checks.py answers the driver's handshakes while REAPER runs.
launch() {
	local project=$1 script=$2 out=$3 limit=$4 timed_out=false start pid code hooks_pid=
	start=$(now)
	# Job control gives the background job its own process group, whose id is REAPER's pid, so
	# `kill -- -$pid` reaches REAPER and the scanner children it spawns. -newinst starts a new REAPER
	# even when the user's own is running. -ignoreerrors keeps load errors from opening a dialog that
	# would block the driver.
	set -m
	"$REAPER" -cfgfile "$CFG" -nosplash -newinst -ignoreerrors "$project" "$script" > "$out/reaper-output.txt" 2>&1 &
	pid=$!
	set +m
	REAPER_PID=$pid
	echo "$pid" > "$out/reaper.pid"
	if [ "${5:-0}" = 1 ]; then
		python3 "$VERIFY/checks.py" hooks "$out" "$pid" > "$out/hooks-output.txt" 2>&1 &
		hooks_pid=$!
	fi
	while kill -0 "$pid" 2>/dev/null; do
		if python3 -c "import sys; sys.exit(0 if $(now) - $start > $limit else 1)"; then
			timed_out=true; kill -9 -- "-$pid" 2>/dev/null; break
		fi
		sleep 0.5
	done
	wait "$pid" 2>/dev/null; code=$?
	kill -9 -- "-$pid" 2>/dev/null
	REAPER_PID=
	if [ -n "$hooks_pid" ]; then kill "$hooks_pid" 2>/dev/null; wait "$hooks_pid" 2>/dev/null; fi
	mkdir -p "$out/logs"
	for f in "$LOGS/$pid"-*.jsonl; do [ -e "$f" ] && mv "$f" "$out/logs/"; done
	printf '{"pid": %s, "exit": %s, "timed_out": %s, "wall_s": %s}\n' "$pid" "$code" "$timed_out" \
		"$(python3 -c "print(round($(now) - $start, 2))")" > "$out/reaper.json"
	echo "  reaper pid $pid exit $code timed_out $timed_out"
}

# REAPER writes the VST3 scan cache as it goes, so an SP Track entry there marks a config that has
# scanned at least once. warm() then checks all three formats.
cold() { ! grep -q "SP_Track.vst3" "$CFG_DIR/reaper-vstplugins_arm64.ini" 2>/dev/null; }

# Put the audio settings every scenario assumes into the kit config, keeping whatever else REAPER
# wrote there. Without an input and output device, REAPER opens its audio setup at startup and the
# driver never runs.
seed() {
	mkdir -p "$CFG_DIR"
	python3 - "$CFG" <<-'PY'
		import configparser, os, sys
		path = sys.argv[1]
		ini = configparser.ConfigParser(interpolation=None, strict=False)
		ini.optionxform = str
		if os.path.exists(path):
		    ini.read(path)
		if not ini.has_section("REAPER"):
		    ini.add_section("REAPER")
		want = {"coreaudioindevnew": "<default>", "coreaudiooutdevnew": "<default>", "coreaudiosrate": "48000",
		        "coreaudiosrateuse": "1", "coreaudiobs": "512", "coreaudiobsuse": "1", "coreaudioignprojsr": "0"}
		if any(ini.get("REAPER", k, fallback=None) != v for k, v in want.items()):
		    for k, v in want.items():
		        ini.set("REAPER", k, v)
		    with open(path + ".tmp", "w") as f:
		        ini.write(f, space_around_delimiters=False)
		    os.replace(path + ".tmp", path)
	PY
}

# The first launch on a fresh config scans every installed plug-in, which takes minutes and can stall
# on a third-party plug-in. The cache survives a killed launch, so relaunch until a launch gets as far
# as loading SP Track in all three formats.
warm() {
	seed
	local out="$CFG_DIR/warm"
	for attempt in 1 2 3; do
		rm -rf "$out"; mkdir -p "$out"
		# A one-track project and a script that inserts SP Track in each format, writes each FX index
		# (-1 when REAPER cannot find that format), saves, and quits (action 40004).
		printf '<REAPER_PROJECT 0.1 "7.86/macOS-arm64" 0 0\n  <TRACK\n  >\n>\n' > "$out/warm.RPP"
		cat > "$out/warm.lua" <<-EOF
			local tr = reaper.GetTrack(0, 0)
			local f = io.open("$out/warm.txt", "w")
			for _, fx in ipairs({"VST3:SP Track", "AU:SP Track", "CLAP:SP Track"}) do
			  f:write(fx .. " " .. reaper.TrackFX_AddByName(tr, fx, false, -1) .. "\\n")
			end
			f:close()
			reaper.Main_SaveProject(0, false)
			reaper.Main_OnCommand(40004, 0)
		EOF
		echo "warm: launch $attempt of 3 (a fresh config scans every plug-in; allow up to 5 minutes)"
		launch "$out/warm.RPP" "$out/warm.lua" "$out" 300
		if [ -f "$out/warm.txt" ]; then
			cat "$out/warm.txt"
			grep -q -- " -1$" "$out/warm.txt" && die "REAPER cannot find an SP Track format. Build and install the plug-ins (see --doctor)."
			return 0
		fi
	done
	die "REAPER never finished its plug-in scan in $CFG_DIR. Run --warm once while watching the screen and dismiss any plug-in dialog."
}

doctor() {
	local bad=0
	row() { printf '  [%s] %s\n' "$1" "$2"; if [ "$1" = FAIL ]; then bad=1; fi; }
	echo "doctor (read-only)"
	if [ -x "$REAPER" ]; then row ok "REAPER $(defaults read "$(dirname "$(dirname "$REAPER")")/Info.plist" CFBundleShortVersionString 2>/dev/null)"; else row FAIL "no REAPER at $REAPER"; fi
	for tool in python3 ffmpeg swiftc; do command -v $tool >/dev/null && row ok "$tool" || row FAIL "$tool not on PATH"; done
	for role in Track Master; do
		local id="io.github.nate-raubenheimer.sonic-portal.$(echo $role | tr '[:upper:]' '[:lower:]')"
		for b in "VST3/SP $role.vst3" "Components/SP $role.component" "CLAP/SP $role.clap"; do
			local p="$HOME/Library/Audio/Plug-Ins/$b" got
			got=$(/usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" "$p/Contents/Info.plist" 2>/dev/null)
			if [ "$got" = "$id" ]; then row ok "$b, installed $(stat -f %Sm "$p/Contents/Info.plist")"; else row FAIL "$b missing or id '$got' (build with cmake --build build)"; fi
		done
	done
	if cold; then row FAIL "config $CFG_DIR is cold: the first run scans plug-ins (or run --warm)"; else row ok "config $CFG_DIR is warm"; fi
	local mine; mine=$(pgrep -f -- "-cfgfile $CFG" | tr '\n' ' ')
	[ -z "$mine" ] && row ok "no REAPER running on the kit config" || row FAIL "REAPER on the kit config still running: pids $mine (run --cleanup)"
	local owner; owner=$(cat "$LOCK/pid" 2>/dev/null)
	if [ -z "$owner" ]; then row ok "no verify run holds the lock"; elif kill -0 "$owner" 2>/dev/null; then row FAIL "verify run pid $owner holds $LOCK"; else row ok "stale lock from pid $owner (the next run clears it)"; fi
	[ -e "$SWITCH" ] && row ok "debug-log switch is on (plug-ins are logging)" || row ok "debug-log switch is off (a run turns it on)"
	return $bad
}

cleanup() {
	local mine; mine=$(pgrep -f -- "-cfgfile $CFG")
	for pid in $mine; do echo "killing REAPER pid $pid (kit config)"; kill -9 "$pid"; done
	local owner; owner=$(cat "$LOCK/pid" 2>/dev/null)
	if [ -n "$owner" ] && ! kill -0 "$owner" 2>/dev/null; then
		[ -e "$LOCK/made-switch" ] && rm -f "$SWITCH"
		rm -rf "$LOCK"; echo "removed stale lock from pid $owner"
	fi
	echo "evidence kept in $RUNS"
}

# --help prints the header comment by line number (2 to 13), so moving the header breaks the help.
case "${1:-}" in
	"" | -h | --help) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
	--list) ls "$VERIFY/scenarios" | sed -n 's/\.py$//p'; exit 0 ;;
	--doctor) doctor; exit $? ;;
	--cleanup) cleanup; exit 0 ;;
	--warm) lock; warm; exit 0 ;;
esac

scenario=$1; shift
command -v python3 >/dev/null || die "python3 not on PATH"
[ -x "$REAPER" ] || die "no REAPER at $REAPER"
lock
seed
cold && warm
RUN="$RUNS/$scenario/$(date -u +%Y%m%dT%H%M%SZ)"
mkdir -p "$RUN"
variants=$(python3 "$HERE/gen.py" "$scenario" "$RUN" "$@") || die "gen.py failed"
ln -sfn "$RUN" "$RUNS/$scenario/latest"
total_start=$(now)
while read -r variant limit hooks; do
	echo "== $scenario $variant"
	launch "$RUN/$variant/project.RPP" "$RUN/$variant/run.lua" "$RUN/$variant" "${SP_VERIFY_TIMEOUT:-$limit}" "$hooks"
done <<< "$variants"
echo "wall time $(python3 -c "print(round($(now) - $total_start, 2))") s for $(echo "$variants" | wc -l | tr -d ' ') variants"
python3 "$VERIFY/checks.py" evaluate "$RUN"
