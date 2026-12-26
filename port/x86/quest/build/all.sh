#!/bin/bash
# port/x86/quest/build/all.sh DIR: the app for the Quest from nothing, in DIR: DIR/sm64dsvr.apk (about 5 minutes and 3 GB). Needs the Android SDK (platform 36, build-tools 36.1.0) and NDK 27.2.12479018, a JDK, the .NET SDK 10,
# cmake, ninja, perl, python3 with pip, curl, zip and gh. For a release: VERSION and KEY, see apk.sh. The parts can also be run one at a time in DIR, with PORT set to this repository's port/
set -e; here=$(cd "$(dirname "$0")" && pwd); export PORT=$(cd "$here/../../.." && pwd); mkdir -p "$1"; cd "$1"; cp "$here"/{tools,net10,native,dev,apk,net,licences}.sh .
export NDK=${NDK:-$HOME/Android/Sdk/ndk/27.2.12479018}; T=$(ls -d "$NDK"/toolchains/llvm/prebuilt/*); l=$T/sysroot/usr/lib/aarch64-linux-android
S=2.32.10; [ -e SDL2-$S ] || { gh release download release-$S --repo libsdl-org/SDL -p SDL2-$S.tar.gz; tar xzf SDL2-$S.tar.gz; }
X=1.1.65; [ -e loader ] || { curl -fsS "https://repo1.maven.org/maven2/org/khronos/openxr/openxr_loader_for_android/$X/openxr_loader_for_android-$X.aar" -o loader.zip; echo "b81c1049f63302428fbf473d1b310de51c32b969  loader.zip" | sha1sum -c --quiet; unzip -qo loader.zip 'jni/arm64-v8a/*' -d loader; }
mkdir -p ndk/lib ndk/rt; cp -r "$T/sysroot/usr/include" ndk/; cp -r "$l"/29/. ndk/lib/; cp "$l"/lib{c,m,dl,z,c++_static,c++abi}.a ndk/lib/
rt=$(find "$T/lib/clang" -name libclang_rt.builtins-aarch64-android.a | head -1); cp "$rt" "$(dirname "$rt")/aarch64/libunwind.a" ndk/rt/
{ cmake -S SDL2-$S -B sdl-build -G Ninja -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=29 -DSDL_SHARED=OFF -DSDL_TEST=OFF -DCMAKE_BUILD_TYPE=Release && nice ninja -C sdl-build; } > sdl.log 2>&1; cp sdl-build/libSDL2.a ndk/lib/
./net.sh; ./tools.sh > tools.log 2>&1; mkdir -p net10 dev; ./net10.sh net10/out > net10.log; ./licences.sh; ./dev.sh > dev.log; ./apk.sh
