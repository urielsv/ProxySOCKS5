#!/bin/sh
# build.sh rejects an empty member list, then two renders match (0007 criteria 3, 16).

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

meta=docs/report/metadata.yaml
bak=$(mktemp)
cp "$meta" "$bak"
trap 'cp "$bak" "$meta"; rm -f "$bak"' EXIT

cat >"$meta" <<'EOF'
title: "ProxySOCKS5"
subtitle: "SOCKSv5 proxy, management protocol and client"
course: "Protocolos de Comunicación, ITBA"
term: "2026/2"
group: 0
delivery: "First delivery"
date: "2026-12-10"
members:
lang: en
papersize: a4
EOF
if sh tools/report/build.sh; then
    echo "build_test: empty members was accepted" >&2
    exit 1
fi

cat >"$meta" <<'EOF'
title: "ProxySOCKS5"
subtitle: "SOCKSv5 proxy, management protocol and client"
course: "Protocolos de Comunicación, ITBA"
term: "2026/2"
group: 0
delivery: "First delivery"
date: "2026-12-10"
members:
  - name: "Ada"
    id: ""
lang: en
papersize: a4
EOF
if sh tools/report/build.sh; then
    echo "build_test: a member without an id was accepted" >&2
    exit 1
fi

cp "$bak" "$meta"
first=$(mktemp)
sh tools/report/build.sh
cp docs/report/report.pdf "$first"
sh tools/report/build.sh
cmp "$first" docs/report/report.pdf
rm -f "$first"
sh tools/report/check.sh
echo "build_test: ok"
