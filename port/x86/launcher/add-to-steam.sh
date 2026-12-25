#!/bin/bash
# add-to-steam.sh: on the headset, one entry in Steam's library (SM64DS_PORT_VR) that starts start.sh, at 120 Hz and 2160 per eye unless something else
# was chosen for it already. Needs developer mode (that brings ~/devkit-utils). Running it again changes nothing.
set -e
id=SM64DS_PORT_VR; d=~/devkit-game/$id; start=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)/start.sh
[ -e ~/devkit-utils/steam-client-create-shortcut ] || { echo "Developer mode is off. Add this to Steam by hand as a non-Steam game: $start"; exit 1; }
mkdir -p "$d"; printf '#!/bin/bash\nexec %q "$@"\n' "$start" > "$d/$id"; chmod +x "$d/$id"
parms=$(python3 -c 'import json, sys; i, d, tool = sys.argv[1:]; print(json.dumps(dict(gameid=i, directory=d, argv=[i], env={}, settings=dict(steam_play="0", compat_tool=tool), clear_settings=True, force_appid="", lepton_args="")))' "$id" "$d" "${TOOL-}")
python3 ~/devkit-utils/steam-client-create-shortcut --parms "$parms" 2>/dev/null | tail -n 1
app=$(python3 - $id <<'P'
import re, struct, sys, time
from pathlib import Path
for _ in range(6):
    f = {struct.unpack("<I", a)[0] for p in (Path.home() / ".steam/steam/userdata").glob("*/config/shortcuts.vdf")
         for a, t in re.findall(rb"\x02appid\x00(.{4})\x01appname\x00([^\x00]*)\x00", p.read_bytes(), re.S | re.I) if t.split(b": ")[-1] == sys.argv[1].encode()}
    if f: break
    time.sleep(1)
print(*sorted(f))
P
)
echo "app $app"; bin=/opt/steamvr/bin/linuxarm64; export LD_LIBRARY_PATH=$bin XDG_RUNTIME_DIR=/run/user/$(id -u)
for a in $app; do for s in preferredRefreshRate=120 resolutionOverride=2160; do k=steam.app.$a.${s%=*}
  [ -n "$(timeout 8 $bin/vrcmd --settings-int $k </dev/null 2>/dev/null)" ] || timeout 8 $bin/vrcmd --set-settings-int $k ${s#*=} </dev/null >/dev/null 2>&1
  echo "$k = $(timeout 8 $bin/vrcmd --settings-int $k </dev/null 2>/dev/null)"; done; done
