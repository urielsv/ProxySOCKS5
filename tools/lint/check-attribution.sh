#!/bin/sh

status=0
for file do
    source=$(sed -n '1s|^/\* Derived from \(reference/course-material/[^[:space:]]*\)$|\1|p' "$file")
    if [ -z "$source" ] || [ ! -f "$source" ] ||
        ! sed -n '2p' "$file" | grep -Eq '^ \* by [^;]+; rewritten and extended by the ProxySOCKS5 team\. \*/$'; then
        printf '%s: missing or invalid course material attribution header\n' "$file" >&2
        status=1
    fi
done
exit "$status"
