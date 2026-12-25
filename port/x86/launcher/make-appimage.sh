#!/bin/bash
# make-appimage.sh OUT.AppImage: packs this repository's part of the program (nothing of the game) as one file for the Steam Frame. Any Linux with mksquashfs.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../.." && pwd); here=$repo/port/x86/launcher; out=$(realpath -m "${1:?where to}"); t=$(mktemp -d "${TMPDIR:-/var/tmp}/appimage.XXXXXX"); trap 'rm -rf "$t"' EXIT
curl -fsSL -o "$t/runtime" https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-aarch64
echo "00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444  $t/runtime" | sha256sum -c --quiet
mkdir "$t/a"; cd "$repo"
git ls-files -z port/x86 port/wasm/host_common port/wasm/host_linux port/wasm/host_frame port/third_party/stb LICENSE CREDITS.md | tar -c --null -T - | tar -x -C "$t/a"      # only what is in git
cp "$here/AppRun" "$t/a/"; cp "$here/icon.svg" "$t/a/sm64ds-vr.svg"; cp "$here/icon.svg" "$t/a/.DirIcon"
printf '%s\n' '[Desktop Entry]' Type=Application 'Name=Super Mario 64 DS VR' Exec=AppRun Icon=sm64ds-vr 'Categories=Game;' "X-AppImage-Version=$(cat "$here/version")" > "$t/a/sm64ds-vr.desktop"
mksquashfs "$t/a" "$t/fs" -root-owned -noappend -comp zstd -quiet -no-progress
cat "$t/runtime" "$t/fs" > "$out"; chmod +x "$out"; ls -l "$out"
