/* port/x86/win.c -- the part of KERNEL32 that walk_window.exe uses, on Linux: memory, threads, locks, fibers, time, start.
   win_file.c has the files and text, win_ui.c the window. One thread of the program runs at a time (win_enter, win_leave), so
   nothing here needs a lock of its own, and what one thread wrote is there for the next, as an x86 program expects. */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include "fiber.h"
#include <unistd.h>
#include "run.h"
#include "host_x86.h"
#include "hooks.h"

int win_verbose;
char win_dir[4096];
extern char **environ;

/* ---------------------------------------------------------------- the functions by name */
static struct { const char *name; int args; WinFn *f; } g_fn[1200];
static int g_fns;
void win_add(const char *name, int args, WinFn *f) { if (g_fns < 1200) { g_fn[g_fns].name = name; g_fn[g_fns].args = args; g_fn[g_fns++].f = f; } }
u32 win_function(const char *name)
{
    for (int k = 0; k < g_fns; ++k) if (!strcmp(g_fn[k].name, name)) return WIN_AT + 16 * (u32)k;
    return 0;
}
static u32 missing(Cpu *c, const u32 *a) { (void)a; trap(c, 0); }
static int win_loose(void);
static int win_main(void);
void win_call(Cpu *c, u32 to)
{
    const u32 k = (to - WIN_AT) / 16;
    if (k >= (u32)g_fns || to & 15) trap(c, to);
    if (g_fn[k].f == missing) { fprintf(stderr, "[win] %s is not there\n", g_fn[k].name); trap(c, L32(c->esp)); }
    const u32 esp = c->esp, a = esp + 4;
    if (win_verbose > 1) fprintf(stderr, "[win] %s(%x, %x, %x, %x) from %s\n", g_fn[k].name, L32(a), L32(a + 4), L32(a + 8), L32(a + 12), x86_name(L32(esp)));
    const int loose = win_loose();
    if (loose) win_enter();
    const u32 r = g_fn[k].f(c, (const u32 *)AT(a));
    if (loose) win_leave();
    c->eax = r;
    c->esp = esp + 4 + (g_fn[k].args > 0 ? 4u * (u32)g_fn[k].args : 0);
}

/* ---------------------------------------------------------------- one at a time: the main thread, which makes the pictures, before the others, and those in
   the order they came. It lets one of them in when that has waited for 2 ms: sharper pictures being made in the background don't slow the game. */
volatile int x86_want;
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_c;
static u32 g_next, g_now;
static int g_held, g_first, g_let, g_main_has;     /* the turn is taken; the main thread wants it; the next one goes before the main thread; it has the turn */
static struct timespec in(u64 ns) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); ns += (u64)t.tv_nsec; t.tv_sec += (time_t)(ns / 1000000000u); t.tv_nsec = (long)(ns % 1000000000u); return t; }
void win_enter(void)
{
    const int first = win_main();
    pthread_mutex_lock(&g_m);
    const u32 mine = first ? 0 : g_next++;
    if (first) g_first = 1;
    while (g_held || (first ? g_let : mine != g_now || (g_first && !g_let))) {
        const struct timespec t = in(first || !g_main_has ? 200000 : 2000000);
        if (pthread_cond_timedwait(&g_c, &g_m, &t) == ETIMEDOUT) x86_want = 1;       /* the one that runs lets go at its next loop */
    }
    if (first) g_first = 0; else { ++g_now; g_let = 0; }
    g_held = 1; g_main_has = first;
    x86_want = 0;
    pthread_mutex_unlock(&g_m);
}
static void leave(int let)
{
    pthread_mutex_lock(&g_m);
    g_held = 0;
    g_let = let && g_next != g_now;
    if (g_next != g_now || g_first) pthread_cond_broadcast(&g_c);
    pthread_mutex_unlock(&g_m);
}
void win_leave(void) { leave(0); }
void yield(Cpu *c) { (void)c; if (win_loose()) return; const int e = errno; leave(win_main()); sched_yield(); win_enter(); errno = e; }

/* anything a thread can wait for counts this up when it changes */
static u32 g_change;
static void changed(void) { __atomic_add_fetch(&g_change, 1, __ATOMIC_SEQ_CST); syscall(SYS_futex, &g_change, FUTEX_WAKE_PRIVATE, INT_MAX, 0, 0, 0); }
/* waits until something changed since `seen`, or until `until` (0: for ever) */
static void change_wait(u32 seen, u64 until)
{
    struct timespec t, *p = NULL;
    const u64 now = win_now();
    if (until != ~0ull) { const u64 d = until > now ? (until - now) * 100 : 0; t.tv_sec = (time_t)(d / 1000000000u); t.tv_nsec = (long)(d % 1000000000u); p = &t; }
    win_leave();
    syscall(SYS_futex, &g_change, FUTEX_WAIT_PRIVATE, seen, p, 0, 0);
    win_enter();
}

/* ---------------------------------------------------------------- time */
static struct timespec g_t0;
u64 win_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)((t.tv_sec - g_t0.tv_sec) * 10000000ll + (t.tv_nsec - g_t0.tv_nsec) / 100) + 36000000000ull; }
u64 ticks(void) { return win_now() * 300; }              /* a processor of 3 GHz */
static u64 wall(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return (u64)t.tv_sec * 10000000u + (u64)t.tv_nsec / 100 + 116444736000000000ull; }
u64 win_ticks(u64 ns) { return (u64)(((i64)ns - g_t0.tv_sec * 1000000000ll - g_t0.tv_nsec) / 100) + 36000000000ull; }
W(QueryPerformanceCounter, 1) { S64(a[0], win_now()); return 1; }
W(QueryPerformanceFrequency, 1) { S64(a[0], 10000000); return 1; }
W(GetTickCount, 0) { return (u32)(win_now() / 10000); }
W(timeGetTime, 0) { return (u32)(win_now() / 10000); }
W(GetTickCount64, 0) { const u64 t = win_now() / 10000; c->edx = (u32)(t >> 32); return (u32)t; }
W(GetSystemTimeAsFileTime, 1) { S64(a[0], wall()); return 0; }
W(GetSystemTimePreciseAsFileTime, 1) { S64(a[0], wall()); return 0; }
W(timeBeginPeriod, 1) { return 0; }
W(timeEndPeriod, 1) { return 0; }
static void system_time(u32 at, const struct tm *t, u32 ms)
{
    const u32 v[8] = {(u32)t->tm_year + 1900, (u32)t->tm_mon + 1, (u32)t->tm_wday, (u32)t->tm_mday, (u32)t->tm_hour, (u32)t->tm_min, (u32)t->tm_sec, ms};
    for (u32 k = 0; k < 8; ++k) S16(at + 2 * k, v[k]);
}
W(GetLocalTime, 1) { struct timespec t; struct tm b; clock_gettime(CLOCK_REALTIME, &t); localtime_r(&t.tv_sec, &b); system_time(a[0], &b, (u32)(t.tv_nsec / 1000000)); return 0; }
W(GetSystemTime, 1) { struct timespec t; struct tm b; clock_gettime(CLOCK_REALTIME, &t); gmtime_r(&t.tv_sec, &b); system_time(a[0], &b, (u32)(t.tv_nsec / 1000000)); return 0; }
W(FileTimeToSystemTime, 2) { const u64 v = L64(a[0]) - 116444736000000000ull; const time_t s = (time_t)(v / 10000000u); struct tm b; gmtime_r(&s, &b); system_time(a[1], &b, (u32)(v / 10000 % 1000)); return 1; }
W(FileTimeToLocalFileTime, 2) { const u64 v = L64(a[0]); const time_t s = (time_t)((v - 116444736000000000ull) / 10000000u); struct tm b; localtime_r(&s, &b); S64(a[1], v + (u64)(b.tm_gmtoff * 10000000ll)); return 1; }
W(CompareFileTime, 2) { const u64 x = L64(a[0]), y = L64(a[1]); return x < y ? ~0u : x > y; }
W(GetTimeZoneInformation, 1) { const time_t s = time(NULL); struct tm b; localtime_r(&s, &b); memset(AT(a[0]), 0, 172); S32(a[0], (u32)(-b.tm_gmtoff / 60)); return 0; }
static u32 times(u32 made, u32 left, u32 kernel, u32 user, clockid_t k)
{
    struct timespec t; clock_gettime(k, &t);
    S64(made, wall() - win_now() + 36000000000ull); S64(left, 0); S64(kernel, 0); S64(user, (u64)t.tv_sec * 10000000u + (u64)t.tv_nsec / 100);
    return 1;
}
W(GetProcessTimes, 5) { return times(a[1], a[2], a[3], a[4], CLOCK_PROCESS_CPUTIME_ID); }
W(GetThreadTimes, 5) { return times(a[1], a[2], a[3], a[4], CLOCK_THREAD_CPUTIME_ID); }

/* ---------------------------------------------------------------- memory: 4 KB pages, handed out in 64 KB steps, from the top down
   so that the fixed places the port wants for the DS (0x02000000 and on) stay free */
enum { FREE, KEPT, USED };
#define PAGES (1u << 20)
static u8 g_state[PAGES], g_prot[PAGES], g_watch[PAGES];     /* g_watch: 1 watched and untouched, 2 watched and written to */
static u32 g_from[PAGES];                                     /* the start of the piece a page belongs to */
static const u32 TOP = 0x7FFE0000u;
static int linux_prot(u32 p) { switch (p & 0xFF) { case 1: return PROT_NONE; case 2: case 0x20: case 0x10: return PROT_READ; default: return PROT_READ | PROT_WRITE; } }
static u8 small_prot(u32 p) { return (u8)(p & 0xFF); }
static void set_pages(u32 p, u32 n, u32 prot) { memset(g_prot + p, small_prot(prot), n); mprotect(AT(p << 12), (size_t)n << 12, prot & 0x100 ? PROT_NONE : linux_prot(prot)); }
u32 win_alloc(u32 at, u32 size, u32 how, u32 prot)
{
    if (!size) return win_error(87);
    if (at && !(how & 0x2000)) {                              /* use pages of a piece that is there */
        const u32 p = at >> 12, n = (u32)(((u64)(at & 4095) + size + 4095) >> 12);
        if ((u64)p + n > PAGES) return win_error(487);
        for (u32 k = p; k < p + n; ++k) if (g_state[k] == FREE) { if (how & 0x1000) break; return win_error(487); }
        if (g_state[p] != FREE) {
            for (u32 k = p; k < p + n; ++k) if (g_state[k] == KEPT || g_prot[k] != small_prot(prot)) { set_pages(k, 1, prot); g_state[k] = USED; }
            return p << 12;
        }
    }
    const u32 n = (u32)(((u64)(at & 0xFFFF) + size + 4095) >> 12);
    u32 p;
    if (at) {
        p = (at & ~0xFFFFu) >> 12;
        for (u32 k = p; k < p + n; ++k) if (k >= PAGES || g_state[k] != FREE) return win_error(487);
    } else {
        u32 run = 0, need = (n + 15) & ~15u;
        for (p = TOP >> 12; p > 16; ) { --p; run = g_state[p] == FREE ? run + 1 : 0; if (run >= need && !(p & 15)) break; }
        if (p <= 16) { fprintf(stderr, "[win] no room for %u bytes\n", size); return win_error(8); }
    }
    for (u32 k = p; k < p + n; ++k) { g_from[k] = p; g_state[k] = how & 0x1000 ? USED : KEPT; g_prot[k] = small_prot(prot); g_watch[k] = how & 0x200000 ? 1 : 0; }
    if (how & 0x1000) set_pages(p, n, how & 0x200000 ? 2 : prot);
    if (how & 0x200000) memset(g_prot + p, small_prot(prot), n);
    return p << 12;
}
W(VirtualAlloc, 4) { return win_alloc(a[0], a[1], a[2], a[3]); }
W(VirtualFree, 3)
{
    u32 p = a[0] >> 12, n;
    if (g_state[p] == FREE) return win_error(487);
    if (a[2] & 0x8000) { const u32 f = g_from[p]; for (n = 0; p + n < PAGES && g_state[p + n] != FREE && g_from[p + n] == f; ++n) ; }
    else { n = ((a[0] & 4095) + a[1] + 4095) >> 12; if (!a[1]) { const u32 f = g_from[p]; for (n = 0; p + n < PAGES && g_state[p + n] != FREE && g_from[p + n] == f; ++n) ; } }
    if (n) mmap(AT(p << 12), (size_t)n << 12, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);       /* the next one finds zeros */
    memset(g_state + p, a[2] & 0x8000 ? FREE : KEPT, n);
    return 1;
}
W(VirtualProtect, 4)
{
    const u32 p = a[0] >> 12, n = ((a[0] & 4095) + a[1] + 4095) >> 12;
    for (u32 k = p; k < p + n; ++k) if (g_state[k] != USED) return win_error(487);
    const u32 was = g_prot[p];
    set_pages(p, n, a[2]);
    if (a[3]) S32(a[3], was);
    if (linux_prot(a[2]) == PROT_READ && linux_prot(was) & PROT_WRITE) x86_code_changed(a[0], a[1]);        /* closed again: done writing */
    return 1;
}
W(FlushInstructionCache, 3) { x86_code_changed(a[1], a[2]); return 1; }
W(VirtualQuery, 3)
{
    const u32 p = a[0] >> 12; u32 e = p;
    if (a[0] >= TOP + 0x10000u) return win_error(87);
    while (e < PAGES && g_state[e] == g_state[p] && (g_state[p] == FREE || (g_from[e] == g_from[p] && g_prot[e] == g_prot[p]))) ++e;
    const int image = g_state[p] != FREE && (g_from[p] == x86_base >> 12 || mod_base(a[0]));
    const u32 v[7] = {p << 12, g_state[p] == FREE ? 0 : g_from[p] << 12, g_state[p] == FREE ? 0 : image ? 0x80 : 4, (e - p) << 12, g_state[p] == FREE ? 0x10000u : g_state[p] == KEPT ? 0x2000u : 0x1000u,
                      g_state[p] == USED ? g_prot[p] : g_state[p] == FREE ? 1 : 0, g_state[p] == FREE ? 0 : image ? 0x1000000u : 0x20000u};
    memcpy(AT(a[1]), v, 28);
    return 28;
}
int win_image(u32 at, u32 size)                               /* room for a DLL, open for writing */
{
    const u32 p = at >> 12, n = (size + 4095) >> 12;
    for (u32 k = p; k < p + n; ++k) if (g_state[k] != FREE) return 0;
    for (u32 k = p; k < p + n; ++k) { g_state[k] = USED; g_from[k] = p; g_watch[k] = 0; }
    set_pages(p, n, 4);
    return 1;
}
int win_readable(u32 at, u32 n)
{
    for (u64 k = at >> 12; k <= ((u64)at + (n ? n - 1 : 0)) >> 12; ++k) if (k >= PAGES || g_state[k] != USED || linux_prot(g_prot[k]) == PROT_NONE) return 0;
    return 1;
}
W(IsBadReadPtr, 2) { return a[1] && !win_readable(a[0], a[1]); }
W(ReadProcessMemory, 5) { if (!win_readable(a[1], a[3])) return win_error(299); memcpy(AT(a[2]), AT(a[1]), a[3]); if (a[4]) S32(a[4], a[3]); return 1; }
/* Which pages were written to since the last look: such pages are read-only until somebody does (on_fault). Threads without the turn write too,
   so a page and its mark change together, under a lock a signal may take: whoever has it touches none of the program's memory. */
static int g_watch_lock;
static void watch_lock(void) { while (__atomic_exchange_n(&g_watch_lock, 1, __ATOMIC_ACQUIRE)) sched_yield(); }
static void watch_unlock(void) { __atomic_store_n(&g_watch_lock, 0, __ATOMIC_RELEASE); }
static void watch_again(u32 p, u32 n) { watch_lock(); mprotect(AT(p << 12), (size_t)n << 12, PROT_READ); memset(g_watch + p, 1, n); watch_unlock(); }
static int watch_fault(u32 p)                    /* 1: it may write now */
{
    watch_lock();
    const int ok = g_state[p] == USED && g_watch[p] && linux_prot(g_prot[p]) & PROT_WRITE;      /* 2: another thread was first */
    if (ok && g_watch[p] == 1) { g_watch[p] = 2; mprotect(AT(p << 12), 4096, PROT_READ | PROT_WRITE); }
    watch_unlock();
    return ok;
}
W(GetWriteWatch, 6)
{
    const u32 p = a[1] >> 12, n = (a[2] + 4095) >> 12, room = L32(a[4]); u32 k = 0;
    for (u32 q = p; q < p + n && k < room; ++q) if (g_watch[q] == 2) { if (a[0] & 1) watch_again(q, 1); S32(a[3] + 4 * k++, q << 12); }
    S32(a[4], k); if (a[5]) S32(a[5], 4096);
    return 0;
}
W(ResetWriteWatch, 2)
{
    const u32 p = a[0] >> 12, n = (a[1] + 4095) >> 12;
    for (u32 q = p; q < p + n; ) { u32 e = q; while (e < p + n && g_watch[e] == 2) ++e; if (e > q) watch_again(q, e - q); q = e + 1; }
    return 0;
}
/* The heap: pieces of set sizes, four to each doubling, kept in lists when given back; large ones straight from VirtualAlloc.
   In front of each: its size as asked for, and a mark. */
static u32 g_list[128], g_room_at, g_room_left;
#define MARK 0x48454150u
static int size_class(u32 n, u32 *full)
{
    if (n < 16) n = 16;
    const int up = 31 - __builtin_clz(n); const u32 step = 1u << (up - 2), k = (n - (1u << up) + step - 1) / step;
    *full = ((1u << up) + k * step + 7) & ~7u;
    return (up - 4) * 4 + (int)k;
}
static u32 heap_get_(u32 size, int zero)
{
    u32 full, at;
    if (size > 0x7F000000u) return 0;
    if (size >= 0x40000u) { at = win_alloc(0, size + 16, 0x3000, 4); if (!at) return 0; S32(at + 8, size); S32(at + 12, MARK); return at + 16; }
    const int k = size_class(size, &full);
    if (g_list[k]) { at = g_list[k]; g_list[k] = L32(at); if (zero) memset(AT(at), 0, size); }
    else {
        const u32 all = (full + 8 + 15) & ~15u;
        if (g_room_left < all) { const u32 r = win_alloc(0, 0x400000, 0x3000, 4); if (!r) return 0; g_room_at = r + 8; g_room_left = 0x400000 - 16; }
        at = g_room_at + 8; g_room_at += all; g_room_left -= all;
    }
    S32(at - 8, size); S32(at - 4, MARK);
    return at;
}
u32 heap_get(u32 size) { return heap_get_(size, 1); }
void heap_put(u32 at)
{
    u32 full;
    if (!at) return;
    if (L32(at - 4) != MARK) { fprintf(stderr, "[win] %08x given back, but it is not from the heap\n", at); return; }
    S32(at - 4, 0);
    const u32 size = L32(at - 8);
    if (size >= 0x40000u) { w_VirtualFree(NULL, (const u32[]){at - 16, 0, 0x8000}); return; }
    const int k = size_class(size, &full);
    S32(at, g_list[k]); g_list[k] = at;
}
W(GetProcessHeap, 0) { return 0x00FE0000u; }
W(HeapAlloc, 3) { return heap_get_(a[2], a[1] & 8); }
W(HeapFree, 3) { heap_put(a[2]); return 1; }
W(HeapSize, 3) { return L32(a[2] - 8); }
W(HeapReAlloc, 4)
{
    u32 full; const u32 was = L32(a[2] - 8);
    if (was < 0x40000u && a[3] < 0x40000u && size_class(was, &full) == size_class(a[3], &full)) { if (a[3] > was && a[1] & 8) memset(AT(a[2] + was), 0, a[3] - was); S32(a[2] - 8, a[3]); return a[2]; }
    if (a[1] & 16) return 0;
    const u32 n = heap_get_(a[3], a[1] & 8);
    if (!n) return 0;
    memcpy(AT(n), AT(a[2]), was < a[3] ? was : a[3]); heap_put(a[2]);
    return n;
}
W(HeapQueryInformation, 5) { if (a[3] >= 4) S32(a[2], 2); return 1; }
W(HeapValidate, 3) { return 1; }
W(GlobalAlloc, 2) { return heap_get_(a[1], a[0] & 0x40); }
W(GlobalFree, 1) { heap_put(a[0]); return 0; }
W(GlobalLock, 1) { return a[0]; }
W(GlobalUnlock, 1) { return 1; }
W(LocalAlloc, 2) { return heap_get_(a[1], a[0] & 0x40); }
W(LocalFree, 1) { heap_put(a[0]); return 0; }

/* ---------------------------------------------------------------- threads */
struct Thread { Cpu cpu, *now; u32 teb, id, start, arg, handle, slots[128], fls[128]; int main, loose; pthread_t p; };
static _Thread_local Thread *me;
static int win_main(void) { return me && me->main; }
static int win_loose(void) { return me && me->loose; }
Cpu *win_cpu(void) { return me ? me->now : NULL; }
u32 win_error(u32 e) { if (me) S32(me->teb + 0x34, e); return 0; }
W(GetLastError, 0) { return L32(c->fs + 0x34); }
W(SetLastError, 1) { S32(c->fs + 0x34, a[0]); return 0; }
W(GetCurrentThreadId, 0) { return me->id; }
W(GetCurrentProcessId, 0) { return (u32)getpid(); }
W(GetCurrentProcess, 0) { return ~0u; }
W(GetCurrentThread, 0) { return ~1u; }

/* everything with a handle */
enum { H_NONE, H_THREAD, H_EVENT, H_MUTEX, H_SEMAPHORE, H_TIMER, H_PROCESS };
void (*win_end)(void);
static void done(u32 code) __attribute__((noreturn));
static void done(u32 code) { if (win_end) win_end(); fflush(NULL); win_next(); _exit((int)code); }
static struct Object { u8 kind, manual, on; u32 count, owner, code, refs; u64 due; char name[64]; pid_t pid; } g_ob[4096];
#define OB(h) ((h) >= 0x10000u && (h) < 0x10000u + 4 * 4096u ? &g_ob[((h) - 0x10000u) / 4] : &g_ob[0])
static u32 object(int kind)
{
    static u32 last;
    for (u32 n = 1; n < 4096; ++n) { const u32 k = 1 + (last + n) % 4095; if (!g_ob[k].kind) { last = k; memset(&g_ob[k], 0, sizeof g_ob[k]); g_ob[k].kind = (u8)kind; g_ob[k].refs = 1; return 0x10000u + 4 * k; } }
    return win_error(8);
}
int win_close(u32 h) { struct Object *o = OB(h); if (!o->kind) return 0; if (!--o->refs) o->kind = H_NONE; return 1; }
int win_dup(u32 h) { struct Object *o = OB(h); if (!o->kind) return 0; ++o->refs; return 1; }
u32 win_event(int manual, int set) { const u32 h = object(H_EVENT); OB(h)->manual = manual != 0; OB(h)->on = set != 0; return h; }
void win_set(u32 h, int on) { OB(h)->on = (u8)on; if (on) changed(); }
u32 win_process(pid_t pid) { const u32 h = object(H_PROCESS); OB(h)->pid = pid; return h; }
static u32 named(int kind, u32 name, int *old)
{
    *old = 0;
    if (name) for (u32 k = 1; k < 4096; ++k) if (g_ob[k].kind == kind && !strcmp(g_ob[k].name, STR(name))) { ++g_ob[k].refs; *old = 1; return 0x10000u + 4 * k; }
    const u32 h = object(kind);
    if (name) snprintf(OB(h)->name, sizeof OB(h)->name, "%s", STR(name));
    return h;
}
void win_set_named(const char *start) { for (u32 k = 1; k < 4096; ++k) if (g_ob[k].kind == H_EVENT && !strncmp(g_ob[k].name, start, strlen(start))) win_set(0x10000u + 4 * k, 1); }
W(CreateEventA, 4) { int old; const u32 h = named(H_EVENT, a[3], &old); win_error(old ? 183 : 0); if (!old) { OB(h)->manual = a[1] != 0; OB(h)->on = a[2] != 0; } return h; }
W(CreateEventW, 4) { return win_event((int)a[1], (int)a[2]); }
W(OpenEventA, 3) { for (u32 k = 1; k < 4096; ++k) if (g_ob[k].kind == H_EVENT && g_ob[k].name[0] && !strcmp(g_ob[k].name, STR(a[2]))) { ++g_ob[k].refs; return 0x10000u + 4 * k; } return win_error(2); }
W(SetEvent, 1) { win_set(a[0], 1); return 1; }
W(ResetEvent, 1) { win_set(a[0], 0); return 1; }
W(CreateMutexA, 3) { int old; const u32 h = named(H_MUTEX, a[2], &old); win_error(old ? 183 : 0); if (!old && a[1]) { OB(h)->owner = me->id; OB(h)->count = 1; } return h; }
W(ReleaseMutex, 1) { struct Object *o = OB(a[0]); if (o->owner != me->id) return win_error(288); if (!--o->count) { o->owner = 0; changed(); } return 1; }
W(CreateSemaphoreA, 4) { const u32 h = object(H_SEMAPHORE); OB(h)->count = a[1]; return h; }
W(CreateSemaphoreW, 4) { const u32 h = object(H_SEMAPHORE); OB(h)->count = a[1]; return h; }
W(ReleaseSemaphore, 3) { struct Object *o = OB(a[0]); if (a[2]) S32(a[2], o->count); o->count += a[1]; changed(); return 1; }
W(CreateWaitableTimerExW, 4) { const u32 h = object(H_TIMER); OB(h)->manual = a[2] & 1; OB(h)->due = ~0ull; return h; }
W(CreateWaitableTimerW, 3) { const u32 h = object(H_TIMER); OB(h)->manual = a[1] != 0; OB(h)->due = ~0ull; return h; }
W(SetWaitableTimer, 6) { const i64 d = (i64)L64(a[1]); const u64 w = wall(); OB(a[0])->due = d <= 0 ? win_now() + (u64)-d : win_now() + ((u64)d > w ? (u64)d - w : 0); changed(); return 1; }
W(CancelWaitableTimer, 1) { OB(a[0])->due = ~0ull; return 1; }
/* 1: h is there for the taking, and taken */
static int ready(u32 h, u64 *due)
{
    struct Object *o = h == ~1u ? &g_ob[0] : OB(h);
    switch (o->kind) {
    case H_THREAD: return o->on;
    case H_EVENT: if (!o->on) return 0; if (!o->manual) o->on = 0; return 1;
    case H_MUTEX: if (o->owner && o->owner != me->id) return 0; o->owner = me->id; ++o->count; return 1;
    case H_SEMAPHORE: if (!o->count) return 0; --o->count; return 1;
    case H_TIMER: if (win_now() < o->due) { if (o->due < *due) *due = o->due; return 0; } if (!o->manual) o->due = ~0ull; return 1;
    case H_PROCESS: return 0;
    default: return -1;
    }
}
static u32 wait(const u32 *h, u32 n, int all, u32 ms)
{
    const u64 end = ms == ~0u ? ~0ull : win_now() + ms * 10000ull;
    if (all && n > 1) { for (u32 k = 0; k < n; ++k) { const u64 now = win_now(); const u32 r = wait(h + k, 1, 0, ms == ~0u ? ms : end > now ? (u32)((end - now) / 10000) : 0); if (r) return r; } return 0; }       /* shortcut: takes them one by one, and keeps the first ones when a later one is too late */
    for (;;) {
        const u32 seen = __atomic_load_n(&g_change, __ATOMIC_SEQ_CST);
        u64 until = end;
        for (u32 k = 0; k < n; ++k) { const int r = ready(h[k], &until); if (r > 0) return k; if (r < 0) { win_error(6); return ~0u; } }
        if (win_now() >= end) return 258;
        change_wait(seen, until);
    }
}
W(WaitForSingleObject, 2) { return wait(a, 1, 0, a[1]); }
W(WaitForSingleObjectEx, 3) { return wait(a, 1, 0, a[1]); }
W(WaitForMultipleObjects, 4) { return wait((const u32 *)AT(a[1]), a[0], (int)a[2], a[3]); }
W(WaitForMultipleObjectsEx, 5) { return wait((const u32 *)AT(a[1]), a[0], (int)a[2], a[3]); }
W(MsgWaitForMultipleObjects, 5) { const u32 r = a[0] ? wait((const u32 *)AT(a[1]), a[0], 0, a[3] < 5 ? a[3] : 5) : 258; return r == 258 ? a[0] : r; }
static void nap(u64 ns) { struct timespec t = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)}; win_leave(); if (ns) nanosleep(&t, NULL); else sched_yield(); win_enter(); }
W(Sleep, 1) { nap(a[0] * 1000000ull); return 0; }
W(SleepEx, 2) { nap(a[0] * 1000000ull); return 0; }
W(SwitchToThread, 0) { nap(0); return 1; }

/* locks: a word or two in the program's memory */
#define CS_COUNT 8       /* RecursionCount */
#define CS_OWNER 12      /* OwningThread */
static void lock(u32 at) { while (L32(at + CS_OWNER) && L32(at + CS_OWNER) != me->id) { S32(at + 16, 1); change_wait(__atomic_load_n(&g_change, __ATOMIC_SEQ_CST), ~0ull); } S32(at + CS_OWNER, me->id); S32(at + CS_COUNT, L32(at + CS_COUNT) + 1); }
W(InitializeCriticalSection, 1) { memset(AT(a[0]), 0, 24); S32(a[0] + 4, ~0u); return 0; }
W(InitializeCriticalSectionAndSpinCount, 2) { memset(AT(a[0]), 0, 24); S32(a[0] + 4, ~0u); return 1; }
W(InitializeCriticalSectionEx, 3) { memset(AT(a[0]), 0, 24); S32(a[0] + 4, ~0u); return 1; }
W(DeleteCriticalSection, 1) { memset(AT(a[0]), 0, 24); return 0; }
W(EnterCriticalSection, 1) { lock(a[0]); return 0; }
W(TryEnterCriticalSection, 1) { if (L32(a[0] + CS_OWNER) && L32(a[0] + CS_OWNER) != me->id) return 0; lock(a[0]); return 1; }
W(LeaveCriticalSection, 1) { const u32 n = L32(a[0] + CS_COUNT) - 1; S32(a[0] + CS_COUNT, n); if (!n) { S32(a[0] + CS_OWNER, 0); if (L32(a[0] + 16)) { S32(a[0] + 16, 0); changed(); } } return 0; }
/* SRW locks: 1 taken alone, else 2 for each that shares it; bit 31: somebody waits */
#define WAITS 0x80000000u
static void srw_take(u32 at, int shared)
{
    for (;;) {
        const u32 v = L32(at), n = v & ~WAITS;
        if (shared ? !(n & 1) : !n) { S32(at, v + (shared ? 2 : 1)); return; }
        S32(at, v | WAITS); change_wait(__atomic_load_n(&g_change, __ATOMIC_SEQ_CST), ~0ull);
    }
}
static void srw_give(u32 at, int shared) { const u32 v = L32(at) - (shared ? 2 : 1); if (v & WAITS && !(v & ~WAITS)) { S32(at, 0); changed(); } else S32(at, v); }
W(InitializeSRWLock, 1) { S32(a[0], 0); return 0; }
W(AcquireSRWLockExclusive, 1) { srw_take(a[0], 0); return 0; }
W(ReleaseSRWLockExclusive, 1) { srw_give(a[0], 0); return 0; }
W(AcquireSRWLockShared, 1) { srw_take(a[0], 1); return 0; }
W(ReleaseSRWLockShared, 1) { srw_give(a[0], 1); return 0; }
W(TryAcquireSRWLockExclusive, 1) { if (L32(a[0]) & ~WAITS) return 0; S32(a[0], L32(a[0]) + 1); return 1; }
W(TryAcquireSRWLockShared, 1) { if (L32(a[0]) & 1) return 0; S32(a[0], L32(a[0]) + 2); return 1; }
/* condition variables: the word counts the wake-ups. More than one may wake for one: allowed. */
static u32 cv_wait(u32 cv, u32 ms, u32 was)
{
    const u64 end = ms == ~0u ? ~0ull : win_now() + ms * 10000ull;
    while (L32(cv) == was) {
        if (win_now() >= end) { win_error(1460); return 0; }
        const u32 seen = __atomic_load_n(&g_change, __ATOMIC_SEQ_CST);
        change_wait(seen, end);
    }
    return 1;
}
W(InitializeConditionVariable, 1) { S32(a[0], 0); return 0; }
W(WakeConditionVariable, 1) { S32(a[0], L32(a[0]) + 1); changed(); return 0; }
W(WakeAllConditionVariable, 1) { S32(a[0], L32(a[0]) + 1); changed(); return 0; }
W(SleepConditionVariableSRW, 4) { const u32 was = L32(a[0]); srw_give(a[1], a[3] & 1); const u32 r = cv_wait(a[0], a[2], was); srw_take(a[1], a[3] & 1); return r; }
W(SleepConditionVariableCS, 3) { const u32 was = L32(a[0]); w_LeaveCriticalSection(c, a + 1); const u32 r = cv_wait(a[0], a[2], was); lock(a[1]); return r; }
W(InitializeSListHead, 1) { S64(a[0], 0); return 0; }
W(InterlockedFlushSList, 1) { const u32 first = L32(a[0]); S64(a[0], 0); return first; }

/* thread-local storage: slots by number, and the program's own block (__declspec(thread)) */
static u8 g_slot_used[128], g_fls_used[128]; static u32 g_fls_end[128];
W(TlsAlloc, 0) { for (u32 k = 1; k < 128; ++k) if (!g_slot_used[k]) { g_slot_used[k] = 1; return k; } return ~0u; }
W(TlsFree, 1) { if (a[0] < 128) g_slot_used[a[0]] = 0; return 1; }
W(TlsGetValue, 1) { win_error(0); return a[0] < 128 ? me->slots[a[0]] : 0; }
W(TlsSetValue, 2) { if (a[0] >= 128) return win_error(87); me->slots[a[0]] = a[1]; return 1; }
W(FlsAlloc, 1) { for (u32 k = 1; k < 128; ++k) if (!g_fls_used[k]) { g_fls_used[k] = 1; g_fls_end[k] = a[0]; return k; } return ~0u; }
W(FlsFree, 1) { if (a[0] < 128) g_fls_used[a[0]] = 0; return 1; }
W(FlsGetValue, 1) { win_error(0); return a[0] < 128 ? me->fls[a[0]] : 0; }
W(FlsSetValue, 2) { if (a[0] >= 128) return win_error(87); me->fls[a[0]] = a[1]; return 1; }
static u32 g_tls;                                          /* the image's TLS directory */
static u32 g_peb;
static void callbacks(Cpu *c, u32 why) { if (g_tls) for (u32 p = L32(g_tls + 12); p && L32(p); p += 4) CALL(c, L32(p), x86_base, why, 0); }
static Thread *thread_new(u32 stack)
{
    Thread *t = calloc(1, sizeof *t);
    static u32 id = 100;
    stack = (stack + 0xFFFFu) & ~0xFFFFu; if (stack < 0x100000u) stack = 0x100000u;
    const u32 s = win_alloc(0, stack, 0x3000, 4), b = win_alloc(0, 0x10000, 0x3000, 4);
    if (!t || !s || !b) { free(t); return NULL; }
    t->teb = b; t->id = id += 4; t->now = &t->cpu;
    t->cpu.esp = s + stack - 64; t->cpu.fs = b; t->cpu.cw = 0x27F; t->cpu.mxcsr = 0x1F80;
    S32(b, ~0u); S32(b + 4, s + stack); S32(b + 8, s); S32(b + 0x18, b); S32(b + 0x20, (u32)getpid()); S32(b + 0x24, t->id); S32(b + 0x30, g_peb);
    S32(b + 0x2C, b + 0x1000);
    if (g_tls) {
        const u32 from = L32(g_tls), n = L32(g_tls + 4) - from, zero = L32(g_tls + 16), d = heap_get(n + zero + 16);
        memcpy(AT(d), AT(from), n); S32(b + 0x1000 + 4 * L32(L32(g_tls + 8)), d);
    }
    return t;
}
static void thread_end(u32 code)
{
    Thread *t = me;
    for (u32 k = 0; k < 128; ++k) if (t->fls[k] && g_fls_used[k] && g_fls_end[k]) CALL(t->now, g_fls_end[k], t->fls[k]);
    callbacks(t->now, 3);
    struct Object *o = OB(t->handle);
    o->code = code; o->on = 1; win_close(t->handle); changed();
    w_VirtualFree(t->now, (const u32[]){L32(t->teb + 8), 0, 0x8000});
    w_VirtualFree(t->now, (const u32[]){t->teb, 0, 0x8000});
    me = NULL; free(t);
    win_leave();
}
/* The headset gives a game its cores 5 to 7 (xr.c); 7 is a quarter faster: for the game's own thread alone, from its first level on. What it starts goes where there is room. */
void win_core(int first)
{
#ifdef __ANDROID__
    (void)first; return;                                                     /* Android places an app's threads itself, and another headset has other cores */
#endif
    cpu_set_t s; CPU_ZERO(&s);
    for (int k = first; k < 8; ++k) CPU_SET(k, &s);
    sched_setaffinity(0, sizeof s, &s);
}
static void signal_stack(void) { stack_t s = {.ss_sp = malloc(65536 * 4), .ss_size = 65536 * 4}; sigaltstack(&s, NULL); }
static void *thread_main(void *p)
{
    me = p; signal_stack(); if (host_on()) win_core(5);
    win_enter();
    char n[16]; snprintf(n, sizeof n, "%.15s", x86_name(me->start) + (x86_name(me->start)[0] == '?')); if (n[0]) pthread_setname_np(pthread_self(), n);
    callbacks(me->now, 2);
    const u32 r = CALL(me->now, me->start, me->arg);
    thread_end(r);
    return NULL;
}
static u32 thread_start(u32 stack, u32 f, u32 arg, u32 id)
{
    Thread *t = thread_new(stack);
    if (!t) return win_error(8);
    t->start = f; t->arg = arg; t->handle = object(H_THREAD); ++OB(t->handle)->refs; OB(t->handle)->code = 259; OB(t->handle)->owner = t->id;
    if (id) S32(id, t->id);
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 64u << 20); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    const u32 h = t->handle;
    if (pthread_create(&t->p, &at, thread_main, t)) { win_close(h); return win_error(8); }
    return h;
}
u32 win_start(u32 f, u32 arg) { return thread_start(0, f, arg, 0); }
W(CreateThread, 6) { return thread_start(a[1], a[2], a[3], a[5]); }        /* shortcut: CREATE_SUSPENDED is not looked at */
W(ExitThread, 1) { thread_end(a[0]); pthread_exit(NULL); }
W(FreeLibraryAndExitThread, 2) { thread_end(a[1]); pthread_exit(NULL); }
W(GetExitCodeThread, 2) { S32(a[1], OB(a[0])->code); return 1; }
W(OpenThread, 3) { return win_error(5); }
W(SuspendThread, 1) { return ~0u; }
W(ResumeThread, 1) { return ~0u; }
W(GetThreadContext, 2) { return win_error(5); }
W(SetThreadContext, 2) { return win_error(5); }
W(SetThreadPriority, 2) { return 1; }
W(GetThreadPriority, 1) { return 0; }
W(SetThreadDescription, 2) { return 0; }
W(SetThreadExecutionState, 1) { return 0x80000000u; }
W(SetPriorityClass, 2) { return 1; }
W(SetProcessInformation, 4) { return 1; }

/* ---------------------------------------------------------------- fibers: the DS's own threads */
typedef struct Fiber { FiberRegs u; Cpu cpu; u32 start, arg, list, base, limit; void *stack; } Fiber;
static Fiber *g_fiber[1024];
static u32 fiber_new(u32 arg, Fiber **out)
{
    for (u32 k = 1; k < 1024; ++k) if (!g_fiber[k]) {
        Fiber *f = g_fiber[k] = calloc(1, sizeof *f);
        const u32 at = heap_get(16);
        S32(at, arg); S32(at + 4, k); f->arg = arg; *out = f;
        return at;
    }
    fprintf(stderr, "[win] too many fibers\n"); x86_where(me->now); abort();
}
static void fiber_main(void)
{
    Fiber *const f = g_fiber[L32(L32(me->teb + 0x10) + 4)];
    CALL(&f->cpu, f->start, f->arg);
    w_ExitThread(me->now, (const u32[]){0});
}
W(ConvertThreadToFiber, 1) { Fiber *f; if (L32(c->fs + 0x10)) return win_error(1280); const u32 at = fiber_new(a[0], &f); S32(c->fs + 0x10, at); return at; }
W(ConvertThreadToFiberEx, 2) { Fiber *f; if (L32(c->fs + 0x10)) return win_error(1280); const u32 at = fiber_new(a[0], &f); S32(c->fs + 0x10, at); return at; }
W(CreateFiber, 3)
{
    Fiber *f; const u32 at = fiber_new(a[2], &f), n = ((a[0] ? a[0] : 0x100000u) + 0xFFFFu) & ~0xFFFFu, s = win_alloc(0, n, 0x3000, 4);
    if (!s) return 0;
    f->start = a[1]; f->cpu.esp = s + n - 64; f->cpu.cw = 0x27F; f->cpu.mxcsr = 0x1F80; f->list = ~0u; f->base = s + n; f->limit = s;
    const size_t room = 16u << 20;
    f->stack = mmap(NULL, room, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    fiber_ready(&f->u, f->stack, room, fiber_main);
    return at;
}
W(SwitchToFiber, 1)
{
    const u32 t = me->teb; Fiber *const from = g_fiber[L32(L32(t + 0x10) + 4)], *const to = g_fiber[L32(a[0] + 4)];
    if (from == to) return 0;
    from->list = L32(t); from->base = L32(t + 4); from->limit = L32(t + 8);
    S32(t, to->list); S32(t + 4, to->base); S32(t + 8, to->limit); S32(t + 0x10, a[0]);
    if (!to->stack && to->cpu.fs == 0) to->cpu.fs = t;
    static _Thread_local Cpu *home;                            /* the thread's first fiber goes on with the thread's own registers */
    if (!home) home = &me->cpu;
    if (to->stack) to->cpu.fs = t;
    me->now = to->stack ? &to->cpu : home;
    FIBER_SWAP(&from->u, &to->u);
    return 0;
}
W(DeleteFiber, 1)
{
    const u32 k = L32(a[0] + 4); Fiber *f = g_fiber[k];
    if (!f) return 0;
    if (f->stack) { munmap(f->stack, 16u << 20); w_VirtualFree(c, (const u32[]){f->limit, 0, 0x8000}); }
    free(f); g_fiber[k] = NULL; heap_put(a[0]);
    return 0;
}

/* ---------------------------------------------------------------- exceptions */
static u32 g_vectored[16], g_top_filter;
int win_vectored(Cpu *c, u32 both) { for (int k = 0; k < 16; ++k) if (g_vectored[k] && CALL(c, g_vectored[k], both) == ~0u) return 1; return 0; }
void win_unhandled(Cpu *c, u32 both) { if (g_top_filter) { const u32 f = g_top_filter; g_top_filter = 0; CALL(c, f, both); } }
W(AddVectoredExceptionHandler, 2)
{
    if (a[0]) { memmove(g_vectored + 1, g_vectored, sizeof g_vectored - 4); g_vectored[0] = a[1]; return a[1]; }
    for (int k = 0; k < 16; ++k) if (!g_vectored[k]) { g_vectored[k] = a[1]; return a[1]; }
    return 0;
}
W(RemoveVectoredExceptionHandler, 1) { for (int k = 0; k < 16; ++k) if (g_vectored[k] == a[0]) g_vectored[k] = 0; return 1; }
W(SetUnhandledExceptionFilter, 1) { const u32 was = g_top_filter; g_top_filter = a[0]; return was; }
W(UnhandledExceptionFilter, 1) { win_unhandled(c, a[0]); return 1; }
W(RaiseException, 4)
{
    if (a[0] == 0x406D1388u) return 0;                         /* a thread's name, for a debugger */
    x86_raise(c, a[0], a[1], a[2], a[3], L32(c->esp));
    return 0;
}
W(RtlUnwind, 4) { x86_unwind(c, a[0], a[2], a[3]); return a[3]; }
W(RtlCaptureContext, 1) { memset(AT(a[0]), 0, 0x2CC); S32(a[0], 0x1003F); S32(a[0] + 0xB4, c->ebp); S32(a[0] + 0xB8, L32(c->esp)); S32(a[0] + 0xC4, c->esp + 8); return 0; }
W(RtlCaptureStackBackTrace, 4) { return 0; }
W(IsDebuggerPresent, 0) { return 0; }
W(EncodePointer, 1) { return a[0]; }
W(DecodePointer, 1) { return a[0]; }
W(IsProcessorFeaturePresent, 1) { return a[0] == 10 || a[0] == 6 || a[0] == 13; }       /* SSE2, SSE, SSE3; not "fail fast" */
/* the processor stopped at an address: a page that is watched, a stray pointer of the program, or a mistake of ours */
static void on_fault(int s, siginfo_t *i, void *u)
{
    (void)u;
    const u64 at = (u64)(uintptr_t)i->si_addr - X86_AT;
    if (s == SIGSEGV && at < 1ull << 32) {
        const u32 p = (u32)(at >> 12);
        if (watch_fault(p)) return;
        if (me) {
            Cpu *c = me->now;
            static _Thread_local int deep;
            if (deep++ < 3) {
                if (win_verbose) { fprintf(stderr, "[win] the program touched %08x\n", (u32)at); x86_where(c); }
                sigset_t none; sigemptyset(&none); sigaddset(&none, SIGSEGV); pthread_sigmask(SIG_UNBLOCK, &none, NULL);
                c->esp -= 0x8000;                              /* the function's own variables lie under c->esp: stay clear of them */
                const u32 e = c->esp -= 8; S32(e, 0); S32(e + 4, (u32)at);
                deep = 0;
                x86_raise(c, 0xC0000005u, 0, 2, e, L32(c->esp + 0x8008));
            }
            fprintf(stderr, "[x86] stopped: the program touched %08x\n", (u32)at); x86_where(c);
        }
    } else { fprintf(stderr, "[x86] stopped: signal %d at %p\n", s, i->si_addr); if (me) x86_where(me->now); }
    signal(s, SIG_DFL); raise(s);
}

/* ---------------------------------------------------------------- the machine */
W(GetSystemInfo, 1) { memset(AT(a[0]), 0, 36); S32(a[0] + 4, 4096); S32(a[0] + 8, 0x10000); S32(a[0] + 12, 0x7FFEFFFF); S32(a[0] + 16, 1); S32(a[0] + 20, 1); S32(a[0] + 24, 586); S32(a[0] + 28, 0x10000); S16(a[0] + 32, 6); return 0; }
W(GetNativeSystemInfo, 1) { return w_GetSystemInfo(c, a); }
W(GetProcessAffinityMask, 3) { S32(a[1], 1); S32(a[2], 1); return 1; }
W(SetProcessAffinityMask, 2) { return 1; }
W(SetThreadAffinityMask, 2) { return 1; }
static u32 memory_info(u32 at, u32 n) { u32 pages = 0, all; FILE *f = fopen("/proc/self/statm", "r"); if (f) { if (fscanf(f, "%u %u", &all, &pages) != 2) pages = 0; fclose(f); } memset(AT(at), 0, n); S32(at, n); for (u32 k = 8; k < n && k <= 12; k += 4) S32(at + k, pages * 4096); if (n >= 40) S32(at + 32, pages * 4096); return 1; }
W(K32GetProcessMemoryInfo, 3) { return memory_info(a[1], a[2]); }
W(GetProcessMemoryInfo, 3) { return memory_info(a[1], a[2]); }
W(GetProcessIoCounters, 2) { memset(AT(a[1]), 0, 48); return 1; }
W(GlobalMemoryStatusEx, 1) { const u64 all = (u64)sysconf(_SC_PHYS_PAGES) * 4096, left = (u64)sysconf(_SC_AVPHYS_PAGES) * 4096; S32(a[0] + 4, (u32)(100 - left * 100 / all)); S64(a[0] + 8, all); S64(a[0] + 16, left); S64(a[0] + 24, all); S64(a[0] + 32, left); S64(a[0] + 40, 0x7FFE0000u); S64(a[0] + 48, 0x40000000u); S64(a[0] + 56, 0); return 1; }
W(CreateToolhelp32Snapshot, 2) { return ~0u; }
W(Thread32First, 2) { return 0; }
W(Thread32Next, 2) { return 0; }
W(Module32First, 2) { return 0; }
W(Module32Next, 2) { return 0; }
W(RtlGetVersion, 1) { S32(a[0] + 4, 10); S32(a[0] + 8, 0); S32(a[0] + 12, 19045); S32(a[0] + 16, 2); return 0; }
W(ExitProcess, 1) { if (a[0]) { fprintf(stderr, "[win] the game ends itself with code %u\n", a[0]); x86_where(c); } done(a[0]); }
W(TerminateProcess, 2) { if (a[0] == ~0u) done(a[1]); if (OB(a[0])->kind == H_PROCESS && OB(a[0])->pid > 0) kill(OB(a[0])->pid, SIGTERM); return 1; }
W(NtTerminateProcess, 2) { done(a[1]); }
W(RtlExitUserProcess, 1) { done(a[0]); }
W(GetExitCodeProcess, 2) { S32(a[1], 259); return 1; }
W(OpenProcess, 3) { return win_error(5); }

/* the libraries: all functions are in one list, so a library is only a number; those that aren't here can't be loaded */
static const char *const LIBS[] = {"kernel32", "user32", "gdi32", "winmm", "ntdll", "psapi", "shell32", "ws2_32", "winhttp", "bcrypt", "advapi32", "ole32", "xinput1_4", "dwmapi"};
static u32 library(const char *n)
{
    const u32 mod = mod_find(n);
    if (mod) return mod;
    const char *b = n; for (const char *p = n; *p; ++p) if (*p == '\\' || *p == '/') b = p + 1;
    for (u32 k = 0; k < sizeof LIBS / sizeof *LIBS; ++k) { const size_t l = strlen(LIBS[k]); if (!strncasecmp(b, LIBS[k], l) && (!b[l] || !strcasecmp(b + l, ".dll"))) return 0x70000000u + 0x10000u * k; }
    if (win_verbose) fprintf(stderr, "[win] no library %s\n", n);
    return win_error(126);
}
static char *narrow(char *o, u32 n, u32 at) { u32 k = 0; for (; k + 1 < n && L16(at + 2 * k); ++k) o[k] = (char)(L16(at + 2 * k) < 128 ? L16(at + 2 * k) : '?'); o[k] = 0; return o; }
static u32 load(Cpu *c, const char *n)                        /* a DLL that lies there as a file is a mod's */
{
    char host[4096]; host_path(host, n);
    const u32 h = strpbrk(n, "\\/") && !access(host, R_OK) ? mod_load(c, n) : library(n);
    return h ? h : win_error(126);
}
W(LoadLibraryA, 1) { return load(c, STR(a[0])); }
W(LoadLibraryExA, 3) { return load(c, STR(a[0])); }
W(LoadLibraryW, 1) { char n[1024]; return load(c, narrow(n, 1024, a[0])); }
W(LoadLibraryExW, 3) { char n[1024]; return load(c, narrow(n, 1024, a[0])); }
W(GetModuleHandleA, 1) { return a[0] ? library(STR(a[0])) : x86_base; }
W(GetModuleHandleW, 1) { char n[260]; return a[0] ? library(narrow(n, 260, a[0])) : x86_base; }
W(GetModuleHandleExW, 3) { char n[260]; const u32 in = mod_base(a[1]), h = a[0] & 4 || !a[1] ? in ? in : x86_base : library(narrow(n, 260, a[1])); S32(a[2], h); return h != 0; }
W(GetModuleHandleExA, 3) { const u32 in = mod_base(a[1]), h = a[0] & 4 || !a[1] ? in ? in : x86_base : library(STR(a[1])); S32(a[2], h); return h != 0; }
W(FreeLibrary, 1) { return 1; }
W(GetProcAddress, 2)
{
    const u32 mod = mod_base(a[0]), f = mod ? mod_function(mod, a[1]) : a[1] >> 16 ? win_function(STR(a[1])) : 0;
    if (!f) { if (win_verbose) fprintf(stderr, a[1] >> 16 ? "[win] no function %s\n" : "[win] no function by number\n", STR(a[1])); return win_error(127); }
    return f;
}

/* ---------------------------------------------------------------- start */
void win_files_init(int argc, char **argv);
void win_imports(u32 base)                                    /* the addresses of our functions, where a program or a DLL looks for Windows' */
{
    const u32 dir = L32(base + L32(base + 0x3C) + 24 + 96 + 8);
    if (dir) for (u32 d = base + dir; L32(d + 12); d += 20)
        for (u32 n = base + (L32(d) ? L32(d) : L32(d + 16)), i = base + L32(d + 16); L32(n); n += 4, i += 4) {
            const char *const name = L32(n) >> 31 ? "(by number)" : STR(base + L32(n) + 2);
            if (!win_function(name)) { win_add(name, 0, missing); if (win_verbose) fprintf(stderr, "[win] missing: %s\n", name); }
            S32(i, win_function(name));
        }
}
#ifdef NET_TEST
/* three threads write to the same watched pages at once while a fourth looks and resets: nobody is stopped and no write goes unseen */
enum { WT_PAGES = 64, WT_ROUNDS = 3000 };
static u32 wt_at; static int wt_end; static u32 wt_seen[WT_PAGES][3];
static void *wt_write(void *x)
{
    const int k = (int)(long)x;
    for (u32 r = 1; r <= WT_ROUNDS; ++r) for (u32 q = 0; q < WT_PAGES; ++q) __atomic_store_n((u32 *)AT(wt_at + (q << 12) + 64u * (u32)k), r, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&wt_end, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void wt_look(Cpu *c, u32 list)
{
    S32(list + 4096, WT_PAGES); const u32 a[6] = {1, wt_at, WT_PAGES << 12, list, list + 4096, 0};
    w_GetWriteWatch(c, a);
    for (u32 n = L32(list + 4096), i = 0; i < n; ++i) { const u32 q = (L32(list + 4 * i) - wt_at) >> 12; for (int k = 0; k < 3; ++k) wt_seen[q][k] = __atomic_load_n((u32 *)AT(wt_at + (q << 12) + 64u * (u32)k), __ATOMIC_SEQ_CST); }
}
static void watch_test(Cpu *c)
{
    const u32 v[4] = {0, WT_PAGES << 12, 0x203000, 4}, l[4] = {0, 8192, 0x3000, 4}; wt_at = w_VirtualAlloc(c, v); const u32 list = w_VirtualAlloc(c, l);
    pthread_t t[3]; for (long k = 0; k < 3; ++k) pthread_create(&t[k], NULL, wt_write, (void *)k);
    while (__atomic_load_n(&wt_end, __ATOMIC_SEQ_CST) < 3) wt_look(c, list);
    for (int k = 0; k < 3; ++k) pthread_join(t[k], NULL);
    wt_look(c, list);
    int lost = 0; for (int q = 0; q < WT_PAGES; ++q) for (int k = 0; k < 3; ++k) lost += wt_seen[q][k] != WT_ROUNDS;
    fprintf(stderr, "watched pages: %s, %d writes unseen\n", lost ? "WRONG" : "ok", lost);
    if (lost) done(1);
}
/* four threads call functions by their addresses at once ("return N" ones, whose answer is known): each gets the one it asked for */
static u32 ct_at[256], ct_n; static int ct_bad;
static void *call_many(void *x)
{
    Cpu *c = x; u32 r = (u32)(uintptr_t)x >> 4 | 1;
    for (int i = 0; i < 4000000; ++i) {
        r ^= r << 13; r ^= r >> 17; r ^= r << 5;
        const u32 f = ct_at[r % ct_n];
        if (x86_call(c, f, 0, NULL) != L32(f + 1)) __atomic_add_fetch(&ct_bad, 1, __ATOMIC_SEQ_CST);
        if (!(i & 0xFFFF)) x86_forget();
    }
    return NULL;
}
static void call_test(void)
{
    for (u32 k = 0; k < x86_count && ct_n < 256; ++k) if (L8(x86_table[k].at) == 0xB8 && L8(x86_table[k].at + 5) == 0xC3) ct_at[ct_n++] = x86_table[k].at;
    pthread_t t[4]; for (int k = 0; k < 4; ++k) { Thread *n = thread_new(0); pthread_create(&t[k], NULL, call_many, &n->cpu); }
    for (int k = 0; k < 4; ++k) pthread_join(t[k], NULL);
    fprintf(stderr, "calls by address: %s, %d of 16 million wrong, %u functions\n", ct_bad || ct_n < 16 ? "WRONG" : "ok", ct_bad, ct_n);
    if (ct_bad || ct_n < 16) done(1);
}
#endif
static void *run(void *p)
{
    (void)p; signal_stack();
    win_enter();
    const u32 pe = x86_base + L32(x86_base + 0x3C), stack = L32(pe + 24 + 72);
    g_tls = L32(pe + 24 + 96 + 72) ? x86_base + L32(pe + 24 + 96 + 72) : 0;
    g_peb = win_alloc(0, 0x10000, 0x3000, 4); S32(g_peb + 8, x86_base); S32(g_peb + 0x10, g_peb + 0x1000); S32(g_peb + 0x64, 1); S32(g_peb + 0xA4, 10);
    if (g_tls) S32(L32(g_tls + 8), 0);
    win_imports(x86_base);
    me = thread_new(stack > 0x800000u ? stack : 0x800000u); me->main = 1; me->handle = object(H_THREAD); ++OB(me->handle)->refs;
    x86_guard(x86_base);
#ifdef NET_TEST                              /* X=-DNET_TEST build-lib.sh DIR; then as always: win_net.c checks itself and stops */
    watch_test(me->now); call_test();
    u32 net_test(Cpu *); done(net_test(me->now));
#endif
    callbacks(me->now, 1);
    const u32 r = CALL(me->now, x86_entry);
    done(r);
}
/* the program's own memory, protected as its file says, once the addresses of our functions are in */
void x86_guard(u32 base)
{
    const u32 pe = base + L32(base + 0x3C), n = L16(pe + 6), s = pe + 24 + L16(pe + 20);
    set_pages(base >> 12, 1, 2);
    for (u32 k = 0; k < n; ++k) { const u32 h = s + 40 * k, f = L32(h + 36); set_pages((base + L32(h + 12)) >> 12, (L32(h + 8) + 4095) >> 12, f & 0x20000000u ? 0x20 : f & 0x80000000u ? 4 : 2); }
}
/* ---- ROWS OF A PICTURE ON THREE CORES. ntr::gx_parallel_rows's own threads would take turns here (win_enter); its rows are each their
   own, so they may run at once: two helpers do a part each without the turn, and ask for one only around a Windows function. */
enum { HELPERS = 2 };
static struct { sem_t go; Thread *t; int y0, y1; } g_help[HELPERS]; static sem_t g_helped; static u32 g_rows_fn, g_rows_ctx;
static void *help_main(void *x)
{
    const long k = (long)x; me = g_help[k].t; me->loose = 1; if (host_on()) win_core(5);
    for (;;) { while (sem_wait(&g_help[k].go)) { } const u32 a[3] = {g_rows_ctx, (u32)g_help[k].y0, (u32)g_help[k].y1}; x86_call(&me->cpu, g_rows_fn, 3, a); sem_post(&g_helped); }
    return NULL;
}
void HOOK_parallel_rows(Cpu *c)                 /* (rows, min_rows, fn(ctx, y0, y1), ctx, switch) */
{
    static int busy, there;
    const int rows = (i32)L32(c->esp + 4), least = (i32)L32(c->esp + 8);
    if (busy || rows < least || rows < 3 || L32(AT_par_serial) || win_loose()) { ORIG_parallel_rows(c); return; }
    if (!there) {
        there = 1; sem_init(&g_helped, 0, 0);
        for (long k = 0; k < HELPERS; ++k) { pthread_t p; sem_init(&g_help[k].go, 0, 0); g_help[k].t = thread_new(1u << 20); if (!g_help[k].t || pthread_create(&p, NULL, help_main, (void *)k)) there = 0; }
    }
    if (!there) { ORIG_parallel_rows(c); return; }
    busy = 1; g_rows_fn = L32(c->esp + 12); g_rows_ctx = L32(c->esp + 16);
    for (int k = 0; k < HELPERS; ++k) { g_help[k].y0 = rows * (k + 1) / (HELPERS + 1); g_help[k].y1 = rows * (k + 2) / (HELPERS + 1); sem_post(&g_help[k].go); }
    const u32 a[3] = {g_rows_ctx, 0, (u32)(rows / (HELPERS + 1))};
    x86_call(c, g_rows_fn, 3, a);
    win_leave(); for (int k = 0; k < HELPERS; ++k) while (sem_wait(&g_helped)) { } win_enter();
    busy = 0; c->esp += 4;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s TRANSLATED-DIR GAME-DIR [ARGUMENTS]\n", argv[0]); return 2; }
    clock_gettime(CLOCK_MONOTONIC, &g_t0);
    pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setclock(&ca, CLOCK_MONOTONIC); pthread_cond_init(&g_c, &ca);
    const char *v = getenv("X86_VERBOSE"); win_verbose = v ? atoi(v) : 0;
    if (x86_map()) { perror("the program's 4 GB"); return 1; }
    char p[8192]; snprintf(p, sizeof p, "%s/names.txt", argv[1]); x86_names(p);
    snprintf(p, sizeof p, "%s/image.bin", argv[1]);
    const u32 b = x86_base >> 12, n = (x86_size + 4095) >> 12;
    for (u32 k = b; k < b + n; ++k) { g_state[k] = USED; g_from[k] = b; }
    set_pages(b, n, 4);
    FILE *f = fopen(p, "rb"); if (!f) { perror(p); return 1; }
    const size_t got = fread(AT(x86_base), 1, x86_size, f); fclose(f);
    if (got < 4096) { fprintf(stderr, "%s is too short\n", p); return 1; }
    { char *const d = realpath(argv[1], NULL); if (d) setenv("X86_DIR", d, 1); free(d); }       /* for win_next, after the folder has changed */
    mods_init(argv[1], argv[2]);                              /* both may be relative to where we still are */
    if (!realpath(argv[2], win_dir) || chdir(win_dir)) { perror(argv[2]); return 1; }
    host_start();
    win_files_init(argc - 2, argv + 2);
    struct sigaction sa = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER};
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); signal(SIGPIPE, SIG_IGN);
    pthread_t t; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 512u << 20);
    if (pthread_create(&t, &at, run, NULL)) { perror("thread"); return 1; }
    pthread_join(t, NULL);
    return 0;
}
