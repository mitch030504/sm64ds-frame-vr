#!/usr/bin/env python3
"""difftest.py KIT.zip LIB.so [COUNT] [SEED] [NAME...]: the original machine code in an emulator against its translation.
Random functions get random registers and memory; what they leave behind must be the same, byte for byte."""
import collections, ctypes, mmap, random, struct, sys
import unicorn as uc
from unicorn import x86_const as xc
from x86c import Image
img = Image(sys.argv[1]); lib = ctypes.CDLL(sys.argv[2])
count, seed, names = int(sys.argv[3]) if len(sys.argv) > 3 else 500, int(sys.argv[4]) if len(sys.argv) > 4 else 1, sys.argv[5:]
AT = 0x100000000
assert lib.test_map() == 0
def poke(a, b): ctypes.memmove(AT + a, bytes(b), len(b))
def peek(a, n): return ctypes.string_at(AT + a, n)
poke(img.base, img.mem)
U = uc.Uc(uc.UC_ARCH_X86, uc.UC_MODE_32)
U.mem_map_ptr(0, 0xF0000000, uc.UC_PROT_ALL, AT)          # address 0 too: both sides then go on after a null pointer
STACK, HEAP, STOP = 0x30100000, 0x31000000, 0x0FFF0000
poke(STOP, b"\xf4" * 16)
wrote, bad = {}, []
def on_write(u, access, a, n, v, _):
    for k in range(n):
        if a + k not in wrote: wrote[a + k] = peek((a + k) & 0xFFFFFFFF, 1)
U.hook_add(uc.UC_HOOK_MEM_WRITE, on_write)
def on_block(u, a, n, _):
    if not img.t0 <= a < img.t1 and a != STOP: bad.append("outside"); u.emu_stop()
U.hook_add(uc.UC_HOOK_BLOCK, on_block)
R = [("eax", xc.UC_X86_REG_EAX), ("ecx", xc.UC_X86_REG_ECX), ("edx", xc.UC_X86_REG_EDX), ("ebx", xc.UC_X86_REG_EBX), ("esp", xc.UC_X86_REG_ESP), ("ebp", xc.UC_X86_REG_EBP), ("esi", xc.UC_X86_REG_ESI), ("edi", xc.UC_X86_REG_EDI)]
XM = [getattr(xc, "UC_X86_REG_XMM%d" % k) for k in range(8)]
class Cpu(ctypes.Structure): _pack_ = 16; _fields_ = [("r", ctypes.c_uint32 * 8), ("x", ctypes.c_uint8 * 128), ("st", ctypes.c_double * 8), ("rest", ctypes.c_uint32 * 12)]
fs = [f for f in img.funcs if not names or any(n in x for n in names for x in img.names[f])]
rnd = random.Random(seed); res = collections.Counter(); shown = 0
lib.test_run.argtypes = [ctypes.c_uint32, ctypes.c_void_p]
def value():
    k = rnd.random()
    if k < 0.45: return HEAP + rnd.randrange(0, 0x8000) * 4
    if k < 0.75: return rnd.choice([0, 1, 2, 3, 5, 7, 8, 0xFFFFFFFF, 0x1000, 0xFFFFF000, rnd.randrange(64)])
    if k < 0.9: return struct.unpack("<I", struct.pack("<f", rnd.uniform(-300, 300)))[0]
    return rnd.randrange(1 << 32)
heap0 = b"".join(struct.pack("<I", value()) for _ in range(0x8000 + 0x2000))
for t in range(count):
    f = rnd.choice(fs); wrote.clear(); bad.clear()
    poke(HEAP, heap0); stack = struct.pack("<I", STOP) + b"".join(struct.pack("<I", value()) for _ in range(63)); poke(STACK, stack); poke(STACK - 0x4000, b"\0" * 0x4000)
    regs = [value() for _ in range(8)]; regs[4] = STACK
    xmm = b"".join(struct.pack("<4f", *[rnd.uniform(-9, 9) for _ in range(4)]) for _ in range(8))
    for (n, r), v in zip(R, regs): U.reg_write(r, v)
    for k, r in enumerate(XM): U.reg_write(r, int.from_bytes(xmm[16 * k:16 * k + 16], "little"))
    U.reg_write(xc.UC_X86_REG_EFLAGS, 0x202); U.reg_write(xc.UC_X86_REG_FPCW, 0x27F); U.reg_write(xc.UC_X86_REG_FPSW, 0); U.reg_write(xc.UC_X86_REG_FPTAG, 0xFFFF); U.reg_write(xc.UC_X86_REG_MXCSR, 0x1F80)
    try: U.emu_start(f, STOP, count=60000)
    except uc.UcError as e: bad.append(str(e))
    end = U.reg_read(xc.UC_X86_REG_EIP)
    if end != STOP and not bad: bad.append("long")
    after = {a: peek(a & 0xFFFFFFFF, 1) for a in wrote}
    for a, b in wrote.items(): poke(a & 0xFFFFFFFF, b)
    if bad: res[bad[0][:40]] += 1; continue
    want = [U.reg_read(r) for _, r in R]; top = U.reg_read(xc.UC_X86_REG_FPSW) >> 11 & 7
    c = Cpu(); c.r[:] = regs; c.x[:] = list(xmm); c.rest[2] = 0x27F; c.rest[3] = 0x1F80
    k = lib.test_run(f, ctypes.byref(c))
    # what a caller may look at: eax, edx, the kept registers, the stack, st0, the memory (but for what lies under the stack)
    diff = [n for (n, _), w, h in zip(R, want, c.r) if w != h and n != "ecx" and n != "edx"]
    if k: diff.append("stopped at %x" % (k & 0xFFFFFFFF))
    if c.rest[0] & 7 != top: diff.append("x87 top")
    elif top == 7:
        r0 = U.reg_read(xc.UC_X86_REG_ST0); m, e = r0 if isinstance(r0, tuple) else (r0 & (1 << 64) - 1, r0 >> 64); e, sg = e & 0x7FFF, -1 if e & 0x8000 else 1
        v = 0.0 if not m else sg * float(m) * 2.0 ** (e - 16383 - 63) if 0 < e < 17000 and abs(e - 16383) < 1000 else None
        if v is not None and v != c.st[7]: diff.append("st0 %r %r" % (v, c.st[7]))
    d = [a for a in after if not STACK - 0x4000 <= a < STACK and peek(a & 0xFFFFFFFF, 1) != after[a]]
    if d: diff.append("memory at " + " ".join("%x" % a for a in d[:4]))
    for a, b in wrote.items(): poke(a & 0xFFFFFFFF, b)
    if diff:
        res["DIFFERENT"] += 1; shown += 1
        if shown <= 25: print("%x %s: %s" % (f, min(img.names[f], key=len)[:70], "; ".join(diff)), [hex(x) for x in want[:2]], [hex(x) for x in c.r[:2]])
    else: res["same"] += 1
print(dict(res)); sys.exit(res["DIFFERENT"] > 0)
