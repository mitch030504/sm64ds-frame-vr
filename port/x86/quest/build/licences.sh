#!/bin/bash
# quest/licences.sh: the licences of everything the app brings along that is not ours, as assets/LICENSES.txt (run after tools.sh and net10.sh)
set -e; cd "$(dirname "$0")"; NDK=${NDK:-$HOME/Android/Sdk/ndk/27.2.12479018}; u=tools/all/data/data/com.termux/files/usr/share/doc; mkdir -p assets; o=assets/LICENSES.txt
part() { printf '\n\n================================================================\n%s\n================================================================\n\n' "$1"; shift; for f in "$@"; do [ -s "$f" ] || { echo "$f is missing" >&2; exit 1; }; tr -d '\r' < "$f"; echo; done; }
{ echo "What this app brings along. None of it is changed; the programs come from Termux's packages (https://github.com/termux/termux-packages), whose recipes name the"
  echo "sources. libiconv is under the LGPL: a library file of its own (dev/usr/lib/libiconv.so in the app's folder) that may be replaced; source: https://ftp.gnu.org/pub/gnu/libiconv/"
  while read -r _ _ n v; do case $n in clang | libcompiler-rt | lld) part "$n $v: see libllvm";; termux-licenses) ;; zstd) part "$n $v: used under its BSD licence, Copyright (c) Meta Platforms, Inc. and affiliates; https://github.com/facebook/zstd/blob/dev/LICENSE";; liblzma) part "$n $v (the library only)" $u/$n/COPYING;; *) part "$n $v" $(for f in $u/$n/*; do [ ! -L $f ] || f=${u%doc}LICENSES/$(basename $(readlink $f)); [[ $f == *GPL-3* ]] || echo $f; done);; esac; done < tools/list
  for p in net10/*.nupkg; do unzip -qop "$p" '*.nuspec' > net10/x/nuspec; n=$(sed -n 's/.*<id>\(.*\)<\/id>.*/\1/p' net10/x/nuspec); v=$(sed -n 's/.*<version>\(.*\)<\/version>.*/\1/p' net10/x/nuspec | head -1)
      t=$(unzip -Z1 "$p" | grep -iE '^(LICENSE|THIRD-PARTY-NOTICES)[^/]*$' || true); rm -rf net10/x/lic; mkdir -p net10/x/lic; [ -z "$t" ] || unzip -qoj "$p" $t -d net10/x/lic
      if [ -n "$t" ]; then part "$n $v" net10/x/lic/*; else part "$n $v"; sed -n 's/.*<license[^>]*>\(.*\)<\/license>.*/\1 licence/p; s/.*<projectUrl>\(.*\)<\/projectUrl>.*/\1/p; s/.*<copyright>\(.*\)<\/copyright>.*/\1/p' net10/x/nuspec; fi; done
  part "Android NDK: Bionic, libc++ and compiler-rt" "$NDK/NOTICE"; part "SDL 2.32.10" SDL2-2.32.10/LICENSE.txt
  part "OpenXR loader (Khronos): Apache License 2.0, https://github.com/KhronosGroup/OpenXR-SDK-Source"; part "curl" net/c/COPYING; part "OpenSSL (in the game itself)" net/o/LICENSE.txt
} > $o; wc -c $o; grep -c '^====' $o
