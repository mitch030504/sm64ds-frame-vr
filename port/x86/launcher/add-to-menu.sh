#!/bin/bash
# add-to-menu.sh [remove]: what the launcher's "make shortcuts" (which runs this) and its .tang file type are on Windows: start.sh in the menu and on the
# desktop, and opening a mod (.tang) with it. Writes two files in ~/.local/share and one on the desktop; "remove" takes them away.
set -e
start=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)/start.sh; data=${XDG_DATA_HOME:-$HOME/.local/share}
app=$data/applications/sm64ds-vr.desktop mime=$data/mime/packages/sm64ds-vr.xml
desk=$(xdg-user-dir DESKTOP 2>/dev/null || echo ~/Desktop)/sm64ds-vr.desktop
mkdir -p "$data/applications" "$data/mime/packages"
if [ "$1" = remove ]; then rm -f "$app" "$mime" "$desk"; else
    case $start in *[\"\`\$\\%]*) echo "the menu cannot start a program with this path: $start"; exit 1;; esac
    printf '%s\n' '[Desktop Entry]' Type=Application 'Name=Super Mario 64 DS VR' 'Comment=Launcher, mods and settings' "Exec=\"$start\" %f" \
        Icon=input-gaming 'Categories=Game;' 'MimeType=application/x-tang-mod;' Terminal=false > "$app"
    printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' '<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">' \
        '<mime-type type="application/x-tang-mod"><comment>SM64DS mod</comment><glob pattern="*.tang"/></mime-type></mime-info>' > "$mime"
    [ ! -d "${desk%/*}" ] || install -m 755 "$app" "$desk"
fi
update-mime-database "$data/mime"; update-desktop-database "$data/applications"
[ "$1" = remove ] || echo "In the menu and on the desktop: Super Mario 64 DS VR. A .tang file opens with it too."
