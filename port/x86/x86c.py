#!/usr/bin/env python3
"""x86c.py KIT.zip OUTDIR [-j N] [--only NAME...]: walk_window.exe of an official release as C.
x86c.py KIT OUTDIR --dll MOD.dll --base ADDRESS: the same for the DLL of a mod, moved to that address.
x86c.py KIT OUTDIR --live FILE --game DIR: single functions as the running program's memory has them now (a mod changed them); DIR is the translated game.

Every function of the program becomes a C function `void f_ADDRESS(Cpu *c)`. walk_window.symtab, which ships beside the
program, says where they start; from there the code is followed jump by jump, so tables between the functions are never taken
for code. The program's memory is one 4 GB area (cpu.h, L32 and friends), its registers are C variables inside a function and
in *c between functions. What it does with the flags is worked out here: only those somebody looks at are computed.
An instruction that is not known becomes a trap(): the program stops there, with the address, if it ever gets that far."""
import argparse, bisect, collections, multiprocessing as mp, os, re, struct, sys, zipfile
import capstone
from capstone import x86 as X

REG32 = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"]
SUB = {}
for r, w, l, h in (("eax", "ax", "al", "ah"), ("ecx", "cx", "cl", "ch"), ("edx", "dx", "dl", "dh"), ("ebx", "bx", "bl", "bh")):
    SUB[w] = (r, 2, 0); SUB[l] = (r, 1, 0); SUB[h] = (r, 1, 8)
for r, w in (("esp", "sp"), ("ebp", "bp"), ("esi", "si"), ("edi", "di")): SUB[w] = (r, 2, 0)
U = {1: "u8", 2: "u16", 4: "u32", 8: "u64"}
I = {1: "i8", 2: "i16", 4: "i32", 8: "i64"}
ALL = frozenset("CZSOP")
SEG = {"cs": "0x23u", "ds": "0x2Bu", "es": "0x2Bu", "ss": "0x2Bu", "fs": "0x53u", "gs": "0x2Bu"}   # as 32-bit programs see them on Windows

class Image:
    def __init__(self, kit):
        read = zipfile.ZipFile(kit).read if os.path.isfile(kit) else lambda n: open(os.path.join(kit, n), "rb").read()      # Tango's zip, or the folder it was unpacked to
        self.load(read("walk_window.exe"))
        self.names = {}
        for l in read("walk_window.symtab").decode("latin1").splitlines():
            p = l.split("\t")
            if len(p) == 2 and not l.startswith("#"): self.names.setdefault(int(p[1], 16), []).append(p[0])
        # $LN12 is a label inside a function, a case of a switch: only names of whole functions count
        by = lambda *l: {a for a, n in self.names.items() if any(re.fullmatch(p, x) for p in l for x in n)}
        self.prologs = by(r"__SEH_prolog4.*", r"__EH_prolog.*")
        self.jumpers = by(r"\?_JumpToContinuation@@.*", r"@_EH4_TransferToHandler@8")     # end in the middle of a function that is waiting further up
        g0, g1 = by("_os_arena_game_code_lo"), by("_os_arena_game_code_hi")
        self.game = (min(g0), min(g1)) if g0 and g1 else (0, 0)
        self.hooks, self.patched, self.data = {}, set(), {}
        self.funcs = sorted(a for a, n in self.names.items() if self.t0 <= a < self.t1 and not all(x.startswith("$LN") for x in n))
        self.more, self.known = [], None                     # --live: pieces of code outside the program; the functions the game has
    def load(self, exe, base=None):
        pe = struct.unpack_from("<I", exe, 0x3c)[0]
        n = struct.unpack_from("<H", exe, pe + 6)[0]
        opt = pe + 24
        self.entry, self.base = struct.unpack_from("<I", exe, opt + 16)[0], struct.unpack_from("<I", exe, opt + 28)[0]
        self.entry += self.base
        self.size = struct.unpack_from("<I", exe, opt + 56)[0]
        secs = opt + struct.unpack_from("<H", exe, pe + 20)[0]
        self.mem = bytearray(self.size)
        hdr = struct.unpack_from("<I", exe, opt + 60)[0]
        self.mem[:hdr] = exe[:hdr]
        self.secs = []
        for i in range(n):
            nm, vs, va, rs, rp = struct.unpack_from("<8sIIII", exe, secs + 40 * i)
            k = min(rs, vs)
            self.mem[va:va + k] = exe[rp:rp + k]
            self.secs.append((nm.rstrip(b"\0").decode(), self.base + va, vs))
        self.dirs = [struct.unpack_from("<II", exe, opt + 96 + 8 * i) for i in range(16)]
        self.t0, self.t1 = self.secs[0][1], self.secs[0][1] + self.secs[0][2]
        if base is None: return
        at, end = self.dirs[5]; end += at; by, self.base = base - self.base, base      # moved: every absolute address in it is in this table
        self.moved = []
        while at < end:
            page, n = struct.unpack_from("<II", self.mem, at)
            if n < 8: break
            for e in struct.unpack_from("<%dH" % ((n - 8) // 2), self.mem, at + 8):
                if e >> 12 == 3: q = page + (e & 4095); struct.pack_into("<I", self.mem, q, (struct.unpack_from("<I", self.mem, q)[0] + by) & 0xFFFFFFFF); self.moved.append(q)
                elif e >> 12: raise SystemExit("a kind of address in the DLL that is not known: %d" % (e >> 12))
            at += n
        self.entry += by; self.t0 += by; self.t1 += by; self.secs = [(n, a + by, z) for n, a, z in self.secs]
    def dll(self, exe, base):
        """from now on this is a mod's DLL. It has no names; the C library's two odd kinds of functions are found by their looks in the game"""
        odd = [(kind, bytes(self.code(a, 24))) for kind in ("prologs", "jumpers") for a in getattr(self, kind) if self.t0 <= a < self.t1]
        lo, hi = self.base, self.base + self.size
        self.load(exe, base)
        if struct.unpack_from("<H", exe, struct.unpack_from("<I", exe, 0x3c)[0] + 4)[0] != 0x14C or not self.dirs[5][1]: raise SystemExit("not a 32-bit DLL that can be moved")
        text = bytes(self.mem[self.t0 - self.base:self.t1 - self.base]); self.prologs, self.jumpers = set(), set()
        for kind, b in odd:                                  # an address in it is another one here, and so is how far a call goes: only the part before
            r = b"".join(re.escape(b[i:i + 1]) if not any(lo <= struct.unpack_from("<I", b, j)[0] < hi for j in range(max(0, i - 3), min(i, 20) + 1)) else b"[\\s\\S]" for i in range(16))
            getattr(self, kind).update(self.t0 + m.start() for m in re.finditer(r, text))
        out = struct.unpack_from("<10I", self.mem, self.dirs[0][0]) if self.dirs[0][1] else (0,) * 10
        ends = {self.base + struct.unpack_from("<I", self.mem, out[7] + 4 * k)[0] for k in range(out[5])}
        self.names, self.funcs, self.hooks, self.patched, self.data, self.game = {}, sorted(a for a in ends if self.t0 <= a < self.t1), {}, set(), {}, (0, 0)
    def live(self, path, game):
        """FILE: `m ADDRESS HEX` what stands in memory there, `f ADDRESS` make this function"""
        want = []
        for l in open(path):
            l = l.split()
            if l[0] == "f": want.append(int(l[1], 16)); continue
            a, b = int(l[1], 16), bytes.fromhex(l[2])
            if self.inside(a): self.mem[a - self.base:a - self.base + len(b)] = b
            else: self.more.append((a, b))
        self.known = {int(x, 16) for x in re.findall(r"void f_(\w+)\(", open(os.path.join(game, "funcs.h")).read())}
        self.hooks, self.patched = {}, set()
        return want
    def lists(self, path):
        """hooks.txt: `hook ALIAS NAME`: our own code may take this function's place; `patch NAME`: the program writes a jump over its start"""
        at = {x: a for a, n in self.names.items() for x in n}
        for l in open(path):
            l = l.split("#")[0].split()
            if not l: continue
            if l[-1] not in at: print("hooks.txt: %s is not in this release" % l[-1], file=sys.stderr); continue
            if l[0] == "hook": self.hooks[at[l[-1]]] = l[1]
            elif l[0] == "data": self.data[l[1]] = at[l[-1]]
            else: self.patched.add(at[l[-1]])
    def u32(self, a): return struct.unpack_from("<I", self.mem, a - self.base)[0]
    def code(self, a, n):
        for at, b in self.more:
            if at <= a < at + len(b): return b[a - at:a - at + n]
        return bytes(self.mem[a - self.base:a - self.base + n]) if self.inside(a) else b""
    def ours(self, a): return self.t0 <= a < self.t1 or any(at <= a < at + len(b) for at, b in self.more)
    def inside(self, a): return self.base <= a < self.base + self.size

# ---------------------------------------------------------------- what an instruction does to the flags: (reads, writes)
CC = {"o": "O", "no": "O", "b": "C", "ae": "C", "e": "Z", "ne": "Z", "be": "CZ", "a": "CZ", "s": "S", "ns": "S", "p": "P", "np": "P",
      "l": "SO", "ge": "SO", "le": "SOZ", "g": "SOZ"}
WRITES_ALL = set("add sub cmp and or xor test neg adc sbb imul mul comiss comisd ucomiss ucomisd cmpxchg xadd sahf popfd bsf bsr tzcnt lzcnt shld shrd fucomi fucompi fcomi fcompi fucomip fcomip ptest bt bts btr btc cmpsb cmpsw cmpsd scasb scasw scasd".split())
def flags(ins):
    m = ins.mnemonic.replace("lock ", "")
    rep = m.startswith("rep")
    if rep: m = m.split(" ")[1]
    if m[0] == "j" and m[1:] in CC: return CC[m[1:]], ""
    if m.startswith("cmov"): return CC.get(m[4:], "CZSOP"), ""
    if m.startswith("fcmov"): return "CZP", ""
    if m.startswith("set") and m[3:] in CC: return CC[m[3:]], ""
    if m in ("adc", "sbb"): return "C", "CZSOP"
    if m in ("rcl", "rcr"): return "C", "CO"
    if m in ("rol", "ror"): return "CO", "CO"            # unchanged for a count of 0
    if m in ("shl", "sal", "shr", "sar", "shld", "shrd"):
        n = ins.operands[-1]
        if n.type == X.X86_OP_IMM: return ("CZSOP", "") if not n.imm & 31 else ("", "CZSOP")
        return "CZSOP", "CZSOP"
    if m in ("inc", "dec"): return "", "ZSOP"
    if m == "lahf" or m == "pushfd": return "CZSOP" if m == "pushfd" else "CZSP", ""
    if m in ("stc", "clc"): return "", "C"
    if m == "cmc": return "C", "C"
    if m == "sahf": return "", "CZSP"
    if m in ("cmpsd",) and ins.operands and ins.operands[0].type == X.X86_OP_REG and ins.reg_name(ins.operands[0].reg).startswith("xmm"): return "", ""
    if rep and m[:4] in ("cmps", "scas"): return "CZSOP", "CZSOP"
    if m in WRITES_ALL: return "", "CZSOP"
    return "", ""

class Fn:
    """one function: found by following its jumps, then written out"""
    def __init__(self, img, md, start, starts):
        self.img, self.md, self.start, self.starts = img, md, start, starts
        self.ins, self.jumps, self.tables, self.leaders, self.calls = {}, {}, {}, {start}, set()
        self.eh = False                                      # puts up an exception handler: a throw can come back into it
        self.follow()
        if start in img.prologs or start in img.jumpers: self.eh = False

    def one(self, a):
        for i in self.md.disasm(self.img.code(a, 16), a, 1): return i
        return None

    def table(self, ins):
        """the targets of `jmp [reg*4 + table]`"""
        o = ins.operands[0]
        if o.type != X.X86_OP_MEM or o.mem.scale != 4 or not o.mem.index or o.mem.base: return None
        t = o.mem.disp & 0xFFFFFFFF
        out = []
        while self.img.inside(t) and len(out) < 1024:
            if out and any(t == x for x in out): break       # the code after the table
            v = self.img.u32(t)
            if not self.img.t0 <= v < self.img.t1 or abs(v - ins.address) > 0x20000: break
            out.append(v); t += 4
        # an entry that is another function's start is the next table's or code read as a number: tables stay inside
        return out or None

    def follow(self):
        todo = [self.start]
        while todo:
            a = todo.pop()
            while a not in self.ins:
                i = self.one(a)
                if i is None: self.ins[a] = None; break
                self.ins[a] = i
                m, nxt = i.mnemonic, a + i.size
                if m.startswith("bnd "): m = m[4:]
                if m in ("mov", "push") and i.operands[-1].type == X.X86_OP_IMM and self.img.t0 <= i.operands[-1].imm & 0xFFFFFFFF < self.img.t1: self.calls.add(i.operands[-1].imm & 0xFFFFFFFF)   # where a catch goes on, a function's address
                if m == "mov" and i.operands[0].type == X.X86_OP_MEM and i.operands[0].mem.segment == X.X86_REG_FS and not i.operands[0].mem.base and i.operands[0].mem.disp == 0: self.eh = True
                if m == "jmp":
                    o = i.operands[0]
                    if o.type == X.X86_OP_IMM:
                        t = o.imm & 0xFFFFFFFF
                        if t in self.starts and t != self.start: self.jumps[a] = ("tail", t)
                        elif not self.img.ours(t): self.jumps[a] = ("away", t)
                        else: self.jumps[a] = ("goto", t); self.leaders.add(t); todo.append(t)
                    else:
                        t = self.table(i)
                        if t:
                            t = [x for x in t if x not in self.starts or x == self.start] or t
                            self.tables[a] = t; self.jumps[a] = ("table", t)
                            for x in set(t): self.leaders.add(x); todo.append(x)
                        else: self.jumps[a] = ("itail", None)
                    break
                if m[0] == "j" or m in ("loop", "loope", "loopne"):
                    t = i.operands[0].imm & 0xFFFFFFFF
                    if (t in self.starts and t != self.start) or not self.img.ours(t): self.jumps[a] = ("ctail", t)
                    else: self.jumps[a] = ("cond", t); self.leaders.add(t); todo.append(t)
                    self.leaders.add(nxt)
                elif m == "call" and i.operands[0].type == X.X86_OP_IMM:
                    t = i.operands[0].imm & 0xFFFFFFFF; self.calls.add(t)
                    if t in self.img.prologs: self.eh = True
                elif m in ("ret", "retf", "int3", "ud2", "hlt", "iretd"): break
                elif m == "int" and i.operands[0].imm == 0x29: break
                a = nxt
                if a in self.starts and a != self.start:     # falls into the next function
                    self.jumps[i.address] = self.jumps.get(i.address) or ("fall", a)
                    if self.jumps[i.address][0] != "fall": self.jumps[i.address] = self.jumps[i.address] + (a,)
                    break

    # ------------------------------------------------------------ blocks and which flags are looked at later
    def blocks(self):
        order = sorted(self.ins)
        for a, b in zip(order, order[1:]):                  # code read in two ways: go on where the instruction ends
            if self.ins[a] is not None and b != a + self.ins[a].size in self.ins: self.leaders.add(a + self.ins[a].size)
        self.block, cur = {}, None
        for k, a in enumerate(order):
            prev = order[k - 1] if k else None
            if cur is None or a in self.leaders or prev is None or self.ins[prev] is None or prev + self.ins[prev].size != a or prev in self.jumps: cur = a; self.block[cur] = []
            self.block[cur].append(a)
        self.succ = {}
        for b, l in self.block.items():
            a = l[-1]; i = self.ins[a]; j = self.jumps.get(a); s = []
            if i is not None:
                n = a + i.size
                if j is None: s = [n] if n in self.ins and i.mnemonic not in ("ret", "int3", "ud2", "hlt") else []
                elif j[0] == "goto": s = [j[1]]
                elif j[0] == "table": s = list(set(j[1]))
                elif j[0] in ("cond", "ctail"): s = ([j[1]] if j[0] == "cond" else []) + ([n] if n in self.ins and len(j) < 3 else [])
            self.succ[b] = s
        rw = {}
        for b, l in self.block.items():
            need, kill = set(), set()
            for a in l:
                if self.ins[a] is None: continue
                r, w = flags(self.ins[a]); need |= set(r) - kill; kill |= set(w)
            rw[b] = (need, kill)
        self.live = {b: set() for b in self.block}          # flags looked at after the block's end
        change = True
        while change:
            change = False
            for b in sorted(self.block, reverse=True):
                out = set()
                for s in self.succ[b]:
                    if s in rw: out |= rw[s][0] | (self.live[s] - rw[s][1])
                if out != self.live[b]: self.live[b] = out; change = True

    # ------------------------------------------------------------ operands
    def rn(self, r): return self.md.reg_name(r)
    def addr(self, o):
        m = o.mem; p = []
        if any(r and self.rn(r) not in REG32 for r in (m.base, m.index)): raise NotImplementedError
        if m.base: p.append(self.rn(m.base))
        if m.index: p.append("%s*%du" % (self.rn(m.index), m.scale) if m.scale > 1 else self.rn(m.index))
        d = m.disp & 0xFFFFFFFF
        if d or not p: p.append("0x%xu" % d)
        a = " + ".join(p)
        if m.segment == X.X86_REG_FS: a = "c->fs + " + a
        elif m.segment == X.X86_REG_GS: a = "0 * (" + a + ")"
        for r in (m.base, m.index):
            if r: self.uses.add(self.rn(r))
        return a
    def get(self, o, size=None):
        n = size or o.size
        if o.type == X.X86_OP_IMM: return "0x%xu" % (o.imm & ((1 << 8 * n) - 1))
        if o.type == X.X86_OP_MEM: return "L%d(%s)" % (8 * n, self.addr(o))
        r = self.rn(o.reg)
        if r in SUB:
            f, k, s = SUB[r]; self.uses.add(f)
            return "(u8)(%s >> 8)" % f if s else "(%s)%s" % (U[k], f)
        if r in SEG: return SEG[r]
        if r not in REG32 and r[:3] != "xmm": raise NotImplementedError
        self.uses.add(r)
        return r
    def put(self, o, v):
        if o.type == X.X86_OP_MEM: return "S%d(%s, %s);" % (8 * o.size, self.addr(o), v)
        r = self.rn(o.reg)
        if r in SUB:
            f, k, s = SUB[r]; self.uses.add(f); self.sets.add(f)
            if k == 2: return "%s = (%s & 0xFFFF0000u) | (u16)(%s);" % (f, f, v)
            return "%s = (%s & 0x%xu) | (u32)(u8)(%s)%s;" % (f, f, 0xFFFF00FF if s else 0xFFFFFF00, v, " << 8" if s else "")
        if r not in REG32: raise NotImplementedError
        self.uses.add(r); self.sets.add(r)
        return "%s = %s;" % (r, v)
    def isx(self, o): return o.type == X.X86_OP_REG and self.rn(o.reg).startswith("xmm")
    def isy(self, o): return o.type == X.X86_OP_REG and self.rn(o.reg)[:3] in ("ymm", "zmm")

    # ------------------------------------------------------------ conditions, from what set the flags last
    def flag(self, f, s):
        """one flag as an expression; s: (kind, size) of the setter whose operands are in fa, fb, fr, or None: in its variable"""
        if s is None: return {"C": "cf", "Z": "zf", "S": "sf", "O": "of", "P": "pf"}[f]
        k, n = s; u, i = U.get(n), I.get(n)
        if k == "fcmp": return {"C": "!(xa >= xb)", "Z": "!(xa < xb || xa > xb)", "S": "0", "O": "0", "P": "(xa != xa || xb != xb)"}[f]
        if f == "Z": return "((%s)fr == 0)" % u
        if f == "S": return "((%s)fr < 0)" % i
        if f == "P": return "parity(fr)"
        if k == "sub": return "((%s)fa < (%s)fb)" % (u, u) if f == "C" else "((%s)((fa ^ fb) & (fa ^ fr)) < 0)" % i
        if k == "add": return "((%s)fr < (%s)fa)" % (u, u) if f == "C" else "((%s)((fa ^ fr) & (fb ^ fr)) < 0)" % i
        if k == "logic": return "0"
        if k == "inc": return "cf" if f == "C" else "((%s)fr == (%s)0x%xu)" % (u, u, 1 << (8 * n - 1))
        if k == "dec": return "cf" if f == "C" else "((%s)fr == (%s)0x%xu)" % (u, u, (1 << (8 * n - 1)) - 1)
        raise KeyError(k)
    def cond(self, cc, s):
        F = lambda f: self.flag(f, s)
        neg = {"no": "o", "ae": "b", "ne": "e", "a": "be", "ns": "s", "np": "p", "ge": "l", "g": "le"}
        if s:
            k, n = s
            if k == "sub":
                op = {"e": "==", "ne": "!=", "b": "<", "ae": ">=", "be": "<=", "a": ">", "l": "<", "ge": ">=", "le": "<=", "g": ">"}.get(cc)
                if op: t = I[n] if cc in ("l", "ge", "le", "g") else U[n]; return "(%s)fa %s (%s)fb" % (t, op, t)
            if k == "logic":
                op = {"l": "< 0", "ge": ">= 0", "le": "<= 0", "g": "> 0"}.get(cc)
                if op: return "(%s)fr %s" % (I[n], op)
            if k == "fcmp":
                op = {"a": "xa > xb", "ae": "xa >= xb", "b": "!(xa >= xb)", "be": "!(xa > xb)"}.get(cc)
                if op: return op
        if cc in neg: return "!(%s)" % self.cond(neg[cc], s)
        return {"o": F("O"), "b": F("C"), "e": F("Z"), "be": "%s || %s" % (F("C"), F("Z")), "s": F("S"), "p": F("P"), "l": "%s != %s" % (F("S"), F("O")),
                "le": "%s || %s != %s" % (F("Z"), F("S"), F("O"))}[cc]

    # ------------------------------------------------------------ the C text
    def text(self):
        self.blocks()
        self.uses, self.sets, body = {"esp"}, {"esp"}, []
        for b in sorted(self.block):
            body.append(" L_%x:;" % b)
            self.write_block(b, body)
        t = "\n".join(body)                                  # a jump into nothing: only in data taken for code
        body += [" L_%s: trap(c, 0x%su);" % (x, x) for x in sorted(set(re.findall(r"goto L_(\w+);", t)) - set(re.findall(r"^ L_(\w+):;", t, re.M)))]
        regs = [r for r in REG32 if r in self.uses | self.sets]
        xmm = sorted(r for r in self.uses | self.sets if r.startswith("xmm"))
        names = self.img.names.get(self.start, ["?"])
        hook = self.start in self.img.hooks
        out = ["/* %s */" % min(names, key=len).replace("*/", "* /")]
        if hook: out.append("__attribute__((weak)) void f_%x(Cpu *c) { o_%x(c); }" % (self.start, self.start))
        out += ["void %s_%x(Cpu *c)" % ("o" if hook else "f", self.start), "{"]
        if self.start in self.img.patched: out.append("    if (L8(0x%xu) == 0xE9) { icall(c, 0x%xu + L32(0x%xu)); return; }" % (self.start, self.start + 5, self.start + 1))
        if self.eh:                                          # the variables below are not looked at again after a throw
            out.append("    Eh eh_; eh_.prev = c->eh; eh_.esp = c->esp; c->eh = &eh_;")
            out.append("    if (_setjmp(eh_.buf)) { eh_go(c); c->eh = c->eh->prev; return; }")
            body = [re.sub(r"\breturn;", "{ c->eh = eh_.prev; return; }", l) for l in body]
        out.append("    u32 " + ", ".join("%s = c->%s" % (r, r) for r in regs) + ";")
        if xmm: out.append("    V " + ", ".join("%s = c->%s" % (r, r) for r in xmm) + ";")
        out.append("    u32 fa = 0, fb = 0, fr = 0; int cf = 0, zf = 0, sf = 0, of = 0, pf = 0; double xa = 0, xb = 0; (void)fa; (void)fb; (void)fr; (void)cf; (void)zf; (void)sf; (void)of; (void)pf; (void)xa; (void)xb;")
        save = " ".join("c->%s = %s;" % (r, r) for r in regs) + " " + " ".join("c->%s = %s;" % (r, r) for r in xmm)
        load = " ".join("%s = c->%s;" % (r, r) for r in regs) + " " + " ".join("%s = c->%s;" % (r, r) for r in xmm)
        out.append("#define SAVE " + save); out.append("#define LOAD " + load)
        if self.start != min(self.block): out.append("    goto L_%x;" % self.start)
        out += body
        out += ["#undef SAVE", "#undef LOAD", "}"]
        return "\n".join(out)

    def to(self, t): return "f_%x(c);" % t if self.img.t0 <= t < self.img.t1 and (self.img.known is None or t in self.img.known) else "icall(c, 0x%xu);" % t

    def write_block(self, b, body):
        l = self.block[b]
        # the flags somebody looks at after each instruction
        need, after = set(self.live[b]), {}
        for a in reversed(l):
            after[a] = set(need)
            if self.ins[a] is not None:
                r, w = flags(self.ins[a]); need = (need - set(w)) | set(r)
        # and whether they have to be in variables: after the block's end, or after something that sets only some
        self.cur = None
        for k, a in enumerate(l):
            i = self.ins[a]
            if i is None: body.append("    trap(c, 0x%xu);" % a); return
            tail = set(self.live[b])
            for x in l[k + 1:]:
                if self.ins[x] is not None: tail -= set(flags(self.ins[x])[1])
            self.need, self.out = after[a], tail             # looked at later, of these beyond the block
            try: s = self.write(i, l, k)
            except (KeyError, NotImplementedError, IndexError) as e: s = ["trap(c, 0x%xu); /* %s %s */" % (a, i.mnemonic, i.op_str)]; self.odd[i.mnemonic] += 1; self.cur = None
            if s: body.append("    " + " ".join(s))
        a = l[-1]; j = self.jumps.get(a); n = a + self.ins[a].size
        end = self.ins[a].mnemonic
        if j is None:
            if n in self.ins and end not in ("ret", "retf", "int3", "ud2", "hlt", "iretd") and n not in self.block: body.append("    goto L_%x;" % n)
            elif n not in self.ins and end not in ("ret", "retf", "int3", "ud2", "hlt", "iretd", "int"): body.append("    trap(c, 0x%xu);" % n)
            elif n in self.block and end not in ("ret", "retf", "int3", "ud2", "hlt", "iretd") and self.follows(b) != n: body.append("    goto L_%x;" % n)
        elif j[0] == "fall" or len(j) > 2: body.append("    SAVE f_%x(c); return;" % j[-1])
        elif j[0] in ("cond", "ctail") and self.follows(b) != n: body.append("    goto L_%x;" % n if n in self.block else "    trap(c, 0x%xu);" % n)
    def follows(self, b):
        if not hasattr(self, "_next"):
            o = sorted(self.block); self._next = dict(zip(o, o[1:]))
        return self._next.get(b)

    def settle(self, s, kind, n):
        """after a setter that left fa, fb, fr: put in variables what is looked at beyond this block"""
        self.cur = (kind, n)
        for f in sorted(self.out & self.need):
            if kind in ("inc", "dec") and f == "C": continue
            s.append("%s = %s;" % (self.flag(f, None), self.flag(f, self.cur)))
        return s
    def vars(self, s, only=None):
        """put the flags of the last setter in variables, for something that keeps some of them"""
        if self.cur:
            for f in sorted(only or self.need): s.append("%s = %s;" % (self.flag(f, None), self.flag(f, self.cur)))
        self.cur = None

    def write(self, i, l, k):
        m, o, s = i.mnemonic, i.operands, []
        a, nxt = i.address, i.address + i.size
        if m.startswith("bnd "): m = m[4:]
        if m.startswith("lock "): m = m[5:]                   # one thread of the program runs at a time (cpu.h)
        j = self.jumps.get(a)
        g, p = self.get, self.put
        # ---- control
        if m == "jmp":
            if j[0] == "goto": return ["BACK(0x%x)" % a if j[1] <= a else "", "goto L_%x;" % j[1]]
            if j[0] in ("tail", "away"): return ["SAVE %s return;" % self.to(j[1])]
            if j[0] == "table":
                return ["switch (%s) {" % g(o[0], 4)] + ["case 0x%xu: goto L_%x;" % (t, t) for t in sorted(set(j[1]))] + ["default: trap(c, 0x%xu); }" % a]
            t = g(o[0], 4); return ["{ u32 t_ = %s; SAVE %s(c, t_); return; }" % (t, "eh_jump" if self.start in self.img.jumpers else "icall")]
        if m in ("jecxz", "jcxz", "loop", "loope", "loopne"):
            self.uses.add("ecx")
            if m == "loop": self.sets.add("ecx"); x = "--ecx != 0"
            elif m == "jecxz": x = "ecx == 0"
            else: raise NotImplementedError
            return ["if (%s) goto L_%x;" % (x, j[1])]
        if m[0] == "j":
            x = self.cond(m[1:], self.cur)
            self.spill(s, j)
            if j[0] == "ctail": return s + ["if (%s) { SAVE %s return; }" % (x, self.to(j[1]))]
            return s + ["if (%s) {" % x, "BACK(0x%x)" % a if j[1] <= a else "", "goto L_%x; }" % j[1]]
        if m == "call":
            self.cur = None
            if o[0].type == X.X86_OP_IMM:
                t = o[0].imm & 0xFFFFFFFF
                if not self.img.t0 <= t < self.img.t1 and self.img.known is None: raise NotImplementedError
                return ["PUSH(0x%xu); SAVE %s LOAD" % (nxt, self.to(t))]
            return ["{ u32 t_ = %s; PUSH(0x%xu); SAVE icall(c, t_); LOAD }" % (g(o[0], 4), nxt)]
        if m == "ret":
            n = 4 + (o[0].imm if o else 0)
            return ["esp += %du; SAVE return;" % n]
        if m == "int3": return ["trap(c, 0x%xu);" % a]
        if m == "int" and o[0].imm == 0x29: return ["trap(c, 0x%xu);" % a]
        # ---- moves
        if m == "mov": return [p(o[0], g(o[1], o[0].size))]
        if m == "movzx": return [p(o[0], "(u32)" + g(o[1]))]
        if m == "movsx": return [p(o[0], "(u32)(i32)(%s)%s" % (I[o[1].size], g(o[1])))]
        if m == "lea": return [p(o[0], self.addr(o[1]))]
        if m == "push":
            n = o[0].size
            if n == 2: raise NotImplementedError
            v = "0x%xu" % (o[0].imm & 0xFFFFFFFF) if o[0].type == X.X86_OP_IMM else g(o[0], 4)
            return ["{ u32 t_ = %s; PUSH(t_); }" % v]
        if m == "pop":
            if o[0].type == X.X86_OP_MEM: return ["{ u32 t_ = L32(esp); esp += 4; %s }" % p(o[0], "t_")]
            if o[0].size == 2: raise NotImplementedError
            if self.rn(o[0].reg) == "esp": return ["esp = L32(esp);"]
            return [p(o[0], "L32(esp)"), "esp += 4;"]
        if m == "leave": self.uses.add("ebp"); self.sets.add("ebp"); return ["esp = ebp + 4; ebp = L32(ebp);"]
        if m == "xchg": return ["{ %s t_ = %s;" % (U[o[0].size], g(o[0])), p(o[0], g(o[1])) if o[0].type != X.X86_OP_MEM else "u32 v_ = %s; %s" % (g(o[1]), p(o[0], "v_")), p(o[1], "t_"), "}"]
        if m == "cdq": self.uses |= {"eax", "edx"}; self.sets.add("edx"); return ["edx = (u32)((i32)eax >> 31);"]
        if m == "cwde": self.uses.add("eax"); self.sets.add("eax"); return ["eax = (u32)(i32)(i16)eax;"]
        if m == "cbw" : self.uses.add("eax"); self.sets.add("eax"); return ["eax = (eax & 0xFFFF0000u) | (u16)(i16)(i8)eax;"]
        if m == "cwd": self.uses |= {"eax", "edx"}; self.sets.add("edx"); return ["edx = (edx & 0xFFFF0000u) | (u16)((i16)eax >> 15);"]
        if m == "bswap": return [p(o[0], "__builtin_bswap32(%s)" % g(o[0]))]
        if m in ("nop", "pause", "wait", "fwait", "emms", "vzeroupper", "prefetchnta", "prefetcht0", "fnop", "mfence", "sfence", "lfence", "fnclex"):
            return ["yield(c);"] if m == "pause" else []
        if m.startswith("cmov"):
            x = self.cond(m[4:], self.cur)
            return ["if (%s) { %s }" % (x, p(o[0], g(o[1])))]
        if m.startswith("set"): return [p(o[0], "(%s) ? 1 : 0" % self.cond(m[3:], self.cur))]
        if m in ("cld", "std"): return ["c->df = %d;" % (m == "std")]
        if m in ("stc", "clc"): self.vars(s); return s + ["cf = %d;" % (m == "stc")]
        if m == "cmc": self.vars(s, self.need | {"C"}); return s + ["cf = !cf;"]
        if m == "lahf":
            F = lambda f: self.flag(f, self.cur); self.uses.add("eax"); self.sets.add("eax")
            return ["eax = (eax & 0xFFFF00FFu) | (u32)((%s) << 7 | (%s) << 6 | (%s) << 2 | 2 | (%s)) << 8;" % (F("S"), F("Z"), F("P"), F("C"))]
        if m == "sahf": self.cur = None; self.uses.add("eax"); return ["cf = eax >> 8 & 1; pf = eax >> 10 & 1; zf = eax >> 14 & 1; sf = eax >> 15 & 1;"]
        if m == "pushfd":
            F = lambda f: self.flag(f, self.cur)
            return ["{ u32 t_ = (u32)((%s) | 2 | (%s) << 2 | (%s) << 6 | (%s) << 7 | (%s) << 11) | 0x200u | c->idf; PUSH(t_); }" % (F("C"), F("P"), F("Z"), F("S"), F("O"))]
        if m == "popfd":
            self.cur = None; return ["{ u32 t_ = L32(esp); esp += 4; cf = t_ & 1; pf = t_ >> 2 & 1; zf = t_ >> 6 & 1; sf = t_ >> 7 & 1; of = t_ >> 11 & 1; c->df = t_ >> 10 & 1; c->idf = t_ & 0x200000u; }"]
        # ---- arithmetic
        n = o[0].size if o else 4
        if m in ("add", "sub", "cmp", "and", "or", "xor", "test", "neg", "inc", "dec", "not"):
            if m == "not": return [p(o[0], "~%s" % g(o[0]))]
            if m == "xor" and o[0].type == o[1].type == X.X86_OP_REG and o[0].reg == o[1].reg:
                if self.need: s.append("fr = 0;")
                s.append(p(o[0], "0")); return self.settle(s, "logic", n) if self.need else self.dead(s)
            if m in ("inc", "dec"):
                if "C" in self.need: self.vars(s, {"C"})
                if not self.need: return self.dead([p(o[0], "%s %s 1u" % (g(o[0]), "+" if m == "inc" else "-"))])
                s += ["fr = (u32)%s %s 1u;" % (g(o[0]), "+" if m == "inc" else "-"), p(o[0], "fr")]
                return self.settle(s, m, n)
            if m == "neg":
                if not self.need: return self.dead([p(o[0], "0u - %s" % g(o[0]))])
                s += ["fa = 0; fb = %s; fr = 0u - fb;" % g(o[0]), p(o[0], "fr")]; return self.settle(s, "sub", n)
            op = {"add": "+", "sub": "-", "cmp": "-", "and": "&", "or": "|", "xor": "^", "test": "&"}[m]
            if not self.need:
                if m in ("cmp", "test"): return self.dead([])
                return self.dead([p(o[0], "%s %s %s" % (g(o[0]), op, g(o[1], n)))])
            if m in ("add", "sub", "cmp"): s.append("fa = %s; fb = %s; fr = fa %s fb;" % (g(o[0]), g(o[1], n), op))
            else: s.append("fr = %s %s %s;" % (g(o[0]), op, g(o[1], n)) if not (m == "test" and o[0].type == o[1].type == X.X86_OP_REG and o[0].reg == o[1].reg) else "fr = %s;" % g(o[0]))
            if m not in ("cmp", "test"): s.append(p(o[0], "fr"))
            return self.settle(s, {"add": "add", "sub": "sub", "cmp": "sub"}.get(m, "logic"), n)
        if m in ("adc", "sbb"):
            t = U[n]; cin = self.flag("C", self.cur)
            s.append("{ u32 ci_ = (%s) ? 1 : 0; fa = %s; fb = %s;" % (cin, g(o[0]), g(o[1], n)))
            s.append("u64 w_ = (u64)(%s)fa %s (u64)(%s)fb %s ci_; fr = (u32)w_; cf = (int)(w_ >> %d & 1);" % (t, "+" if m == "adc" else "-", t, "+" if m == "adc" else "-", 8 * n))
            s.append("zf = (%s)fr == 0; sf = (%s)fr < 0; pf = parity(fr); of = (%s)(%s) < 0;" % (t, I[n], I[n], "(fa ^ fr) & (fb ^ fr)" if m == "adc" else "(fa ^ fb) & (fa ^ fr)"))
            s.append(p(o[0], "fr") + " }"); self.cur = None; return s
        if m in ("shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr", "shld", "shrd"): return self.shift(m, i, o, n, s)
        if m == "imul" and len(o) > 1:
            x, y = (o[0], o[1]) if len(o) == 2 else (o[1], o[2])
            if self.need: s += ["{ i64 w_ = (i64)(%s)%s * (%s)%s; fr = (u32)w_; cf = of = w_ != (%s)w_; zf = (%s)fr == 0; sf = (%s)fr < 0; pf = parity(fr);" % (I[n], g(x), I[n], g(y, n), I[n], U[n], I[n]), p(o[0], "fr") + " }"]; self.cur = None; return s
            return self.dead([p(o[0], "(u32)%s * (u32)%s" % (g(x), g(y, n)))])
        if m in ("mul", "imul"):
            self.uses |= {"eax", "edx"}; self.sets |= {"eax", "edx"}; w, h = (("i64", "i32") if m == "imul" else ("u64", "u32"))
            if n != 4: raise NotImplementedError
            s.append("{ u64 w_ = (u64)((%s)(%s)eax * (%s)(%s)%s); eax = (u32)w_; edx = (u32)(w_ >> 32);" % (w, h, w, h, g(o[0])))
            if self.need: s.append("cf = of = %s; zf = eax == 0; sf = (i32)eax < 0; pf = parity(eax);" % ("edx != 0" if m == "mul" else "edx != (u32)((i32)eax >> 31)"))
            self.cur = None; return s + ["}"]
        if m in ("div", "idiv"):
            self.uses |= {"eax", "edx"}; self.sets |= {"eax", "edx"}; self.cur = None
            if n != 4: raise NotImplementedError
            game = self.img.game[0] < a < self.img.game[1]       # there x / 0 is x, remainder 0, as on the DS (the port catches the fault: ?handle@div_fault)
            return ["{ u32 d_ = %s; %s(c, 0x%xu, &eax, &edx, d_, %d); }" % (g(o[0]), "divu" if m == "div" else "divs", a, game)]
        if m in ("bt", "bts", "btr", "btc"):
            e = {"bts": "v_ | 1u << b_", "btr": "v_ & ~(1u << b_)", "btc": "v_ ^ 1u << b_"}.get(m)
            if o[0].type == X.X86_OP_MEM and o[1].type != X.X86_OP_IMM:      # a row of bits as long as you like
                if n != 4: raise NotImplementedError
                s.append("{ u32 b_ = %s, a_ = %s + ((u32)((i32)b_ >> 5) << 2), v_ = L32(a_); b_ &= 31; cf = v_ >> b_ & 1;" % (g(o[1]), self.addr(o[0])))
                if e: s.append("S32(a_, %s);" % e)
            else:
                s.append("{ u32 v_ = %s, b_ = %s & %d; cf = v_ >> b_ & 1;" % (g(o[0]), g(o[1], n), 8 * n - 1))
                if e: s.append(p(o[0], e))
            self.cur = None; return s + ["}"]
        if m in ("bsf", "bsr", "tzcnt", "lzcnt"):
            v = g(o[1]); self.cur = None
            if n != 4: raise NotImplementedError
            if m in ("bsf", "bsr"): return ["{ u32 v_ = %s; zf = v_ == 0; if (v_) { %s } }" % (v, p(o[0], "(u32)__builtin_ctz(v_)" if m == "bsf" else "31u - (u32)__builtin_clz(v_)"))]
            return ["{ u32 v_ = %s, r_ = v_ ? (u32)%s(v_) : 32u; cf = v_ == 0; zf = r_ == 0; %s }" % (v, "__builtin_ctz" if m == "tzcnt" else "__builtin_clz", p(o[0], "r_"))]
        if m == "xadd":
            s += ["fa = %s; fb = %s; fr = fa + fb;" % (g(o[0]), g(o[1])), p(o[1], "fa"), p(o[0], "fr")]; return self.settle(s, "add", n)
        if m == "cmpxchg":
            acc = {1: "(u8)eax", 2: "(u16)eax", 4: "eax"}[n]; self.uses.add("eax"); self.sets.add("eax")
            keep = {1: "eax = (eax & ~0xFFu) | (u8)fb;", 2: "eax = (eax & ~0xFFFFu) | (u16)fb;", 4: "eax = fb;"}[n]
            s += ["fa = %s; fb = %s; fr = fa - fb;" % (acc, g(o[0])), "if ((%s)fr == 0) { %s } else { %s }" % (U[n], p(o[0], g(o[1])), keep)]; return self.settle(s, "sub", n)
        if m == "cmpxchg8b":
            for r in ("eax", "edx", "ebx", "ecx"): self.uses.add(r); self.sets.add(r)
            self.cur = None; return ["{ u32 a_ = %s; u64 v_ = L64(a_); zf = v_ == ((u64)edx << 32 | eax); if (zf) S64(a_, (u64)ecx << 32 | ebx); else { eax = (u32)v_; edx = (u32)(v_ >> 32); } }" % self.addr(o[0])]
        if m == "cpuid":
            for r in ("eax", "edx", "ebx", "ecx"): self.uses.add(r); self.sets.add(r)
            return ["cpuid(&eax, &ebx, &ecx, &edx);"]
        if m == "xlatb": self.uses |= {"eax", "ebx"}; self.sets.add("eax"); return ["eax = (eax & ~0xFFu) | L8(ebx + (u8)eax);"]
        if m == "xgetbv": self.uses |= {"eax", "edx"}; self.sets |= {"eax", "edx"}; return ["eax = 3; edx = 0;"]
        if m == "rdtsc": self.uses |= {"eax", "edx"}; self.sets |= {"eax", "edx"}; return ["{ u64 t_ = ticks(); eax = (u32)t_; edx = (u32)(t_ >> 32); }"]
        r = re.match(r"(?:(rep|repe|repz|repne|repnz) )?(movs|stos|lods|scas|cmps)([bwd])$", m)
        if r and not (r.group(2) in ("movs", "cmps") and r.group(3) == "d" and o and (self.isx(o[0]) or self.isx(o[1]))): return self.string(r.group(1), r.group(2), {"b": 1, "w": 2, "d": 4}[r.group(3)], s)
        if m[0] == "f": return self.x87(m, o, i, s)
        if m in ("ldmxcsr", "stmxcsr"): return ["c->mxcsr = %s;" % g(o[0], 4)] if m == "ldmxcsr" else [p(o[0], "c->mxcsr")]
        return self.sse(m, o, i, s)

    def spill(self, s, j): pass
    def dead(self, s): self.cur = None; return s

    def shift(self, m, i, o, n, s):
        g, p = self.get, self.put; t, bits = U[n], 8 * n
        if m in ("shld", "shrd"):
            if n != 4: raise NotImplementedError
            c = g(o[2], 1); self.vars(s) if o[2].type != X.X86_OP_IMM else None; self.cur = None
            e = "v_ << n_ | w_ >> (32 - n_)" if m == "shld" else "v_ >> n_ | w_ << (32 - n_)"
            return s + ["{ u32 n_ = %s & 31, v_ = %s, w_ = %s; if (n_) { fr = %s; cf = v_ >> %s & 1; zf = fr == 0; sf = (i32)fr < 0; of = (i32)(fr ^ v_) < 0; pf = parity(fr); %s } }" % (c, g(o[0]), g(o[1]), e, "(32 - n_)" if m == "shld" else "(n_ - 1)", p(o[0], "fr"))]
        c = g(o[1], 1) if len(o) > 1 else "1u"
        imm = (o[1].imm & 31) if len(o) > 1 and o[1].type == X.X86_OP_IMM else 1 if len(o) == 1 else None
        if m in ("shl", "sal", "shr", "sar"):
            if imm == 0: return []
            if not self.need or not self.need & ALL:
                if imm is not None:
                    e = {"shl": "(u32)%s << %d", "sal": "(u32)%s << %d", "shr": "(u32)%s >> %d", "sar": "(u32)((i32)(" + I[n] + ")%s >> %d)"}[m] % (g(o[0]), min(imm, 31))
                    if imm >= bits and m != "sar": e = "0"
                    return self.dead([p(o[0], e)])
                e = {"shl": "(u32)%s << (%s & 31)", "sal": "(u32)%s << (%s & 31)", "shr": "(u32)%s >> (%s & 31)", "sar": "(u32)((i32)(" + I[n] + ")%s >> (%s & 31))"}[m] % (g(o[0]), c)
                return self.dead([p(o[0], e)])
            if imm is None: self.vars(s)
            self.cur = None
            e = {"shl": "(u32)v_ << n_", "sal": "(u32)v_ << n_", "shr": "(u32)v_ >> n_", "sar": "(u32)((i32)(%s)v_ >> n_)" % I[n]}[m]
            cf = {"shl": "(int)((u64)v_ << n_ >> %d & 1)" % bits, "sal": "(int)((u64)v_ << n_ >> %d & 1)" % bits, "shr": "(int)(v_ >> (n_ - 1) & 1)", "sar": "(int)((i32)(%s)v_ >> (n_ - 1) & 1)" % I[n]}[m]
            of = {"shl": "((%s)fr < 0) ^ cf" % I[n], "sal": "((%s)fr < 0) ^ cf" % I[n], "shr": "(%s)v_ < 0" % I[n], "sar": "0"}[m]
            return s + ["{ u32 n_ = %s & 31, v_ = %s; if (n_) { fr = %s; cf = %s; of = %s; zf = (%s)fr == 0; sf = (%s)fr < 0; pf = parity(fr); %s } }" % (c, g(o[0]), e, cf, of, t, I[n], p(o[0], "fr"))]
        if m in ("rol", "ror"):
            if self.need & {"C", "O"} or self.need: self.vars(s)
            k = "(%s & %d)" % (c, bits - 1)
            e = "(%s)(v_ << n_ | v_ >> ((%d - n_) & %d))" % (t, bits, bits - 1) if m == "rol" else "(%s)(v_ >> n_ | v_ << ((%d - n_) & %d))" % (t, bits, bits - 1)
            f = "cf = r_ & 1; of = cf ^ (r_ >> %d & 1);" % (bits - 1) if m == "rol" else "cf = r_ >> %d & 1; of = cf ^ (r_ >> %d & 1);" % (bits - 1, bits - 2)
            return s + ["{ u32 n_ = %s, v_ = %s, r_ = %s; if (%s & 31) { %s } %s }" % (k, g(o[0]), e, c, f, p(o[0], "r_"))]
        if m in ("rcl", "rcr"):                               # by one, as the 64-bit helpers of the library use it
            if imm != 1 or n != 4: raise NotImplementedError
            self.vars(s, self.need | {"C"})
            if m == "rcr": return s + ["{ u32 v_ = %s, r_ = v_ >> 1 | (u32)cf << 31; cf = v_ & 1; of = (r_ >> 31 ^ r_ >> 30) & 1; %s }" % (g(o[0]), p(o[0], "r_"))]
            return s + ["{ u32 v_ = %s, r_ = v_ << 1 | (u32)cf; cf = v_ >> 31; of = (r_ >> 31 ^ (u32)cf) & 1; %s }" % (g(o[0]), p(o[0], "r_"))]
        raise NotImplementedError

    def string(self, rep, op, n, s):
        for r in {"movs": ("esi", "edi"), "stos": ("eax", "edi"), "lods": ("esi", "eax"), "scas": ("eax", "edi"), "cmps": ("esi", "edi")}[op]: self.uses.add(r); self.sets.add(r)
        if rep: self.uses.add("ecx"); self.sets.add("ecx")
        st = "(c->df ? -%du : %du)" % (n, n); b = 8 * n
        if op == "movs": return ["str_movs(%s, &edi, &esi, &ecx, %d);" % ("c->df", n)] if rep else ["S%d(edi, L%d(esi)); edi += %s; esi += %s;" % (b, b, st, st)]
        if op == "stos": return ["str_stos(%s, &edi, eax, &ecx, %d);" % ("c->df", n)] if rep else ["S%d(edi, eax); edi += %s;" % (b, st)]
        if op == "lods":
            if rep: raise NotImplementedError
            return [("eax = (eax & ~0x%xu) | L%d(esi);" % ((1 << b) - 1, b) if n < 4 else "eax = L32(esi);") + " esi += %s;" % st]
        eq = rep in ("rep", "repe", "repz")
        one = "fa = %s; fb = L%d(edi); fr = fa - fb; edi += %s;" % ("(%s)eax" % U[n] if op == "scas" else "L%d(esi)" % b, b, st) + (" esi += %s;" % st if op == "cmps" else "")
        if not rep: s.append(one); return self.settle(s, "sub", n)
        self.vars(s)
        s.append("while (ecx) { --ecx; %s cf = (%s)fa < (%s)fb; zf = (%s)fr == 0; sf = (%s)fr < 0; of = (%s)((fa ^ fb) & (fa ^ fr)) < 0; pf = parity(fr); if (%szf) break; }" % (one, U[n], U[n], U[n], I[n], I[n], "!" if eq else ""))
        self.cur = None; return s

    # ------------------------------------------------------------ x87: the stack is c->st[], as double (the program runs it at 53 bits)
    def x87(self, m, o, i, s):
        g = self.get
        ST = lambda n: "ST(%d)" % n
        sti = lambda x: int(re.search(r"\((\d)\)", i.reg_name(x.reg)).group(1)) if "(" in i.reg_name(x.reg) else 0
        mem = o and o[0].type == X.X86_OP_MEM
        def src(integer=False):
            n = o[0].size; a = self.addr(o[0])
            if integer: return "(double)(i%d)L%d(%s)" % (8 * n, 8 * n, a)
            if n == 4: return "(double)LF(%s)" % a
            if n == 8: return "LD(%s)" % a
            return "load80(%s)" % a
        if m == "fld": return ["{ double t_ = %s; FPUSH(t_); }" % (src() if mem else ST(sti(o[0])))]
        if m == "fild": return ["{ double t_ = %s; FPUSH(t_); }" % src(True)]
        if m in ("fld1", "fldz", "fldpi", "fldln2", "fldlg2", "fldl2e", "fldl2t"):
            return ["FPUSH(%s);" % {"fld1": "1.0", "fldz": "0.0", "fldpi": "3.14159265358979323846", "fldln2": "0.693147180559945309417", "fldlg2": "0.301029995663981195214", "fldl2e": "1.44269504088896340736", "fldl2t": "3.32192809488736234787"}[m]]
        if m in ("fst", "fstp"):
            pop = " FPOP();" if m == "fstp" else ""
            if not mem: return ["%s = %s;%s" % (ST(sti(o[0])), ST(0), pop)]
            n = o[0].size; a = self.addr(o[0])
            return [("SF(%s, (float)ST(0));" % a if n == 4 else "SD(%s, ST(0));" % a if n == 8 else "store80(%s, ST(0));" % a) + pop]
        if m in ("fist", "fistp", "fisttp"):
            n = o[0].size; pop = "" if m == "fist" else " FPOP();"
            return ["S%d(%s, (u%d)f_to_int(c, ST(0), %d, %d));%s" % (8 * n, self.addr(o[0]), 8 * n, n, m == "fisttp", pop)]
        r = re.match(r"f(i?)(add|mul|sub|subr|div|divr)(p?)$", m)
        if r:
            integer, op, pop = r.groups(); e = {"add": "%s + %s", "mul": "%s * %s", "sub": "%s - %s", "subr": "%s - %s", "div": "%s / %s", "divr": "%s / %s"}[op]
            if mem: x, y, d = ST(0), src(bool(integer)), ST(0)
            elif pop: d = ST(sti(o[0])) if o else ST(1); x, y = d, ST(0)
            else:
                d = ST(sti(o[0])); x, y = d, ST(sti(o[1])) if len(o) > 1 else ST(0)
                if len(o) == 1: d = ST(0); x, y = d, ST(sti(o[0]))
            if op in ("subr", "divr"): x, y = y, x
            return ["%s = %s;%s" % (d, e % (x, y), " FPOP();" if pop else "")]
        if m == "fchs": return ["ST(0) = -ST(0);"]
        if m == "fabs": return ["ST(0) = fabs(ST(0));"]
        if m == "fsqrt": return ["ST(0) = sqrt(ST(0));"]
        if m == "frndint": return ["ST(0) = f_round(c, ST(0));"]
        if m == "fsin": return ["ST(0) = sin(ST(0)); c->sw &= ~0x400u;"]
        if m == "fcos": return ["ST(0) = cos(ST(0)); c->sw &= ~0x400u;"]
        if m == "fpatan": return ["ST(1) = atan2(ST(1), ST(0)); FPOP();"]
        if m == "fscale": return ["ST(0) = scalbn(ST(0), (int)trunc(ST(1)));"]
        if m == "f2xm1": return ["ST(0) = expm1(ST(0) * 0.693147180559945309417);"]
        if m == "fyl2x": return ["ST(1) = ST(1) * log2(ST(0)); FPOP();"]
        if m == "fptan": return ["ST(0) = tan(ST(0)); FPUSH(1.0); c->sw &= ~0x400u;"]
        if m in ("fprem", "fprem1"): return ["ST(0) = %s(ST(0), ST(1)); c->sw &= ~0x400u;" % ("fmod" if m == "fprem" else "remainder")]
        if m == "fxam": return ["f_xam(c);"]
        if m == "ftst": return ["f_com(c, ST(0), 0.0);"]
        if m == "fxch": n = sti(o[-1]) if o else 1; return ["{ double t_ = ST(0); ST(0) = ST(%d); ST(%d) = t_; }" % (n, n)]
        if m in ("fcom", "fcomp", "fcompp", "fucom", "fucomp", "fucompp", "ficom", "ficomp"):
            y = src(m.startswith("fi")) if mem else ST(sti(o[-1])) if o else ST(1)
            return ["f_com(c, ST(0), %s);" % y + (" FPOP();" if m.endswith("p") else "") + (" FPOP();" if m.endswith("pp") else "")]
        if m in ("fcomi", "fucomi", "fcompi", "fucompi", "fcomip", "fucomip"):
            self.cur = None
            return ["{ double x_ = ST(0), y_ = %s; cf = !(x_ >= y_); zf = !(x_ < y_ || x_ > y_); pf = x_ != x_ || y_ != y_; sf = of = 0; }" % ST(sti(o[-1])) + (" FPOP();" if "p" in m[4:] or m.endswith("p") else "")]
        if m in ("fnstsw", "fstsw"): return [self.put(o[0], "(u16)((c->sw & ~0x3800u) | (c->top & 7) << 11)")]
        if m in ("fnstcw", "fstcw"): return [self.put(o[0], "(u16)c->cw")]
        if m == "fldcw": return ["c->cw = %s;" % g(o[0], 2)]
        if m == "ffree": return []
        if m in ("fnstenv", "fldenv", "fnsave", "frstor"): return ["x87_%s(c, %s);" % (m, self.addr(o[0]))]
        if m.startswith("fcmov"):
            cc = {"b": "C", "e": "Z", "be": "CZ", "u": "P"}; k = m[5:]; neg = k.startswith("n"); k = k[1:] if neg else k
            x = " || ".join(self.flag(f, self.cur) for f in cc[k]); return ["if (%s(%s)) ST(0) = %s;" % ("!" if neg else "", x, ST(sti(o[-1])))]
        raise NotImplementedError

    # ------------------------------------------------------------ SSE, SSE2: a V has every view of the 16 bytes
    PACK = {"addps": "f+", "subps": "f-", "mulps": "f*", "divps": "f/", "addpd": "d+", "subpd": "d-", "mulpd": "d*", "divpd": "d/", "paddb": "b+", "paddw": "w+", "paddd": "u+", "paddq": "q+",
            "psubb": "b-", "psubw": "w-", "psubd": "u-", "psubq": "q-", "pand": "u&", "por": "u|", "pxor": "u^", "andps": "u&", "orps": "u|", "xorps": "u^", "andpd": "u&", "orpd": "u|", "xorpd": "u^", "pmullw": "w*", "pmulld": "u*"}
    CALL = set("""pandn andnps andnpd minps maxps minpd maxpd punpcklbw punpckhbw punpcklwd punpckhwd punpckldq punpckhdq punpcklqdq punpckhqdq unpcklps unpckhps unpcklpd unpckhpd packuswb packssdw packsswb
        pcmpeqb pcmpeqw pcmpeqd pcmpgtb pcmpgtw pcmpgtd pmaddwd pmulhw pmulhuw pmuludq pmaxsw pminsw pmaxub pminub pmaxsd pminsd pmaxud pminud paddusb psubusb paddusw psubusw pavgb psadbw pshufb""".split())
    def v(self, o, n=16):
        """an operand as a V: a register, or n bytes of memory with zeros above"""
        if o.type == X.X86_OP_MEM: return "LV%d(%s)" % (n, self.addr(o))
        if not self.isx(o): raise NotImplementedError
        return self.get(o)
    def lane(self, o, t):
        if o.type == X.X86_OP_MEM: return ("LF(%s)" if t == "f" else "LD(%s)") % self.addr(o)
        if not self.isx(o): raise NotImplementedError
        return "%s.%s[0]" % (self.get(o), t)
    def x(self, o):
        if not self.isx(o): raise NotImplementedError
        r = self.rn(o.reg); self.uses.add(r); self.sets.add(r); return r
    def sse(self, m, o, i, s):
        g, p = self.get, self.put
        if m[0] == "v" or not o or any(self.isy(x) for x in o): raise NotImplementedError
        if m in ("movss", "movsd"):
            t = "f" if m == "movss" else "d"
            if o[0].type == X.X86_OP_MEM: return ["S%s(%s, %s.%s[0]);" % (t.upper(), self.addr(o[0]), g(o[1]), t)]
            if o[1].type == X.X86_OP_MEM: return ["%s = LV%d(%s);" % (self.x(o[0]), 4 if t == "f" else 8, self.addr(o[1]))]
            t = "u" if m == "movss" else "q"; return ["%s.%s[0] = %s.%s[0];" % (self.x(o[0]), t, g(o[1]), t)]
        if m in ("movaps", "movups", "movapd", "movupd", "movdqa", "movdqu", "movntps", "movntdq", "lddqu"):
            if o[0].type == X.X86_OP_MEM: return ["SV16(%s, %s);" % (self.addr(o[0]), g(o[1]))]
            return ["%s = %s;" % (self.x(o[0]), self.v(o[1]))]
        if m == "movd":
            if self.isx(o[0]): return ["%s = v_u32(%s);" % (self.x(o[0]), g(o[1], 4))]
            return [p(o[0], g(o[1]) + ".u[0]")]
        if m == "movq":
            if o[0].type == X.X86_OP_MEM: return ["S64(%s, %s.q[0]);" % (self.addr(o[0]), g(o[1]))]
            v = self.v(o[1], 8); return ["%s = v_low(%s);" % (self.x(o[0]), v)]
        if m in ("movlpd", "movlps", "movhpd", "movhps"):
            k = m[3] == "h"
            if o[0].type == X.X86_OP_MEM: return ["S64(%s, %s.q[%d]);" % (self.addr(o[0]), g(o[1]), k)]
            return ["%s.q[%d] = L64(%s);" % (self.x(o[0]), k, self.addr(o[1]))]
        if m == "movlhps": return ["%s.q[1] = %s.q[0];" % (self.x(o[0]), g(o[1]))]
        if m == "movhlps": return ["%s.q[0] = %s.q[1];" % (self.x(o[0]), g(o[1]))]
        if m in self.PACK:
            f, op = self.PACK[m]
            if m in ("xorps", "pxor", "xorpd") and self.isx(o[1]) and o[0].reg == o[1].reg: return ["%s = v_u32(0);" % self.x(o[0])]
            v = self.v(o[1]); d = self.x(o[0]); return ["{ V t_ = %s; %s.v%s = %s.v%s %s t_.v%s; }" % (v, d, f, d, f, op, f)]
        if m in self.CALL: v = self.v(o[1]); d = self.x(o[0]); return ["%s = v_%s(%s, %s);" % (d, m, d, v)]
        r = re.match(r"(add|sub|mul|div)(ss|sd)$", m)
        if r: t = "fd"[r.group(2) == "sd"]; v = self.lane(o[1], t); d = self.x(o[0]); return ["%s.%s[0] = %s.%s[0] %s %s;" % (d, t, d, t, {"add": "+", "sub": "-", "mul": "*", "div": "/"}[r.group(1)], v)]
        r = re.match(r"(min|max)(ss|sd)$", m)
        if r: t = "fd"[r.group(2) == "sd"]; v = self.lane(o[1], t); d = self.x(o[0]); return ["{ %s t_ = %s; %s.%s[0] = %s.%s[0] %s t_ ? %s.%s[0] : t_; }" % ("float" if t == "f" else "double", v, d, t, d, t, "<" if r.group(1) == "min" else ">", d, t)]
        if m in ("sqrtss", "sqrtsd"): t = "fd"[m == "sqrtsd"]; v = self.lane(o[1], t); return ["%s.%s[0] = sqrt%s(%s);" % (self.x(o[0]), t, "f" if t == "f" else "", v)]
        if m == "cvtss2sd": v = self.lane(o[1], "f"); return ["%s.d[0] = (double)%s;" % (self.x(o[0]), v)]
        if m == "cvtsd2ss": v = self.lane(o[1], "d"); return ["%s.f[0] = (float)%s;" % (self.x(o[0]), v)]
        if m in ("cvtsi2ss", "cvtsi2sd"): v = g(o[1], 4); return ["%s.%s[0] = (%s)(i32)%s;" % (self.x(o[0]), "f" if m[-1] == "s" else "d", "float" if m[-1] == "s" else "double", v)]
        if m in ("cvttss2si", "cvttsd2si", "cvtss2si", "cvtsd2si"):
            v = self.lane(o[1], "f" if "ss2" in m else "d"); return [p(o[0], "%s((double)%s)" % ("to_i32" if m[3] == "t" else "round_i32", v))]
        if m in ("comiss", "ucomiss", "comisd", "ucomisd"):
            t = "f" if m[-1] == "s" else "d"
            if not self.need: return self.dead([])
            s.append("xa = %s; xb = %s;" % (self.lane(o[0], t), self.lane(o[1], t))); return self.settle(s, "fcmp", 0)
        if m in ("cvtdq2ps", "cvttps2dq", "cvtps2dq"): v = self.v(o[1]); return ["%s = v_%s(%s);" % (self.x(o[0]), m, v)]
        if m in ("cvtdq2pd", "cvtps2pd"): v = self.v(o[1], 8); return ["%s = v_%s(%s);" % (self.x(o[0]), m, v)]
        if m in ("cvtpd2ps", "cvttpd2dq", "cvtpd2dq"): v = self.v(o[1]); return ["%s = v_%s(%s);" % (self.x(o[0]), m, v)]
        if m in ("sqrtps", "sqrtpd"): v = self.v(o[1]); return ["%s = v_%s(%s);" % (self.x(o[0]), m, v)]
        r = re.match(r"cmp(eq|lt|le|unord|neq|nlt|nle|ord)(ss|sd|ps|pd)$", m)
        if r:
            t = r.group(2); f = "f" if t[1] == "s" else "d"; e = {"eq": "x_ == y_", "lt": "x_ < y_", "le": "x_ <= y_", "unord": "x_ != x_ || y_ != y_", "neq": "x_ != y_", "nlt": "!(x_ < y_)", "nle": "!(x_ <= y_)", "ord": "x_ == x_ && y_ == y_"}[r.group(1)]
            v = self.v(o[1], 16 if t[0] == "p" else 4 if f == "f" else 8); d = self.x(o[0]); n = 1 if t[0] == "s" else 4 if f == "f" else 2
            return ["{ V t_ = %s; for (int k_ = 0; k_ < %d; ++k_) { %s x_ = %s.%s[k_], y_ = t_.%s[k_]; %s.%s[k_] = (%s) ? ~(%s)0 : 0; } }" % (v, n, "float" if f == "f" else "double", d, f, f, d, "u" if f == "f" else "q", e, "u32" if f == "f" else "u64")]
        if m in ("pshufd", "shufps", "shufpd", "pshuflw", "pshufhw"):
            n = o[2].imm & 255; v = self.v(o[1]); d = self.x(o[0])
            if m == "pshufd": return ["{ V t_ = %s, r_; " % v + " ".join("r_.u[%d] = t_.u[%d];" % (k, n >> 2 * k & 3) for k in range(4)) + " %s = r_; }" % d]
            if m == "shufps": return ["{ V t_ = %s, r_; r_.u[0] = %s.u[%d]; r_.u[1] = %s.u[%d]; r_.u[2] = t_.u[%d]; r_.u[3] = t_.u[%d]; %s = r_; }" % (v, d, n & 3, d, n >> 2 & 3, n >> 4 & 3, n >> 6 & 3, d)]
            if m == "shufpd": return ["{ V t_ = %s, r_; r_.q[0] = %s.q[%d]; r_.q[1] = t_.q[%d]; %s = r_; }" % (v, d, n & 1, n >> 1 & 1, d)]
            b = 0 if m == "pshuflw" else 4
            return ["{ V t_ = %s, r_ = t_; " % v + " ".join("r_.w[%d] = t_.w[%d];" % (b + k, b + (n >> 2 * k & 3)) for k in range(4)) + " %s = r_; }" % d]
        r = re.match(r"ps(ll|rl|ra)(w|d|q)$", m)
        if r:
            d = self.x(o[0]); n = "%du" % (o[1].imm & 255) if o[1].type == X.X86_OP_IMM else "v_count(%s)" % self.v(o[1])
            return ["%s = v_ps%s%s(%s, %s);" % (d, r.group(1), r.group(2), d, n)]
        if m in ("pslldq", "psrldq"): d = self.x(o[0]); return ["%s = v_%s(%s, %d);" % (d, m, d, o[1].imm & 255)]
        if m == "pextrw": return [p(o[0], "(u32)%s.w[%d]" % (g(o[1]), o[2].imm & 7))]
        if m == "pinsrw": v = g(o[1], 2) if o[1].type == X.X86_OP_MEM else "(u16)" + g(o[1]); return ["%s.w[%d] = %s;" % (self.x(o[0]), o[2].imm & 7, v)]
        if m == "movmskps": v = g(o[1]); return [p(o[0], " | ".join("(%s.u[%d] >> 31) << %d" % (v, k, k) for k in range(4)))]
        if m == "movmskpd": v = g(o[1]); return [p(o[0], "(u32)(%s.q[0] >> 63) | (u32)(%s.q[1] >> 63) << 1" % (v, v))]
        if m == "pmovmskb": v = g(o[1]); return [p(o[0], "v_mask(%s)" % v)]
        raise NotImplementedError

# ---------------------------------------------------------------------------------------------------- all of it
def loose_entries(img, starts):
    """addresses inside functions that the program keeps in its data: exception filters and the like, started like functions"""
    out = set()
    for nm, va, vs in img.secs[1:]:
        if nm not in (".rdata", ".data"): continue
        n = min(vs, len(img.mem) - (va - img.base)) & ~3
        for v in struct.unpack_from("<%dI" % (n // 4), img.mem, va - img.base):
            if img.t0 <= v < img.t1 and v not in starts: out.add(v)
    return out

def work(part):
    out, odd, calls = [], collections.Counter(), set()
    for a in part:
        f = Fn(IMG, MD, a, STARTS); f.odd = odd
        calls |= f.calls | {j[1] for j in f.jumps.values() if j[0] in ("tail", "ctail")}
        try: out.append((a, f.text(), len(f.ins)))
        except Exception as e:
            print("cannot translate %x: %r" % (a, e), file=sys.stderr); out.append((a, "void f_%x(Cpu *c) { trap(c, 0x%xu); }" % (a, a), 0))
    return out, odd, calls

def spread(parts, n):
    """work() on each part in processes of their own, n at a time, the results in order; nobody waits for a slow one. Not mp's Pool: that wants semaphores, which an Android app does not have"""
    ctx, rest, busy, done, at = mp.get_context("fork"), enumerate(parts), {}, {}, 0
    while True:
        while len(busy) < n and (job := next(rest, None)):
            r, w = ctx.Pipe(False)
            p = ctx.Process(target=lambda: w.send(work(job[1]))); p.start(); w.close(); busy[r] = job[0], p
        if not busy: return
        for r in mp.connection.wait(list(busy)):
            i, p = busy.pop(r); done[i] = r.recv(); p.join(); r.close()
        while at in done: yield done.pop(at); at += 1

def main():
    global IMG, MD, STARTS
    ap = argparse.ArgumentParser(); ap.add_argument("kit"); ap.add_argument("out"); ap.add_argument("-j", type=int, default=4); ap.add_argument("--only", nargs="*"); ap.add_argument("--per", type=int, default=250); ap.add_argument("--hooks", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "hooks.txt"))
    ap.add_argument("--dll"); ap.add_argument("--base", type=lambda x: int(x, 0)); ap.add_argument("--live"); ap.add_argument("--game")
    a = ap.parse_args()
    IMG = Image(a.kit); IMG.lists(a.hooks); part = a.dll or a.live; MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); MD.detail = True
    if a.dll: IMG.dll(open(a.dll, "rb").read(), a.base)
    want = IMG.live(a.live, a.game) if a.live else None
    STARTS = set(IMG.funcs) | {IMG.entry}
    loose = loose_entries(IMG, STARTS) if not a.live else set()
    # a number in the data that only happens to look like an address inside the code must not cut functions apart: these get functions of their own beside the ones they lie in
    todo = sorted(STARTS | loose) if not a.live else sorted(want)
    if a.only: todo = [f for f in todo if any(o in n for o in a.only for n in IMG.names.get(f, [])) or "%x" % f in a.only]
    os.makedirs(a.out, exist_ok=True)
    odd, total, files = collections.Counter(), 0, 0
    parts, k, made = [todo[i:i + a.per] for i in range(0, len(todo), a.per)], -1, set(todo)
    while parts:
      called = set()
      for out, o, calls in spread(parts, a.j):
        k += 1; called |= calls
        text = '#include "cpu.h"\n#include "funcs.h"\n' + "\n".join(t for _, t, _ in out) + "\n"
        p = os.path.join(a.out, "x%03d.c" % k); files += 1; total += sum(n for _, _, n in out); odd += o
        if not os.path.exists(p) or open(p).read() != text: open(p, "w").write(text)
      more = sorted(x for x in called - made if IMG.t0 <= x < IMG.t1) if not a.only and not a.live else []       # called, but without a name
      made |= set(more); todo += more; parts = [more[i:i + a.per] for i in range(0, len(more), a.per)]
    open(os.path.join(a.out, "funcs.h"), "w").write("".join("void f_%x(Cpu *c);\n" % f for f in sorted(STARTS | loose | set(todo) | (IMG.known or set()))) + "".join("void o_%x(Cpu *c);\n" % f for f in sorted(IMG.hooks)))
    open(os.path.join(a.out, "hooks.h"), "w").write("/* our own code in place of the program's: void HOOK_x(Cpu *c); the original stays callable as ORIG_x */\n" + "".join("#define HOOK_%s f_%x\n#define ORIG_%s o_%x\nvoid f_%x(Cpu *c); void o_%x(Cpu *c);\n" % (n, f, n, f, f, f) for f, n in sorted(IMG.hooks.items())) + "".join("#define AT_%s 0x%xu\n" % x for x in sorted(IMG.data.items())))
    if part:                                                 # a library of its own: everything in it stays inside but this
        open(os.path.join(a.out, "table.c"), "w").write('#include "cpu.h"\n#include "funcs.h"\nstatic const Entry t[] = {\n' + "".join("{0x%xu, f_%x},\n" % (f, f) for f in sorted(todo)) + "};\n__attribute__((visibility(\"default\"))) const Module x86_module = {t, sizeof t / sizeof *t, 0x%xu, 0x%xu, 0x%xu};\n" % ((IMG.base, IMG.size, IMG.entry) if a.dll else (0, 0, 0)))
        if a.dll: open(os.path.join(a.out, "image.bin"), "wb").write(IMG.mem)
        print("%d functions, %d instructions; not known: %s" % (len(todo), total, " ".join("%s:%d" % x for x in odd.most_common(60)))); return
    open(os.path.join(a.out, "table.c"), "w").write('#include "cpu.h"\n#include "funcs.h"\nconst Entry x86_table[] = {\n' + "".join("{0x%xu, f_%x},\n" % (f, f) for f in sorted(todo)) + "};\nconst u32 x86_count = sizeof x86_table / sizeof *x86_table;\nconst u32 x86_entry = 0x%xu, x86_base = 0x%xu, x86_size = 0x%xu;\nconst u32 x86_text[2] = {0x%xu, 0x%xu};\nconst u32 x86_patched[] = {%s};\n" % (IMG.entry, IMG.base, IMG.size, IMG.t0, IMG.t1, "".join("0x%xu, " % x for x in sorted(IMG.patched)) + "0"))
    open(os.path.join(a.out, "names.txt"), "w").write("".join("%x %s\n" % (f, min(IMG.names[f], key=len)) for f in IMG.funcs))
    open(os.path.join(a.out, "image.bin"), "wb").write(IMG.mem.rstrip(b"\0"))
    print("%d functions (%d loose), %d instructions, %d files; not known: %s" % (len(todo), len(loose), total, files, " ".join("%s:%d" % x for x in odd.most_common(60))))
if __name__ == "__main__": main()
