#!/usr/bin/env python3
"""unpack.py SM64DSLauncher.exe OUT [CACHE]: Tango's launcher made ready for .NET on ARM Linux. With CACHE also its two drawing libraries, from NuGet.

The launcher is a .NET program in one file, written with Avalonia, which also draws on Linux. This takes its own parts out of that file (what
belongs to Windows comes from .NET's own Linux version instead) and marks them as ARM64: they hold no processor code, only the mark says x64."""
import io, json, os, re, struct, sys, urllib.request, zipfile, zlib

MARK = bytes.fromhex("8b1202b96a612038727b930214d7a03213f5b9e6efae3318ee3b2dce24b36aae")   # stands behind the place of the list of files
OWN = ("SM64DSLauncher.", "Avalonia", "SkiaSharp", "HarfBuzzSharp", "NVorbis", "MicroCom", "Tmds.DBus", "BouncyCastle")


def entries(d):
    """(name, bytes) of all files in a single-file .NET program"""
    at = d.find(MARK)
    if at < 8: raise SystemExit("not a .NET program in one file")
    p = struct.unpack_from("<q", d, at - 8)[0]
    if not 0 < p < len(d) - 12: raise SystemExit("the list of files is not where it should be")
    major, _, n = struct.unpack_from("<IIi", d, p); p += 12

    def text(p):
        size = shift = 0
        while True:
            b = d[p]; p += 1; size |= (b & 127) << shift; shift += 7
            if b < 128: return d[p:p + size].decode(), p + size
    if major < 2 or not 0 < n < 10000: raise SystemExit(f"a list of files this does not know ({major}, {n})")
    _, p = text(p); p += 16 + 16 + 8                      # the id, where deps.json and runtimeconfig.json are, flags
    for _ in range(n):
        off, size, packed = struct.unpack_from("<qqq" if major >= 6 else "<qq8x", d, p)[:3] if major >= 6 else (*struct.unpack_from("<qq", d, p), 0)
        p += (24 if major >= 6 else 16) + 1
        name, p = text(p)
        yield name, (zlib.decompress(d[off:off + packed], -15) if packed else d[off:off + size])


def arm(b):
    e = struct.unpack_from("<I", b, 60)[0]
    return b[:e + 4] + struct.pack("<H", 0xAA64) + b[e + 6:] if struct.unpack_from("<H", b, e + 4)[0] == 0x8664 else b


def natives(deps, out, cache):
    """libSkiaSharp.so and libHarfBuzzSharp.so in exactly the versions the launcher was built with"""
    for name in ("SkiaSharp", "HarfBuzzSharp"):
        v = re.search(rf'"{name}/([0-9][0-9A-Za-z.-]*)"', deps).group(1); pkg = f"{name}.NativeAssets.Linux".lower(); keep = os.path.join(cache, f"{pkg}.{v}.nupkg")
        if not os.path.exists(keep):
            os.makedirs(cache, exist_ok=True)
            with urllib.request.urlopen(f"https://api.nuget.org/v3-flatcontainer/{pkg}/{v}/{pkg}.{v}.nupkg", timeout=60) as r: b = r.read()
            zipfile.ZipFile(io.BytesIO(b)).testzip()
            with open(keep + ".part", "wb") as f: f.write(b)
            os.replace(keep + ".part", keep)
        with open(os.path.join(out, f"lib{name}.so"), "wb") as f: f.write(zipfile.ZipFile(keep).read(f"runtimes/linux-arm64/native/lib{name}.so"))


def main(exe, out, cache=None):
    os.makedirs(out, exist_ok=True); n = 0; deps = ""
    for name, b in entries(open(exe, "rb").read()):
        if name.endswith(".deps.json"): deps = b.decode()
        base = os.path.basename(name.replace("\\", "/"))
        if "/" in name or not base.startswith(OWN) or ".Win32" in base or not base.endswith((".dll", ".runtimeconfig.json")):
            if base != "Avalonia.Win32.dll": continue                                      # Avalonia.Desktop names it, also on Linux
        if base.endswith(".dll"): b = arm(b)
        else:
            j = json.loads(b); o = j["runtimeOptions"]; have = o.pop("includedFrameworks", [])
            o["framework"] = dict(name="Microsoft.NETCore.App", version=next((f["version"] for f in have if f["name"] == "Microsoft.NETCore.App"), "10.0.0"))
            b = json.dumps(j, indent=2).encode()
        with open(os.path.join(out, base), "wb") as f: f.write(b)
        n += 1
    if not os.path.exists(os.path.join(out, "SM64DSLauncher.Ava.dll")): raise SystemExit("the launcher itself is not in there")
    if cache: natives(deps, out, cache)
    print(n, "files")


if __name__ == "__main__": main(*sys.argv[1:4])
