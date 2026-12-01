#!/usr/bin/env bash
# Fails if an MIT-offered module includes a JUCE header (architecture section 1).
# sp-core, sp-net and the bridge must build with no JUCE include path.
# Usage: ci/check-boundaries.sh, from any directory. ctest runs it as boundaries.no_juce.
set -uo pipefail
cd "$(dirname "$0")/.."

dirs=()
for d in core net bridge; do [ -d "$d" ] && dirs+=("$d"); done

grep -rnE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"](juce_|JuceHeader)' "${dirs[@]}"
case $? in
	0) echo "FAIL  JUCE include in an MIT-offered module"; exit 1 ;;
	1) echo "ok    no JUCE include in ${dirs[*]}" ;;
	*) echo "FAIL  grep error"; exit 2 ;;
esac
