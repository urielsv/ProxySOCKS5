#!/bin/sh
# Test A and Test B runner (0006 criteria 28, 31-36; research #6 §2-§4).
# Usage: tools/stress/run.sh A0|A1|A2|B-bulk-down|B-bulk-up|B-rr
# Results go to docs/report/stress/<run-id>/; tools/stress/README.md explains each test.

set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tools/stress/lib.sh"

usage() {
    printf 'usage: %s A0|A1|A2|B-bulk-down|B-bulk-up|B-rr\n' "$0" >&2
    exit 3
}

[ $# -eq 1 ] || usage
TEST=$1
PARAMS="$ROOT/tools/stress/params/$TEST.env"
case "$TEST" in
A0 | A1 | A2 | B-bulk-down | B-bulk-up | B-rr) ;;
*) usage ;;
esac
[ -f "$PARAMS" ] || stress_die "missing $PARAMS"

# Defaults every test shares; params/<test>.env and the environment override them.
: "${PROXY_CPUS:=2-3}" "${GEN_CPUS:=4-7}" "${MOCK_CPUS:=8-9}" "${GOMAXPROCS:=4}"
: "${SOCKS_PORT:=21080}" "${MGMT_PORT:=28080}" "${STATS_PORT:=19099}"
: "${ECHO_PORTS:=19001,19002,19003,19004}" "${SINK_PORTS:=19011,19012}" "${SOURCE_PORTS:=19021,19022}"
: "${REPS:=3}" "${OPEN_RATE_DEFAULT:=200}"
. "$PARAMS"

if [ "$(uname -s)" = Linux ]; then
    : "${SRC_ADDRS:=127.0.0.1:0,127.0.0.2:0,127.0.0.3:0,127.0.0.4:0}"
else
    : "${SRC_ADDRS:=127.0.0.1:0}"
fi

RUN_ID="$(date -u +%Y%m%dT%H%M%SZ)-$TEST-$(git -C "$ROOT" rev-parse --short=7 HEAD)"
RUN_DIR="$ROOT/docs/report/stress/$RUN_ID"
RESULT='interrupted'

finish() {
    trap - EXIT INT TERM
    stress_stop
    if [ -d "$RUN_DIR" ]; then
        stress_readme "$RESULT"
        stress_log "results in $RUN_DIR"
    fi
}
trap finish EXIT
trap 'RESULT=interrupted; exit 2' INT TERM


# Half the sustainable open rate from the latest A0 run, as RFC 9411 ramps (research #6 §3).
open_rate() {
    if [ -n "${OPEN_RATE:-}" ]; then
        printf '%s' "$OPEN_RATE"
        return
    fi
    if a0=$(stress_latest_run A0) && [ -s "$a0/sustainable_open_rate" ]; then
        rate=$(($(cat "$a0/sustainable_open_rate") / 2))
        if [ "$rate" -gt 0 ]; then
            printf '%s' "$rate"
            return
        fi
    fi
    printf '%s' "$OPEN_RATE_DEFAULT"
}

hold_variant() {
    hv_variant=$1
    shift
    case "$hv_variant" in
    idle*) traffic='-payload 64 -interval 10s' ;;
    active*) traffic='-payload 1024 -interval 62.5ms' ;;
    esac
    # shellcheck disable=SC2086 # traffic holds two flags.
    stress_pair "$hv_variant" -mode hold -test "$TEST" -variant "$hv_variant" -dest "$ECHO_ADDRS" \
        -src "$SRC_ADDRS" -open-rate "$RATE" -reps "$REPS" $traffic "$@"
}

# Highest proxied, passing and valid hold level of a variant in a summary.csv.
last_passing() {
    python3 - "$1" "$2" <<'EOF'
import csv, sys
best = 0
with open(sys.argv[1], newline="") as f:
    for row in csv.DictReader(f):
        if (row["proxied"], row["workload"], row["variant"], row["pass"], row["valid"]) == (
            "true", "hold", sys.argv[2], "true", "true"):
            best = max(best, int(row["sessions_target"]))
print(best)
EOF
}

run_a0() {
    stress_loadgen churn-direct -direct -mode churn -test A0 -dest "$ECHO_ADDRS" -src "$SRC_ADDRS" \
        -rates "$RATES" -per-rate "$PER_RATE" -reps "$REPS" >/dev/null || true
    stress_rest
    stress_loadgen churn-proxied -proxy "$PROXY" -proxy-pid "$STRESS_PROXY_PID" \
        -reference "$RUN_DIR/summary.csv" -mode churn -test A0 -dest "$ECHO_ADDRS" \
        -src "$SRC_ADDRS" -rates "$RATES" -per-rate "$PER_RATE" -reps "$REPS" \
        >"$RUN_DIR/churn.out" || true
    rate=$(sed -n 's/^sustainable_open_rate=//p' "$RUN_DIR/churn.out")
    [ -n "$rate" ] || stress_die "loadgen churn printed no sustainable_open_rate"
    printf '%s\n' "$rate" >"$RUN_DIR/sustainable_open_rate"
    STRESS_NOTES="Sustainable open rate: $rate sessions/s; A1 and A2 ramp at half of it."
}

run_a1() {
    RATE=$(open_rate)
    for variant in idle active; do
        # The direct pass has no cap to meet; with -expect-cap it fails at 1200 and stops its repetitions.
        STRESS_PROXIED_FLAGS="-expect-cap $EXPECT_CAP"
        hold_variant "$variant" -target "$TARGET" -step "$STEP" -step-hold "$STEP_HOLD"
        STRESS_PROXIED_FLAGS=''
    done
}

run_a2() {
    RATE=$(open_rate)
    notes=''
    for variant in idle active; do
        # The direct pass never meets the proxy's limit, so it stops at the descriptor budget.
        STRESS_DIRECT_FLAGS="-target $MAX_SESSIONS"
        STRESS_PROXIED_FLAGS='-continue'
        hold_variant "$variant" -target "$TARGET" -step "$STEP" -step-hold "$STEP_HOLD"
        STRESS_DIRECT_FLAGS=''
        STRESS_PROXIED_FLAGS=''
        level=$(last_passing "$RUN_DIR/summary.csv" "$variant")
        if [ "$level" -gt 0 ]; then
            hold_variant "$variant-confirm" -target "$level" -step "$level" -step-hold "$CONFIRM_HOLD"
        fi
        notes="${notes:+$notes; }$variant maximum $level"
    done
    STRESS_NOTES="Last passing levels before confirmation: $notes."
}

# Sets BULK_GRID: the session grid, extended past 1000 up to the latest A2 maximum (criterion 31).
bulk_grid() {
    grid=$GRID
    if a2=$(stress_latest_run A2); then
        max=$(last_passing "$a2/summary.csv" idle-confirm)
        [ "$max" -gt 0 ] || max=$(last_passing "$a2/summary.csv" idle)
        for n in $GRID_EXTRA; do
            [ "$n" -le "$max" ] && grid="$grid,$n"
        done
        STRESS_NOTES="Grid extended to the A2 maximum of $max sessions from $(basename "$a2")."
    else
        STRESS_NOTES='No A2 run found; the grid stops at 1000 sessions.'
    fi
    BULK_GRID=$grid
}

# Splits a grid into groups by sustain: 300 s at the headline points, the default elsewhere.
grid_groups() {
    printf '%s' "$1" | tr ',' '\n' | awk -v headline="$HEADLINE" -v sustain="$SUSTAIN" '
        BEGIN { n = split(headline, h, ","); for (i = 1; i <= n; i++) long[h[i]] = 1 }
        {
            s = ($1 in long) ? "300s" : sustain
            if (s != last && group != "") { print last " " group; group = "" }
            group = group == "" ? $1 : group "," $1
            last = s
        }
        END { if (group != "") print last " " group }'
}

# Headroom for the bulk probe session: Test B measures throughput, never the cap (NFR-009).
max_clients_for() {
    top=$(printf '%s' "$1" | tr ',' '\n' | sort -n | tail -n 1)
    cap=$((top + 64))
    [ "$cap" -gt 65535 ] && cap=65535
    [ "$cap" -gt 1000 ] && MAX_CLIENTS=$cap
}

run_bulk() {
    mode=$1
    case "$mode" in
    bulk-down) dest=$SOURCE_ADDRS extra='-verify' ;;
    bulk-up) dest=$SINK_ADDRS extra='' ;;
    esac
    RATE=$(open_rate)
    grid_groups "$BULK_GRID" >"$RUN_DIR/grid.txt"
    while read -r sustain sessions; do
        # shellcheck disable=SC2086 # extra is empty or one flag.
        stress_pair "$mode-$sessions" -mode "$mode" -test "$TEST" -variant "$mode" -dest "$dest" \
            -src "$SRC_ADDRS" -probe "${ECHO_ADDRS%%,*}" -sessions "$sessions" -open-rate "$RATE" \
            -warmup "$WARMUP" -sustain "$sustain" -reps "$REPS" $extra
    done <"$RUN_DIR/grid.txt"
}

# Median proxied B-bulk goodput in bytes/s at N sessions, or RR_CAPACITY (MiB/s) when set.
capacity_at() {
    if [ -n "${RR_CAPACITY:-}" ]; then
        printf '%s\n' "$RR_CAPACITY" | awk '{ printf "%.0f\n", $1 * 1048576 }'
        return
    fi
    python3 - "$BULK_SUMMARY" "$1" <<'EOF'
import csv, statistics, sys
rates = []
with open(sys.argv[1], newline="") as f:
    for row in csv.DictReader(f):
        if (row["proxied"], row["sessions_target"], row["valid"]) == ("true", sys.argv[2], "true") \
                and row["workload"] in ("bulk-down", "bulk-up") and row["goodput_bps"]:
            rates.append(float(row["goodput_bps"]))
print(f"{statistics.median(rates):.0f}" if rates else 0)
EOF
}

run_rr() {
    if [ -z "${RR_CAPACITY:-}" ]; then
        bulk=$(stress_latest_run B-bulk-down) || stress_die "B-rr needs a B-bulk-down run or RR_CAPACITY"
        BULK_SUMMARY="$bulk/summary.csv"
        STRESS_NOTES="Offered load derived from $(basename "$bulk")."
    else
        STRESS_NOTES="Offered load derived from RR_CAPACITY=$RR_CAPACITY MiB/s."
    fi
    grid=$GRID
    RATE=$(open_rate)
    for size in $(printf '%s' "$SIZES" | tr ',' ' '); do
        for frac in $FRACTIONS; do
            for n in $(printf '%s' "$grid" | tr ',' ' '); do
                capacity=$(capacity_at "$n")
                if [ "$capacity" = 0 ]; then
                    stress_log "no valid B-bulk capacity at N=$n; skipping it"
                    continue
                fi
                per=$(awk -v f="$frac" -v c="$capacity" -v n="$n" -v s="$size" \
                    'BEGIN { printf "%.6f", f * c / (n * s) }')
                sustain=$SUSTAIN
                case ",$HEADLINE," in *",$n,"*) sustain=300s ;; esac
                variant="rr-$size-$frac"
                stress_pair "$variant-$n" -mode rr -test "$TEST" -variant "$variant" -dest "$ECHO_ADDRS" \
                    -src "$SRC_ADDRS" -sessions "$n" -size "$size" -rate-per-session "$per" \
                    -open-rate "$RATE" -warmup "$WARMUP" -sustain "$sustain" -reps "$REPS"
            done
        done
    done
}

stress_preflight
mkdir -p "$RUN_DIR" || stress_die "cannot create $RUN_DIR"
stress_build
stress_credentials
case "$TEST" in
B-bulk-*)
    bulk_grid
    max_clients_for "$BULK_GRID"
    ;;
B-rr) max_clients_for "$GRID" ;;
esac
stress_start_mocks
stress_start_proxy
stress_configure_proxy
STRESS_TW_BASELINE=$(stress_timewait)
: "${STRESS_TW_BASELINE:=0}"

PROXY="127.0.0.1:$SOCKS_PORT"

case "$TEST" in
A0) run_a0 ;;
A1) run_a1 ;;
A2) run_a2 ;;
B-bulk-down) run_bulk bulk-down ;;
B-bulk-up) run_bulk bulk-up ;;
B-rr) run_rr ;;
esac
RESULT='finished; see summary.csv'
