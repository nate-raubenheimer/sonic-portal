#!/usr/bin/env bash
# ci/local.sh [--jobs <job,...>] [--perf] [--base <ref>] [--post]
#
# Runs the CI jobs on this Mac, as GitHub Actions does for a pull request, and prints a pass/fail table. Exits 1 if any
# job fails.
#
#   core-macos     sp-core build and ctest, natively. The golden tests run on Linux only, as in CI.
#   core-linux     the same in an Ubuntu 24.04 container on colima. Starts colima if it is not
#                  running. When a run of this script started it, the last run still using it,
#                  from any worktree, stops it.
#   plugins-macos  the plugins, ctest -L bench, pluginval strictness 5 on the VST3s, auval on the AUs.
#                  The build installs the bundles into ~/Library/Audio/Plug-Ins, as a normal build does.
#   rtsan-macos    rt_bench built with Homebrew LLVM 22 and -fsanitize=realtime, then ctest -L bench.
#   perf-macos     the core build's ctest -L perf: the tests that fail when the code takes longer or
#   perf-linux     uses more CPU than a budget. The core jobs leave them out, so a busy machine cannot
#                  fail a correctness run. Run them on an idle machine. --perf adds both jobs.
#
# Jobs that share something on this Mac wait for each other, across worktrees: core-linux and
# perf-linux (colima), plugins-macos (the installed plug-ins and the AU registry) and perf-macos (the
# CPU). The waiting run prints who it waits for and gives up after $SP_LOCAL_LOCK_TIMEOUT seconds
# (default 3600).
#
# With no --jobs, the core jobs always run. The plugin jobs run only when the change touches juce/,
# bench/, cmake/, ci/, or the sources of sp-core or sp-net (core/include, core/src, net/include,
# net/src), because the plug-ins link both libraries. The change is the working
# tree, untracked files included, against its merge base with --base. --base defaults to the open
# pull request's base branch, or origin/main when there is none.
#
# --post sets one GitHub commit status per job on HEAD (context local/<job>) through the commit status
# API, which uses no Actions minutes. A job the change check skipped gets success. --post needs a clean
# tree and a HEAD that is already pushed, so each status describes the commit it is on.
#
# Windows cannot run here. GitHub Actions runs core-windows on each pull request.
#
# Builds and logs go to build/local/.
set -uo pipefail

all_jobs="core-macos core-linux plugins-macos rtsan-macos perf-macos perf-linux"
plugin_paths='^(juce/|bench/|cmake/|ci/|core/(include|src)/|net/(include|src)/)'

usage() { sed -n '2s/^# /usage: /p' "$0"; exit 2; }
jobs="" base="" post=0
while [ $# -gt 0 ]; do
	case $1 in
		--jobs) [ $# -ge 2 ] || usage; jobs="$jobs $(echo "$2" | tr ',' ' ')"; shift 2 ;;
		--perf) jobs="$jobs perf-macos perf-linux"; shift ;;
		--base) [ $# -ge 2 ] || usage; base=$2; shift 2 ;;
		--post) post=1; shift ;;
		*) usage ;;
	esac
done
for job in $jobs; do
	case " $all_jobs " in *" $job "*) ;; *) echo "unknown job: $job (jobs: $all_jobs)"; exit 2 ;; esac
done

root=$(git rev-parse --show-toplevel) || exit 2
cd "$root" || exit 2
out=build/local
mkdir -p "$out/logs"
generator=()
command -v ninja > /dev/null && generator=(-G Ninja)
sha=$(git rev-parse HEAD)

if [ "$post" = 1 ]; then
	if [ -n "$(git status --porcelain)" ]; then
		echo "--post needs a clean tree, so the statuses describe HEAD. Commit or stash first."
		exit 2
	fi
	if ! gh api "repos/{owner}/{repo}/commits/$sha" --silent 2> /dev/null; then
		echo "--post needs HEAD ($sha) on GitHub. Push it first."
		exit 2
	fi
fi

if [ -z "$base" ]; then
	pr_base=$(gh pr view --json baseRefName -q .baseRefName 2> /dev/null) && base=origin/$pr_base || base=origin/main
fi
gated=""
if [ -z "${jobs// /}" ]; then
	jobs="core-macos core-linux"
	merge_base=$(git merge-base "$base" HEAD) || exit 2
	changed=$(git diff --name-only "$merge_base"; git ls-files --others --exclude-standard)
	if grep -qE "$plugin_paths" <<< "$changed"; then
		jobs="$jobs plugins-macos rtsan-macos"
	else
		gated="plugins-macos rtsan-macos"
	fi
fi

post_status() { # <job> <state> <description>
	[ "$post" = 1 ] || return 0
	gh api -X POST "repos/{owner}/{repo}/statuses/$sha" -f state="$2" -f context="local/$1" \
		-f description="$(echo "$3" | cut -c1-140)" --silent || echo "could not post local/$1"
}

# A lock per shared resource, held by at most one run on this Mac. It is a symlink in the git common
# dir, which every worktree shares, and its target names the owner: "<pid> <branch> <worktree>". ln -s
# makes it and its content in one step. A lock whose pid is no longer a run of this script is stale.
locks=$(git rev-parse --path-format=absolute --git-common-dir)
branch=$(git branch --show-current)
owner="$$ ${branch:-detached} $root"
lock_timeout=${SP_LOCAL_LOCK_TIMEOUT:-3600}
held=""

lock_for() { # <job>: the resource the job shares, if any
	case $1 in
		core-linux | perf-linux) echo colima ;;
		plugins-macos) echo plugins ;;
		perf-macos) echo cpu ;;
	esac
}

lock() { # <resource> <timeout s>
	local path=$locks/sp-local-$1.lock seen pid shown="" waited=0
	until ln -s "$owner" "$path" 2> /dev/null; do
		seen=$(readlink "$path") || continue
		pid=${seen%% *}
		if ! ps -p "$pid" -o command= 2> /dev/null | grep -q local.sh; then
			break_lock "$path" "$seen" && echo "$1: removed the stale lock of pid $pid, which is not running" && continue
		elif [ "$waited" -ge "$2" ]; then
			[ "$2" -gt 0 ] && echo "$1: gave up after ${2}s waiting for pid $pid (${seen#* })"
			return 1
		elif [ "$seen" != "$shown" ]; then
			echo "$1: waiting for pid $pid (${seen#* }), started $(ps -p "$pid" -o lstart= | xargs)"
			shown=$seen
		fi
		sleep 5
		waited=$((waited + 5))
	done
	held=$path
}

# Two waiters that find the same stale lock must not both remove it, or the second removes the lock the
# first then took. Removal happens under a second lock, and only if the lock still names the dead owner.
# A remover holds it for microseconds, so one older than a minute is left by a killed run.
break_lock() { # <path> <owner seen>
	find "$1.break" -maxdepth 0 -mmin +1 -exec rmdir {} \; 2> /dev/null
	mkdir "$1.break" 2> /dev/null || return 1
	[ "$(readlink "$1")" = "$2" ] && rm -f "$1"
	rmdir "$1.break"
}

unlock() {
	[ -n "$held" ] && [ "$(readlink "$held")" = "$owner" ] && rm -f "$held"
	held=""
}

# Runs that use colima keep a file named after their PID in colima_runs from before they wait for the
# lock until they exit. A run that starts colima adds a "started" marker. A run that exits with the
# marker there and no other run registered stops colima, under the lock, so no run stops it under
# another and no waiting run sees it stop and start again.
colima_runs=$locks/sp-local-colima
finish() {
	unlock
	[ -e "$colima_runs/$$" ] || return 0
	rm -f "$colima_runs/$$"
	[ -e "$colima_runs/started" ] || return 0
	# A live holder registered before it locked, so it is still running and stops colima itself.
	lock colima 0 || return 0
	local run
	for run in "$colima_runs"/[0-9]*; do
		[ -e "$run" ] || continue
		kill -0 "${run##*/}" 2> /dev/null && { unlock; return 0; }
		rm -f "$run" # left by a killed run
	done
	rm -f "$colima_runs/started"
	colima stop > /dev/null 2>&1 && echo "stopped colima, which this script started"
	unlock
}
trap finish EXIT

core_macos() { # <ctest args>
	cmake -S . -B "$out/core-macos" "${generator[@]}" -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=OFF &&
		cmake --build "$out/core-macos" &&
		ctest --test-dir "$out/core-macos" "$@"
}
job_core_macos() { core_macos -LE 'golden|perf' --output-on-failure -j4; }
job_perf_macos() { core_macos -L perf -V; }

core_linux() { # <ctest args>
	command -v colima > /dev/null && command -v docker > /dev/null || { echo "needs colima and docker"; return 1; }
	if ! colima status > /dev/null 2>&1; then
		touch "$colima_runs/started"
		colima start || return 1
	fi
	# Something outside this lock, such as an older copy of this script, may be starting colima. Its
	# status succeeds before docker can connect, so wait for the daemon.
	for _ in $(seq 60); do docker info > /dev/null 2>&1 && break; sleep 2; done
	# Docker's layer cache makes this instant after the first run. net.live needs curl and nc.
	docker build -q -t sp-local-linux - <<- 'EOF' || return 1
		FROM ubuntu:24.04
		RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		    ca-certificates cmake ninja-build g++ python3 python3-venv nodejs npm ffmpeg curl netcat-openbsd \
		    && rm -rf /var/lib/apt/lists/*
	EOF
	# rt.tsan runs under setarch -R, which calls personality(ADDR_NO_RANDOMIZE). Docker's default seccomp
	# profile refuses that call whatever the capabilities, so the container runs without the seccomp
	# filter. It keeps the default capabilities and is not privileged.
	# Under the lock, a container labelled sp-local is left by a run that was killed, so remove it.
	# The sp-local-npm volume keeps npm's cache, so npx does not download ajv again on every run.
	docker ps -q --filter label=sp-local | xargs docker rm -f > /dev/null 2>&1
	docker run --rm --label sp-local --security-opt seccomp=unconfined -v "$root:$root" -w "$root" -v sp-local-npm:/root/.npm sp-local-linux bash -ec "
		cmake -S . -B $out/core-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=OFF
		cmake --build $out/core-linux
		ctest --test-dir $out/core-linux $*"
}
job_core_linux() { core_linux -LE perf --output-on-failure -j4; }
job_perf_linux() { core_linux -L perf -V; }

# pluginval at the version and SHA-256 that ci.yml pins.
fetch_pluginval() {
	local url hash dir
	url=$(sed -n 's/^ *PLUGINVAL_URL: //p' .github/workflows/ci.yml)
	hash=$(sed -n 's/^ *PLUGINVAL_SHA256: //p' .github/workflows/ci.yml)
	dir=$out/tools/pluginval-${hash:0:12}
	if [ ! -x "$dir/pluginval.app/Contents/MacOS/pluginval" ]; then
		mkdir -p "$dir" &&
			curl -sSL -o "$dir/pluginval.zip" "$url" &&
			echo "$hash  $dir/pluginval.zip" | shasum -a 256 -c - > /dev/null &&
			unzip -qo "$dir/pluginval.zip" -d "$dir" || return 1
	fi
	echo "$dir/pluginval.app/Contents/MacOS/pluginval"
}

job_plugins_macos() {
	local pluginval name code
	pluginval=$(fetch_pluginval) || { echo "could not fetch pluginval"; return 1; }
	cmake -S . -B "$out/plugins" "${generator[@]}" -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=ON -DSP_INSTALL_PLUGINS=ON &&
		cmake --build "$out/plugins" &&
		ctest --test-dir "$out/plugins" -L bench --output-on-failure || return 1
	for name in "SP Track" "SP Master"; do
		"$pluginval" --strictness-level 5 --skip-gui-tests --validate "$HOME/Library/Audio/Plug-Ins/VST3/$name.vst3" || return 1
	done
	# The AU registry caches components. Killing it makes auval see the bundles this build just installed.
	killall -9 AudioComponentRegistrar 2> /dev/null || true
	for code in Trck Mstr; do
		auval -v aufx "$code" Sonp | tee "$out/logs/auval-$code.txt"
		grep -q "AU VALIDATION SUCCEEDED" "$out/logs/auval-$code.txt" || return 1
	done
}

# The first SDK, starting with the default and then newest first, whose Metal headers LLVM 22 compiles
# as C++20. JUCE needs that, and LLVM 22 fails it on the macOS 27 SDK.
rtsan_sysroot() { # <llvm bin dir>
	local default sdk
	default=$(xcrun --show-sdk-path)
	for sdk in "$default" $(ls -d "$(dirname "$default")"/MacOSX[0-9]*.sdk | sort -rV); do
		if echo '#include <Metal/Metal.h>' | "$1/clang++" -std=c++20 -x objective-c++ -fsyntax-only -isysroot "$sdk" - 2> /dev/null; then
			echo "$sdk"
			return 0
		fi
	done
	return 1
}

job_rtsan_macos() {
	local llvm sysroot
	llvm=$(brew --prefix llvm@22 2> /dev/null)/bin
	[ -x "$llvm/clang++" ] || { echo "needs Homebrew LLVM 22: brew install llvm@22"; return 1; }
	sysroot=$(rtsan_sysroot "$llvm") || { echo "no macOS SDK whose Metal headers LLVM 22 compiles"; return 1; }
	echo "SDK $sysroot"
	cmake -S . -B "$out/rtsan" "${generator[@]}" -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=ON -DSP_INSTALL_PLUGINS=OFF \
		-DCMAKE_C_COMPILER="$llvm/clang" -DCMAKE_CXX_COMPILER="$llvm/clang++" -DCMAKE_OSX_SYSROOT="$sysroot" \
		-DCMAKE_C_FLAGS=-fsanitize=realtime -DCMAKE_CXX_FLAGS=-fsanitize=realtime \
		-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=realtime &&
		grep -q "^SP_RTSAN:INTERNAL=1" "$out/rtsan/CMakeCache.txt" &&
		cmake --build "$out/rtsan" --target rt_bench &&
		ctest --test-dir "$out/rtsan" -L bench --output-on-failure
}

table=""
failed=0
for job in $all_jobs; do
	case " $jobs " in
		*" $job "*) ;;
		*)
			case " $gated " in *" $job "*)
				table+=$(printf '%-14s %-5s %6s  %s' "$job" skip - "no plugin paths changed since $base")$'\n'
				post_status "$job" success "skipped: no plugin paths changed since $base" ;;
			esac
			continue ;;
	esac
	log=$out/logs/$job.log
	echo "== $job (log: $log)"
	resource=$(lock_for "$job")
	if [ "$resource" = colima ]; then
		mkdir -p "$colima_runs" && touch "$colima_runs/$$"
	fi
	if [ -n "$resource" ] && ! lock "$resource" "$lock_timeout"; then
		failed=1
		post_status "$job" error "not run: another run held the $resource lock for ${lock_timeout}s"
		table+=$(printf '%-14s %-5s %6s  %s' "$job" FAIL - "not run: another run held the $resource lock")$'\n'
		continue
	fi
	post_status "$job" pending "running"
	start=$SECONDS
	"job_${job//-/_}" > "$log" 2>&1
	code=$?
	unlock
	took=$((SECONDS - start))s
	summary=$(grep -E "tests passed|tests failed" "$log" | tail -1 | sed 's/^[0-9]*% tests passed, //')
	[ "$code" = 0 ] && summary=${summary:-ok} || summary=${summary:-$(tail -1 "$log")}
	# A perf result means little without how busy the machine was: the 1, 5 and 15 minute load averages.
	case $job in perf-*) summary="$summary, load $(sysctl -n vm.loadavg | awk '{print $2, $3, $4}')" ;; esac
	if [ "$code" = 0 ]; then
		state=pass
		post_status "$job" success "passed in $took. $summary"
	else
		state=FAIL
		failed=1
		post_status "$job" failure "failed in $took. $summary"
	fi
	table+=$(printf '%-14s %-5s %6s  %s' "$job" "$state" "$took" "$summary")$'\n'
done

printf '\n%-14s %-5s %6s  %s\n%s' job state time summary "$table"
echo "windows        not run: no Windows host here; GitHub Actions runs it on the pull request"
[ "$post" = 1 ] && echo "posted statuses on $sha"
exit "$failed"
