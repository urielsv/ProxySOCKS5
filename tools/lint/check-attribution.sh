#!/bin/sh

status=0
for file do
    # The formatter can wrap the attribution across several comment lines.
    header=$(awk '
        NR == 1 { if (!sub(/^\/\*[[:space:]]*/, "")) exit }
        NR > 1 { if (!sub(/^[[:space:]]*\*[[:space:]]+/, "")) exit }
        sub(/[[:space:]]*\*\/[[:space:]]*$/, "") { print text $0; exit }
        { sub(/[[:space:]]+$/, ""); text = text $0 " " }
    ' "$file")
    source=$(printf '%s\n' "$header" |
        sed -n 's|^Derived from \(reference/course-material/[^[:space:]]*\) by [^;][^;]*; rewritten and extended by the ProxySOCKS5 team\.$|\1|p')
    if [ -z "$source" ] || [ ! -f "$source" ]; then
        printf '%s: missing or invalid course material attribution header\n' "$file" >&2
        status=1
    fi
done
exit "$status"
