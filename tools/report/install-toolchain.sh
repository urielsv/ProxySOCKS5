#!/bin/sh
# Installs the pinned pandoc and Typst for this user. No root (0007 criterion 14).

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
# shellcheck disable=SC1091
. "$ROOT/tools/lib/sha256.sh"
# shellcheck disable=SC1091
. "$ROOT/tools/report/toolchain.env"

case "$(uname -s):$(uname -m)" in
Linux:x86_64) key=linux_x86_64 ;;
Linux:aarch64 | Linux:arm64) key=linux_aarch64 ;;
Darwin:arm64) key=darwin_arm64 ;;
Darwin:x86_64) key=darwin_x86_64 ;;
*)
    echo "install-toolchain: unsupported platform $(uname -s) $(uname -m)" >&2
    exit 1
    ;;
esac

case $key in
linux_x86_64)
    pandoc_asset=$PANDOC_ASSET_linux_x86_64
    pandoc_sha=$PANDOC_SHA256_linux_x86_64
    typst_asset=$TYPST_ASSET_linux_x86_64
    typst_sha=$TYPST_SHA256_linux_x86_64
    ;;
linux_aarch64)
    pandoc_asset=$PANDOC_ASSET_linux_aarch64
    pandoc_sha=$PANDOC_SHA256_linux_aarch64
    typst_asset=$TYPST_ASSET_linux_aarch64
    typst_sha=$TYPST_SHA256_linux_aarch64
    ;;
darwin_arm64)
    pandoc_asset=$PANDOC_ASSET_darwin_arm64
    pandoc_sha=$PANDOC_SHA256_darwin_arm64
    typst_asset=$TYPST_ASSET_darwin_arm64
    typst_sha=$TYPST_SHA256_darwin_arm64
    ;;
darwin_x86_64)
    pandoc_asset=$PANDOC_ASSET_darwin_x86_64
    pandoc_sha=$PANDOC_SHA256_darwin_x86_64
    typst_asset=$TYPST_ASSET_darwin_x86_64
    typst_sha=$TYPST_SHA256_darwin_x86_64
    ;;
esac

dest=${XDG_DATA_HOME:-$HOME/.local/share}/proxysocks5/report-toolchain/pandoc-${PANDOC_VERSION}-typst-${TYPST_VERSION}
if [ -x "$dest/bin/pandoc" ] && [ -x "$dest/bin/typst" ]; then
    got_p=$("$dest/bin/pandoc" --version | awk 'NR==1 { print $2 }')
    got_t=$("$dest/bin/typst" --version | awk 'NR==1 { print $2 }')
    if [ "$got_p" = "$PANDOC_VERSION" ] && [ "$got_t" = "$TYPST_VERSION" ]; then
        exit 0
    fi
fi

command -v curl >/dev/null 2>&1 || {
    echo "install-toolchain: curl is required" >&2
    exit 1
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

fetch() {
    url=$1
    file=$2
    want=$3
    curl -fsSL "$url" -o "$work/$file"
    got=$(sha256_file "$work/$file") || exit 2
    if [ "$got" != "$want" ]; then
        echo "install-toolchain: checksum mismatch for $file" >&2
        exit 1
    fi
}

unpack_bin() {
    archive=$1
    name=$2
    dir=$work/unpack-$name
    mkdir -p "$dir"
    case $archive in
    *.zip) unzip -q "$work/$archive" -d "$dir" ;;
    *) tar -xf "$work/$archive" -C "$dir" ;;
    esac
    found=$(find "$dir" -type f -name "$name" | head -n 1)
    if [ -z "$found" ]; then
        echo "install-toolchain: $name not found in $archive" >&2
        exit 1
    fi
    mkdir -p "$dest/bin"
    cp "$found" "$dest/bin/$name"
    chmod 755 "$dest/bin/$name"
}

fetch "https://github.com/jgm/pandoc/releases/download/${PANDOC_VERSION}/${pandoc_asset}" \
    "$pandoc_asset" "$pandoc_sha"
fetch "https://github.com/typst/typst/releases/download/v${TYPST_VERSION}/${typst_asset}" \
    "$typst_asset" "$typst_sha"
unpack_bin "$pandoc_asset" pandoc
unpack_bin "$typst_asset" typst
