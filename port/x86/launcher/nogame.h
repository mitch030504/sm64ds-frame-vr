/* port/x86/launcher/nogame.h -- once per program: screen.c, ../quest/panel.c */
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include "hostmem.h"
#include "host.h"
#include "testaid.h"
#include "xr.h"

/* what xr.c, vr.c and gx_vk.c want of a host; there is no game here */
w2c_sm64 g_inst;
void host_log(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); }
void host_fatal(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); fputc('\n', stderr); _exit(71); }
uint64_t host_clock_ns(int real) { struct timespec t; clock_gettime(real ? CLOCK_REALTIME : CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
void host_sleep_ns(uint64_t ns) { nanosleep(&(struct timespec){(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)}, NULL); }
uint32_t host_presented(void) { return 0; }
int aid_wants(void) { return 0; }
uint32_t aid_present(const uint32_t *px, int w, int h, int pitch) { (void)px; (void)w; (void)h; (void)pitch; return 0; }
