#!/usr/bin/env bash
# bench/ab.sh <base-ref> [runs]
#
# Measures the working tree's audio thread against <base-ref> on this machine. It builds rt_bench for
# both sides in Release, runs every rt_bench_<plugin> `runs` times per side (default 5), alternating
# which side goes first, and prints bench/report.py's table and verdict. Exits with report.py's status.
#
# Both sides run the working tree's harness: bench/ and juce/common/Realtime.h are copied over the base
# checkout, so the numbers differ only by plugin code. Realtime.h's macro is empty outside RTSan builds.
#
# Everything lives in bench/out/ (git-ignored): the base worktree, both builds, and one folder per run
# holding base.jsonl, head.jsonl, the load average and the report.
set -euo pipefail

base_ref=${1:?usage: bench/ab.sh <base-ref> [runs]}
runs=${2:-5}
root=$(git rev-parse --show-toplevel)
out=$root/bench/out
base_src=$out/base-src
base_sha=$(git -C "$root" rev-parse --verify "$base_ref^{commit}")
run_dir=$out/runs/$(date -u +%Y%m%dT%H%M%SZ)
mkdir -p "$run_dir"

generator=()
command -v ninja > /dev/null && generator=(-G Ninja)
build() { # <source dir> <build dir>
	[ -f "$2/CMakeCache.txt" ] || cmake -S "$1" -B "$2" "${generator[@]}" -DCMAKE_BUILD_TYPE=Release \
		-DSP_PLUGINS=ON -DSP_INSTALL_PLUGINS=OFF > "$2.configure.log"
	cmake --build "$2" --target rt_bench > "$2.build.log" || { tail -20 "$2.build.log"; exit 1; }
}

if [ -d "$base_src" ]; then
	git -C "$base_src" checkout -q --force --detach "$base_sha"
	git -C "$base_src" clean -fdq
else
	git -C "$root" worktree add -q --detach "$base_src" "$base_sha"
fi
rsync -a --delete --exclude /out/ "$root/bench/" "$base_src/bench/"
mkdir -p "$base_src/juce/common"
cp "$root/juce/common/Realtime.h" "$base_src/juce/common/Realtime.h"

echo "base $base_ref ($(git -C "$root" rev-parse --short "$base_sha")), head $(git -C "$root" describe --always --dirty)"
echo "building base"
build "$base_src" "$out/base-build"
echo "building head"
build "$root" "$out/head-build"

uptime > "$run_dir/load.txt"
for i in $(seq "$runs"); do
	for exe in "$out"/head-build/bench/rt_bench_*; do
		name=$(basename "$exe")
		sides=(base head)
		[ $((i % 2)) -eq 0 ] && sides=(head base)
		for side in "${sides[@]}"; do
			"$out/$side-build/bench/$name" >> "$run_dir/$side.jsonl" || true
		done
	done
done
uptime >> "$run_dir/load.txt"

echo "load average before and after:"
sed 's/.*load averages*: */  /' "$run_dir/load.txt"
status=0
python3 "$root/bench/report.py" "$run_dir/head.jsonl" "$run_dir/base.jsonl" | tee "$run_dir/report.txt" || status=$?
echo "runs in $run_dir"
exit "$status"
