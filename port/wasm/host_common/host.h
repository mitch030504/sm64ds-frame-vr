/* port/wasm/host_common/host.h -- shared by the files of both native hosts.
 *
 * A host runs the wasm2c output of the port (module name "sm64") and implements its
 * imports: WASI preview 1 (host_common/wasi.c) and the "port" module of
 * host/port_host.h (host_linux/ on SDL2, host_ps3/ on PSL1GHT). No game data lives
 * here. */
#ifndef PORT_WASM_HOST_H
#define PORT_WASM_HOST_H

#include "hostmem.h"

struct w2c_port {
    int unused;
};
struct w2c_wasi__snapshot__preview1 {
    int unused;
};

extern int g_trace;      /* log file opens and other host calls */

/* ---- what each host supplies (its main.c) */
__attribute__((format(printf, 1, 2))) void host_log(const char *fmt, ...);
__attribute__((noreturn, format(printf, 1, 2))) void host_fatal(const char *fmt, ...);
__attribute__((noreturn)) void host_exit(int code);
/* What the module writes to its standard output (1) or error (2). */
void host_console(int fd, const void *text, size_t n);
/* A clock that only goes forward (realtime = 0) or the time of day since 1970, in ns. */
uint64_t host_clock_ns(int realtime);
void host_sleep_ns(uint64_t ns);
/* "name+0x12" of a place in the program, or its address where names are not at hand */
const char *host_place(const void *pc, char *buf, size_t cap);
/* Where the function that asks was called from (up = 0), where that one was (1), ... */
const void *host_caller(int up);
/* Where a function's code starts. On the PS3 a function pointer is the address of a
   descriptor, and the code's address is the first thing in it. */
static inline const void *host_code(const void *fn)
{
#ifdef HOST_PS3
    return fn ? *(const void *const *)fn : NULL;
#else
    return fn;
#endif
}
/* a VK_* code by the name of its key ("Return", "Escape", "Up"), 0 if there is none */
int host_vk_by_name(const char *name);

/* ---- wasi.c */
int wasi_init(const char *root);
/* Two players (host_linux/coop.c): before the fork, and in player 2's process after it, which
   needs its own place in every open file. */
void wasi_second_player(void);
int wasi_reopen(void);
int host_turbo(void);            /* waits move the clock on instead of sleeping */
void host_clock_hold(uint64_t ns);
uint64_t host_now_ns(void);      /* the module's monotonic clock */

#endif
