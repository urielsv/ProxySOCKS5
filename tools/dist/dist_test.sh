#!/bin/sh
# BR-005, BR-024, spec 0007 criteria 31–39.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export GIT_AUTHOR_NAME=Test GIT_AUTHOR_EMAIL=test@example.invalid
export GIT_COMMITTER_NAME=$GIT_AUTHOR_NAME GIT_COMMITTER_EMAIL=$GIT_AUTHOR_EMAIL
fixture=$work/repo
mkdir -p "$fixture/src" "$fixture/tools/report" "$fixture/docs/report" \
    "$fixture/tools/diagrams" "$fixture/tools/dist" "$fixture/docs/diagrams/export"
cd "$fixture"
git init -q -b delivery
printf '/dist/\n/bin/\n' >.gitignore
touch README.md LICENSE src/placeholder docs/report/report.pdf
printf 'test -f docs/report/fresh\n' >tools/report/check.sh
touch docs/report/fresh docs/diagrams/export/exports.stamp
printf 'test -f docs/diagrams/export/exports.stamp && test ! -f stale-diagram\n' >tools/diagrams/check.sh
printf 'test -x bin/socks5d && test ! -f invalid-readme\n' >tools/dist/check-readme.sh
cat >Makefile <<'MAKE'
all:
	@if [ -n "$${DIST_TEST_STARTED-}" ]; then touch "$$DIST_TEST_STARTED"; sleep 2; fi
	@test -z "$${PROFILE-}"
	@mkdir -p bin
	@touch bin/socks5d bin/socks5ctl
	@chmod +x bin/socks5d bin/socks5ctl
	@test ! -f dirty-build || echo changed >>README.md
test:
	@test ! -f broken
MAKE
git add .
git commit -qm fixture
git commit --allow-empty -qm history
git branch private
dist() { sh "$root/tools/dist/dist.sh"; }
reject() {
    if dist >"$work/log" 2>&1; then
        echo "Expected refusal: $1" >&2
        exit 1
    fi
    cat "$work/log"
    grep -Eq "$1" "$work/log" || exit 1
    test ! -d dist
}
echo edited >README.md
reject README.md
git checkout -- README.md
touch stray
reject 'stray'
git add stray
reject 'stray'
git reset -q --hard HEAD
git clone -q --depth 1 "file://$fixture" "$work/shallow"
(cd "$work/shallow" && reject 'git fetch --unshallow')
for case in broken stale dirty-build stale-diagram invalid-readme; do
    case "$case" in
        stale) git rm -q docs/report/fresh; expected='Report freshness failed' ;;
        broken) touch broken; expected='Tests failed' ;;
        dirty-build) touch dirty-build; expected='Build changed' ;;
        stale-diagram) touch stale-diagram; expected='Diagram freshness failed' ;;
        invalid-readme) touch invalid-readme; expected='README check failed' ;;
    esac
    git add .
    git commit -qm "$case"
    reject "$expected"
    git reset -q --hard HEAD^
done
mkdir "$work/tmp"
DIST_TEST_STARTED=$work/build-started TMPDIR=$work/tmp python3 - "$root/tools/dist/dist.sh" <<'PYTHON'
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

with subprocess.Popen(["sh", sys.argv[1]], start_new_session=True) as dist:
    for _ in range(100):
        if Path(os.environ["DIST_TEST_STARTED"]).exists():
            os.killpg(dist.pid, signal.SIGINT)
            break
        time.sleep(0.05)
    else:
        dist.terminate()
        raise AssertionError("delivery build did not start")
    assert dist.wait(timeout=10) == 130
assert not any(Path(os.environ["TMPDIR"]).iterdir())
assert not Path("dist").exists()
PYTHON

git tag -a d1 -m 'fixture release'
mkdir bin
touch bin/ignored
export PROFILE=asan DIST_ORIGIN_URL=https://example.invalid/repo.git
dist
name=ProxySOCKS5-d1
(cd dist; for sum in *.sha256; do
    if command -v sha256sum >/dev/null; then sha256sum -c "$sum"; else shasum -a 256 -c "$sum"; fi
done)
mkdir "$work/extracted"
tar -xzf "dist/$name.tar.gz" -C "$work/extracted"
copy=$work/extracted/$name
test -d "$copy/.git"
test ! -e "$copy/.git/FETCH_HEAD"
test ! -d "$copy/bin"
test -z "$(find "$copy" -name '._*' -print)"
test "$(git -C "$copy" rev-list --count HEAD)" = "$(git rev-list --count HEAD)"
test "$(git -C "$copy" rev-parse HEAD)" = "$(git rev-parse HEAD)"
test "$(git -C "$copy" for-each-ref --format='%(refname)' refs/heads)" = refs/heads/delivery
test "$(git -C "$copy" tag)" = d1
test "$(git -C "$copy" remote -v | awk 'NR == 1 {print $2}')" = "$DIST_ORIGIN_URL"
tar -tzf dist/"$name"-*-*.tar.gz | awk -F/ 'NF == 2 && $2 != "" {print $2}' | sort >"$work/binaries"
printf '%s\n' LICENSE README.md socks5ctl socks5d | diff - "$work/binaries"
git checkout -q --detach HEAD
dist
tar -xzf "dist/$name.tar.gz" -C "$work/extracted"
if git -C "$copy" symbolic-ref -q HEAD; then exit 1; fi
