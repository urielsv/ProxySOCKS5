#!/bin/sh
set -eu
PROF_TOOL=massif
. "$(dirname "$0")/common.sh"
[ "$#" -eq 0 ] || prof_fail "Usage: massif.sh"
prof_attach=
prof_need valgrind "install Valgrind"
prof_need ms_print "install the Valgrind report tools"
prof_init
prof_start_proxy valgrind --tool=massif --error-exitcode=99 --massif-out-file="$prof_out/massif.out"
prof_workload
prof_stop_proxy
ms_print "$prof_out/massif.out" >"$prof_out/massif.txt"
