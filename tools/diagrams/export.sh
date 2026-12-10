#!/bin/sh
# ADR-0014, spec 0007 criteria 22–25.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$root"
skill=$root/.agents/skills/diagram-design/scripts
if ! python3 - <<'PYTHON'
from playwright.sync_api import sync_playwright

with sync_playwright() as playwright:
    playwright.chromium.launch().close()
PYTHON
then
    echo 'Diagram export needs Playwright and Chromium. Run python3 -m pip install playwright, then python3 -m playwright install chromium.' >&2
    exit 1
fi
work=$(mktemp -d "$root/docs/diagrams/.export.XXXXXXXX")
output=$root/docs/diagrams/export
cleanup() {
    if [ -d "$work/previous" ] && [ ! -e "$output" ]; then mv "$work/previous" "$output"; fi
    rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -p "$work/docs/diagrams/export"
for src in docs/diagrams/*.html; do
    python3 "$skill/self_check.py" "$src"
    python3 "$skill/verify_geometry.py" "$src"
    cp "$src" "$work/$src"
    slug=${src##*/}
    svg=$work/docs/diagrams/export/${slug%.html}.svg
    python3 "$skill/export_svg.py" "$work/$src" "$svg" --system-fonts
    python3 "$skill/export_png.py" "$work/$src" "${svg%.svg}.png" 2
done
(
    cd "$work"
    set --
    for src in docs/diagrams/*.html; do set -- "$@" --in "$src"; done
    for file in docs/diagrams/export/*; do set -- "$@" --out "$file"; done
    sh "$root/tools/lib/stamp.sh" write docs/diagrams/export/exports.stamp "$@"
)
if [ -d "$output" ]; then mv "$output" "$work/previous"; fi
mv "$work/docs/diagrams/export" "$output"
