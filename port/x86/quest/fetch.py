"""port/x86/quest/fetch.py KIT OUTSIDE: Tango's newest release from tangos.dev, checked, as the folder KIT, if there is none yet; and the player's own cartridge dump (.nds, European) out of
the folder OUTSIDE, which a PC can reach, into KIT. 3: there is no dump. As launcher/install.sh on the Frame"""
import hashlib, json, os, shutil, sys, urllib.request, zipfile

kit, outside = sys.argv[1:3]
new, got = kit + ".new", kit + ".zip"


def get(url, f=None):
    with urllib.request.urlopen(url, timeout=60) as r:
        if not f: return r.read()
        size, have = int(r.headers.get("Content-Length") or 0), 0
        while part := r.read(1 << 20):
            f.write(part); have += len(part)
            print("at %d of %d" % (have >> 20, size >> 20), flush=True)
        if size and have != size: sys.exit("the connection broke off")


def release():
    m = json.loads(get("https://tangos.dev/port/manifest.json"))
    if not m["zipUrl"].startswith("https://tangos.dev/"): sys.exit("the release is not on tangos.dev?")
    with open(got, "w+b") as f:
        get(m["zipUrl"], f)
        f.seek(0)
        if hashlib.file_digest(f, "sha256").hexdigest() != m["sha256"].strip().lower(): sys.exit("the release is not what it should be")
    shutil.rmtree(new, ignore_errors=True)
    with zipfile.ZipFile(got) as z:
        for i in z.infolist():
            name = i.filename.replace("\\", "/")
            if name.startswith("/") or ".." in name.split("/"): sys.exit("a strange name in the release: " + name)
            p = os.path.join(new, name)
            os.makedirs(p if name.endswith("/") else os.path.dirname(p), exist_ok=True)
            if not name.endswith("/"):
                with z.open(i) as a, open(p, "wb") as b: shutil.copyfileobj(a, b)
    os.remove(got)
    os.replace(new, kit)


def european(p):
    with open(p, "rb") as f: return f.read(16)[12:] == b"ASMP"


if not os.path.exists(kit + "/walk_window.exe"): release()
place = kit + "/PLACE YOUR ROM HERE"
if os.path.isdir(kit + "/extracted/dsd") or os.path.isdir(place) and any(n.lower().endswith(".nds") for n in os.listdir(place)): sys.exit()
for n in sorted(os.listdir(outside)):
    if n.lower().endswith(".nds") and european(os.path.join(outside, n)):
        os.makedirs(place, exist_ok=True)
        shutil.copyfile(os.path.join(outside, n), place + "/part"); os.replace(place + "/part", place + "/" + n)
        sys.exit()
sys.exit(3)
