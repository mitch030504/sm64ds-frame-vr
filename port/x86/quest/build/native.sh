#!/bin/bash
# quest/native.sh APP DEV: our own programs for Android: the app's libraries into APP (libmain.so, libpanel.so), the ones beside it into DEV (bin/play, bin/dn, launcher/{crypt32,winmm,kernel32,xinput1_4}.dll). Drawn-ahead shaders and OpenXR's headers come from dev/ (dev.sh)
set -e; cd "$(dirname "$0")"; mkdir -p "$1" "$2/bin" "$2/launcher"; app=$(readlink -f "$1"); dev=$(readlink -f "$2"); NDK=${NDK:-$HOME/Android/Sdk/ndk/27.2.12479018}; cc="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang -O2 -Wall -Wno-unused-parameter"
p=${PORT:-../repo/port}; q=$p/x86/quest; w=$p/wasm; so="-shared -fPIC -Wl,-z,max-page-size=16384"; inc="-std=gnu11 -D_GNU_SOURCE -DHOST_FRAME -I$p/x86 -I$p/x86/host -Idev/spv -I$w/host_common -I$w/host_linux -I$w/host_frame -Idev/src/openxr -I$q"
$cc $so -Wextra -fvisibility=hidden $q/main.c -o "$app/libmain.so" -landroid -llog &
$cc $so $inc -fvisibility=hidden -Wl,-Bsymbolic -Wl,-z,defs $q/panel.c $w/host_frame/{xr,vr,vr_view,moves,gx_vk,keys}.c -o "$app/libpanel.so" -lvulkan -landroid -llog -lm -ldl &
$cc $q/play.c -o "$dev/bin/play" & $cc $q/dn.c -o "$dev/bin/dn" &
$cc $so -include $q/sound.h -ISDL2-2.32.10/include $p/x86/launcher/winlibs.c $q/sound.c $q/nosdl.c -Wl,-z,defs -o "$dev/launcher/crypt32.dll" -laaudio &
printf '%s\n' '#!/system/bin/sh' '# port/x86/mod.sh on Android' 'd=${0%/bin/mod}; export LD_LIBRARY_PATH=$d/usr/lib:$d/ssl PYTHONHOME=$d/usr LIBCAPSTONE_PATH=$d/usr/lib PYTHONDONTWRITEBYTECODE=1; exec "$d/usr/bin/python3" "$d/src/port/x86/quest/mod.py" "$@"' > "$dev/bin/mod"; chmod +x "$dev/bin/mod"
for j in $(jobs -p); do wait "$j"; done; for n in winmm kernel32 xinput1_4; do cp "$dev/launcher/crypt32.dll" "$dev/launcher/$n.dll"; done; ls -la "$app" "$dev/bin"
