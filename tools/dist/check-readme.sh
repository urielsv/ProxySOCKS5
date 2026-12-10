#!/bin/sh
# BR-004, BR-010, NFR-020, spec 0007 criteria 27–30.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
exec python3 - "$root" "$@" <<'PYTHON'
import argparse
from pathlib import Path
import re
import subprocess
from urllib.parse import unquote, urlsplit


def fail(message):
    raise SystemExit(f"README.md: {message}")


parser = argparse.ArgumentParser(description="Verify README sections, paths and CLI help.")
parser.add_argument("root", type=Path, help=argparse.SUPPRESS)
parser.add_argument("--bin", type=Path, help="Directory containing socks5d and socks5ctl")
args = parser.parse_args()
bin_dir = args.bin if args.bin is not None else args.root / "bin"
readme = (args.root / "README.md").read_bytes()
text = readme.decode("utf-8")

# Commands and literal examples can contain Markdown syntax.
fence = r"(?ms)^ {0,3}(`{3,}|~{3,})[^\n]*\n.*?^ {0,3}\1[ \t]*(?:\n|$)"
prose = re.sub(fence, "", text)
headings = list(re.finditer(r"(?m)^##[ \t]+([^\n]+?)\s*$", prose))
required = {"Materials", "Building", "Build artifacts", "Running", "Delivery"}
missing = sorted(required - {h[1] for h in headings})
if missing:
    fail("missing sections: " + ", ".join(missing))
if "*(pending)*" in text:
    fail("remove the *(pending)* marker")

for i, heading in enumerate(headings):
    if heading[1] == "Materials":
        end = headings[i + 1].start() if i + 1 < len(headings) else len(prose)
        materials = prose[heading.end():end]
        break

for path in re.findall(r"`([^`\n]+)`", materials):
    if not (args.root / path).exists():
        fail(f"missing Materials path: {path}")

# Inline and reference link destinations, including relative image paths.
links = re.findall(r"\]\(\s*(<[^>\n]+>|(?:[^()\s]|\([^()\n]*\))+)", prose)
links += re.findall(r"(?m)^ {0,3}\[[^\]\n]+\]:\s*(<[^>\n]+>|[^\s]+)", prose)
for target in links:
    link = urlsplit(target.strip("<>"))
    if link.scheme or link.netloc or not link.path:
        continue
    path = unquote(link.path)
    if not (args.root / path).exists():
        fail(f"missing link target: {path}")

running = re.search(rb"(?ms)^## Running[ \t]*\n(.*?)(?=^##[ \t]+|\Z)", readme)
if running is None:
    fail("missing Running section")
for program in ("socks5d", "socks5ctl"):
    marker = b"<!-- usage: " + program.encode() + b" -->"
    pattern = (
        rb"(?ms)^" + re.escape(marker)
        + rb"\n[ \t]*\n?```[^\n]*\n(.*?)^```[ \t]*\n[ \t]*\n?<!-- /usage -->$"
    )
    block = re.search(pattern, running[1])
    if block is None or readme.count(marker) != 1:
        fail(f"expected one fenced usage block for {program} in Running")
    try:
        help_text = subprocess.run(
            [bin_dir.resolve() / program, "-h"], stdout=subprocess.PIPE, check=False
        )
    except OSError as error:
        fail(f"cannot execute {program} -h: {error}")
    if help_text.returncode:
        fail(f"{program} -h exited {help_text.returncode}")
    if help_text.stdout != block[1]:
        fail(f"{program} usage block differs from {program} -h")
PYTHON
