#!/bin/bash
# quest/dev.sh: everything the app needs to make the game on the headset (port/x86/quest/translate.py's DEV) into quest/dev and quest/assets/dev.tgz, which apk.sh packs: tools.sh's programs, headers, libraries, our sources, the drawn-ahead shaders. Nothing of Tango's is in it.
set -e; cd "$(dirname "$0")"; P=${PORT:-../repo/port}; rm -rf dev; mkdir -p dev/{inc,lib,spv,src/port/{x86/quest,x86/host,wasm,third_party},src/openxr}
[ -x tools/usr/bin/python3 ] || ./tools.sh > /dev/null
cp -r tools/usr dev/; cp -r ndk/include/. dev/inc/; rm -rf dev/inc/c++; cp -r SDL2-2.32.10/include dev/inc/SDL2; cp -r SDL2-2.32.10/include/. dev/inc/; cp -r net/out/include/. dev/inc/
cp ndk/lib/{crtbegin_so.o,crtend_so.o,libSDL2.a,libc++_static.a,libc++abi.a,lib{vulkan,android,log,OpenSLES,aaudio,z,GLESv1_CM,GLESv2,m,dl,c}.so} ndk/rt/*.a net/out/lib/*.a dev/lib/
s=$HOME/Android/Sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip; "$s" --strip-debug dev/lib/*.a dev/lib/*.o
cp $P/x86/*.{c,h,py,txt} dev/src/port/x86/; cp $P/x86/quest/*.{c,h,py} dev/src/port/x86/quest/; rm dev/src/port/x86/quest/{main,panel,play,dn}.c dev/src/port/x86/quest/link.h; cp -r $P/x86/host/. dev/src/port/x86/host/; cp -r $P/third_party/stb dev/src/port/third_party/
for d in host_common host_linux host_frame; do mkdir -p dev/src/port/wasm/$d; cp $P/wasm/$d/*.{c,h} dev/src/port/wasm/$d/; done
cp -r $P/x86/third_party/openxr/openxr dev/src/openxr/
# the shaders as port/x86/build-lib.sh makes them, but for Vulkan 1.1: which one a Quest has is not known here
g=$(ls ${NDK:-$HOME/Android/Sdk/ndk/27.2.12479018}/shader-tools/*/glslc); for s in gx.vert: gx.frag: full.vert: gx.vert:_vr gx.frag:_vr; do t=${s%:*}; v=${s#*:}; $g --target-env=vulkan1.1 -O -mfmt=c ${v:+-DVR} -o dev/spv/${t%.*}$v.${t#*.}.inc $P/wasm/host_frame/$t; done
# game.id: what the translated game is made of; only when that changes, an app update makes it anew (translate.py)
(cd dev && find usr inc lib spv src ! -type d ! -name fit.py | LC_ALL=C sort | xargs -d '\n' sha256sum | sha256sum | cut -c1-16) > dev/game.id
mkdir -p dev/src/port/x86/launcher dev/ssl; cp $P/x86/launcher/{unpack,settings}.py dev/src/port/x86/launcher/; cp tools/all/data/data/com.termux/files/usr/lib/lib{crypto,ssl}.so.3 dev/ssl/
./net10.sh dev; ./native.sh app dev
du -sh dev dev/* | sort -h
mkdir -p assets; tar -C dev --owner=0 --group=0 -cf - . | gzip -6 > assets/dev.tgz; sha256sum assets/dev.tgz | cut -c1-16 > assets/dev.id; ls -la assets
