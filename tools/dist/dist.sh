#!/bin/sh
# ADR-0013, BR-003, BR-005, BR-007, BR-024.
set -eu

fail() { printf '%s\n' "$*" >&2; exit 1; }
script_dir=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
. "$script_dir/../lib/sha256.sh"

for tool in git make tar gzip; do
    command -v "$tool" >/dev/null || fail "Missing required tool: $tool"
done
command -v sha256sum >/dev/null || command -v shasum >/dev/null ||
    fail 'Install sha256sum or shasum.'
top=$(git rev-parse --show-toplevel)
cd "$top"
dirty=$(git status --porcelain=v1 --untracked-files=normal)
[ -z "$dirty" ] || fail "Delivery requires a clean working tree:
$dirty"
[ "$(git rev-parse --is-shallow-repository)" = false ] ||
    fail 'Delivery requires full history. Run git fetch --unshallow.'

commit=$(git rev-parse HEAD)
count=$(git rev-list --count HEAD)
name=ProxySOCKS5-$(git describe --tags --always --abbrev=7)
case "$name" in */*) fail 'The delivery tag must not contain a slash.' ;; esac
branch=$(git symbolic-ref --quiet --short HEAD || :)
tag=$(git describe --exact-match --tags HEAD 2>/dev/null || :)
origin=${DIST_ORIGIN_URL:-https://github.com/urielsv/ProxySOCKS5.git}
work=$(mktemp -d "${TMPDIR:-/tmp}/proxysocks-dist.XXXXXXXX")
stage=
cleanup() {
    rm -rf "$work"
    if [ -n "$stage" ]; then rm -rf "$stage"; fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

clone=$work/$name
git init -q --template= "$clone"
git -C "$clone" fetch -q --no-tags "$top" "$commit"
if [ -n "$branch" ]; then
    git -C "$clone" checkout -qb "$branch" "$commit"
else
    git -C "$clone" checkout -q --detach "$commit"
fi
if [ -n "$tag" ]; then
    git -C "$clone" fetch -q --no-tags "$top" "refs/tags/$tag:refs/tags/$tag"
fi
git -C "$clone" remote add origin "$origin"
rm -f "$clone/.git/FETCH_HEAD"
[ "$(git -C "$clone" rev-parse HEAD)" = "$commit" ] &&
    [ "$(git -C "$clone" rev-list --count HEAD)" = "$count" ] ||
    fail 'Delivery clone history differs from HEAD.'

export COPYFILE_DISABLE=1
mkdir "$work/out" "$work/extracted"
source_archive=$name.tar.gz
tar --exclude='._*' -czf "$work/out/$source_archive" -C "$work" "$name"
tar -xzf "$work/out/$source_archive" -C "$work/extracted"
extracted=$work/extracted/$name
for path in README.md Makefile docs/report/report.pdf; do
    [ -f "$extracted/$path" ] || fail "Missing delivery file: $path"
done
for path in src .git; do
    [ -d "$extracted/$path" ] || fail "Missing delivery directory: $path"
done

(
    cd "$extracted"
    unset PROFILE CC CPP CXX LD AR CFLAGS CPPFLAGS CXXFLAGS LDFLAGS         MAKEFLAGS MFLAGS MAKEOVERRIDES GNUMAKEFLAGS MAKEFILES WRAPPER
    sh tools/report/check.sh || fail 'Report freshness failed.'
    # The diagram and README checks are provided by spec 0007 T3 and T5.
    if [ -f tools/diagrams/export.sh ] || [ -f docs/diagrams/export/exports.stamp ]; then
        sh tools/lib/stamp.sh check docs/diagrams/export/exports.stamp \
            --expect 'docs/diagrams/*.html' --expect 'docs/diagrams/export/*.svg' \
            --expect 'docs/diagrams/export/*.png' || fail 'Diagram freshness failed.'
    fi
    jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
    make -j"$jobs" || fail 'Build failed.'
    make -j"$jobs" test || fail 'Tests failed.'
    if [ -f tools/dist/check-readme.sh ]; then
        sh tools/dist/check-readme.sh || fail 'README check failed.'
    fi
    changes=$(git status --porcelain=v1 --untracked-files=normal)
    [ -z "$changes" ] || fail "Build changed the extracted working tree:
$changes"
)

os=$(uname -s | tr '[:upper:]' '[:lower:]')
binary_name=$name-$os-$(uname -m)
binary_archive=$binary_name.tar.gz
mkdir "$work/$binary_name"
cp "$extracted/bin/socks5d" "$extracted/bin/socks5ctl" \
    "$extracted/README.md" "$extracted/LICENSE" "$work/$binary_name/"
tar -czf "$work/out/$binary_archive" -C "$work" "$binary_name"
for archive in "$source_archive" "$binary_archive"; do
    digest=$(sha256_file "$work/out/$archive")
    [ "${#digest}" -eq 64 ] || fail "Could not hash $archive"
    printf '%s  %s\n' "$digest" "$archive" >"$work/out/$archive.sha256"
done

# Stage on the destination filesystem so each final rename is atomic.
mkdir -p "$top/dist"
stage=$(mktemp -d "$top/dist/.publish.XXXXXXXX")
cp "$work/out/"* "$stage/"
for file in "$stage/"*; do
    mv -f "$file" "$top/dist/"
done
printf 'Source archive: %s (%s bytes)\nCommit: %s\nSHA-256: %s\n' \
    "$top/dist/$source_archive" "$(wc -c <"$work/out/$source_archive" | tr -d ' ')" \
    "$commit" "$(awk '{print $1}' "$work/out/$source_archive.sha256")"
