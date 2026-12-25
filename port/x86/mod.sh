#!/bin/bash
# mod.sh dll  KIT APP MOD.dll      : a mod's DLL as a library for this processor, in APP/../mods/<first 16 of its sha256>/. APP: the translated game
# mod.sh live KIT APP IN.txt OUT.so: single functions as a mod left them in the running game's memory (mods.c)
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd); what=$1 kit=$2 app=$3 in=$4 out=$5; py=${PYTHON:-python3}
F="-shared -fPIC -std=gnu11 -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-math-errno -ftrapping-math -fvisibility=hidden -w -I$here -I. -lm"
if [ "$what" = dll ]; then
    all=$(dirname "$app")/mods; id=$(sha256sum "$in" | cut -c1-16); mkdir -p "$all"; exec > "$all/$id.log" 2>&1
    [ ! -e "$all/$id/mod.so" ] || exit 0
    n=0; while grep -qsx "$(printf 0x%x $((0x20000000 + n * 0x400000)))" "$all"/*/base; do n=$((n + 1)); done; base=$(printf 0x%x $((0x20000000 + n * 0x400000)))    # each its own 4 MB, always the same
    [ $n -lt 256 ]; part=$all/$id.part; rm -rf "$part"; mkdir "$part"
    "$py" "$here/x86c.py" "$kit" "$part" --dll "$in" --base $base --per 60 -j "${J:-6}"
    cd "$part"; [ "$(stat -c %s image.bin)" -le $((0x400000)) ]; echo $base > base
    ls x*.c table.c | xargs -P "${J:-6}" -I{} nice clang $F -c -O2 {} -o {}.o; clang -shared -Wl,-Bsymbolic -o mod.so *.o -lm; rm -f *.o x*.c; mv "$part" "$all/$id"
else
    part=$out.part; rm -rf "$part"; mkdir -p "$part"; exec > "$out.log" 2>&1; trap 'rm -rf "$part"' EXIT
    "$py" "$here/x86c.py" "$kit" "$part" --live "$in" --game "$app" -j 1
    cd "$part"; clang $F -Wl,-Bsymbolic -O2 *.c -o new.so; mv new.so "$out"
fi
