/* port/x86/run.h -- between cpu.c, win*.c and what plugs into them */
#ifndef X86_RUN_H
#define X86_RUN_H
#include "cpu.h"
#define WIN_AT 0xF8000000u           /* the stand-in addresses of Windows' functions start here (win.c) */
extern int win_verbose;
extern void (*x86_trap)(Cpu *, u32);
int x86_map(void);
void x86_names(const char *path);
const char *x86_name(u32 at);
void x86_where(Cpu *c);
const Entry *x86_find(const Entry *t, u32 n, u32 to); const Entry *x86_entry_of(u32 to); void x86_forget(void); void x86_extent(u32 at, u32 *s, u32 *e);
/* mods.c */
void mods_init(const char *app, const char *kit);
u32 mod_load(Cpu *c, const char *name); u32 mod_find(const char *name); u32 mod_function(u32 base, u32 name); u32 mod_base(u32 a);
const char *mod_path(u32 base); const char *mod_name(u32 a);
const Entry *mod_entry(u32 to);
void x86_code_changed(u32 at, u32 n);                    /* the program wrote there, or may have */
int win_image(u32 at, u32 size); void win_imports(u32 base);
u32 x86_call(Cpu *c, u32 f, int n, const u32 *a);
#define CALL(c, f, ...) x86_call(c, f, (int)(sizeof((u32[]){__VA_ARGS__}) / 4), (const u32[]){__VA_ARGS__})
void x86_raise(Cpu *c, u32 code, u32 flags, u32 n, u32 args, u32 at);
void x86_unwind(Cpu *c, u32 target, u32 rec, u32 value);
void win_call(Cpu *c, u32 to);
int win_readable(u32 at, u32 n);
int win_vectored(Cpu *c, u32 both);
void win_unhandled(Cpu *c, u32 both);
/* win.c: a function of Windows is `W(Name, how many arguments) { ... return what goes in eax; }`, a[] its arguments. -1: the caller takes them off. */
typedef u32 WinFn(Cpu *c, const u32 *a);
void win_add(const char *name, int args, WinFn *f);
#define W(name, n) static WinFn w_##name; __attribute__((constructor)) static void r_##name(void) { win_add(#name, n, w_##name); } static u32 w_##name(__attribute__((unused)) Cpu *c, __attribute__((unused)) const u32 *a)
#define STR(at) ((char *)AT(at))
u32 win_function(const char *name);                      /* its stand-in address, 0: not here */
void win_leave(void); void win_enter(void);              /* around anything that waits: lets the program's other threads run */
u32 win_alloc(u32 at, u32 size, u32 how, u32 prot);      /* VirtualAlloc */
u32 heap_get(u32 size); void heap_put(u32 at);           /* zeroed */
u32 win_error(u32 e);                                    /* SetLastError; answers 0 */
typedef struct Thread Thread;
Cpu *win_cpu(void);
u64 win_now(void);                                       /* 100 ns since the start */
void win_core(int first);                /* the calling thread: on the cores from there to 7 */
u64 win_ticks(u64 ns);                                   /* the same of a time on CLOCK_MONOTONIC */
extern void (*win_end)(void);                            /* what is to be put away before the program ends */
void win_next(void);                                     /* the program it has started, if any, in its own place */
u32 win_event(int manual, int set); void win_set(u32 h, int on);
u32 win_start(u32 f, u32 arg);
u32 to_guest(u32 at, u32 room, const char *s);           /* copies with the 0; answers the length */
void host_path(char out[4096], const char *windows);
void windows_path(char out[4096], const char *host);
extern char win_dir[4096];                               /* where the program lies */
void x86_guard(u32 base);
#endif
