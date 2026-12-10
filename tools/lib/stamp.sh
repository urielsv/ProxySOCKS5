#!/bin/sh
# Content-hash stamps (0007 criteria 18-20). Paths are relative to the
# working directory and must not contain whitespace.
#   sh tools/lib/stamp.sh write STAMP [--meta KEY=VALUE]... --out FILE... --in FILE...
#   sh tools/lib/stamp.sh check STAMP [--expect GLOB]...

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
# shellcheck disable=SC1091
. "$ROOT/tools/lib/sha256.sh"

usage() {
    echo "usage: stamp.sh write STAMP [--meta KEY=VALUE]... --out FILE... --in FILE..." >&2
    echo "       stamp.sh check STAMP [--expect GLOB]..." >&2
    exit 2
}

refuse_space() {
    case $1 in
    *[[:space:]]*)
        echo "stamp: path contains whitespace: $1" >&2
        exit 2
        ;;
    esac
}

cmd=${1:-}
[ $# -ge 1 ] || usage
shift

case $cmd in
write)
    [ $# -ge 1 ] || usage
    stamp=$1
    shift
    metas=$(mktemp)
    outs=$(mktemp)
    ins=$(mktemp)
    trap 'rm -f "$metas" "$outs" "$ins"' EXIT
    kind=
    while [ $# -gt 0 ]; do
        case $1 in
        --meta)
            [ $# -ge 2 ] || usage
            shift
            key=${1%%=*}
            val=${1#*=}
            if [ -z "$key" ] || [ "$key" = "$1" ] || [ -z "$val" ]; then
                echo "stamp: --meta needs KEY=VALUE" >&2
                exit 2
            fi
            refuse_space "$key"
            refuse_space "$val"
            printf '%s %s\n' "$key" "$val" >>"$metas"
            kind=
            ;;
        --out)
            kind=out
            ;;
        --in)
            kind=in
            ;;
        --*)
            usage
            ;;
        *)
            [ -n "$kind" ] || usage
            refuse_space "$1"
            [ -f "$1" ] || {
                echo "stamp: not a file: $1" >&2
                exit 2
            }
            hash=$(sha256_file "$1") || exit 2
            if [ "$kind" = out ]; then
                printf '%s %s\n' "$hash" "$1" >>"$outs"
            else
                printf '%s %s\n' "$hash" "$1" >>"$ins"
            fi
            ;;
        esac
        shift
    done
    {
        echo "# Hash stamp. Do not edit."
        LC_ALL=C sort -k1,1 "$metas" | awk '{ print "meta " $1 " " $2 }'
        LC_ALL=C sort -k2,2 "$outs" | awk '{ print "out " $1 " " $2 }'
        LC_ALL=C sort -k2,2 "$ins" | awk '{ print "in " $1 " " $2 }'
    } >"$stamp.tmp"
    mv "$stamp.tmp" "$stamp"
    ;;
check)
    [ $# -ge 1 ] || usage
    stamp=$1
    shift
    [ -f "$stamp" ] || {
        echo "stamp: not a file: $stamp" >&2
        exit 2
    }
    listed=$(mktemp)
    stale=$(mktemp)
    trap 'rm -f "$listed" "$stale"' EXIT
    while IFS= read -r line || [ -n "$line" ]; do
        case $line in
        '' | '#'*) continue ;;
        esac
        kind=$(printf '%s' "$line" | awk '{ print $1 }')
        case $kind in
        meta)
            key=$(printf '%s' "$line" | awk '{ print $2 }')
            val=$(printf '%s' "$line" | awk '{ print $3 }')
            [ -n "$key" ] && [ -n "$val" ] && [ "$(printf '%s' "$line" | awk '{ print NF }')" -eq 3 ] || {
                echo "stamp: malformed line: $line" >&2
                exit 2
            }
            ;;
        out | in)
            hash=$(printf '%s' "$line" | awk '{ print $2 }')
            path=$(printf '%s' "$line" | awk '{ print $3 }')
            [ "$(printf '%s' "$line" | awk '{ print NF }')" -eq 3 ] || {
                echo "stamp: malformed line: $line" >&2
                exit 2
            }
            printf '%s' "$hash" | grep -Eq '^[0-9a-f]{64}$' || {
                echo "stamp: malformed hash: $line" >&2
                exit 2
            }
            if grep -Fqx "$kind $path" "$listed"; then
                echo "stamp: duplicate $kind $path" >&2
                exit 2
            fi
            printf '%s %s\n' "$kind" "$path" >>"$listed"
            if [ ! -f "$path" ]; then
                printf 'stale: %s (missing)\n' "$path" >>"$stale"
                continue
            fi
            now=$(sha256_file "$path") || exit 2
            if [ "$now" != "$hash" ]; then
                printf 'stale: %s (changed)\n' "$path" >>"$stale"
            fi
            ;;
        *)
            echo "stamp: malformed line: $line" >&2
            exit 2
            ;;
        esac
    done <"$stamp"
    while [ $# -gt 0 ]; do
        [ "$1" = --expect ] || usage
        [ $# -ge 2 ] || usage
        shift
        pattern=$1
        shift
        # shellcheck disable=SC2086
        set +f
        for path in $pattern; do
            if [ "$path" = "$pattern" ] && [ ! -e "$path" ]; then
                continue
            fi
            if ! awk -v path="$path" '$2 == path { found = 1 } END { exit !found }' "$listed"; then
                printf 'stale: %s (unlisted)\n' "$path" >>"$stale"
            fi
        done
        set -f
    done
    if [ -s "$stale" ]; then
        LC_ALL=C sort -u "$stale"
        exit 1
    fi
    ;;
*)
    usage
    ;;
esac
