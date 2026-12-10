# ADR-0011, ADR-0016, NFR-022, spec 0006 criteria 49–50.
# Sourced by the profiling entry points.

prof_fail() {
    printf '%s\n' "$*" >&2
    printf 'Lab alternative: make lab PROFILE=profile; PROFILE=profile docker compose --profile profile run --rm profile sh tools/profile/%s.sh\n' "$PROF_TOOL" >&2
    exit 1
}

prof_need() {
    command -v "$1" >/dev/null 2>&1 || prof_fail "Missing $1 ($2)."
}

prof_stop() {
    [ -n "$1" ] || return 0
    kill "-$2" "$1" 2>/dev/null || :
    prof_wait "$1"
}

prof_wait() {
    stop_pid=$1
    stop_secs=0
    while kill -0 "$stop_pid" 2>/dev/null && [ "$stop_secs" -lt 30 ]; do
        sleep 1
        stop_secs=$((stop_secs + 1))
    done
    if kill -0 "$stop_pid" 2>/dev/null; then
        kill -KILL "$stop_pid" 2>/dev/null || :
    fi
    wait "$stop_pid"
}

prof_cleanup() {
    cleanup_status=$?
    trap - EXIT
    prof_stop "$prof_recorder" INT || :
    prof_stop_proxy || :
    prof_stop "$prof_mock" TERM || :
    exit "$cleanup_status"
}

prof_init() {
    [ "$(uname -s)" = Linux ] || prof_fail "$PROF_TOOL profiling requires Linux."
    prof_root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
    cd "$prof_root"
    build_profile=${LAB_BUILD_PROFILE:-${PROFILE:-profile}}
    if [ "$build_profile" != profile ] && [ "${ALLOW_PROFILE:-0}" != 1 ]; then
        prof_fail "A profile build is required; the selected build is $build_profile."
    fi
    if [ -n "${LAB_BUILD_PROFILE:-}" ]; then
        prof_bin=$prof_root/bin
        prof_mock_host=10.56.0.10
        prof_echo=10.56.0.10:9000
        prof_source=10.56.0.10:9002
    else
        prof_bin=$prof_root/build/$build_profile/bin
        prof_mock_host=127.0.0.1
        prof_echo=127.0.0.1:11900
        prof_source=127.0.0.1:11902
        PATH="$prof_root/build/tools:$PATH"
        export PATH
    fi
    [ -x "$prof_bin/socks5d" ] || prof_fail "Missing $prof_bin/socks5d; build with make profile."
    prof_need loadgen "build ./loadgen from tools/"
    prof_socks_port=${PROF_SOCKS_PORT:-11080}
    prof_mgmt_port=${PROF_MGMT_PORT:-18080}
    if [ -n "$prof_attach" ]; then
        case "$prof_attach" in ''|*[!0-9]*|0) prof_fail "Attach requires a positive PID." ;; esac
        [ -r "/proc/$prof_attach/status" ] || prof_fail "PID $prof_attach is not visible."
        prof_socks_port=${PROF_SOCKS_PORT:-1080}
        prof_mgmt_port=${PROF_MGMT_PORT:-8080}
    fi

    : "${LOADGEN_USER:=lab}" "${LOADGEN_PASS:=lab-socks}"
    : "${S5MP_USER:=admin}" "${S5MP_PASS:=lab-admin}"
    export LOADGEN_USER LOADGEN_PASS S5MP_USER S5MP_PASS
    prof_commit=${LAB_GIT_COMMIT:-$(git rev-parse --short HEAD 2>/dev/null || echo unknown)}
    mkdir -p "$prof_root/build/profile"
    prof_out=$(mktemp -d "$prof_root/build/profile/$(date -u +%Y%m%dT%H%M%SZ)-$PROF_TOOL-$prof_commit-XXXXXX")
    prof_proxy=
    prof_proxy_wrapped=0
    prof_mock=
    prof_recorder=
    trap prof_cleanup EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    echo "Profiling artifacts: $prof_out"
}

prof_start_proxy() {
    if [ "$prof_mock_host" = 127.0.0.1 ]; then
        prof_need mocks "build ./mocks from tools/"
        mocks -echo "$prof_echo" -source "$prof_source" >"$prof_out/mock.log" 2>&1 &
        prof_mock=$!
    fi
    "$@" "$prof_bin/socks5d" -l 127.0.0.1 -p "$prof_socks_port" -P "$prof_mgmt_port" \
        -u "$LOADGEN_USER:$LOADGEN_PASS" -a "$S5MP_USER:$S5MP_PASS" \
        >/dev/null 2>"$prof_out/proxy.log" &
    prof_proxy=$!
    prof_attempts=0
    until "$prof_bin/socks5ctl" -P "$prof_mgmt_port" GET no-auth >/dev/null 2>&1; do
        kill -0 "$prof_proxy" 2>/dev/null || prof_fail "Profile proxy exited; see $prof_out/proxy.log."
        prof_attempts=$((prof_attempts + 1))
        [ "$prof_attempts" -lt 60 ] || prof_fail "Profile proxy did not become ready."
        sleep 1
    done
    kill -0 "$prof_proxy" 2>/dev/null || prof_fail "Profile proxy exited; see $prof_out/proxy.log."
    if [ "$prof_mock_host" = 127.0.0.1 ]; then
        "$prof_bin/socks5ctl" -P "$prof_mgmt_port" SET allow-loopback on >/dev/null
    fi
}

prof_workload() {
    # These fixed workloads collect profiles. Reference measurements use tools/stress/run.sh.
    loadgen run -mode bulk-down -test smoke -proxy "127.0.0.1:$prof_socks_port" \
        -dest "$prof_source" -probe "$prof_echo" -sessions 50 -open-rate 100 \
        -warmup 0s -sustain 20s -handshake-p99 15s -echo-p99 10s -out "$prof_out/bulk-down"
    loadgen run -mode hold -test smoke -proxy "127.0.0.1:$prof_socks_port" \
        -dest "$prof_echo" -target 200 -step 200 -open-rate 100 \
        -interval 1s -step-hold 30s -handshake-p99 15s -echo-p99 10s -out "$prof_out/hold"
}

prof_stop_proxy() {
    if [ -n "$prof_proxy" ]; then
        pid_to_stop=$prof_proxy
        prof_proxy=
        if [ "$prof_proxy_wrapped" -eq 1 ]; then
            child=$(ps -o pid=,comm= --ppid "$pid_to_stop" | awk '$2 == "socks5d" {print $1; exit}')
            if [ -n "$child" ]; then
                kill -TERM "$child" 2>/dev/null || :
                prof_wait "$pid_to_stop"
                return
            fi
        fi
        prof_stop "$pid_to_stop" TERM
    fi
}

prof_parse_attach() {
    prof_attach=
    case "$#" in
        0) ;;
        2) [ "$1" = --attach ] || prof_fail "Usage: $PROF_TOOL.sh [--attach PID]"
           prof_attach=$2 ;;
        *) prof_fail "Usage: $PROF_TOOL.sh [--attach PID]" ;;
    esac
}
