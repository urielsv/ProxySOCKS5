#!/bin/sh
set -eu
PROF_TOOL=perf
. "$(dirname "$0")/common.sh"
prof_parse_attach "$@"
prof_need perf "install the Linux perf package"
prof_need stackcollapse-perf.pl "install FlameGraph"
prof_need flamegraph.pl "install FlameGraph"
prof_init

if ! perf stat -e cycles -- true >"$prof_out/perf-check.log" 2>&1; then
    prof_fail "perf cannot open hardware counters; check perf_event_paranoid and container permissions ($prof_out/perf-check.log)."
fi
if [ -z "$prof_attach" ]; then
    prof_start_proxy
fi
perf record -F 999 -g --call-graph fp -o "$prof_out/perf.data" \
    -p "${prof_attach:-$prof_proxy}" 2>"$prof_out/recorder.log" &
prof_recorder=$!
prof_workload
recorder=$prof_recorder
prof_recorder=
prof_stop "$recorder" INT || {
    status=$?
    [ "$status" -eq 130 ] || exit "$status"
}
prof_stop_proxy
perf report -f --stdio -i "$prof_out/perf.data" >"$prof_out/report.txt"
perf script -f -i "$prof_out/perf.data" >"$prof_out/stacks.txt"
stackcollapse-perf.pl "$prof_out/stacks.txt" >"$prof_out/stacks.folded"
flamegraph.pl "$prof_out/stacks.folded" >"$prof_out/flame.svg"
