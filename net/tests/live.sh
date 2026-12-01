#!/usr/bin/env bash
# The sp-net live check from #32 (P22): curl and nc against sp-net-fixture on a real loopback port.
# Usage: live.sh <path to sp-net-fixture>. Prints one line per check and exits non-zero on any failure.
# ctest runs it as net.live on macOS and Linux.
set -uo pipefail

fixture=$1
dir=$(mktemp -d)
pids=""
trap 'kill $pids 2>/dev/null; wait 2>/dev/null; rm -rf "$dir"' EXIT

# start_fixture <name> [<first> <last>]: starts sp-net-fixture and sets $listening to the port it
# listens on, or to "" if it did not start within 5 s. Sets $started to its pid.
start_fixture() {
	local name=$1
	shift
	"$fixture" "$@" >"$dir/$name" 2>&1 &
	started=$!
	pids="$pids $started"
	listening=""
	for _ in $(seq 50); do
		listening=$(sed -n 's/^listening //p' "$dir/$name")
		[ -n "$listening" ] && return
		sleep 0.1
	done
}

start_fixture main
port=$listening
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

# A port that nc listens on, on every IPv4 address or on 127.0.0.1, is skipped (#82). The fixture's
# port block was all free when it started, so the two ports after its own are free for nc and for a
# second fixture.
taken=$((port + 1))
for nc_args in "-4 -lk $taken" "-lk 127.0.0.1 $taken"; do
	nc $nc_args </dev/null >/dev/null 2>&1 &
	nc_pid=$!
	pids="$pids $nc_pid"
	for _ in $(seq 50); do
		nc -z 127.0.0.1 "$taken" 2>/dev/null && break
		sleep 0.1
	done
	start_fixture beside "$taken" $((taken + 1))
	check "fixture beside nc $nc_args" "$listening" $((taken + 1))
	kill "$started" "$nc_pid" 2>/dev/null
	wait "$started" "$nc_pid" 2>/dev/null
done

exit $failed
