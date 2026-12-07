#!/bin/sh
# Runs every unit-test binary and keeps going after a failure (criterion 14).
# A crash, a check timeout or a sanitizer abort is a non-zero status, so it
# counts as failed and the next binary still runs (criterion 16).

n=0
f=0
names=''

if [ -n "${WRAPPER:-}" ]; then
    export CK_FORK=no
    export CK_TIMEOUT_MULTIPLIER=10
fi

for bin in "$@"; do
    n=$((n + 1))
    if [ -n "${WRAPPER:-}" ]; then
        # WRAPPER is a command line (valgrind --error-exitcode=99 ...).
        # shellcheck disable=SC2086
        if $WRAPPER "$bin"; then
            continue
        fi
    elif "$bin"; then
        continue
    fi
    f=$((f + 1))
    names="$names $bin"
done

echo "unit: $n binaries, $f failed:$names"
if [ "$n" -eq 0 ] || [ "$f" -gt 0 ]; then
    exit 1
fi
exit 0
