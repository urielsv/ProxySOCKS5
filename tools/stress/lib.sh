# Helpers for run.sh (0006 design, "Stress runner"). POSIX sh; sourced, never run.
# Callers set ROOT, RUN_DIR and the params/<test>.env variables first.

STRESS_STARTED_PIDS=''
STRESS_OVERRIDES=''
STRESS_PROXY_PID=''
STRESS_PROXY_STATUS='not started'
STRESS_LOADGEN_STATUSES=''

stress_log() {
    printf 'stress: %s\n' "$*" >&2
}

stress_die() {
    stress_log "$*"
    RESULT="setup error: $*"
    exit 3
}

stress_override() {
    STRESS_OVERRIDES="${STRESS_OVERRIDES:+$STRESS_OVERRIDES,}$1"
}

stress_os() {
    uname -s
}

stress_ncpus() {
    getconf _NPROCESSORS_ONLN
}

# Highest CPU number named by a taskset list such as "2-3" or "4,6".
stress_cpu_max() {
    printf '%s\n' "$1" | tr ',-' '\n\n' | sort -n | tail -n 1
}

# Pinning plan and the development label (criteria 33 and 36).
stress_plan_pinning() {
    STRESS_PINNED=0
    STRESS_TOPOLOGY='loopback, one host, unpinned'
    if [ "$(stress_os)" = Darwin ]; then
        STRESS_TOPOLOGY='loopback, one host, unpinned (development, macOS)'
        stress_override development
        return
    fi
    need=0
    for set in "$PROXY_CPUS" "$GEN_CPUS" "$MOCK_CPUS"; do
        top=$(stress_cpu_max "$set")
        [ "$top" -ge "$need" ] && need=$((top + 1))
    done
    have=$(stress_ncpus)
    if [ "$have" -ge "$need" ] && command -v taskset >/dev/null 2>&1; then
        STRESS_PINNED=1
        STRESS_TOPOLOGY="loopback, one host, pinned proxy $PROXY_CPUS, generator $GEN_CPUS, mocks $MOCK_CPUS"
        return
    fi
    if [ "${ALLOW_UNPINNED:-0}" != 1 ]; then
        stress_die "the pinning plan needs $need CPUs and taskset; this host has $have. Set ALLOW_UNPINNED=1 to run unpinned."
    fi
    stress_override ALLOW_UNPINNED
}

# Replaces the calling (background) shell with the command, so $! is the command's PID.
stress_exec_pinned() {
    cpus=$1
    shift
    if [ "$STRESS_PINNED" = 1 ]; then
        exec taskset -c "$cpus" "$@"
    fi
    exec "$@"
}

# Runs a command pinned to a CPU list when pinning is on.
stress_pinned() {
    cpus=$1
    shift
    if [ "$STRESS_PINNED" = 1 ]; then
        taskset -c "$cpus" "$@"
    else
        "$@"
    fi
}

stress_preflight() {
    for tool in go python3 make git; do
        command -v "$tool" >/dev/null 2>&1 || stress_die "$tool is required"
    done
    # Earlier runs' result directories are expected; B reads A2's, B-rr reads B-bulk's.
    if [ -n "$(git -C "$ROOT" status --porcelain -- . ':!docs/report/stress')" ]; then
        if [ "${ALLOW_DIRTY:-0}" != 1 ]; then
            stress_die "the tree is dirty; commit first or set ALLOW_DIRTY=1"
        fi
        stress_override ALLOW_DIRTY
    fi
    stress_plan_pinning
    # Every process may hold 2 descriptors per session plus listeners and logs (research #6 §3).
    need=$((2 * MAX_SESSIONS + 64))
    soft=$(ulimit -Sn)
    if [ "$soft" != unlimited ] && [ "$soft" -lt "$need" ]; then
        ulimit -Sn "$need" 2>/dev/null ||
            stress_die "ulimit -n is $soft (hard $(ulimit -Hn)); $need is needed for $MAX_SESSIONS sessions"
    fi
}

stress_build() {
    make -C "$ROOT" release >/dev/null || stress_die "make release failed"
    (cd "$ROOT/tools" && go build -o "$ROOT/build/tools/" ./loadgen ./mocks) ||
        stress_die "go build failed"
    SOCKS5D="$ROOT/build/release/bin/socks5d"
    SOCKS5CTL="$ROOT/build/release/bin/socks5ctl"
    LOADGEN="$ROOT/build/tools/loadgen"
    MOCKS="$ROOT/build/tools/mocks"
}

# Exits 0 once HOST:PORT accepts a connection, 3 after 10 s.
stress_wait_port() {
    python3 - "$1" "$2" <<'EOF' || stress_die "nothing listens on $1:$2 after 10 s"
import socket, sys, time
deadline = time.monotonic() + 10
while True:
    try:
        socket.create_connection((sys.argv[1], int(sys.argv[2])), 1).close()
        break
    except OSError:
        if time.monotonic() > deadline:
            sys.exit(1)
        time.sleep(0.05)
EOF
}

stress_addrs() {
    out=''
    for port in $(printf '%s' "$2" | tr ',' ' '); do
        out="${out:+$out,}$1:$port"
    done
    printf '%s' "$out"
}

stress_start_mocks() {
    ECHO_ADDRS=$(stress_addrs 127.0.0.1 "$ECHO_PORTS")
    SINK_ADDRS=$(stress_addrs 127.0.0.1 "$SINK_PORTS")
    SOURCE_ADDRS=$(stress_addrs 127.0.0.1 "$SOURCE_PORTS")
    STATS_ADDR="127.0.0.1:$STATS_PORT"
    stress_exec_pinned "$MOCK_CPUS" "$MOCKS" -echo "$ECHO_ADDRS" -sink "$SINK_ADDRS" \
        -source "$SOURCE_ADDRS" -stats "$STATS_ADDR" 2>"$RUN_DIR/mocks.log" &
    STRESS_MOCK_PID=$!
    STRESS_STARTED_PIDS="$STRESS_STARTED_PIDS $STRESS_MOCK_PID"
    stress_wait_port 127.0.0.1 "$STATS_PORT"
    for port in $(printf '%s' "$ECHO_PORTS" | tr ',' ' '); do
        stress_wait_port 127.0.0.1 "$port"
    done
}

# The passwords live only in this shell's environment and the proxy's argv,
# which socks5d wipes (0003 criterion 62, 0004); never in RUN_DIR.
stress_credentials() {
    LOADGEN_USER=stress
    LOADGEN_PASS=$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')
    S5MP_USER=admin
    S5MP_PASS=$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')
    export LOADGEN_USER LOADGEN_PASS S5MP_USER S5MP_PASS
}

stress_start_proxy() {
    # The access log is not a result; stderr is proxy.log (criterion 28).
    stress_exec_pinned "$PROXY_CPUS" "$SOCKS5D" -l 127.0.0.1 -p "$SOCKS_PORT" -L 127.0.0.1 -P "$MGMT_PORT" \
        -u "$LOADGEN_USER:$LOADGEN_PASS" -a "$S5MP_USER:$S5MP_PASS" \
        >/dev/null 2>"$RUN_DIR/proxy.log" &
    STRESS_PROXY_PID=$!
    STRESS_PROXY_STATUS=running
    stress_wait_port 127.0.0.1 "$SOCKS_PORT"
    stress_wait_port 127.0.0.1 "$MGMT_PORT"
}

stress_ctl() {
    "$SOCKS5CTL" -L 127.0.0.1 -P "$MGMT_PORT" "$@"
}

# Sets only what the test varies, plus allow-loopback for the loopback mocks (criterion 32).
stress_configure_proxy() {
    stress_ctl SET log-level warn >/dev/null || stress_die "socks5ctl SET log-level failed"
    stress_ctl SET allow-loopback on >/dev/null || stress_die "socks5ctl SET allow-loopback failed"
    if [ -n "${MAX_CLIENTS:-}" ]; then
        stress_ctl SET max-clients "$MAX_CLIENTS" >/dev/null || stress_die "socks5ctl SET max-clients failed"
    fi
    stress_ctl SETTINGS >"$RUN_DIR/settings.txt" || stress_die "socks5ctl SETTINGS failed"
    stress_pinned "$GEN_CPUS" "$LOADGEN" env -out "$RUN_DIR/env.json" -proxy-pid "$STRESS_PROXY_PID" \
        -mock-pid "$STRESS_MOCK_PID" -settings "$RUN_DIR/settings.txt" -profile release \
        -topology "$STRESS_TOPOLOGY" -override "$STRESS_OVERRIDES" ||
        stress_die "loadgen env failed"
}

# TIME-WAIT sockets on this host, or nothing when the platform does not say.
stress_timewait() {
    if [ -r /proc/net/sockstat ]; then
        awk '/^TCP:/ { for (i = 2; i < NF; i++) if ($i == "tw") print $(i + 1) }' /proc/net/sockstat
    elif [ "$(stress_os)" = Darwin ]; then
        netstat -an -p tcp 2>/dev/null | grep -c TIME_WAIT
    fi
}

# At least 5 s, then until TIME-WAIT is within 1 % of the baseline or 120 s pass (criterion 34).
stress_rest() {
    sleep 5
    waited=5
    allowance=$((STRESS_TW_BASELINE / 100))
    [ "$allowance" -lt 1 ] && allowance=1
    while [ "$waited" -lt 120 ]; do
        now=$(stress_timewait)
        [ -z "$now" ] && return
        [ "$now" -le $((STRESS_TW_BASELINE + allowance)) ] && return
        sleep 1
        waited=$((waited + 1))
    done
    stress_log "TIME-WAIT still at $now after 120 s (baseline $STRESS_TW_BASELINE)"
}

# One loadgen pass. $1 labels it in README.md; the rest are loadgen run flags.
stress_loadgen() {
    pass_label=$1
    shift
    status=0
    # shellcheck disable=SC2086 # LOADGEN_FLAGS holds whole flags.
    stress_pinned "$GEN_CPUS" env GOMAXPROCS="$GOMAXPROCS" "$LOADGEN" run -out "$RUN_DIR" \
        -mock-stats "$STATS_ADDR" -rest "${REST:-5s}" -level-rest "${LEVEL_REST:-5s}" ${LOADGEN_FLAGS:-} "$@" || status=$?
    STRESS_LOADGEN_STATUSES="$STRESS_LOADGEN_STATUSES
- \`$pass_label\`: exit $status"
    # Each pass rewrites params.json; keep every pass's copy next to it.
    cp "$RUN_DIR/params.json" "$RUN_DIR/params-$pass_label.json" 2>/dev/null || true
    return "$status"
}

# Reference pass then proxied pass of one point set (criterion 32). The rest of the
# arguments are loadgen flags shared by both passes; STRESS_DIRECT_FLAGS and
# STRESS_PROXIED_FLAGS come last, and loadgen keeps the last value of a repeated flag.
stress_pair() {
    pair_label=$1
    shift
    # shellcheck disable=SC2086 # each holds whole flags.
    stress_loadgen "$pair_label-direct" -direct "$@" ${STRESS_DIRECT_FLAGS:-} || true
    stress_rest
    # shellcheck disable=SC2086
    stress_loadgen "$pair_label-proxied" -proxy "127.0.0.1:$SOCKS_PORT" -proxy-pid "$STRESS_PROXY_PID" \
        -reference "$RUN_DIR/summary.csv" "$@" ${STRESS_PROXIED_FLAGS:-} || true
    stress_rest
}

# The newest run directory of a test, other than this run.
stress_latest_run() {
    for dir in $(ls -d "$ROOT/docs/report/stress/"*"-$1-"* 2>/dev/null | sort -r); do
        if [ "$dir" != "$RUN_DIR" ] && [ -f "$dir/summary.csv" ]; then
            printf '%s\n' "$dir"
            return 0
        fi
    done
    return 1
}

stress_stop() {
    if [ "$STRESS_PROXY_STATUS" = running ]; then
        # A terminal Ctrl-C or a group signal may have reached the proxy first.
        how='before the runner stopped it'
        if kill -TERM "$STRESS_PROXY_PID" 2>/dev/null; then
            how='after SIGTERM'
            waited=0
            while kill -0 "$STRESS_PROXY_PID" 2>/dev/null && [ "$waited" -lt 10 ]; do
                sleep 1
                waited=$((waited + 1))
            done
            if kill -KILL "$STRESS_PROXY_PID" 2>/dev/null; then
                how='after SIGKILL: it ignored SIGTERM for 10 s'
            fi
        fi
        status=0
        wait "$STRESS_PROXY_PID" || status=$?
        STRESS_PROXY_STATUS="exit $status $how"
    fi
    for pid in $STRESS_STARTED_PIDS; do
        kill -TERM "$pid" 2>/dev/null
        wait "$pid" 2>/dev/null
    done
    STRESS_STARTED_PIDS=''
}

stress_readme() {
    operator=$(git -C "$ROOT" config user.name || printf 'unknown')
    {
        printf '# %s\n\n' "$RUN_ID"
        printf -- '- Test: `%s`\n' "$TEST"
        printf -- '- Purpose: %s\n' "${RUN_PURPOSE:-not given (set RUN_PURPOSE)}"
        printf -- '- Operator: %s\n' "$operator"
        printf -- '- Commit: `%s`\n' "$(git -C "$ROOT" rev-parse HEAD)"
        printf -- '- Topology: %s\n' "$STRESS_TOPOLOGY"
        printf -- '- Overrides: %s\n' "${STRESS_OVERRIDES:-none}"
        printf -- '- Proxy: %s\n' "$STRESS_PROXY_STATUS"
        printf -- '- Result: %s\n' "$1"
        if [ -n "${STRESS_NOTES:-}" ]; then
            printf -- '- %s\n' "$STRESS_NOTES"
        fi
        printf '\n## loadgen passes\n%s\n' "${STRESS_LOADGEN_STATUSES:-
none}"
        printf '\nExit codes: 0 pass, 1 a point failed, 2 a point was invalid or the pass was interrupted, 3 setup error.\n'
    } >"$RUN_DIR/README.md"
}
