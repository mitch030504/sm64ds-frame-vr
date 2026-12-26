"""port/x86/quest/translate.py DEV KIT OUT: on Android: the game for the walk_window.exe in the folder KIT, translated and built in OUT.part; OUT appears when all of it worked.
DEV is what quest/dev.sh packed: usr (clang, lld, Python, capstone), inc, lib, src, spv. DEV/game.id says which DEV that is: another one, or another walk_window.exe, and the game is made anew. Goes on where it was stopped. A line "at N of M" for each file done."""
import os, shutil, sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from cc import GAME, clang, dev, jobs, lib, link, run, src, w, x86

kit, out = (os.path.abspath(p) for p in sys.argv[2:4])
part = out + ".part"
GAME = GAME + ["-fsemantic-interposition", "-fpatchable-function-entry=4"]
OURS = ["-std=gnu11", "-O2", "-g1", "-w", "-fPIC", "-D_GNU_SOURCE", "-DHOST_FRAME", "-DCURL_STATICLIB", "-include", x86 + "/quest/sound.h"] + ["-I" + d for d in (
    x86, part, x86 + "/host", dev + "/spv", w + "/host_common", w + "/host_linux", w + "/host_frame", src + "/third_party/stb", dev + "/src/openxr")]


def build(job):
    path, flags = job
    o = part + "/obj/" + os.path.basename(path)[:-2] + ".o"
    if not os.path.exists(o) or os.path.getmtime(o) < os.path.getmtime(path):
        run(clang + flags + ["-c", path, "-o", o + ".new"])
        os.replace(o + ".new", o)
    return o


def made(d):
    try: return open(d + "/made").read()
    except OSError: return None


exe = os.stat(kit + "/walk_window.exe")
stamp = "%s %d %d" % (open(dev + "/game.id").read().strip(), exe.st_size, exe.st_mtime_ns)
if made(out) == stamp: sys.exit()
if made(part) != stamp: shutil.rmtree(part, ignore_errors=True)
os.makedirs(part + "/obj", exist_ok=True)
open(part + "/made", "w").write(stamp)
if not os.path.exists(part + "/translated"):
    run([sys.executable, x86 + "/x86c.py", kit, part, "-j", str(jobs)])
    open(part + "/translated", "w").close()
todo = [(part + "/" + f, GAME + ["-I" + x86, "-I" + part]) for f in sorted(os.listdir(part)) if f.endswith(".c")]
todo += [(p, OURS) for p in ["%s/%s.c" % (x86, n) for n in "cpu win win_file win_net win_ui mods host vr_game quest/sound quest/clip".split()] +
         ["%s/host_frame/%s.c" % (w, n) for n in "vr vr_view moves gx_vk xr keys".split()] + [w + "/host_linux/port_sdl.c", w + "/host_common/testaid.c"]]
with ThreadPoolExecutor(jobs) as pool:
    made_of = [pool.submit(build, t) for t in todo]
    for n, _ in enumerate(as_completed(made_of), 1): print("at %d of %d" % (n, len(todo)), flush=True)
objs = [o.result() for o in made_of]
link(objs, part + "/game.so", ["-Wl,-z,defs", "-Wl,-soname,game.so"] + [lib + n for n in "libSDL2.a libcurl.a libssl.a libcrypto.a libc++_static.a libc++abi.a libunwind.a".split()] +
     "-L{} -lvulkan -landroid -llog -lOpenSLES -laaudio -lz -lGLESv1_CM -lGLESv2".format(lib).split())
shutil.rmtree(part + "/obj"); os.remove(part + "/translated")
for f in os.listdir(part):
    if f.endswith((".c", ".h")) and f != "funcs.h": os.remove(part + "/" + f)          # x86c.py --live reads that one (mod.py)
shutil.rmtree(out, ignore_errors=True)
os.replace(part, out)
shutil.rmtree(os.path.dirname(out) + "/mods", ignore_errors=True)          # mods that are programs: this translator makes them anew (mod.py)
print("done", flush=True)
