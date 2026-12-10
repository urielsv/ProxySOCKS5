#!/bin/sh
# BR-004, BR-010, 0007 criteria 27–30.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
fixture=$(mktemp -d)
trap 'rm -rf "$fixture"' EXIT
cd "$fixture"
mkdir -p tools/dist programs
cp "$here/check-readme.sh" tools/dist/
touch "example file.md" example.md
for name in socks5d socks5ctl; do
    printf '#!/bin/sh\n[ "$1" = -h ] || exit 2\nprintf "Usage: %s\\n"\n' "$name" >"programs/$name"
    chmod +x "programs/$name"
done
cat >README.md <<'MARKDOWN'
# Fixture

## Materials

| Material | Location |
| --- | --- |
| Example | `example.md` |

## Building

[Example](example%20file.md#heading) and [RFC](https://example.org/path).

## Build artifacts

## Running

<!-- usage: socks5d -->
```text
Usage: socks5d
```
<!-- /usage -->

<!-- usage: socks5ctl -->
```text
Usage: socks5ctl
```
<!-- /usage -->

## Delivery
MARKDOWN
cp README.md original.md
check() { sh tools/dist/check-readme.sh --bin programs; }
reject() {
    if check >output 2>&1; then
        echo "Expected rejection naming $1" >&2
        exit 1
    fi
    grep -F -- "$1" output
    cp original.md README.md
}
check
sed '/^## Building$/d' original.md >README.md
reject Building
printf '\n*(pending)*\n' >>README.md
reject '(pending)'
printf '\n[Broken](missing.md)\n' >>README.md
reject missing.md
sed 's/`example.md`/`missing-path.md`/' original.md >README.md
reject missing-path.md
sed 's/Usage: socks5d$/Usage: socks5D/' original.md >README.md
reject socks5d
printf 'exit 1\n' >>programs/socks5ctl
reject 'socks5ctl -h exited 1'
