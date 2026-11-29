#!/usr/bin/env bash
# validate.sh [--coverage] [<file>...]: checks JSON files against the schemas with validate.js, which loads ajv
# once for all of them. With no files, checks every example in schemas/examples, and that every schema has one.
# This is the one place that pins the ajv and ajv-formats versions.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
if [ $# -eq 0 ]; then
	set -- --coverage "$here"/examples/*.json "$here"/examples/invalid/*.json
fi
exec npx --yes -p ajv@8.20.0 -p ajv-formats@2.1.1 node "$here/validate.js" "$@"
