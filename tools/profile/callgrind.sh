#!/bin/sh
set -eu
PROF_TOOL=callgrind
. "$(dirname "$0")/common.sh"
[ "$#" -eq 0 ] || prof_fail "Usage: callgrind.sh"
prof_attach=
prof_need valgrind "install Valgrind"
prof_need callgrind_annotate "install the Valgrind report tools"
prof_init
prof_start_proxy valgrind --tool=callgrind --error-exitcode=99 --callgrind-out-file="$prof_out/callgrind.out"
prof_workload
prof_stop_proxy
callgrind_annotate "$prof_out/callgrind.out" >"$prof_out/callgrind.txt"
