#!/bin/bash
# quest/net10.sh OUT: into the folder OUT: dotnet/ (.NET for Android with what Microsoft leaves out of that package: its list of files), launcher/ (what Tango's launcher needs on Android: Skia and HarfBuzz in its versions, Avalonia's part without a window system, our screen for it: port/x86/quest/launcher, hook.dll). Nothing of Tango's.
set -e; cd "$(dirname "$0")"; o=$(readlink -f "$1"); V=10.0.16; c=net10; s=$(readlink -f ${PORT:-../repo/port}/x86); mkdir -p $c
get() { [ -e "$c/$1.$2.nupkg" ] || { curl -fsS -m 200 "https://api.nuget.org/v3-flatcontainer/$1/$2/$1.$2.nupkg" -o "$c/part" && mv "$c/part" "$c/$1.$2.nupkg"; }; }
get microsoft.netcore.app.runtime.linux-bionic-arm64 $V; get skiasharp.nativeassets.android 3.119.4; get harfbuzzsharp.nativeassets.android 8.3.1.3; get avalonia.headless 12.1.3; get avalonia 12.1.3
f=$o/dotnet/shared/Microsoft.NETCore.App/$V; l=$o/launcher; mkdir -p "$f" "$o/dotnet/host/fxr/$V" "$l" $c/x
unzip -qoj $c/microsoft.netcore.app.runtime.linux-bionic-arm64.$V.nupkg 'runtimes/*/lib/net10.0/*' 'runtimes/*/native/*.so' 'runtimes/*/native/*.dll' -d "$f"; mv "$f/libhostfxr.so" "$o/dotnet/host/fxr/$V/"
python3 -I - "$f" $V <<'P'
import json, os, sys
f, v = sys.argv[1:]; n = "Microsoft.NETCore.App/" + v; t = ".NETCoreApp,Version=v10.0"
own = sorted(x for x in os.listdir(f) if x.endswith((".dll", ".so")))
json.dump({"runtimeTarget": {"name": t + "/linux-bionic-arm64", "signature": ""}, "compilationOptions": {}, "targets": {t: {}, t + "/linux-bionic-arm64": {n: {
    "runtime": {x: {} for x in own if x.endswith(".dll")}, "native": {x: {} for x in own if x.endswith(".so")}}}},
    "libraries": {n: {"type": "package", "serviceable": True, "sha512": ""}}}, open(f + "/Microsoft.NETCore.App.deps.json", "w"))
P
for n in SkiaSharp HarfBuzzSharp; do p=$(ls $c/${n,,}.nativeassets.android.*.nupkg); i=$(unzip -Z1 "$p" | grep -E "arm64(-v8a)?/.*lib$n\.so$|\.aar$" | head -1)
    case $i in *.aar) unzip -qop "$p" "$i" > $c/x/a.zip; unzip -qoj $c/x/a.zip "jni/arm64-v8a/lib$n.so" -d "$l";; *) unzip -qoj "$p" "$i" -d "$l";; esac; done
unzip -qoj $c/avalonia.headless.12.1.3.nupkg 'lib/net10.0/Avalonia.Headless.dll' -d "$l"
mkdir -p $c/av; unzip -qoj $c/avalonia.12.1.3.nupkg 'lib/net10.0/*.dll' -d $c/av; cp "$l/Avalonia.Headless.dll" $c/av/
b=/var/tmp/claude-1000/quest-screen; mkdir -p $b; cp "$s"/quest/launcher/* $b/; (cd $b; DOTNET_CLI_TELEMETRY_OPTOUT=1 AVALONIA=$OLDPWD/$c/av AVALONIA_VERSION=12.1.3 nice dotnet build -c Release -v q --nologo -o $b/out Screen.csproj 2>&1 | grep -E "error|rror\(s\)" | sort -u | grep -v " 0 Error" || true); cp $b/out/Avalonia.X11.dll "$l/"
cp "$s"/launcher/hook.dll "$s"/launcher/hook.runtimeconfig.json "$l/"; ls -la "$l"
