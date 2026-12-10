#!/bin/sh
# FR-001, NFR-005, NFR-016, NFR-018, NFR-025.
set -eu

: "${SOCKS5D:?set SOCKS5D to the built server}"
: "${SOCKS5CTL:?set SOCKS5CTL to the built client}"
python=${PYTHON:-python3}
profile=${PROFILE:-release}
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"

soft=$(ulimit -Sn)
hard=$(ulimit -Hn)
if [ "$soft" != unlimited ] && [ "$soft" -lt 4096 ]; then
    if ! ulimit -Sn 4096; then
        echo "Stress smoke needs 4096 descriptors (soft $soft, hard $hard)" >&2
        exit 1
    fi
fi

out="build/stress-smoke/$(date -u +%Y%m%dT%H%M%SZ)-smoke-$(git rev-parse --short=7 HEAD)"
mkdir -p build/stress-smoke build/tools
mkdir "$out"
echo "Stress smoke artifacts: $out"
proxy_pid=
mock_pid=
gen_pid=

stop_child() {
    child=$1
    [ -n "$child" ] || return 0
    kill -TERM "$child" 2>/dev/null || :
    tries=0
    while kill -0 "$child" 2>/dev/null && [ "$tries" -lt 10 ]; do
        sleep 1
        tries=$((tries + 1))
    done
    if kill -0 "$child" 2>/dev/null; then
        kill -KILL "$child" 2>/dev/null || :
    fi
    wait "$child"
}

finish_artifacts() {
    for artifact in env.json params.json summary.csv timeseries.csv proxy.log; do
        if [ ! -f "$out/$artifact" ]; then
            echo "Missing smoke artifact: $out/$artifact" >&2
            return 1
        fi
    done
    run_id=$(awk -F, 'NR == 2 { print $1; exit }' "$out/summary.csv")
    if ! printf '%s\n' "$run_id" | grep -Eq '^[0-9]{8}T[0-9]{6}Z-smoke-[0-9a-f]{7,}$'; then
        echo "Invalid run ID in $out/summary.csv" >&2
        return 1
    fi
    result_dir="build/stress-smoke/$run_id"
    if [ "$result_dir" != "$out" ]; then
        if [ -e "$result_dir" ]; then
            echo "Smoke result directory already exists: $result_dir" >&2
            return 1
        fi
        mv "$out" "$result_dir" || return 1
        out=$result_dir
    fi
    echo "Stress smoke results: $out"
}

cleanup() {
    result=$?
    trap - EXIT
    stop_child "$gen_pid" || :
    if ! stop_child "$proxy_pid"; then
        echo "Proxy did not exit cleanly; see $out/proxy.log" >&2
        result=1
    fi
    if ! stop_child "$mock_pid"; then
        echo "Echo mock did not exit cleanly; see $out/mock.log" >&2
        result=1
    fi
    if [ -f "$out/proxy.log" ] &&
        grep -Eq 'AddressSanitizer|LeakSanitizer|ThreadSanitizer|runtime error:|ERROR SUMMARY: [1-9]' "$out/proxy.log"; then
        echo "Proxy memory diagnostic found in $out/proxy.log" >&2
        result=1
    fi
    if [ "$result" -eq 0 ] && ! finish_artifacts; then
        result=1
    fi
    exit "$result"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

(
    cd tools
    go build -o ../build/tools/mocks ./mocks
    go build -o ../build/tools/loadgen ./loadgen
)

ports=$("$python" - <<'PY'
import socket
from contextlib import ExitStack

with ExitStack() as stack:
    listeners = [stack.enter_context(socket.socket()) for _ in range(3)]
    for listener in listeners:
        listener.bind(("127.0.0.1", 0))
    print(*(listener.getsockname()[1] for listener in listeners))
PY
)
read -r socks_port management_port echo_port <<EOF_PORTS
$ports
EOF_PORTS

build/tools/mocks -echo "127.0.0.1:$echo_port" >"$out/mock.log" 2>&1 &
mock_pid=$!
"$SOCKS5D" -l 127.0.0.1 -p "$socks_port" -L 127.0.0.1 -P "$management_port" \
    -u smoke:smoke -a admin:smoke >"$out/access.log" 2>"$out/proxy.log" &
proxy_pid=$!
"$python" - "$management_port" "$echo_port" <<'PY'
import socket
import sys
import time

end = time.monotonic() + 5
for port in map(int, sys.argv[1:]):
    while True:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.25):
                break
        except OSError:
            if time.monotonic() >= end:
                sys.exit(f"Loopback service on port {port} did not start within five seconds")
            time.sleep(0.02)
PY

S5MP_USER=admin S5MP_PASS=smoke "$SOCKS5CTL" -P "$management_port" SET allow-loopback on
S5MP_USER=admin S5MP_PASS=smoke "$SOCKS5CTL" -P "$management_port" SETTINGS >"$out/settings.txt"
LOADGEN_USER=smoke LOADGEN_PASS=smoke build/tools/loadgen run -mode hold -test smoke \
    -proxy "127.0.0.1:$socks_port" -dest "127.0.0.1:$echo_port" -out "$out" \
    -proxy-pid "$proxy_pid" -target 500 -step 500 -open-rate 100 -step-hold 30s \
    -payload 64 -interval 1s -handshake-p99 1s -echo-p99 100ms &
gen_pid=$!
build/tools/loadgen env -out "$out/env.json" -proxy-pid "$proxy_pid" -mock-pid "$mock_pid" \
    -gen-pid "$gen_pid" -settings "$out/settings.txt" -profile "$profile" -topology local
run_status=0
wait "$gen_pid" || run_status=$?
gen_pid=
exit "$run_status"
