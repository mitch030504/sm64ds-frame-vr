/* port/x86/fiber.h -- makecontext and swapcontext, for win.c's fibers. Android has none, so there it is these few lines for ARM64: what a function keeps for its caller, and nothing of the signals.
   Test: cc -DFIBER_TEST=1 -x c fiber.h -o t && ./t */
#ifndef PORT_X86_FIBER_H
#define PORT_X86_FIBER_H
#if defined __ANDROID__ || FIBER_TEST
typedef struct FiberRegs { void *sp; } FiberRegs;
void fiber_swap(void **from, void *to);
__asm__(".text\n.p2align 2\n.global fiber_swap\n.hidden fiber_swap\n.type fiber_swap,%function\nfiber_swap:\n"
    " sub sp,sp,#176\n stp x19,x20,[sp,#0]\n stp x21,x22,[sp,#16]\n stp x23,x24,[sp,#32]\n stp x25,x26,[sp,#48]\n stp x27,x28,[sp,#64]\n stp x29,x30,[sp,#80]\n"
    " stp d8,d9,[sp,#96]\n stp d10,d11,[sp,#112]\n stp d12,d13,[sp,#128]\n stp d14,d15,[sp,#144]\n mrs x9,fpcr\n str x9,[sp,#160]\n mov x9,sp\n str x9,[x0]\n"
    " mov sp,x1\n ldp x19,x20,[sp,#0]\n ldp x21,x22,[sp,#16]\n ldp x23,x24,[sp,#32]\n ldp x25,x26,[sp,#48]\n ldp x27,x28,[sp,#64]\n ldp x29,x30,[sp,#80]\n"
    " ldp d8,d9,[sp,#96]\n ldp d10,d11,[sp,#112]\n ldp d12,d13,[sp,#128]\n ldp d14,d15,[sp,#144]\n ldr x9,[sp,#160]\n msr fpcr,x9\n add sp,sp,#176\n ret\n.size fiber_swap,.-fiber_swap\n");
static void fiber_ready(FiberRegs *f, void *stack, unsigned long room, void (*run)(void))      /* run() must not return */
{
    unsigned long *s = (unsigned long *)(((unsigned long)stack + room) & ~15ul) - 22, fpcr;
    for (int i = 0; i < 22; ++i) s[i] = 0;
    __asm__("mrs %0,fpcr" : "=r"(fpcr));
    s[11] = (unsigned long)run; s[20] = fpcr;
    f->sp = s;
}
#define FIBER_SWAP(from, to) fiber_swap(&(from)->sp, (to)->sp)
#else
#include <ucontext.h>
typedef ucontext_t FiberRegs;
static void fiber_ready(FiberRegs *f, void *stack, unsigned long room, void (*run)(void))
{
    getcontext(f); f->uc_stack.ss_sp = stack; f->uc_stack.ss_size = room; f->uc_link = NULL;
    makecontext(f, run, 0);
}
#define FIBER_SWAP(from, to) swapcontext(from, to)
#endif
#if FIBER_TEST
#include <assert.h>
#include <stdio.h>
static FiberRegs a, b; static double seen; static char room[65536];
static void other(void) { for (double x = 1.5;; x *= 2) { seen = x; FIBER_SWAP(&b, &a); } }
int main(void)
{
    fiber_ready(&b, room, sizeof room, other);
    double keep = 3.25; long n = 7;
    for (int i = 0; i < 5; ++i) { FIBER_SWAP(&a, &b); keep += 1; n *= 3; assert(seen == 1.5 * (1 << i)); }
    assert(keep == 8.25 && n == 1701); puts("fiber: ok"); return 0;
}
#endif
#endif
