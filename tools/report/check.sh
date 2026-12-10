#!/bin/sh
# Report freshness. Does not render and needs no toolchain (0007 criterion 19).

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
exec sh tools/lib/stamp.sh check docs/report/report.stamp \
    --expect 'docs/report/[0-9][0-9]-*.md' \
    --expect 'docs/report/examples/*.txt' \
    --expect docs/report/metadata.yaml \
    --expect 'tools/report/*.lua' \
    --expect tools/report/template.typ \
    --expect tools/report/toolchain.env
