/* port/x86/mods.c -- mods that are programs (mods/NAME/plugin/X.dll). mod.sh makes a library for this processor from the DLL, once; here it is put
   where a DLL would be. Some mods also write into the game's own code. A jump over a function's start is followed; a function changed inside is made
   anew from the bytes that stand there now (mod.sh live), and takes the old one's place. */
#include <dlfcn.h>
#include <errno.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "run.h"

extern const u32 x86_text[2], x86_patched[];
extern char **environ;
static struct Mod { u32 base, size; const Module *m; char path[4096]; } g_mod[32];
static int g_mods;
static char g_app[4096], g_kit[4096];
static const u8 *g_was; static u32 g_was_n;                   /* the game as it was translated */

void mods_init(const char *app, const char *kit)
{
    if (!realpath(app, g_app)) snprintf(g_app, sizeof g_app, "%s", app);
    if (!realpath(kit, g_kit)) snprintf(g_kit, sizeof g_kit, "%s", kit);
    char p[4200]; snprintf(p, sizeof p, "%s/image.bin", g_app);
    FILE *f = fopen(p, "rb"); if (!f) return;
    fseek(f, 0, SEEK_END); g_was_n = (u32)ftell(f);
    void *m = mmap(NULL, g_was_n, PROT_READ, MAP_PRIVATE, fileno(f), 0); fclose(f);
    if (m != MAP_FAILED) g_was = m;
}
static int tool(const char *what, const char *a, const char *b)       /* mod.sh; the game's other threads go on */
{
    const char *sh = getenv("X86_MOD_SH"); int st = -1; pid_t p;
    if (!sh) { fprintf(stderr, "[mods] X86_MOD_SH is not set: %s can't be made\n", a); return 0; }
    char *const v[] = {(char *)sh, (char *)what, g_kit, g_app, (char *)a, (char *)b, NULL};
    win_leave();
    /* not posix_spawn: on Android its child shares our memory and there takes our handler for watched pages out of the runtime's list (win.c, on_fault) */
    if (!(p = fork())) { execve(sh, v, environ); _exit(127); }
    if (p > 0) while (waitpid(p, &st, 0) < 0 && errno == EINTR) { }
    win_enter();
    return WIFEXITED(st) && !WEXITSTATUS(st);
}
static void hex(char o[17], const void *p, size_t n) { u8 h[32]; SHA256(p, n, h); for (int k = 0; k < 8; ++k) sprintf(o + 2 * k, "%02x", h[k]); }

/* ---------------------------------------------------------------- DLLs */
static struct Mod *mod_at(u32 a) { for (int k = 0; k < g_mods; ++k) if (a - g_mod[k].base < g_mod[k].size) return &g_mod[k]; return NULL; }
u32 mod_base(u32 a) { const struct Mod *m = mod_at(a); return m ? m->base : 0; }
const char *mod_path(u32 base) { const struct Mod *m = mod_at(base); return m ? m->path : NULL; }
const char *mod_name(u32 a)
{
    static _Thread_local char s[300]; const struct Mod *m = mod_at(a);
    if (!m) return NULL;
    snprintf(s, sizeof s, "%.250s+%x", strrchr(m->path, '/') + 1, a - m->base);
    return s;
}
u32 mod_find(const char *name)                                /* GetModuleHandle: a name with or without its folder */
{
    const char *b = name; for (const char *p = name; *p; ++p) if (*p == '\\' || *p == '/') b = p + 1;
    for (int k = 0; k < g_mods; ++k) if (!strcasecmp(strrchr(g_mod[k].path, '/') + 1, b)) return g_mod[k].base;
    return 0;
}
u32 mod_load(Cpu *c, const char *name)
{
    char host[4096], path[4096], id[17], p[8300]; u32 base = 0;
    host_path(host, name);
    if (!realpath(host, path)) return 0;
    for (int k = 0; k < g_mods; ++k) if (!strcmp(g_mod[k].path, path)) return g_mod[k].base;
    if (g_mods == (int)(sizeof g_mod / sizeof *g_mod)) return 0;
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); const long n = ftell(f); rewind(f);
    u8 *b = n > 0 && n < 64 << 20 ? malloc((size_t)n) : NULL; const int all = b && fread(b, 1, (size_t)n, f) == (size_t)n; fclose(f);
    if (all) hex(id, b, (size_t)n);
    free(b);
    if (!all) return 0;
    snprintf(p, sizeof p, "%s/../mods/%s/mod.so", g_app, id);
    if (access(p, R_OK) && !tool("dll", path, "")) { fprintf(stderr, "[mods] %s could not be translated\n", path); return 0; }
    void *so = dlopen(p, RTLD_NOW | RTLD_LOCAL); const Module *m = so ? dlsym(so, "x86_module") : NULL;
    if (!m) { fprintf(stderr, "[mods] %s: %s\n", path, dlerror()); return 0; }
    snprintf(p, sizeof p, "%s/../mods/%s/image.bin", g_app, id);
    base = m->base;
    f = fopen(p, "rb");
    if (!f || !win_image(base, m->size) || fread(AT(base), 1, m->size, f) != m->size) { if (f) fclose(f); fprintf(stderr, "[mods] %s: its place %08x is taken\n", path, base); return 0; }
    fclose(f);
    struct Mod *q = &g_mod[g_mods++]; q->base = base; q->size = m->size; q->m = m; snprintf(q->path, sizeof q->path, "%s", path);
    win_imports(base); x86_guard(base);
    if (m->entry != base && !CALL(c, m->entry, base, 1, 0)) { fprintf(stderr, "[mods] %s does not want to start\n", path); --g_mods; return 0; }
    fprintf(stderr, "[mods] %s: %u functions at %08x\n", path, m->count, base);
    return base;
}
u32 mod_function(u32 base, u32 name)                          /* GetProcAddress: a name's address, or a number below 65536 */
{
    const u32 dir = base + L32(base + L32(base + 0x3C) + 24 + 96), first = L32(dir + 16), n = L32(dir + 20), names = L32(dir + 24);
    u32 i = name - first;
    if (dir == base) return 0;
    if (name >> 16) for (i = ~0u, name = (u32)name; ; ) { for (u32 k = 0; k < names; ++k) if (!strcmp(STR(base + L32(base + L32(dir + 32) + 4 * k)), STR(name))) i = L16(base + L32(dir + 36) + 2 * k); break; }
    return i < n ? base + L32(base + L32(dir + 28) + 4 * i) : 0;
}

/* ---------------------------------------------------------------- the game's code, changed */
/* every translated function starts with four instructions that do nothing (-fpatchable-function-entry=4 in build-lib.sh): room for a jump */
#define NOP 0xD503201Fu
typedef void Fn(Cpu *);
static u32 *g_room; static u32 g_room_n;
static Entry g_made[256]; static int g_mades;                 /* code outside the program and its mods: what jumps back to a function's rest */
static struct { u32 at; u8 kind; } g_done[256]; static int g_dones;               /* functions that are not as they were. 1: a jump at the start, 2: made anew */

static int write_code(u32 *at, const u32 v[4])
{
    const uintptr_t a = (uintptr_t)at & ~(uintptr_t)4095, e = ((uintptr_t)(at + 4) + 4095) & ~(uintptr_t)4095;
    if (mprotect((void *)a, e - a, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    memcpy(at, v, 16); __builtin___clear_cache((char *)at, (char *)(at + 4));
    return !mprotect((void *)a, e - a, PROT_READ | PROT_EXEC);
}
static u32 *body(u32 f)                                       /* the translated original, also where one of our own functions stands before it */
{
    char n[16]; snprintf(n, sizeof n, "o_%x", f);
    u32 *p = dlsym(RTLD_DEFAULT, n); const Entry *e;
    return p ? p : (e = x86_entry_of(f)) ? (u32 *)(uintptr_t)e->f : NULL;
}
static int lead(u32 f, Fn *to)                                /* from now on the function at f is `to`; NULL: itself again */
{
    u32 *p = body(f), v[4] = {NOP, NOP, NOP, NOP};
    if (!p || (p[0] != NOP && p[0] != 0x58000050u) || (p[0] == NOP && (p[1] != NOP || p[2] != NOP || p[3] != NOP))) return 0;
    if (to) { v[0] = 0x58000050u; v[1] = 0xD61F0200u; memcpy(v + 2, &to, 8); }    /* ldr x16, #8; br x16; the address */
    return write_code(p, v);
}
static Fn *jump_to(u32 to)                                    /* a function that goes on at an address of the program: icall(c, to) */
{
    if (!g_room) { void *m = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (m == MAP_FAILED) return NULL; g_room = m; }
    if (g_room_n + 6 > 16384) return NULL;
    u32 *p = g_room + g_room_n; Fn *const f = (Fn *)(uintptr_t)p; void (*const go)(Cpu *, u32) = icall; g_room_n += 6;
    p[0] = 0x52800001u | (to & 0xFFFF) << 5; p[1] = 0x72A00001u | (to >> 16) << 5; p[2] = 0x58000050u; p[3] = 0xD61F0200u; memcpy(p + 4, &go, 8);   /* movz w1; movk w1; ldr x16, #8; br x16 */
    __builtin___clear_cache((char *)p, (char *)(p + 6));
    return f;
}
static u8 was(u32 a) { return a - x86_base < g_was_n ? g_was[a - x86_base] : 0; }
static void put(FILE *f, u32 a, u32 n) { fprintf(f, "m %x ", a); for (u32 k = 0; k < n; ++k) fprintf(f, "%02x", L8(a + k)); fputc('\n', f); }
/* functions [s, e) as they stand there now; at: a piece of code outside the program, 0: none */
static int make(u32 s, u32 e, u32 at)
{
    char *text = NULL, id[17], in[4200], out[4200]; size_t n; FILE *f = open_memstream(&text, &n);
    if (!f) return 0;
    if (at) { u32 k = 4096 - (at & 4095); if (k > 256) k = 256; put(f, at, k); fprintf(f, "f %x\n", at); }
    for (u32 k = 0; k < x86_count; ++k) if (x86_table[k].at >= s && x86_table[k].at < e) fprintf(f, "f %x\n", x86_table[k].at);
    for (int k = 0; k < g_dones; ++k) { u32 a, b; x86_extent(g_done[k].at, &a, &b); if (a != s) put(f, a, b - a); }      /* what else is changed: a piece may lead there */
    if (e > s) put(f, s, e - s);
    fclose(f); hex(id, text, n);
    snprintf(out, sizeof out, "%s/live/%s.so", g_app, id); snprintf(in, sizeof in, "%s/live/%s.txt", g_app, id);
    int ok = !access(out, R_OK);
    if (!ok) {
        snprintf(in, sizeof in, "%s/live", g_app); mkdir(in, 0700); snprintf(in, sizeof in, "%s/live/%s.txt", g_app, id);
        if ((f = fopen(in, "w"))) { ok = fwrite(text, 1, n, f) == n; ok = !fclose(f) && ok; }
        ok = ok && tool("live", in, out);
    }
    free(text);
    void *so = ok ? dlopen(out, RTLD_NOW | RTLD_LOCAL) : NULL; const Module *m = so ? dlsym(so, "x86_module") : NULL;
    if (!m) { fprintf(stderr, "[mods] code at %08x could not be made anew\n", at ? at : s); return 0; }
    for (u32 k = 0; k < m->count; ++k) {
        const Entry *t = &m->table[k];
        if (t->at >= s && t->at < e) ok = lead(t->at, t->f) && ok;
        else if (g_mades < (int)(sizeof g_made / sizeof *g_made)) { g_made[g_mades].at = t->at; g_made[g_mades++].f = t->f; }
    }
    return ok;
}
/* a function at an address where the program has none: in a mod, or a few bytes a mod wrote somewhere */
const Entry *mod_entry(u32 to)
{
    const struct Mod *m = mod_at(to);
    if (m) return x86_find(m->m->table, m->m->count, to);
    for (int k = 0; k < g_mades; ++k) if (g_made[k].at == to) return &g_made[k];
    if (!to || !win_readable(to, 64) || (to >= x86_base && to < x86_base + x86_size)) return NULL;
    /* the usual kind: the first bytes of a function, which a jump stands on now, and a jump to the rest. That is the function as it was. */
    for (u32 k = 5; k < 32; ++k) {
        const u32 s = to + k + 5 + L32(to + k + 1) - k; u32 i = 0;
        if (L8(to + k) != 0xE9 || !x86_entry_of(s) || !body(s)) continue;
        while (i < k && was(s + i) == L8(to + i)) ++i;
        if (i < k || g_mades == (int)(sizeof g_made / sizeof *g_made)) continue;
        g_made[g_mades].at = to; g_made[g_mades].f = (Fn *)(uintptr_t)(body(s) + 4);
        if (win_verbose) fprintf(stderr, "[mods] %08x is %s without the jump\n", to, x86_name(s));
        return &g_made[g_mades++];
    }
    fprintf(stderr, "[mods] code at %08x, made by a mod\n", to);
    return make(0, 0, to) ? mod_entry(to) : NULL;
}
void x86_code_changed(u32 at, u32 n)
{
    for (int k = 0; k < g_mades; ++k) if (g_made[k].at + 64 > at && g_made[k].at < at + n) { g_made[k--] = g_made[--g_mades]; x86_forget(); }
    u32 a = at > x86_text[0] ? at : x86_text[0]; const u32 end = at + n < x86_text[1] ? at + n : x86_text[1];
    if (!g_was || at + n < at) return;
    while (a < end) {
        u32 s, e, last = 0, far = 0; int k = 0;
        if (!memcmp(AT(a), g_was + (a - x86_base), end - a)) {     /* as it was. Functions that weren't: them too */
            for (k = 0; k < g_dones; ++k) { x86_extent(g_done[k].at, &s, &e); if (s < end && e > a) break; }
            if (k == g_dones) return;
        } else { u32 d = a; while (L8(d) == was(d)) ++d; for (k = 0; k < g_dones; ++k) if (g_done[k].at >= a && g_done[k].at < d) break; x86_extent(k < g_dones ? g_done[k].at : d, &s, &e); }
        for (u32 q = s; q < e; ++q) if (L8(q) != was(q)) { last = q + 1; far |= q >= s + 16; }
        for (k = 0; k < g_dones && g_done[k].at != s; ++k) { }
        const int known = k < g_dones; int kind = !last ? 0 : L8(s) == 0xE9 && !far ? 1 : 2, own = 0;
        for (const u32 *p = x86_patched; *p; ++p) own |= *p == s;
        if (!(own && kind == 1 && !known)) {                       /* the game's own jumps: those functions look for them themselves */
            int ok = 1;
            if (known && (!kind || kind == 1)) for (u32 q = 0; q < x86_count; ++q) if (x86_table[q].at >= s && x86_table[q].at < e) lead(x86_table[q].at, NULL);
            if (kind == 1) { Fn *f = jump_to(s + 5 + L32(s + 1)); ok = f && lead(s, f); }
            if (kind == 2) ok = make(s, e, 0);
            if (!known && kind && g_dones < (int)(sizeof g_done / sizeof *g_done)) { k = g_dones++; g_done[k].at = s; }
            if (k < g_dones) { if (kind) g_done[k].kind = (u8)kind; else g_done[k] = g_done[--g_dones]; }
            fprintf(stderr, "[mods] %s %s%s\n", x86_name(s), kind == 1 ? "leads somewhere else now" : kind == 2 ? "is changed" : "is as it was", ok ? "" : ": THAT DID NOT WORK, the old one stays");
        }
        a = e > a ? e : end;
    }
}
