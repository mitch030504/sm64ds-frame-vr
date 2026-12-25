#!/bin/bash
# build-lib.sh DIR [-O1|-O2]: compile the C in DIR (made by x86c.py): DIR/walk_window, the game, and DIR/test.so for difftest.py. S=-fsanitize=address: watch over the memory of the files that are not translated.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); cd "$1"; O=${2:--O2}; X=${X:-}; S=${S:-}; mkdir -p obj spv
w=$(cd "$here/../wasm" && pwd); H="-DHOST_FRAME -I$here/host -Ispv -I$w/host_common -I$w/host_linux -I$w/host_frame -I$here/../third_party/stb -I${OPENXR_INCLUDE:-/usr/include} $(pkg-config --cflags sdl2)"
# -ffp-contract=off: a multiply and an add stay two roundings, as in the original
# semantic-interposition, patchable-function-entry: no function is built into another, and each starts with room for a jump: a mod may change it (mods.c)
F="-fPIC -std=gnu11 -fsemantic-interposition -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-math-errno -ftrapping-math -I$here -I."
{ echo "cc = ${CC:-clang}"; echo "f = $F"
  echo 'rule c'; echo ' command = $cc $f $o -MMD -MF $out.d -c $in -o $out'; echo ' depfile = $out.d'; echo ' deps = gcc'; echo ' description = $in'
  echo 'rule so'; echo ' command = $cc -shared -Wl,-Bsymbolic -o $out $in -lm'; echo ' description = $out'
  echo 'rule exe'; echo " command = \$cc $S -rdynamic -o \$out \$in -lm -lpthread -ldl -lvulkan -lcurl -lcrypto -lX11 $(pkg-config --libs sdl2)"; echo ' description = $out'
  o=; for s in x[0-9]*.c table.c; do echo "build obj/${s%.c}.o: c $s"; echo " o = $O -w -fpatchable-function-entry=4"; o="$o obj/${s%.c}.o"; done
  echo 'rule spv'; echo ' command = glslc --target-env=vulkan1.3 -O -mfmt=c $d -MD -MF $out.d -o $out $in'; echo ' depfile = $out.d'
  v=; for s in gx.vert: gx.frag: full.vert: gx.vert:_vr gx.frag:_vr; do t=${s%:*}; n=${t%.*}${s#*:}.${t#*.}.inc; echo "build spv/$n: spv $w/host_frame/$t"; [ -z "${s#*:}" ] || echo ' d = -DVR'; v="$v spv/$n"; done
  h=; for s in host.c vr_game.c ../wasm/host_frame/{vr,vr_view,moves,gx_vk,xr,keys}.c ../wasm/host_linux/port_sdl.c ../wasm/host_common/testaid.c; do n=$(basename "$s" .c); echo "build obj/$n.o: c $here/$s ||$v"; echo " o = -O2 -g -Wall -Wno-unused-parameter $H $S"; h="$h obj/$n.o"; done
  for s in cpu testlib win win_file win_ui win_net mods clip; do echo "build obj/$s.o: c $here/$s.c"; echo " o = -O2 -g -Wall -Wextra -Wno-format-truncation $X $S"; done
  echo "build test.so: so$o obj/cpu.o obj/testlib.o"; echo "build walk_window: exe$o obj/cpu.o obj/win.o obj/win_file.o obj/win_ui.o obj/win_net.o obj/mods.o obj/clip.o$h"; echo "default test.so walk_window"; } > build.ninja
nice ninja -j "${J:-8}" 2>&1 | grep -vE '^\[[0-9]+/[0-9]+\] [^ ]+$' | tail -40 | cut -c1-300 || true
# the launcher's screen in the headset, of the same parts; without it the launcher is a window as ever
${CC:-clang} -std=gnu11 -O2 -Wall -Wno-unused-parameter $H "$here/launcher/screen.c" obj/{xr,vr,vr_view,moves,gx_vk,keys}.o -o screen -lvulkan -lX11 -lXext -lXtst -lXdamage -lm -lpthread -ldl || rm -f screen
ls -la walk_window
