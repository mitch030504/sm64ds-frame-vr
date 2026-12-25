#!/bin/bash
# translate.sh KIT OUT: the game for the walk_window.exe in the folder KIT: translated and built in OUT.part, OUT appears when all of it worked.
# About three minutes on the headset. PYTHON: one with capstone; J: how many at a time; the log is OUT.log.
set -eo pipefail
here=$(cd "$(dirname "$0")" && pwd); kit=$1 out=$2 part=$2.part; mkdir -p "$part"; exec > "$out.log" 2>&1
trap 'rc=$?; [ $rc = 0 ] || echo "translate.sh: failed ($rc)"' EXIT
"${PYTHON:-python3}" "$here/x86c.py" "$kit" "$part" -j "${J:-6}"
rm -f "$part/walk_window"; J=${J:-6} "$here/build-lib.sh" "$part" -O2
[ -x "$part/walk_window" ]; mv "$part" "$out"
