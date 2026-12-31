#!/usr/bin/env bash
# The Linux launcher as one AppImage (docs/launcher-linux.md): the release build's install tree with
# its Qt libraries and plugins, by linuxdeploy and its Qt plugin at pinned versions.
#
#   cmake -S launcher -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DXSEMU_LAUNCHER_RELEASED=ON ...
#   cmake --build build
#   scripts/build-linux-appimage.sh build out/XSEmuLauncher-linux-x86_64.AppImage
#
# QMAKE names the Qt the launcher was built with (default: qmake6, else qmake, on PATH). The tools are
# kept in XSEMU_APPIMAGE_TOOLS (default: ~/.cache/xsemu-appimage-tools) and checked by SHA-256.
set -euo pipefail

build=${1:?usage: build-linux-appimage.sh <build dir> <output AppImage>}
output=${2:?usage: build-linux-appimage.sh <build dir> <output AppImage>}
repo=$(cd "$(dirname "$0")/.." && pwd)
tools=${XSEMU_APPIMAGE_TOOLS:-$HOME/.cache/xsemu-appimage-tools}

fetch() {
    local url=$1 sha=$2 file
    file=$tools/$(basename "$url")
    if [ ! -f "$file" ] || ! echo "$sha  $file" | sha256sum -c --status; then
        curl -sSfL --retry 3 -o "$file.part" "$url"
        echo "$sha  $file.part" | sha256sum -c --status || { echo "Error: $url does not have the pinned SHA-256" >&2; exit 1; }
        mv "$file.part" "$file"
    fi
    chmod +x "$file"
}

mkdir -p "$tools"
fetch https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage \
    c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
fetch https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1/linuxdeploy-plugin-qt-x86_64.AppImage \
    15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
appdir=$work/AppDir
DESTDIR=$appdir cmake --install "$build" --prefix /usr
cp "$repo/assets/logo/xsemu-mark.svg" "$work/xsemu-launcher.svg"

export QMAKE=${QMAKE:-$(command -v qmake6 || command -v qmake)}
export APPIMAGE_EXTRACT_AND_RUN=1 # no FUSE needed on the build machine
export OUTPUT=$work/out.AppImage
export PATH=$tools:$PATH
linuxdeploy-x86_64.AppImage --appdir "$appdir" \
    --executable "$appdir/usr/bin/XSEmuLauncher" \
    --desktop-file "$repo/launcher/packaging/linux/xsemu-launcher.desktop" \
    --icon-file "$work/xsemu-launcher.svg" \
    --plugin qt --output appimage

mkdir -p "$(dirname "$output")"
mv "$OUTPUT" "$output"
chmod 755 "$output"
echo "$output $(stat -c %s "$output") bytes"
