/* port/x86/testlib.c -- for difftest.py: runs one translated function; anything it can't do comes back as an address */
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include "run.h"
static sigjmp_buf g_out;
static u32 g_at;
volatile int x86_want;
int win_verbose;
void yield(Cpu *c) { (void)c; }
u64 ticks(void) { return 0; }
void win_call(Cpu *c, u32 to) { trap(c, to); }
int win_readable(u32 at, u32 n) { (void)at; (void)n; return 1; }
int win_vectored(Cpu *c, u32 both) { (void)c; (void)both; return 0; }
void win_unhandled(Cpu *c, u32 both) { (void)both; trap(c, 0xE0); }
static void stop(Cpu *c, u32 at) { (void)c; g_at = at ? at : 1; siglongjmp(g_out, 1); }
int test_map(void) { x86_trap = stop; return x86_map() || mprotect((void *)X86_AT, 1ull << 32, PROT_READ | PROT_WRITE); }
static void crash(int s) { (void)s; g_at = 0xDEAD; siglongjmp(g_out, 1); }
u32 test_run(u32 f, Cpu *c)
{
    signal(SIGSEGV, crash); signal(SIGALRM, crash); alarm(5);
    g_at = 0;
    if (!sigsetjmp(g_out, 1)) icall(c, f);
    alarm(0);
    return g_at;
}
