"""port/x86/quest/cc.py: the compiler as it stands in the app's tools (quest/dev.sh), for translate.py and mod.py"""
import os, subprocess, sys
dev = os.path.abspath(__file__).rsplit("/src/port/", 1)[0]
src, lib = dev + "/src/port", dev + "/lib/"
x86, w = src + "/x86", src + "/wasm"
jobs = int(os.environ.get("J", 6))
clang = [dev + "/usr/bin/clang", "--target=aarch64-linux-android29", "-nostdinc", "-isystem", dev + "/usr/lib/clang/include", "-isystem", dev + "/inc/aarch64-linux-android", "-isystem", dev + "/inc"]
GAME = "-fPIC -std=gnu11 -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-math-errno -ftrapping-math -O2 -w".split()                          # as build-lib.sh and mod.sh


def run(cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode: sys.exit("%s: failed (%d)\n%s" % (" ".join(cmd[-3:]), r.returncode, r.stdout[-3000:]))


def link(objs, out, more=()):
    run(clang + ["-shared", "-nostdlib", "-fuse-ld=lld", "-Wl,-z,max-page-size=16384", "-Wl,-Bsymbolic", lib + "crtbegin_so.o"] + list(objs) + list(more) +
        [lib + "libclang_rt.builtins-aarch64-android.a", "-L" + lib, "-lm", "-ldl", "-lc", lib + "crtend_so.o", "-o", out])
