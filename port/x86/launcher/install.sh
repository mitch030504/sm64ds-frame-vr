#!/bin/bash
# install.sh [ROM.nds]: Super Mario 64 DS in VR on a Steam Frame, in ~/sm64ds-vr (or ROOT=folder). Run it on the headset, from a copy of this repository.
#
# None of the game and none of Tango's port is in this repository. This fetches the official release from tangos.dev, checks it, and the headset then
# translates it to ARM itself. Your own cartridge dump (.nds, European) goes in "kit/PLACE YOUR ROM HERE", or give it here. Running it again is harmless:
# saves and settings stay.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../../.." && pwd); root=${ROOT:-$HOME/sm64ds-vr}; rom=${1:-}
stop() { echo "install.sh: $*" >&2; exit 1; }
[ "$(uname -m)" = aarch64 ] || stop "this is for the Steam Frame itself (ARM64)"
for t in clang ninja glslc python3 curl pkg-config sha256sum; do command -v $t > /dev/null || stop "$t is missing; SteamOS on the Steam Frame has it"; done
pkg-config --exists sdl2 x11 vulkan libavformat libavcodec libavutil libswresample || stop "headers of SDL2, X11, Vulkan or ffmpeg are missing"
[ -z "$rom" ] || [ "$(head -c 16 "$rom" | tail -c 4)" = ASMP ] || stop "$rom is not the European Super Mario 64 DS"
mkdir -p "$root/cache"

if [ "$repo" != "$root/src" ]; then
    echo "the VR part"; rm -rf "$root/src.new"
    for d in port/x86 port/wasm/host_common port/wasm/host_linux port/wasm/host_frame port/third_party/stb; do mkdir -p "$root/src.new/$d"; cp -r "$repo/$d/." "$root/src.new/$d/"; done
    rm -rf "$root/src"; mv "$root/src.new" "$root/src"
fi
if [ ! -x "$root/python/bin/python3" ] || ! "$root/python/bin/python3" -c 'import capstone' 2> /dev/null; then
    echo "tools that translate the game"; python3 -m venv "$root/python"
    echo "capstone==5.0.9 --hash=sha256:41772ad0c71aa5d3e97d541e802593c2e71fb94ac7e20d4202f97ce2a3eb8ed5" > "$root/cache/needs.txt"
    "$root/python/bin/pip" install -q --disable-pip-version-check --only-binary :all: --require-hashes -r "$root/cache/needs.txt"
fi
"$root/python/bin/python3" -I - "$root" "$rom" <<'P'
import hashlib, io, json, os, shutil, sys, tarfile, urllib.request, zipfile
root, rom = sys.argv[1:]
def get(url, algo=None, want=None, what=None):
    with urllib.request.urlopen(url, timeout=60) as r:
        b, size = bytearray(), int(r.headers.get("Content-Length") or 0)
        while part := r.read(4 << 20):
            b += part
            if what: print(f"{what}: {len(b) >> 20} of {size >> 20} MB", flush=True)
        if size and len(b) != size: raise SystemExit(f"{url}: the connection broke off, nothing was changed")
    if algo and hashlib.new(algo, b).hexdigest() != want.strip().lower(): raise SystemExit(f"{url}: not what it should be, nothing was changed")
    return b
if not os.path.exists(root + "/dotnet/dotnet"):
    j = json.loads(get("https://builds.dotnet.microsoft.com/dotnet/release-metadata/10.0/releases.json"))
    f = next(f for r in j["releases"] if r.get("runtime") for f in r["runtime"]["files"] if f["name"] == "dotnet-runtime-linux-arm64.tar.gz")
    b = get(f["url"], "sha512", f["hash"], ".NET for the launcher"); shutil.rmtree(root + "/dotnet.new", True)
    tarfile.open(fileobj=io.BytesIO(b)).extractall(root + "/dotnet.new", filter="tar"); shutil.rmtree(root + "/dotnet", True); os.rename(root + "/dotnet.new", root + "/dotnet")
kit = root + "/kit"
if not os.path.exists(kit + "/walk_window.exe"):
    m = json.loads(get("https://tangos.dev/port/manifest.json"))
    if not m["zipUrl"].startswith("https://tangos.dev/"): raise SystemExit("the release is not on tangos.dev?")
    z = zipfile.ZipFile(io.BytesIO(get(m["zipUrl"], "sha256", m["sha256"], "Tango's release " + m["version"]))); new = kit + ".new"; shutil.rmtree(new, True)
    for i in z.infolist():
        name = i.filename.replace("\\", "/")
        if name.startswith("/") or ".." in name.split("/"): raise SystemExit("a strange name in the release: " + name)
        p = os.path.join(new, name)
        if name.endswith("/"): os.makedirs(p, exist_ok=True); continue
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f: f.write(z.read(i))
    os.makedirs(kit, exist_ok=True); shutil.copytree(new, kit, dirs_exist_ok=True); shutil.rmtree(new)
if rom: os.makedirs(kit + "/PLACE YOUR ROM HERE", exist_ok=True); shutil.copy(rom, kit + "/PLACE YOUR ROM HERE/")
P
ln -sfn src/port/x86/launcher/start.sh "$root/start.sh"
cp "$root/src/port/x86/launcher/version" "$root/installed"
[ -z "${LATER:-}" ] || exit 0                       # AppRun: start.sh does the rest, with a window
echo "translating the game for the headset: about four minutes"; "$root/start.sh" prepare
echo "Installed. Start: $root/start.sh, or add it to Steam: $root/src/port/x86/launcher/add-to-steam.sh"
