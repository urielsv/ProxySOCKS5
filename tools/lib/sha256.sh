# Lowercase SHA-256 of one file. Sourced by the report and diagram stamps.
# sha256_file FILE prints the digest and returns 2 when no tool exists.

sha256_file() {
    _sha_file=$1
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum -- "$_sha_file" | awk '{ print $1 }'
        return 0
    fi
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 -- "$_sha_file" | awk '{ print $1 }'
        return 0
    fi
    echo "sha256: need sha256sum or shasum" >&2
    return 2
}
