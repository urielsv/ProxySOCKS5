#!/bin/sh
# stamp.sh write/check (0007 criteria 18-20).

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
STAMP_SH=$ROOT/tools/lib/stamp.sh

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
printf 'one\n' >a.txt
printf 'two\n' >b.txt

sh "$STAMP_SH" write report.stamp --meta runner=pinned --meta pandoc=3.14 --out a.txt --in b.txt
sh "$STAMP_SH" check report.stamp --expect '*.txt'

printf 'changed\n' >a.txt
out=$(sh "$STAMP_SH" check report.stamp --expect '*.txt' && echo fresh || true)
printf '%s\n' "$out" | grep -F 'stale: a.txt (changed)' >/dev/null
printf '%s\n' "$out" | grep -F 'stale: b.txt' >/dev/null && exit 1

rm b.txt
out=$(sh "$STAMP_SH" check report.stamp || true)
printf '%s\n' "$out" | grep -F 'stale: b.txt (missing)' >/dev/null

printf 'three\n' >c.txt
printf 'one\n' >a.txt
printf 'two\n' >b.txt
sh "$STAMP_SH" write report.stamp --out a.txt --in b.txt
out=$(sh "$STAMP_SH" check report.stamp --expect '*.txt' || true)
printf '%s\n' "$out" | grep -F 'stale: c.txt (unlisted)' >/dev/null

if sh "$STAMP_SH" write report.stamp --out "a b.txt" 2>/dev/null; then
    echo "whitespace path was accepted" >&2
    exit 1
fi

printf 'not a stamp\n' >bad.stamp
if sh "$STAMP_SH" check bad.stamp 2>/dev/null; then
    echo "malformed stamp was accepted" >&2
    exit 1
fi

echo "stamp_test: ok"
