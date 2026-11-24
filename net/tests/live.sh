#!/usr/bin/env bash
# The P22 live check: curl and nc against sp-net-fixture on a real loopback port.
# Usage: live.sh <path to sp-net-fixture>. Prints one line per check and exits non-zero on any failure.
set -uo pipefail

out=$(mktemp)
"$1" >"$out" &
fixture=$!
trap 'kill $fixture 2>/dev/null; wait $fixture 2>/dev/null; rm -f "$out"' EXIT

port=""
for _ in $(seq 50); do
	port=$(sed -n 's/^listening //p' "$out")
	[ -n "$port" ] && break
	sleep 0.1
done
[ -n "$port" ] || { echo "FAIL  fixture did not start"; exit 1; }
url="http://127.0.0.1:$port/mcp"
echo "fixture listening on $port"

failed=0
check() {
	if [ "$2" = "$3" ]; then echo "ok    $1: $2"; else echo "FAIL  $1: got '$2', want '$3'"; failed=1; fi
}

check "curl -X GET" "$(curl -s -o /dev/null -w '%{http_code}' -X GET "$url")" 405
check "curl -X DELETE" "$(curl -s -o /dev/null -w '%{http_code}' -X DELETE "$url")" 405
check "curl -H 'Origin: http://evil.example'" \
	"$(curl -s -o /dev/null -w '%{http_code}' -H 'Origin: http://evil.example' -d '{}' "$url")" 403
check "curl -H 'Host: evil.example'" \
	"$(curl -s -o /dev/null -w '%{http_code}' -H 'Host: evil.example' -d '{}' "$url")" 403
check "curl POST body echo" "$(curl -s -H 'Content-Type: application/json' -d '{"jsonrpc":"2.0","id":1}' "$url")" \
	'{"jsonrpc":"2.0","id":1}'
check "nc JSON line echo" "$(printf '{"v":1,"id":1,"t":"ping"}\n' | nc -w 1 127.0.0.1 "$port")" '{"v":1,"id":1,"t":"ping"}'

exit $failed
