#!/bin/sh
# Time-boxed report sequence (0006/T13): the six tests with 3 repetitions in about an hour.
# Shorter holds and smaller grids than params/*.env; every value lands in each run's params.json.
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
step B-bulk-down GRID=1,10,100,1000 GRID_EXTRA="2000 4000" HEADLINE= WARMUP=2s SUSTAIN=5s \
    MAX_SESSIONS=4000 REST=15s LEVEL_REST=15s
step B-bulk-up GRID=1,10,100,1000 GRID_EXTRA="2000 4000" HEADLINE= WARMUP=2s SUSTAIN=5s \
    MAX_SESSIONS=4000 REST=15s LEVEL_REST=15s
step B-rr GRID=100,1000 SIZES=64,16384 FRACTIONS="0.5 0.8 1.0" HEADLINE= WARMUP=2s SUSTAIN=5s
