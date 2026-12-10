#!/bin/sh
# ADR-0014, spec 0007 criteria 21 and 25.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$root"
if [ "${1:-}" = --sources ]; then
    for src in docs/diagrams/*.html; do
        python3 .agents/skills/diagram-design/scripts/self_check.py "$src"
        python3 .agents/skills/diagram-design/scripts/verify_geometry.py "$src"
    done
fi
for src in docs/diagrams/*.html; do
    slug=${src##*/}
    slug=${slug%.html}
    for ext in svg png; do
        test -f "docs/diagrams/export/$slug.$ext" || {
            echo "Missing $ext export for $slug" >&2
            exit 1
        }
    done
done
for export in docs/diagrams/export/*.svg docs/diagrams/export/*.png; do
    slug=${export##*/}
    slug=${slug%.*}
    test -f "docs/diagrams/$slug.html" || { echo "Export has no source: $slug" >&2; exit 1; }
done
exec sh tools/lib/stamp.sh check docs/diagrams/export/exports.stamp \
    --expect 'docs/diagrams/*.html' --expect 'docs/diagrams/export/*.svg' \
    --expect 'docs/diagrams/export/*.png'
