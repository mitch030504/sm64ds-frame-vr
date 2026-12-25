/* port/x86/cpu.c -- calls by address, x87 odds and ends, exceptions as 32-bit Windows does them. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "cpu.h"
#include "run.h"
#include "hooks.h"

extern const u32 x86_text[2], x86_patched[];
void (*x86_trap)(Cpu *, u32);

int x86_map(void)
{
    void *const at = (void *)X86_AT;
    return mmap(at, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) == at ? 0 : -1;
}

const Entry *x86_find(const Entry *t, u32 n, u32 to)
{
    u32 lo = 0, hi = n;
    while (lo < hi) { const u32 m = (lo + hi) / 2; if (t[m].at < to) lo = m + 1; else hi = m; }
    return lo < n && t[lo].at == to ? &t[lo] : NULL;
}
const Entry *x86_entry_of(u32 to) { return x86_find(x86_table, x86_count, to); }
static const Entry *seen[4096];                 /* HOOK_parallel_rows's helpers look here too, without the turn: an address and its function are one pointer */
void x86_forget(void) { for (u32 k = 0; k < 4096; ++k) __atomic_store_n(&seen[k], NULL, __ATOMIC_RELEASE); }

void icall(Cpu *c, u32 to)
{
    const u32 h = (to ^ to >> 12) & 4095;
    const Entry *e = __atomic_load_n(&seen[h], __ATOMIC_ACQUIRE);
    if (e && e->at == to) { e->f(c); return; }
    if (to >= WIN_AT) { win_call(c, to); return; }
    e = x86_entry_of(to);
    if (e) { __atomic_store_n(&seen[h], e, __ATOMIC_RELEASE); e->f(c); return; }
    /* the one piece of code the port makes for itself (port/hal/pmf_tc.cpp): push ecx; call f; pop ecx; ret */
    if (to && L8(to) == 0x51 && L8(to + 1) == 0xE8 && L16(to + 6) == 0xC359) {
        c->esp -= 4; S32(c->esp, c->ecx);
        c->esp -= 4; S32(c->esp, to + 6);
        icall(c, to + 6 + L32(to + 2));
        c->ecx = L32(c->esp); c->esp += 8;
        return;
    }
    e = mod_entry(to);
    if (e) { __atomic_store_n(&seen[h], e, __ATOMIC_RELEASE); e->f(c); return; }
    trap(c, to);
}

void trap(Cpu *c, u32 at)
{
    if (x86_trap) x86_trap(c, at);
    fprintf(stderr, "[x86] stopped: no code for %08x %s\n", at, x86_name(at));
    x86_where(c);
    abort();
}
void div_fault(Cpu *c, u32 at) { trap(c, at); }

/* ---- names, for messages: names.txt beside the program */
static struct Name { u32 at; char *name; } *g_name;
static u32 g_names;
void x86_names(const char *path)
{
    FILE *f = fopen(path, "r"); char l[4096]; u32 room = 0;
    if (!f) return;
    while (fgets(l, sizeof l, f)) {
        char *e; const u32 a = (u32)strtoul(l, &e, 16);
        if (*e != ' ') continue;
        e[strcspn(e, "\n")] = 0;
        if (g_names == room) { struct Name *n = realloc(g_name, (room = room ? 2 * room : 4096) * sizeof *n); if (!n) break; g_name = n; }
        g_name[g_names].at = a; g_name[g_names++].name = strdup(e + 1);
    }
    fclose(f);
}
const char *x86_name(u32 at)
{
    u32 lo = 0, hi = g_names;
    static _Thread_local char s[4][320]; static _Thread_local int k;
    while (lo < hi) { const u32 m = (lo + hi) / 2; if (g_name[m].at <= at) lo = m + 1; else hi = m; }
    if (!lo || at < x86_text[0] || at >= x86_text[1]) { const char *m = mod_name(at); return m ? m : ""; }
    k = (k + 1) & 3;
    snprintf(s[k], sizeof s[k], "%.280s+%x", g_name[lo - 1].name, at - g_name[lo - 1].at);
    return s[k];
}
/* the function around an address: from its name to the next one's */
void x86_extent(u32 at, u32 *s, u32 *e)
{
    u32 lo = 0, hi = g_names;
    while (lo < hi) { const u32 m = (lo + hi) / 2; if (g_name[m].at <= at) lo = m + 1; else hi = m; }
    *s = lo ? g_name[lo - 1].at : x86_text[0]; *e = lo < g_names ? g_name[lo].at : x86_text[1];
}
/* who called whom: every word on the stack that lies behind a call. Some are left over from before. */
void x86_where(Cpu *c)
{
    fprintf(stderr, "  eax %08x ecx %08x edx %08x ebx %08x esp %08x ebp %08x esi %08x edi %08x\n", c->eax, c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi);
    if (!win_readable(c->esp, 4)) return;
    for (u32 p = c->esp & ~3u, n = 0; n < 40 && p < c->esp + 0x4000 && win_readable(p, 4); p += 4) {
        const u32 a = L32(p);
        if (a >= x86_text[0] + 6 && a < x86_text[1] && (L8(a - 5) == 0xE8 || (L8(a - 6) == 0xFF && L8(a - 5) == 0x15) || (L8(a - 2) == 0xFF && L8(a - 1) >= 0xD0) || L8(a - 3) == 0xFF)) { fprintf(stderr, "  %08x %s\n", a, x86_name(a)); ++n; }
    }
}

/* ---- calls from here into the program; the arguments are taken off again whoever does it */
u32 x86_call(Cpu *c, u32 f, int n, const u32 *a)
{
    const u32 esp = c->esp;
    for (int k = n; k--;) { c->esp -= 4; S32(c->esp, a[k]); }
    c->esp -= 4; S32(c->esp, 0);
    icall(c, f);
    c->esp = esp;
    return c->eax;
}

/* ---- what the C library does faster than the program's own, translated */
#define ARG(k) L32(c->esp + 4 * (k))
#define DONE(v) do { c->eax = (u32)(v); c->esp += 4; } while (0)
void HOOK_memmove(Cpu *c) { memmove(AT(ARG(1)), AT(ARG(2)), ARG(3)); DONE(ARG(1)); }
void HOOK_memset(Cpu *c) { memset(AT(ARG(1)), (int)ARG(2), ARG(3)); DONE(ARG(1)); }
void HOOK_memcmp(Cpu *c) { const int r = memcmp(AT(ARG(1)), AT(ARG(2)), ARG(3)); DONE(r < 0 ? -1 : r > 0); }
void HOOK_memchr(Cpu *c) { const u8 *p = memchr(AT(ARG(1)), (int)ARG(2), ARG(3)); DONE(p ? (u32)(p - AT(0)) : 0); }
void HOOK_strlen(Cpu *c) { DONE(strlen((const char *)AT(ARG(1)))); }

/* ---- exceptions */
void eh_go(Cpu *c) { icall(c, c->go); }
void eh_jump(Cpu *c, u32 to)
{
    while (c->eh && c->eh->esp <= c->esp) c->eh = c->eh->prev;       /* functions further down than the one that catches */
    if (!c->eh) { fprintf(stderr, "[x86] an exception ends at %08x %s, where nobody waits\n", to, x86_name(to)); trap(c, to); }
    c->go = to;
    longjmp(c->eh->buf, 1);
}
static void describe(u32 rec)
{
    fprintf(stderr, "[x86] exception %08x at %08x %s", L32(rec), L32(rec + 12), x86_name(L32(rec + 12)));
    if (L32(rec) == 0xE06D7363u && L32(rec + 16) >= 3 && L32(rec + 28)) {          /* C++: throw info, its types, the first one's name */
        const u32 types = L32(L32(rec + 28) + 12), type = L32(L32(types + 4) + 4);
        fprintf(stderr, " %s", (const char *)AT(type + 8));
        if (strstr((const char *)AT(type + 8), "exception") || strstr((const char *)AT(type + 8), "error")) { const u32 what = L32(L32(rec + 24) + 4); if (what && win_readable(what, 1)) fprintf(stderr, " \"%.200s\"", (const char *)AT(what)); }
    }
    fputc('\n', stderr);
}
/* The program's handlers, from the innermost on. One that catches doesn't come back: it has the ones before it clean up
   (RtlUnwind) and ends in eh_jump. A handler further up may also say "go on where it happened" (0). */
void x86_raise(Cpu *c, u32 code, u32 flags, u32 n, u32 args, u32 at)
{
    const u32 esp = c->esp;
    c->esp = (c->esp & ~15u) - 80;
    const u32 rec = c->esp;
    memset(AT(rec), 0, 80);
    S32(rec, code); S32(rec + 4, flags); S32(rec + 12, at); S32(rec + 16, n);
    for (u32 k = 0; k < n && k < 15; ++k) S32(rec + 20 + 4 * k, L32(args + 4 * k));
    c->esp -= 0x2D0;
    const u32 ctx = c->esp;                                           /* a CONTEXT, for handlers that read one */
    memset(AT(ctx), 0, 0x2CC);
    S32(ctx, 0x1003F);
    const u32 r[] = {c->edi, c->esi, c->ebx, c->edx, c->ecx, c->eax, c->ebp, at, 0x23, 0x202, esp, 0x2B};
    for (u32 k = 0; k < 12; ++k) S32(ctx + 0x9C + 4 * k, r[k]);
    c->esp -= 8; S32(c->esp, rec); S32(c->esp + 4, ctx);
    const u32 both = c->esp;
    if (win_verbose) describe(rec);
    if (win_vectored(c, both)) { c->esp = esp; return; }
    for (u32 f = L32(c->fs); f != ~0u && f; f = L32(f)) {
        const u32 a[4] = {rec, f, ctx, both};
        const u32 how = x86_call(c, L32(f + 4), 4, a);
        if (how == 0) { c->esp = esp; return; }
    }
    describe(rec);
    win_unhandled(c, both);
    fprintf(stderr, "[x86] nobody catches it\n");
    x86_where(c);
    abort();
}
/* Everything between here and `target` is about to be left: its handlers run once more, to put things away. */
void x86_unwind(Cpu *c, u32 target, u32 rec, u32 value)
{
    const u32 esp = c->esp;
    c->esp = (c->esp & ~15u) - 80 - 0x2D0;
    const u32 ctx = c->esp, own = c->esp + 0x2D0;
    memset(AT(ctx), 0, 0x2D0 + 80);
    if (!rec) { rec = own; S32(rec, 0xC0000027u); }
    S32(rec + 4, L32(rec + 4) | 2u | (target ? 0 : 4u));
    for (u32 f = L32(c->fs); f != ~0u && f != target; f = L32(c->fs)) {
        const u32 next = L32(f), a[4] = {rec, f, ctx, own};
        x86_call(c, L32(f + 4), 4, a);
        S32(c->fs, next);
    }
    c->esp = esp; c->eax = value;
}

/* ---- x87 */
double load80(u32 at)
{
    const u64 m = L64(at); const u32 e = L16(at + 8);
    const double v = !m ? 0.0 : (e & 0x7FFF) == 0x7FFF ? (m << 1 ? NAN : INFINITY) : ldexp((double)m, (int)(e & 0x7FFF) - 16383 - 63);
    return e & 0x8000 ? -v : v;
}
void store80(u32 at, double v)
{
    int e; const u32 s = signbit(v) ? 0x8000u : 0;
    if (v != v) { S64(at, 0xC000000000000000ull); S16(at + 8, s | 0x7FFF); return; }
    if (isinf(v)) { S64(at, 0x8000000000000000ull); S16(at + 8, s | 0x7FFF); return; }
    const double f = frexp(fabs(v), &e);
    S64(at, v == 0 ? 0 : (u64)ldexp(f, 64)); S16(at + 8, s | (v == 0 ? 0 : (u32)(e + 16382)));
}
void x87_fnstenv(Cpu *c, u32 at)
{
    S32(at, 0xFFFF0000u | c->cw); S32(at + 4, 0xFFFF0000u | (c->sw & ~0x3800u) | c->top << 11); S32(at + 8, 0xFFFF0000u);
    for (u32 k = 12; k < 28; k += 4) S32(at + k, 0);
}
void x87_fldenv(Cpu *c, u32 at) { c->cw = L16(at); c->sw = L16(at + 4); c->top = c->sw >> 11 & 7; }
void x87_fnsave(Cpu *c, u32 at)
{
    x87_fnstenv(c, at);
    for (int k = 0; k < 8; ++k) store80(at + 28 + 10 * (u32)k, ST(k));
    c->cw = 0x37F; c->sw = 0; c->top = 0;
}
void x87_frstor(Cpu *c, u32 at) { x87_fldenv(c, at); for (int k = 0; k < 8; ++k) ST(k) = load80(at + 28 + 10 * (u32)k); }

/* A plain processor, with SSE3 and no more: the library and the drawing then take their simple ways, all of which are translated. */
void cpuid(u32 *a, u32 *b, u32 *c, u32 *d)
{
    const u32 leaf = *a;
    *a = *b = *c = *d = 0;
    if (leaf == 0) { *a = 1; memcpy(b, "Genu", 4); memcpy(d, "ineI", 4); memcpy(c, "ntel", 4); }
    else if (leaf == 1) { *a = 0x6F6; *c = 1; *d = 0x07808111u | 1u << 15; }       /* fpu tsc cx8 cmov fxsr sse sse2 */
    else if (leaf == 0x80000000u) *a = 0x80000004u;
    else if (leaf >= 0x80000002u && leaf <= 0x80000004u) { static const char n[49] = "ARM64, translated from x86"; const char *p = n + 16 * (leaf - 0x80000002u); memcpy(a, p, 4); memcpy(b, p + 4, 4); memcpy(c, p + 8, 4); memcpy(d, p + 12, 4); }
}
