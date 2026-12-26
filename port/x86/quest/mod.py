"""port/x86/quest/mod.py: port/x86/mod.sh on Android, the same two uses:
dll  KIT APP MOD.dll      : a mod's DLL as a library for this processor, in APP/../mods/<first 16 of its sha256>/
live KIT APP IN.txt OUT.so: single functions as a mod left them in the running game's memory (mods.c)"""
import glob, hashlib, os, shutil, sys
from concurrent.futures import ThreadPoolExecutor
from cc import GAME, clang, jobs, link, run, x86

what, kit, app, given = sys.argv[1:5]


def build(part, args):
    shutil.rmtree(part, ignore_errors=True); os.makedirs(part)
    run([sys.executable, x86 + "/x86c.py", kit, part] + args)

    def one(c): run(clang + GAME + ["-fvisibility=hidden", "-I" + x86, "-I" + part, "-c", c, "-o", c + ".o"]); return c + ".o"
    with ThreadPoolExecutor(jobs) as pool: link(pool.map(one, sorted(glob.glob(glob.escape(part) + "/*.c"))), part + "/mod.so", [app + "/game.so"])     # by name: Android does not look for the game's functions in what is loaded


if what == "dll":
    every = os.path.dirname(os.path.abspath(app)) + "/mods"
    with open(given, "rb") as f: to = every + "/" + hashlib.file_digest(f, "sha256").hexdigest()[:16]
    if os.path.exists(to + "/mod.so"): sys.exit()
    used = {open(b).read().strip() for b in glob.glob(glob.escape(every) + "/*/base")}
    base = next((b for b in (hex(0x20000000 + n * 0x400000) for n in range(256)) if b not in used), None)       # each its own 4 MB, always the same
    if not base: sys.exit("too many mods")
    build(to + ".part", ["--dll", given, "--base", base, "--per", "60", "-j", str(jobs)])
    if os.path.getsize(to + ".part/image.bin") > 0x400000: sys.exit("the mod is too large")
    open(to + ".part/base", "w").write(base)
    for f in glob.glob(glob.escape(to) + ".part/*.[co]"): os.remove(f)
    os.replace(to + ".part", to)
else:
    out = sys.argv[5]
    build(out + ".part", ["--live", given, "--game", app, "-j", "1"])
    os.replace(out + ".part/mod.so", out); shutil.rmtree(out + ".part")
