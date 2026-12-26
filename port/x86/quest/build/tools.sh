#!/bin/bash
# quest/tools.sh: the programs that translate the game on the headset, for Android: clang, lld, Python and capstone out of Termux's packages (checked against its index), cut down to what x86c.py and the compiler need, into quest/tools/usr
set -e; cd "$(dirname "$0")"; mkdir -p tools/deb; cd tools; at=https://packages.termux.dev/apt/termux-main
[ -e Packages ] || curl -fsS -m 60 $at/dists/stable/main/binary-aarch64/Packages -o Packages
python3 -I - > list <<'E'
import re
P = {}
for b in open("Packages").read().split("\n\n"):
    d = dict(re.findall(r"^([\w-]+): (.*)$", b, re.M))
    if d: P[d["Package"]] = d
for n in "clang libcompiler-rt libc++ lld libllvm libffi libxml2 libandroid-glob libiconv zlib ncurses zstd liblzma ndk-sysroot python libandroid-support libandroid-posix-semaphore libbz2 libcrypt libexpat capstone libandroid-spawn openssl openssl3 termux-licenses".split():
    print(P[n]["Filename"], P[n]["SHA256"], n, P[n]["Version"])
E
while read -r f sum n v; do [ -e "deb/$n.deb" ] || curl -fsS -m 200 "$at/$f" -o "deb/$n.deb"; echo "$sum  deb/$n.deb" | sha256sum -c --quiet; done < list
rm -rf all usr; mkdir all; for d in deb/*.deb; do ar p "$d" data.tar.xz | tar xJ -C all; done
u=all/data/data/com.termux/files/usr; mkdir -p usr/bin usr/lib usr/include; ls "$u/bin" | grep -E "^(clang-[0-9]+|lld|python3\.[0-9]+)$"
cp "$u"/bin/clang-[0-9]* usr/bin/clang; cp -L "$u/bin/lld" usr/bin/ld.lld; cp "$(ls -d "$u"/bin/python3.[0-9]* | grep -v config)" usr/bin/python3
p=$(basename "$(ls -d "$u"/lib/python3.*)"); mkdir -p usr/lib/clang usr/lib/$p; cp -r "$u"/lib/clang/*/include usr/lib/clang/
(cd "$u/lib" && tar --exclude=test --exclude=idlelib --exclude=tkinter --exclude=ensurepip --exclude='config-*' --exclude=__pycache__ --exclude=pydoc_data --exclude=lib2to3 --exclude=turtledemo -cf - $p) | tar -C usr/lib -xf -
# the libraries clang, lld and Python ask for, under the names they ask for (an APK's assets know no links)
need() { readelf -d "$1" 2> /dev/null | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p'; }
todo=$(for f in usr/bin/* usr/lib/$p/lib-dynload/*.so; do need "$f"; done; echo libcapstone.so)
while [ -n "$todo" ]; do next=; for l in $(sort -u <<< "$todo"); do [ -e "usr/lib/$l" ] || [ ! -e "$u/lib/$l" ] || { cp -L "$u/lib/$l" "usr/lib/$l"; next="$next $(need "usr/lib/$l")"; }; done; todo=$(tr ' ' '\n' <<< "$next" | sed '/^$/d'); done
# capstone's Python part, which is plain Python: the same version as its library
v=$(awk '$3 == "capstone" {print $4}' list); ls capstone-$v*.whl > /dev/null 2>&1 || pip download -q --no-deps --only-binary :all: --platform manylinux_2_17_x86_64 --platform manylinux1_x86_64 --platform manylinux2014_x86_64 -d . "capstone==$v"
unzip -qo capstone-$v*.whl 'capstone/__init__.py' 'capstone/*.py' -d usr/lib/$p; (cd usr/lib/$p/capstone && ls | grep -vE '^(__init__|x86|x86_const)\.py$' | wc -l)
du -sh usr usr/lib/* | sort -h | tail -14
llvm=$(ls $HOME/Android/Sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip); find usr -name '*.so*' -exec "$llvm" --strip-unneeded {} + 2> /dev/null || true; "$llvm" usr/bin/* || true; du -sh usr; du -a usr | sort -n | tail -12
