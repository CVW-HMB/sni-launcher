#!/bin/bash
# Build the GTK launcher and package it with the x64 Linux SNI and SNFM release.
# SNFM_EXE=path/to/manage_files replaces the release's file manager.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/out"
VERSION="$(cat "$HERE/VERSION")"
NAME="SNI-Launcher-v$VERSION-linux-x64"
RELEASE_TAG="v0.0.104-fxpak1"
RELEASE_ASSET="sni-$RELEASE_TAG-linux-amd64.tar.xz"
SHA256="b25c77ab0f94dc2f2bde0e3f76133159df302c0318b759c9140bc2fefceb9244"

if [[ $(uname -sm) != "Linux x86_64" ]]; then
    echo "This bundle requires an x86_64 Linux build host." >&2
    exit 1
fi

mkdir -p "$OUT"
WORK="$(mktemp -d "$OUT/work-linux.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
FOLDER="$WORK/$NAME"
mkdir "$FOLDER"

pkg-config --print-errors --exists gtk4
"${CC:-cc}" -O2 -Wall "$HERE/linux/main.c" -o "$FOLDER/sni-launcher" $(pkg-config --cflags --libs gtk4)

if ! echo "$SHA256  $OUT/$RELEASE_ASSET" | sha256sum --check --status 2>/dev/null; then
    curl -fL --retry 3 "https://github.com/CVW-HMB/sni/releases/download/$RELEASE_TAG/$RELEASE_ASSET" \
        -o "$WORK/$RELEASE_ASSET"
    echo "$SHA256  $WORK/$RELEASE_ASSET" | sha256sum -c -
    mv "$WORK/$RELEASE_ASSET" "$OUT/"
fi
tar -xJf "$OUT/$RELEASE_ASSET" --strip-components=1 -C "$FOLDER"
if [[ -n ${SNFM_EXE:-} ]]; then
    install -m 755 "$SNFM_EXE" "$FOLDER/manage_files"
fi
cp "$HERE/LICENSE" "$FOLDER/LICENSE-launcher.txt"
tar -cJf "$WORK/$NAME.tar.xz" -C "$WORK" "$NAME"
mv "$WORK/$NAME.tar.xz" "$OUT/"
echo "packaged $OUT/$NAME.tar.xz"
