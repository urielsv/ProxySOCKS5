#!/bin/sh
set -eu
PROF_TOOL=heaptrack
. "$(dirname "$0")/common.sh"
prof_parse_attach "$@"
prof_need heaptrack "install Heaptrack"
prof_need heaptrack_print "install the Heaptrack report tools"
prof_init
if [ -z "$prof_attach" ]; then
    # Heaptrack waits for its child and flushes the trace after the child exits.
    prof_proxy_wrapped=1
    prof_start_proxy heaptrack --record-only -o "$prof_out/heaptrack"
    prof_workload
    prof_stop_proxy
else
    heaptrack --record-only -o "$prof_out/heaptrack" -p "$prof_attach" >"$prof_out/recorder.log" 2>&1 &
    prof_recorder=$!
    prof_workload
    prof_stop "$prof_recorder" INT || {
        status=$?
        [ "$status" -eq 130 ] || exit "$status"
    }
    prof_recorder=
fi
set -- "$prof_out"/heaptrack*.gz "$prof_out"/heaptrack*.zst
for file in "$@"; do
    if [ -f "$file" ]; then
        heaptrack_print "$file" >"$prof_out/heaptrack.txt"
        exit 0
    fi
done
prof_fail "Heaptrack did not write a trace; see the logs in $prof_out."
