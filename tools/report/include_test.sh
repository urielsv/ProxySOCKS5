#!/bin/sh
# include.lua against the fixtures in testdata/ (0007 criteria 5-9, 11).

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
PANDOC=${PANDOC:-pandoc}
command -v "$PANDOC" >/dev/null 2>&1 || {
    echo "include_test: pandoc is required" >&2
    exit 1
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

run() {
    name=$1
    src=$2
    printf '%s\n' "$src" >"$tmp/in.md"
    if ! REPORT_DEPS=$tmp/deps "$PANDOC" --from=markdown+raw_attribute --lua-filter=tools/report/include.lua \
        -t native -o "$tmp/out.txt" "$tmp/in.md" >"$tmp/err" 2>&1; then
        echo "include_test: $name failed" >&2
        cat "$tmp/err" >&2
        return 1
    fi
}

expect_fail() {
    name=$1
    src=$2
    printf '%s\n' "$src" >"$tmp/in.md"
    if REPORT_DEPS=$tmp/deps "$PANDOC" --from=markdown+raw_attribute --lua-filter=tools/report/include.lua \
        -t native -o "$tmp/out.txt" "$tmp/in.md" >"$tmp/err" 2>&1; then
        echo "include_test: $name should have failed" >&2
        exit 1
    fi
    grep -F 'include.lua:' "$tmp/err" >/dev/null
}

run drop-title '# 2. Section

```{.include drop-title=true}
tools/report/testdata/child.md
```'
if grep -F 'Str "Child"' "$tmp/out.txt" >/dev/null; then
    echo "include_test: title was kept" >&2
    exit 1
fi
grep -F 'Str "Kept"' "$tmp/out.txt" >/dev/null
grep -F 'tools/report/testdata/sibling.md' "$tmp/out.txt" >/dev/null
grep -F 'https://example.com' "$tmp/out.txt" >/dev/null
grep -F 'tools/report/testdata/child.md' "$tmp/deps" >/dev/null

run section '# 2. Section

```{.include section="Wanted"}
tools/report/testdata/unique.md
```'
grep -F 'Str "only"' "$tmp/out.txt" >/dev/null
if grep -F 'Str "not"' "$tmp/out.txt" >/dev/null; then
    echo "include_test: section ran past its heading" >&2
    exit 1
fi

run verbatim '# 2. Section

```{.include as=text}
tools/report/testdata/verbatim.txt
```'
grep -F 'hello from verbatim' "$tmp/out.txt" >/dev/null

run image '# 2. Section

```{.include}
tools/report/testdata/picture.md
```'
grep -F 'tools/report/testdata/dot.png' "$tmp/deps" >/dev/null

expect_fail duplicate '# 2. Section

```{.include section="Wanted"}
tools/report/testdata/section.md
```'
expect_fail absolute '# 2. Section

```{.include}
/etc/passwd
```'
expect_fail parent '# 2. Section

```{.include}
../passwd
```'
expect_fail nested '# 2. Section

```{.include}
tools/report/testdata/nested.md
```'
expect_fail jpeg '# 2. Section

```{.include}
tools/report/testdata/photo.md
```'

echo "include_test: ok"
