#!/bin/bash
# start.sh [prepare | LAUNCHER OPTIONS]: what the Steam entry starts: Tango's launcher, and behind its Play button the game in VR. Everything stands in ROOT
# (made by install.sh): kit/ = the game's folder exactly as on a PC, app/ = the translated game per version, launcher/ = the launcher for ARM, src/ = this.
umask 077
src=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd); root=${SM64DS_VR_ROOT:-$(cd "$src/../../.." && pwd)}; kit=$root/kit; here=$src/launcher
export SM64DS_VR_ROOT=$root PYTHON=${PYTHON:-$root/python/bin/python3} OPENXR_INCLUDE=${OPENXR_INCLUDE:-$src/third_party/openxr}
[ "$1" = prepare ] || [ -n "$SM64DS_SCREEN" ] || exec "$here/screen.sh" "$0" "$@"                   # the launcher on a screen in the headset
av="libavformat libavcodec libavutil libswresample"
sum() { sha256sum "$1" | cut -c1-16; }
say() { echo "$*"; [ -n "$DISPLAY" ] && zenity --error --width=420 --title="SM64DS VR" --text="$*" 2>/dev/null; }

ready() {                                                                    # both programs fit what stands in kit/ now
    local g p l s; g=$(sum "$kit/walk_window.exe")                             # the launcher also anew when our part of it, or the system's libraries, changed
    l=$({ cat "$kit/SM64DSLauncher.exe" "$here/hook.dll" "$here/unpack.py" "$here/winlibs.c" "$here/video.c"; pkg-config --modversion sdl2 $av; } | sha256sum | cut -c1-16)
    if [ "$(cat "$root/launcher/of" 2>/dev/null)" != "$l" ]; then
        rm -rf "$root/launcher.new"
        { "$PYTHON" -I "$here/unpack.py" "$kit/SM64DSLauncher.exe" "$root/launcher.new" "$root/cache" &&
          "$root/dotnet/dotnet" exec --runtimeconfig "$here/hook.runtimeconfig.json" "$here/hook.dll" "$root/launcher.new/SM64DSLauncher.Ava.dll" &&
          clang -shared -fPIC -O2 "$here/winlibs.c" -o "$root/launcher.new/crypt32.dll" $(pkg-config --cflags --libs sdl2) &&
          clang -shared -fPIC -O2 "$here/video.c" -o "$root/launcher.new/mfplat.dll" $(pkg-config --cflags --libs $av) &&
          (cd "$root/launcher.new" && cp crypt32.dll winmm.dll && cp crypt32.dll kernel32.dll && cp crypt32.dll xinput1_4.dll && cp mfplat.dll mfreadwrite.dll && cp mfplat.dll ole32.dll) &&
          echo "$l" > "$root/launcher.new/of"; } > "$root/launcher.log" 2>&1 || { say "The launcher of this version could not be fitted. See $root/launcher.log"; return 1; }
        rm -rf "$root/launcher"; mv "$root/launcher.new" "$root/launcher"
    fi
    s=$(cd "$src" && cat x86c.py hooks.txt translate.sh mod.sh build-lib.sh launcher/screen.c ./*.[ch] ../wasm/host_{common,linux,frame}/* 2> /dev/null | sha256sum | cut -c1-16)
    [ "$(cat "$root/app/of" 2> /dev/null)" = "$s" ] || { rm -rf "$root/app"; mkdir -p "$root/app"; echo "$s" > "$root/app/of"; }           # another version of the translator: all of it anew
    if [ ! -x "$root/app/$g/walk_window" ]; then
        "$src/translate.sh" "$kit" "$root/app/$g" & p=$!
        while kill -0 $p 2>/dev/null; do                                     # 184 files of C and as many objects, more or less
            echo $(( $(find "$root/app/$g.part" -name 'x*.c' -o -name 'x*.o' 2>/dev/null | wc -l) * 97 / 370 )); sleep 1
        done | { [ -n "$DISPLAY" ] && zenity --progress --auto-close --no-cancel --width=420 --title="SM64DS VR" --text="Getting game version $(version) ready for the headset.\nOnce per version, a few minutes." 2>/dev/null || cat > /dev/null; }
        wait $p || { say "Game version $(version) could not be translated. See $root/app/$g.log"; return 1; }
        find "$root/app" -mindepth 1 -maxdepth 1 ! -name "$g*" ! -name of ! -name mods -exec rm -rf {} +        # older versions: nothing starts them any more
    fi
}
version() { "$PYTHON" -I -c 'import json, sys; print(json.load(open(sys.argv[1]))["version"])' "$kit/version.json"; }

[ "$1" != prepare ] || { ready; exit; }                                       # install.sh: so that the first start needs no wait
while :; do
    ready || exit 1
    [ "$SM64DS_SCREEN" != later ] || [ ! -x "$root/app/$(sum "$kit/walk_window.exe")/screen" ] || exec env -u SM64DS_SCREEN "$0" "$@"
    install -m 755 "$here/sm64ds-vr" "$kit/sm64ds-vr"
    "$PYTHON" -I "$here/settings.py" "$kit"                                  # an update brings Tango's launcher_config.json back
    was=$(sum "$kit/SM64DSLauncher.exe")$(sum "$kit/walk_window.exe")
    chip=(); [ ! -d "$SM64DS_SCREEN" ] || chip=(LIBGL_KOPPER_DRI2=1 MESA_LOADER_DRIVER_OVERRIDE=zink MESA_VK_WSI_DEBUG=sw DISABLE_GAMESCOPE_WSI=1)      # hook/StartupHook.cs, DrawOnChip
    env "${chip[@]}" LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$root/launcher" DOTNET_ROOT="$root/dotnet" DOTNET_STARTUP_HOOKS="$here/hook.dll${DOTNET_STARTUP_HOOKS:+:$DOTNET_STARTUP_HOOKS}" DOTNET_CLI_TELEMETRY_OPTOUT=1 SM64DS_KIT="$kit" \
        "$root/dotnet/dotnet" "$root/launcher/SM64DSLauncher.Ava.dll" "$@"
    rc=$?; [ "$was" != "$(sum "$kit/SM64DSLauncher.exe")$(sum "$kit/walk_window.exe")" ] || exit $rc       # updated: the same again with the new version
done
