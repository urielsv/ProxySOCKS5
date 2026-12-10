#!/bin/sh
# Checks a running lab (0006 criterion 47). Exits non-zero on the first mismatch.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

fail() {
    printf 'selftest: %s\n' "$1" >&2
    exit 1
}

probe() {
    dest=$1
    expect=$2
    shift 2
    docker compose exec -T proxy loadgen probe -proxy 127.0.0.1:1080 -dest "$dest" \
        -expect "$expect" "$@" || fail "probe $dest expected $expect"
}

metrics() {
    docker compose exec -T proxy socks5ctl METRICS
}

field() {
    printf '%s\n' "$1" | awk -v key="$2" '$1 == key { print $2; exit }'
}

# The hold workload also opens SOCKS sessions. Stop it for the probes and
# start it again on the way out. The healthcheck still connects.
docker compose stop loadgen >/dev/null
trap 'docker compose start loadgen >/dev/null 2>&1 || true' EXIT

probe 10.56.0.10:9000 0x00
probe echo.lab.test:9000 0x00

before=$(metrics)
probe multi.lab.test:9000 0x00
after=$(metrics)

pos=$(docker compose exec -T proxy getent ahosts multi.lab.test | awk '
    $2 == "STREAM" { n++; if ($1 == "10.56.0.10") { print n; exit } }
')
[ -n "$pos" ] || fail "getent ahosts did not list 10.56.0.10 for multi.lab.test"

attempts_before=$(field "$before" connect_attempts)
attempts_after=$(field "$after" connect_attempts)
reply_before=$(field "$before" reply_00)
reply_after=$(field "$after" reply_00)
[ -n "$attempts_before" ] && [ -n "$attempts_after" ] || fail "connect_attempts missing"
[ -n "$reply_before" ] && [ -n "$reply_after" ] || fail "reply_00 missing"

# Each healthcheck is one successful attempt. The name probe adds one reply
# and one attempt per address up to and including the open one.
health=$(((reply_after - reply_before) - 1))
delta=$(((attempts_after - attempts_before) - health))
[ "$delta" -eq "$pos" ] || fail "connect_attempts grew by $delta, getent position is $pos"

probe loopback.lab.test:9000 0x02
probe missing.lab.test:9000 0x04
probe fail.lab.test:9000 0x04
probe slow.lab.test:9000 0x04 -timeout 12s

echo "selftest: ok"
