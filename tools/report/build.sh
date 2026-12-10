#!/bin/sh
# Renders docs/report/report.pdf and writes report.stamp (0007 criteria 1-3, 12-18).

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
# shellcheck disable=SC1091
. tools/report/toolchain.env

die() {
    printf 'report: %s\n' "$1" >&2
    exit 1
}

toolchain_bin() {
    printf '%s/proxysocks5/report-toolchain/pandoc-%s-typst-%s/bin' \
        "${XDG_DATA_HOME:-$HOME/.local/share}" "$PANDOC_VERSION" "$TYPST_VERSION"
}

lint_sections() {
    expected="01-contents.md|# 1. Índice
02-protocols.md|# 2. Descripción detallada de los protocolos y aplicaciones
03-problems.md|# 3. Problemas encontrados durante el diseño y la implementación
04-limitations.md|# 4. Limitaciones de la aplicación
05-extensions.md|# 5. Posibles extensiones
06-conclusions.md|# 6. Conclusiones
07-test-examples.md|# 7. Ejemplos de prueba
08-installation.md|# 8. Guía de instalación detallada
09-configuration.md|# 9. Instrucciones de configuración
10-configuration-examples.md|# 10. Ejemplos de configuración y monitoreo
11-design.md|# 11. Documento de diseño del proyecto"
    printf '%s\n' "$expected" | while IFS= read -r pair; do
        file=${pair%%|*}
        heading=${pair#*|}
        path=docs/report/$file
        if [ ! -f "$path" ]; then
            echo "report: missing $path" >&2
            exit 1
        fi
        first=$(awk 'NR==1 { print; exit }' "$path")
        if [ "$first" != "$heading" ]; then
            echo "report: $path opens with '$first'" >&2
            exit 1
        fi
    done
    count=0
    for path in docs/report/[0-9][0-9]-*.md; do
        [ -f "$path" ] || die "missing section files"
        count=$((count + 1))
    done
    [ "$count" -eq 11 ] || die "expected 11 section files, found $count"
}

lint_metadata() {
    meta=docs/report/metadata.yaml
    [ -f "$meta" ] || die "missing $meta"
    awk '
        BEGIN { members = 0; ids = 0; empty = 0; in_m = 0 }
        /^members:[[:space:]]*$/ { in_m = 1; next }
        in_m && /^[^[:space:]#]/ { in_m = 0 }
        in_m && /^[[:space:]]*-[[:space:]]*name:/ { members++; next }
        in_m && /^[[:space:]]*id:/ {
            line = $0
            sub(/^[^:]*:[[:space:]]*/, "", line)
            gsub(/^["'\'']|["'\'']$/, "", line)
            if (line == "") empty++
            else ids++
        }
        END {
            if (members < 1 || empty > 0 || ids != members) exit 1
        }
    ' "$meta" || die "metadata.yaml needs every member name and student id"
}

source_date() {
    day=$(awk -F '"' '/^date:/ { print $2; exit }' docs/report/metadata.yaml)
    case $day in
    [0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]) ;;
    *) die "metadata date must be YYYY-MM-DD" ;;
    esac
    awk -v date="$day" '
        function leap(y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0 }
        BEGIN {
            split(date, p, "-")
            y = p[1] + 0
            m = p[2] + 0
            d = p[3] + 0
            split("0 31 59 90 120 151 181 212 243 273 304 334", md, " ")
            days = (y - 1970) * 365 + int((y - 1969) / 4) - int((y - 1901) / 100) + int((y - 1601) / 400)
            days += md[m] + d - 1
            if (m > 2 && leap(y)) days++
            print days * 86400
        }
    '
}

tool_version() {
    "$1" --version | awk 'NR==1 { print $2 }'
}

lint_sections
lint_metadata

bin=$(toolchain_bin)
runner=${REPORT_RUNNER:-}
if [ -z "$runner" ]; then
    if [ -x "$bin/pandoc" ] && [ -x "$bin/typst" ]; then
        runner=pinned
    elif command -v docker >/dev/null 2>&1; then
        runner=docker
    else
        die "no report runner. Run sh tools/report/install-toolchain.sh, or install Docker and leave REPORT_RUNNER unset"
    fi
fi

case $runner in
pinned)
    PATH=$bin:$PATH
    export PATH
    got_p=$(tool_version pandoc)
    got_t=$(tool_version typst)
    [ "$got_p" = "$PANDOC_VERSION" ] && [ "$got_t" = "$TYPST_VERSION" ] ||
        die "pinned toolchain is pandoc $got_p and typst $got_t"
    pandoc_ver=$PANDOC_VERSION
    typst_ver=$TYPST_VERSION
    ;;
docker)
    command -v docker >/dev/null 2>&1 || die "docker is required for the docker runner"
    pandoc_ver=$PANDOC_VERSION
    typst_ver=$TYPST_VERSION
    ;;
path)
    command -v pandoc >/dev/null 2>&1 || die "pandoc is not on PATH"
    command -v typst >/dev/null 2>&1 || die "typst is not on PATH"
    pandoc_ver=$(tool_version pandoc)
    typst_ver=$(tool_version typst)
    if [ "$pandoc_ver" != "$PANDOC_VERSION" ] || [ "$typst_ver" != "$TYPST_VERSION" ]; then
        echo "report: path runner is pandoc $pandoc_ver and typst $typst_ver; pinned pair is pandoc $PANDOC_VERSION and typst $TYPST_VERSION" >&2
    fi
    ;;
*)
    die "REPORT_RUNNER must be pinned, docker or path"
    ;;
esac

export SOURCE_DATE_EPOCH TZ
SOURCE_DATE_EPOCH=$(source_date)
TZ=UTC

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
deps=$tmp/deps

render() {
    # shellcheck disable=SC2086
    pandoc --from=markdown+raw_attribute --metadata-file=docs/report/metadata.yaml \
        --template=tools/report/template.typ --lua-filter=tools/report/include.lua \
        --resource-path=.:docs/report --pdf-engine=typst \
        --pdf-engine-opt=--ignore-system-fonts \
        -o "$1" docs/report/[0-9][0-9]-*.md
}

case $runner in
pinned | path)
    REPORT_DEPS=$deps render "$tmp/report.pdf"
    ;;
docker)
    # Pandoc stages Typst media under its working directory.
    # shellcheck disable=SC2086
    docker run --rm --network none --user "$(id -u):$(id -g)" \
        -e SOURCE_DATE_EPOCH -e TZ=UTC -e REPORT_DEPS=/out/deps -e HOME=/out -e TMPDIR=/out \
        -v "$ROOT:/data:ro" -v "$tmp:/out" -w /out \
        --entrypoint sh "$REPORT_IMAGE" -ec 'ln -s /data/* .; exec pandoc "$@"' sh \
        --from=markdown+raw_attribute --metadata-file=docs/report/metadata.yaml \
        --template=tools/report/template.typ --lua-filter=tools/report/include.lua \
        --resource-path=.:docs/report --pdf-engine=typst \
        --pdf-engine-opt=--ignore-system-fonts \
        -o /out/report.pdf docs/report/[0-9][0-9]-*.md
    deps=$tmp/deps
    ;;
esac

[ -f "$tmp/report.pdf" ] || die "pandoc produced no PDF"
bytes=$(wc -c <"$tmp/report.pdf")
bytes=${bytes##* }
if [ "$bytes" -gt 10485760 ]; then
    die "PDF is ${bytes} bytes, above the 10 MiB limit"
fi
if [ "$bytes" -gt 5242880 ]; then
    echo "report: PDF is ${bytes} bytes, above 5 MiB" >&2
fi

mv "$tmp/report.pdf" docs/report/report.pdf

{
    printf '%s\n' \
        docs/report/01-contents.md \
        docs/report/02-protocols.md \
        docs/report/03-problems.md \
        docs/report/04-limitations.md \
        docs/report/05-extensions.md \
        docs/report/06-conclusions.md \
        docs/report/07-test-examples.md \
        docs/report/08-installation.md \
        docs/report/09-configuration.md \
        docs/report/10-configuration-examples.md \
        docs/report/11-design.md \
        docs/report/metadata.yaml \
        tools/report/template.typ \
        tools/report/include.lua \
        tools/report/toolchain.env
    if [ -f "$deps" ]; then
        while IFS= read -r dep || [ -n "$dep" ]; do
            [ -n "$dep" ] || continue
            printf '%s\n' "$dep"
        done <"$deps"
    fi
} | LC_ALL=C sort -u >"$tmp/inputs"

set --
while IFS= read -r path; do
    set -- "$@" --in "$path"
done <"$tmp/inputs"
sh tools/lib/stamp.sh write docs/report/report.stamp \
    --meta "runner=$runner" --meta "pandoc=$pandoc_ver" --meta "typst=$typst_ver" \
    --out docs/report/report.pdf "$@"
