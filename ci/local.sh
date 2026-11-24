#!/usr/bin/env bash
# ci/local.sh [--jobs <job,...>] [--base <ref>] [--post]
#
# Runs the CI jobs on this Mac instead of GitHub Actions and prints a pass/fail table. Exits 1 if any
# job fails.
#
#   core-macos     sp-core build and ctest, natively. The golden tests run on Linux only, as in CI.
#   core-linux     the same in an Ubuntu 24.04 container on colima. Starts colima if it is not
#                  running. When a run of this script started it, the last run still using it,
#                  from any worktree, stops it.
#   plugins-macos  the plugins, ctest -L bench, pluginval strictness 5 on the VST3s, auval on the AUs.
#                  The build installs the bundles into ~/Library/Audio/Plug-Ins, as a normal build does.
#   rtsan-macos    rt_bench built with Homebrew LLVM 22 and -fsanitize=realtime, then ctest -L bench.
#
# With no --jobs, the core jobs always run. The plugin jobs run only when the change touches juce/,
# bench/, cmake/juce.cmake, core/include/sp/rt.h, core/src/strip/ or ci/. The change is the working
# tree, untracked files included, against its merge base with --base. --base defaults to the open
# pull request's base branch, or origin/main when there is none.
#
# --post sets one GitHub commit status per job on HEAD (context local/<job>) through the commit status
# API, which uses no Actions minutes. A job the change check skipped gets success. --post needs a clean
# tree and a HEAD that is already pushed, so each status describes the commit it is on.
#
# Windows cannot run here. Run that job on Actions by hand: gh workflow run ci.yml --ref <branch>.
#
# Builds and logs go to build/local/.
set -uo pipefail

all_jobs="core-macos core-linux plugins-macos rtsan-macos"
plugin_paths='^(juce/|bench/|cmake/juce\.cmake$|core/include/sp/rt\.h$|core/src/strip/|ci/)'

usage() { sed -n '2s/^# /usage: /p' "$0"; exit 2; }
jobs="" base="" post=0
while [ $# -gt 0 ]; do
	case $1 in
		--jobs) [ $# -ge 2 ] || usage; jobs=$(echo "$2" | tr ',' ' '); shift 2 ;;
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
if [ -z "$jobs" ]; then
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

# Runs in every worktree share one colima. Each core-linux run keeps a file named after its PID in
# colima_runs, and a run that starts colima adds a "started" marker. The run that ends last stops colima
# if the marker is there, so no run stops it under another.
colima_runs=$(git rev-parse --path-format=absolute --git-common-dir)/sp-local-colima
release_colima() {
	[ -e "$colima_runs/$$" ] || return 0
	rm -f "$colima_runs/$$"
	[ -e "$colima_runs/started" ] || return 0
	local run
	for run in "$colima_runs"/[0-9]*; do
		[ -e "$run" ] && kill -0 "${run##*/}" 2> /dev/null && return 0
	done
	rm -f "$colima_runs/started"
	colima stop
}
trap release_colima EXIT

job_core_macos() {
	cmake -S . -B "$out/core-macos" "${generator[@]}" -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=OFF &&
		cmake --build "$out/core-macos" &&
		ctest --test-dir "$out/core-macos" -LE golden --output-on-failure -j4
}

job_core_linux() {
	command -v colima > /dev/null && command -v docker > /dev/null || { echo "needs colima and docker"; return 1; }
	mkdir -p "$colima_runs" && touch "$colima_runs/$$" || return 1
	if ! colima status > /dev/null 2>&1; then
		touch "$colima_runs/started"
		colima start || return 1
	fi
	# colima start returns at once while another run is still starting it, so wait for the daemon.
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
	docker run --rm --security-opt seccomp=unconfined -v "$root:$root" -w "$root" -v sp-local-npm:/root/.npm sp-local-linux bash -ec "
		cmake -S . -B $out/core-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DSP_PLUGINS=OFF
		cmake --build $out/core-linux
		ctest --test-dir $out/core-linux --output-on-failure -j4"
}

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
	post_status "$job" pending "running"
	start=$SECONDS
	"job_${job//-/_}" > "$log" 2>&1
	code=$?
	took=$((SECONDS - start))s
	summary=$(grep -E "tests passed|tests failed" "$log" | tail -1 | sed 's/^[0-9]*% tests passed, //')
	if [ "$code" = 0 ]; then
		state=pass
		post_status "$job" success "passed in $took. ${summary:-ok}"
	else
		state=FAIL
		failed=1
		summary=${summary:-$(tail -1 "$log")}
		post_status "$job" failure "failed in $took. $summary"
	fi
	table+=$(printf '%-14s %-5s %6s  %s' "$job" "$state" "$took" "$summary")$'\n'
done

printf '\n%-14s %-5s %6s  %s\n%s' job state time summary "$table"
echo "windows        not run here. Run it on Actions by hand: gh workflow run ci.yml --ref $(git branch --show-current)"
[ "$post" = 1 ] && echo "posted statuses on $sha"
exit "$failed"
