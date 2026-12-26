#!/bin/bash
# screen.sh PROGRAM [ARGUMENTS]: the program on a screen of its own in the headset, to be pointed at (screen.c), instead of in a window that Steam works with the
# buttons of a gamepad. The game takes the headset over while it runs (sm64ds-vr) and gives it back. SM64DS_VR_FLAT=1, or no headset: a window as ever.
root=$SM64DS_VR_ROOT; here=$(cd "$(dirname "$0")" && pwd)
bin() { ls -t "$root"/app/*/screen 2> /dev/null | head -1; }
[ -n "$(bin)" ] || exec env SM64DS_SCREEN=later "$@"                                                         # not built yet: start.sh comes back when it is
[ "$SM64DS_VR_FLAT" != 1 ] && type -P Xvfb openbox > /dev/null || exec env SM64DS_SCREEN=none "$@"
export XR_RUNTIME_JSON=${XR_RUNTIME_JSON:-/opt/steamvr/steamxr_linuxarm64.json}
dir=$(mktemp -d "${XDG_RUNTIME_DIR:-/var/tmp}/sm64ds-vr.XXXXXX") || exit 1
trap 'kill $view 2> /dev/null; wait $view; kill $main $wm $x 2> /dev/null; rm -rf "$dir"' EXIT; trap 'exit 143' TERM INT HUP
Xvfb -displayfd 3 -screen 0 1440x1080x24 -nolisten tcp -noreset 3> "$dir/display" 2> /dev/null & x=$!
for ((i = 0; i < 100; ++i)); do [ -s "$dir/display" ] && break; sleep 0.05; done
to=:$(cat "$dir/display")
show() { : > "$dir/ready"; SM64DS_SCREEN="$dir" SM64DS_DISPLAY="$DISPLAY" DISPLAY=$to "$(bin)" "$dir/pad" > "$dir/ready" 2> "$root/last-screen.log" & view=$!; echo $view > "$dir/view"; }
show; while [ ! -s "$dir/ready" ] && kill -0 $view 2> /dev/null; do sleep 0.05; done
if [ ! -s "$dir/ready" ]; then kill $x; rm -rf "$dir"; trap - EXIT; exec env SM64DS_SCREEN=none "$@"; fi          # no headset
DISPLAY=$to openbox --config-file "$here/screen.xml" 2> /dev/null & wm=$!
env -u WAYLAND_DISPLAY DISPLAY=$to GDK_SCALE=2 PATH="$here/links:$PATH" SM64DS_SCREEN="$dir" SM64DS_DISPLAY="$DISPLAY" SM64DS_WAYLAND="$WAYLAND_DISPLAY" "$@" & main=$!
while kill -0 $main 2> /dev/null; do
    if [ -s "$dir/game" ] && kill -0 "$(cat "$dir/game")" 2> /dev/null; then :                                    # the game has the headset
    elif ! kill -0 $view 2> /dev/null; then
        [ -e "$dir/game" ] || break                                                                                # closed from the headset
        rm -f "$dir/game"; show
    fi
    sleep 0.2
done
kill $main 2> /dev/null; wait $main
