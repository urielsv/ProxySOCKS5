#!/bin/sh
# Time-boxed report sequence (0006/T13): the six tests with 3 repetitions in about an hour.
# Shorter holds and smaller grids than params/*.env; every value lands in each run's params.json.
# B tests relax the schedule-lag validity limit to 50 ms: unpinned bulk load on one host lags 10-30 ms.
# HEADLINE=0 turns off the 300 s points: an empty value falls back to the params default.
# Sized for a host without tuning: 16 384 ephemeral ports and a 30 s TIME-WAIT (macOS defaults).
# Usage: tools/stress/timeboxed.sh [first-test]   (resume from A0|A1|A2|B-bulk-down|B-bulk-up|B-rr)

set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
RUN="$ROOT/tools/stress/run.sh"
START=${1:-A0}
started=0

step() {
    name=$1
    shift
    [ "$name" = "$START" ] && started=1
    [ "$started" = 1 ] || return 0
    printf 'timeboxed: %s start %s\n' "$name" "$(date '+%H:%M:%S')" >&2
    env REPS=3 RUN_PURPOSE="time-boxed report run (tools/stress/timeboxed.sh)" "$@" sh "$RUN" "$name"
    printf 'timeboxed: %s end %s exit %s\n' "$name" "$(date '+%H:%M:%S')" "$?" >&2
}

step A0 RATES=100,200,500,1000 PER_RATE=2s MAX_SESSIONS=2000 REST=30s
step A1 TARGET=1200 STEP=200 STEP_HOLD=3s
step A2 TARGET=2000 STEP=2000 STEP_HOLD=3s CONFIRM_HOLD=15s MAX_SESSIONS=12000 REST=32s
step B-bulk-down GRID=1,10,100,1000 GRID_EXTRA=3000 HEADLINE=0 WARMUP=1s SUSTAIN=4s \
    MAX_SESSIONS=3000 REST=8s LEVEL_REST=8s LOADGEN_FLAGS="-lag-p99 50ms"
step B-bulk-up GRID=1,10,100,1000 GRID_EXTRA=3000 HEADLINE=0 WARMUP=1s SUSTAIN=4s \
    MAX_SESSIONS=3000 REST=8s LEVEL_REST=8s LOADGEN_FLAGS="-lag-p99 50ms"
# B-rr offers a fixed 1000 MiB/s, the proxied B-bulk-down goodput at N = 10 to 3000: on one unpinned
# host those bulk points are invalid (generator CPU), so run.sh finds no capacity to derive it from.
step B-rr GRID=100,1000 SIZES=16384 FRACTIONS="0.5 0.8 1.0" HEADLINE=0 WARMUP=2s SUSTAIN=5s \
    RR_CAPACITY=1000 LOADGEN_FLAGS="-lag-p99 50ms"
