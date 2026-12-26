"""port/x86/quest/fit.py DEV KIT OUT ID: Tango's launcher out of KIT/SM64DSLauncher.exe made ready for Android in the folder OUT, as launcher/start.sh does it on the Frame: its own files
(unpack.py), the few places that ask for Windows (hook.dll), our screen and libraries for it (DEV/launcher)"""
import os, runpy, shutil, subprocess, sys

dev, kit, out = (os.path.abspath(p) for p in sys.argv[1:4])
here, new = dev + "/src/port/x86/launcher", out + ".new"
exe = kit + "/SM64DSLauncher.exe"
stamp = "%s %d %d" % (sys.argv[4].strip(), os.stat(exe).st_size, os.stat(exe).st_mtime_ns)
try:
    if open(out + "/made").read() == stamp: sys.exit()
except OSError: pass
shutil.rmtree(new, ignore_errors=True)
unpack = runpy.run_path(here + "/unpack.py")
unpack["main"](exe, new)
# shortcut: Avalonia and Skia as this app brought them; a launcher with others needs a newer app (natives() in unpack.py fetches them on the Frame)
for f in os.listdir(dev + "/launcher"): shutil.copy(dev + "/launcher/" + f, new)
env = {**os.environ, "LD_LIBRARY_PATH": dev + "/ssl", "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT": "1", "SM64DS_NO_VIDEO": "1"}
subprocess.run([dev + "/bin/dn", dev + "/dotnet", dev + "/launcher/hook.dll", new + "/SM64DSLauncher.Ava.dll"], env=env, check=True)
open(new + "/made", "w").write(stamp)
shutil.rmtree(out, ignore_errors=True)
os.replace(new, out)
