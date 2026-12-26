#!/bin/bash
# quest/net.sh: OpenSSL and curl for Android, static, into quest/net/out (3 minutes); the sources come from their projects' releases on GitHub (gh). For win_net.c and mods.c.
set -e; mkdir -p "$(dirname "$0")/net"; cd "$(dirname "$0")/net"; export ANDROID_NDK_ROOT=${NDK:-$HOME/Android/Sdk/ndk/27.2.12479018}; export PATH=$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH
O=${O:-openssl-3.5.10} C=${C:-8.24.0}; out=$PWD/out
[ -e "$O.tar.gz" ] || gh release download "$O" --repo openssl/openssl -p "$O.tar.gz" -p "$O.tar.gz.sha256"; [ "$(cut -c1-64 "$O.tar.gz.sha256")" = "$(sha256sum "$O.tar.gz" | cut -c1-64)" ]
[ -e "curl-$C.tar.xz" ] || gh release download "curl-${C//./_}" --repo curl/curl -p "curl-$C.tar.xz"
rm -rf o c cb; mkdir o c; tar xzf "$O.tar.gz" -C o --strip-components=1; tar xJf "curl-$C.tar.xz" -C c --strip-components=1
(cd o && ./Configure android-arm64 -D__ANDROID_API__=29 no-shared no-tests no-apps no-docs no-engine no-legacy no-ssl3 no-dtls no-comp --prefix="$out" && nice make -j4 build_libs && make install_dev) > o.log 2>&1
cmake -S c -B cb -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_ROOT/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=29 -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DHTTP_ONLY=ON \
    -DCURL_USE_OPENSSL=ON -DOPENSSL_INCLUDE_DIR="$out/include" -DOPENSSL_CRYPTO_LIBRARY="$out/lib/libcrypto.a" -DOPENSSL_SSL_LIBRARY="$out/lib/libssl.a" -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DUSE_LIBIDN2=OFF -DUSE_NGHTTP2=OFF -DCURL_ZLIB=ON -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF \
    -DCURL_CA_BUNDLE=none -DCURL_CA_PATH=none -DCMAKE_INSTALL_PREFIX="$out" > c.log 2>&1; nice ninja -C cb -j4 install >> c.log 2>&1; ls -la "$out"/lib/*.a
