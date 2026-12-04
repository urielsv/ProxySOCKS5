#!/bin/sh
# Points this clone's git at .githooks/ (ADR-0015). Idempotent; run by agent
# session-start hooks and by `make`, so nobody has to remember it.
# Leaves a different, deliberately configured hooks path alone.

top=$(git rev-parse --show-toplevel 2>/dev/null) || exit 0
[ -d "$top/.githooks" ] || exit 0

current=$(git -C "$top" config --local --get core.hooksPath)
case "$current" in
    .githooks) exit 0 ;;
    "") git -C "$top" config --local core.hooksPath .githooks &&
        echo "git hooks enabled: core.hooksPath=.githooks" ;;
    *) echo "git hooks: core.hooksPath is '$current', not .githooks; leaving it." >&2 ;;
esac
exit 0
