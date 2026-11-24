#!/usr/bin/env bash
# Validates every example in schemas/examples against its schema (JSON Schema 2020-12, ajv-cli 5).
#   examples/<dir>.<name>.json            -> schemas/<dir>/<name>.json      (dir: tools, wire, discovery)
#   examples/<name>.json                  -> schemas/<name>.json
#   examples/<...>+<variant>.json         -> same schema as without "+variant"
#   examples/invalid/...                  -> must be REJECTED
# Wire examples are also checked against the to_hub or to_track union. Exits non-zero on any failure.
set -uo pipefail
cd "$(dirname "$0")/.."
AJV=(npx --yes -p ajv-cli@5 -p ajv-formats@2 ajv validate --spec=draft2020 -c ajv-formats)
TO_HUB="hello track_state layer_ack window_result window_abort heartbeat"
TO_TRACK="welcome reject layer_set window_arm window_cancel agent_enable bye heartbeat"
fail=0; n=0

run() { # run <schema> <data> <expect: valid|invalid>
  local schema=$1 data=$2 expect=$3 args=() f out got
  while IFS= read -r f; do [ "$f" != "$schema" ] && args+=(-r "$f"); done < <(find schemas -name '*.json' -not -path 'schemas/examples/*' | sort)
  n=$((n+1))
  out=$("${AJV[@]}" -s "$schema" "${args[@]}" -d "$data" 2>&1)
  # Only ajv's own verdict line counts. A schema that fails to compile is an error, never "invalid".
  if echo "$out" | grep -q "^$data valid\$"; then got=valid
  elif echo "$out" | grep -q "^$data invalid\$"; then got=invalid
  else got="error: $(echo "$out" | head -1)"; fi
  if [ "$got" = "$expect" ]; then echo "ok    $data ($expect) vs $schema"; else echo "FAIL  $data expected $expect, got $got, vs $schema"; fail=$((fail+1)); fi
}

schema_for() { # schema_for <example file>
  local b; b=$(basename "$1" .json); b=${b%%+*}
  case "$b" in tools.*|wire.*|discovery.*) echo "schemas/${b%%.*}/${b#*.}.json" ;; *) echo "schemas/$b.json" ;; esac
}

for ex in schemas/examples/*.json; do
  s=$(schema_for "$ex"); [ -f "$s" ] || { echo "FAIL  no schema $s for $ex"; fail=$((fail+1)); continue; }
  run "$s" "$ex" valid
  case "$s" in
    schemas/wire/*) t=$(basename "$s" .json)
      case " $TO_HUB " in *" $t "*) run schemas/wire/to_hub.json "$ex" valid ;; esac
      case " $TO_TRACK " in *" $t "*) run schemas/wire/to_track.json "$ex" valid ;; esac ;;
  esac
done
for ex in schemas/examples/invalid/*.json; do
  s=$(schema_for "$ex"); [ -f "$s" ] || { echo "FAIL  no schema $s for $ex"; fail=$((fail+1)); continue; }
  run "$s" "$ex" invalid
done

# Every schema must have at least one example.
for s in $(find schemas -name '*.json' -not -path 'schemas/examples/*' -not -name defs.json -not -name 'to_*.json'); do
  rel=${s#schemas/}; base=${rel%.json}; dotted=$(echo "$base" | tr / .)
  { compgen -G "schemas/examples/$dotted.json" || compgen -G "schemas/examples/$dotted+*.json"; } >/dev/null || { echo "FAIL  no example for $s"; fail=$((fail+1)); }
done

echo "checked $n, failed $fail"
[ "$fail" -eq 0 ]
