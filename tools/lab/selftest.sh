#!/bin/sh
# FR-005, FR-006, FR-007, FR-013, NFR-008.
set -eu
cd "$(dirname "$0")/../.."

attempts() {
    docker compose exec -T proxy socks5ctl METRICS |
        awk '$1 == "connect_attempts" {print $2; found=1} END {if (!found) exit 1}'
}

# Pause unrelated dials so the metric delta belongs to the multi-address probe.
docker compose pause loadgen >/dev/null
trap 'docker compose unpause loadgen >/dev/null' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# Use another container while loadgen is paused. Its environment has the probe credentials.
probe() {
    docker compose exec -T mocks loadgen probe -proxy 10.56.0.2:1080 "$@"
}

probe -dest 10.56.0.10:9000 -atyp 1 -expect 0x00
probe -dest echo.lab.test.:9000 -atyp 3 -expect 0x00
order=$(docker compose exec -T proxy getent ahosts multi.lab.test.)
position=$(printf '%s\n' "$order" | awk '
    $2 == "STREAM" && !seen[$1]++ {
        count++
        if ($1 == "10.56.0.10") {print count; exit}
    }
')
if [ "$position" != 3 ]; then
    echo "Expected the dead and refused addresses before the echo address: $order" >&2
    exit 1
fi
before=$(attempts)
probe -dest multi.lab.test.:9000 -atyp 3 -expect 0x00
after=$(attempts)
if [ "$((after - before))" -ne "$position" ]; then
    echo "Expected $position connect attempts, observed $((after - before))" >&2
    exit 1
fi

probe -dest loopback.lab.test.:9000 -atyp 3 -expect 0x02
probe -dest unknown.lab.test.:9000 -atyp 3 -expect 0x04
probe -dest servfail.lab.test.:9000 -atyp 3 -expect 0x04
timeout=$(docker compose exec -T proxy socks5ctl GET resolve-timeout)
started=$(date +%s)
probe -dest delayed.lab.test.:9000 -atyp 3 -expect 0x04
elapsed=$(($(date +%s) - started))
if [ "$elapsed" -lt "$timeout" ]; then
    echo "Delayed DNS reply failed after ${elapsed}s, before the ${timeout}s resolve timeout" >&2
    exit 1
fi
echo "Lab self-test passed"
