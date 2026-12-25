/* port/x86/cpu.h -- what the C made by x86c.py runs on: the program's registers, its memory, its instructions. */
#ifndef X86_CPU_H
#define X86_CPU_H
#include <math.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t i8; typedef int16_t i16; typedef int32_t i32; typedef int64_t i64;

typedef u8 vb_ __attribute__((vector_size(16))); typedef u16 vw_ __attribute__((vector_size(16))); typedef u32 vu_ __attribute__((vector_size(16)));
typedef u64 vq_ __attribute__((vector_size(16))); typedef float vf_ __attribute__((vector_size(16))); typedef double vd_ __attribute__((vector_size(16)));
typedef union {
    u8 b[16]; i8 sb[16]; u16 w[8]; i16 sw[8]; u32 u[4]; i32 i[4]; u64 q[2]; float f[4]; double d[2];
    vb_ vb; vw_ vw; vu_ vu; vq_ vq; vf_ vf; vd_ vd;
} V;

/* One for each thread of the program; a fiber takes it along. Between functions the registers are here, inside one in variables. */
typedef struct Cpu {
    u32 eax, ecx, edx, ebx, esp, ebp, esi, edi;
    V xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7;
    double st[8];
    u32 top, sw, cw, mxcsr, fs, df, idf;
    struct Eh *eh; u32 go;
} Cpu;

/* A function that catches exceptions stands here while it runs. A throw ends in eh_jump: back into that function's C frame, and
   from there on at the address where the program goes on, as a function that finishes the rest. */
typedef struct Eh { struct Eh *prev; u32 esp; jmp_buf buf; } Eh;
void eh_jump(Cpu *c, u32 to) __attribute__((noreturn));
void eh_go(Cpu *c);

/* The program's 4 GB start here, so an address is one addition and no pointer has to be read first. */
#define X86_AT 0x100000000ull
#define AT(a) ((u8 *)(uintptr_t)(X86_AT + (u32)(a)))
#define LOAD_(n, t) static inline t L##n(u32 a) { t v; memcpy(&v, AT(a), sizeof v); return v; } static inline void S##n(u32 a, u64 x) { t v = (t)x; memcpy(AT(a), &v, sizeof v); }
LOAD_(8, u8) LOAD_(16, u16) LOAD_(32, u32) LOAD_(64, u64)
#undef LOAD_
static inline float LF(u32 a) { float v; memcpy(&v, AT(a), 4); return v; }
static inline double LD(u32 a) { double v; memcpy(&v, AT(a), 8); return v; }
static inline void SF(u32 a, float v) { memcpy(AT(a), &v, 4); }
static inline void SD(u32 a, double v) { memcpy(AT(a), &v, 8); }
static inline V LV16(u32 a) { V v; memcpy(&v, AT(a), 16); return v; }
static inline V LV8(u32 a) { V v; v.q[0] = L64(a); v.q[1] = 0; return v; }
static inline V LV4(u32 a) { V v; v.q[0] = L32(a); v.q[1] = 0; return v; }
static inline void SV16(u32 a, V v) { memcpy(AT(a), &v, 16); }
#define PUSH(v) do { esp -= 4; S32(esp, v); } while (0)

/* cpu.c, win.c */
typedef struct { u32 at; void (*f)(Cpu *); } Entry;
extern const Entry x86_table[];
typedef struct { const Entry *table; u32 count, base, size, entry; } Module;      /* a mod's DLL, or functions made anew because a mod changed them */
extern const u32 x86_count, x86_entry, x86_base, x86_size;
void icall(Cpu *c, u32 to);        /* a function of the program or, by its stand-in address, of Windows */
void trap(Cpu *c, u32 at) __attribute__((noreturn, cold));
/* One thread of the program runs at a time, so that what one wrote is there for the next without a word about barriers. It
   lets the others in when it waits for something, and here, at the end of a loop's turn, when one has waited long enough. */
extern volatile int x86_want;
void yield(Cpu *c);
#define BACK(at) if (__builtin_expect(x86_want, 0)) yield(c);

static inline int parity(u32 v) { return !(__builtin_popcount(v & 255) & 1); }
void div_fault(Cpu *c, u32 at) __attribute__((noreturn, cold));
static inline void divu(Cpu *c, u32 at, u32 *a, u32 *d, u32 by, int game)
{
    if (game && !by) { *d = 0; return; }
    const u64 n = (u64)*d << 32 | *a;
    if (*d >= by) div_fault(c, at);      /* by 0, or too large an answer */
    *a = (u32)(n / by); *d = (u32)(n % by);
}
static inline void divs(Cpu *c, u32 at, u32 *a, u32 *d, u32 by, int game)
{
    if (game && (!by || (by == ~0u && *a == 0x80000000u))) { *d = 0; return; }
    const i64 n = (i64)((u64)*d << 32 | *a), b = (i32)by;
    if (!b || (n == INT64_MIN && b == -1)) div_fault(c, at);
    const i64 q = n / b;
    if (q != (i32)q) div_fault(c, at);
    *a = (u32)q; *d = (u32)(n % b);
}
void cpuid(u32 *a, u32 *b, u32 *c, u32 *d);
u64 ticks(void);

static inline void str_movs(int df, u32 *edi, u32 *esi, u32 *ecx, u32 n)
{
    const u32 k = *ecx * n;
    if (!df && (*edi - *esi >= k)) memmove(AT(*edi), AT(*esi), k);          /* forwards, and nothing that is still to be read is written over */
    else for (u32 i = 0; i < *ecx; ++i) { const u32 o = df ? 0u - i * n : i * n; memmove(AT(*edi + o), AT(*esi + o), n); }
    *edi += df ? 0u - k : k; *esi += df ? 0u - k : k; *ecx = 0;
}
static inline void str_stos(int df, u32 *edi, u32 v, u32 *ecx, u32 n)
{
    const u32 k = *ecx * n;
    if (n == 1 && !df) memset(AT(*edi), (int)(v & 255), k);
    else for (u32 i = 0; i < *ecx; ++i) memcpy(AT(*edi + (df ? 0u - i * n : i * n)), &v, n);
    *edi += df ? 0u - k : k; *ecx = 0;
}

/* ---- x87, as doubles */
#define ST(n) c->st[(c->top + (n)) & 7]
#define FPUSH(v) do { const double p_ = (v); c->top = (c->top - 1) & 7; c->st[c->top] = p_; } while (0)
#define FPOP() (c->top = (c->top + 1) & 7)
static inline double f_round(const Cpu *c, double v)
{
    switch (c->cw >> 10 & 3) { case 1: return floor(v); case 2: return ceil(v); case 3: return trunc(v); default: return rint(v); }
}
static inline u64 f_to_int(const Cpu *c, double v, int n, int cut)
{
    const double r = cut ? trunc(v) : f_round(c, v), top = n == 2 ? 32768.0 : n == 4 ? 2147483648.0 : 9223372036854775808.0;
    return r >= -top && r < top ? (u64)(i64)r : n == 2 ? 0x8000u : n == 4 ? 0x80000000u : 0x8000000000000000ull;
}
static inline void f_com(Cpu *c, double x, double y) { c->sw = (c->sw & ~0x4500u) | (x != x || y != y ? 0x4500u : x < y ? 0x100u : x == y ? 0x4000u : 0); }
static inline void f_xam(Cpu *c)
{
    const double v = ST(0);
    c->sw = (c->sw & ~0x4700u) | (signbit(v) ? 0x200u : 0) | (v != v ? 0x100u : isinf(v) ? 0x500u : v == 0 ? 0x4000u : 0x400u);
}
void x87_fnstenv(Cpu *c, u32 at); void x87_fldenv(Cpu *c, u32 at); void x87_fnsave(Cpu *c, u32 at); void x87_frstor(Cpu *c, u32 at);
double load80(u32 at);
void store80(u32 at, double v);

/* ---- SSE */
static inline i32 to_i32(double v) { return v > -2147483649.0 && v < 2147483648.0 ? (i32)v : INT32_MIN; }
static inline i32 round_i32(double v) { const double r = rint(v); return r >= -2147483648.0 && r < 2147483648.0 ? (i32)r : INT32_MIN; }
static inline V v_u32(u32 x) { V v; v.q[0] = x; v.q[1] = 0; return v; }
static inline V v_low(V x) { x.q[1] = 0; return x; }
static inline u32 v_count(V x) { return x.q[0] > 255 ? 255u : (u32)x.q[0]; }
#define EACH(n) for (int k = 0; k < (n); ++k)
#define V2(name, n, set) static inline V v_##name(V x, V y) { V r; EACH(n) r.set; return r; }
#define V1(name, n, set) static inline V v_##name(V x) { V r = {{0}}; EACH(n) r.set; return r; }
V2(pandn, 2, q[k] = ~x.q[k] & y.q[k]) V2(andnps, 2, q[k] = ~x.q[k] & y.q[k]) V2(andnpd, 2, q[k] = ~x.q[k] & y.q[k])
V2(minps, 4, f[k] = x.f[k] < y.f[k] ? x.f[k] : y.f[k]) V2(maxps, 4, f[k] = x.f[k] > y.f[k] ? x.f[k] : y.f[k])
V2(minpd, 2, d[k] = x.d[k] < y.d[k] ? x.d[k] : y.d[k]) V2(maxpd, 2, d[k] = x.d[k] > y.d[k] ? x.d[k] : y.d[k])
V2(punpcklbw, 16, b[k] = k & 1 ? y.b[k / 2] : x.b[k / 2]) V2(punpckhbw, 16, b[k] = k & 1 ? y.b[8 + k / 2] : x.b[8 + k / 2])
V2(punpcklwd, 8, w[k] = k & 1 ? y.w[k / 2] : x.w[k / 2]) V2(punpckhwd, 8, w[k] = k & 1 ? y.w[4 + k / 2] : x.w[4 + k / 2])
V2(punpckldq, 4, u[k] = k & 1 ? y.u[k / 2] : x.u[k / 2]) V2(punpckhdq, 4, u[k] = k & 1 ? y.u[2 + k / 2] : x.u[2 + k / 2])
V2(punpcklqdq, 2, q[k] = k ? y.q[0] : x.q[0]) V2(punpckhqdq, 2, q[k] = k ? y.q[1] : x.q[1])
#define v_unpcklps v_punpckldq
#define v_unpckhps v_punpckhdq
#define v_unpcklpd v_punpcklqdq
#define v_unpckhpd v_punpckhqdq
static inline u8 sat_ub(i32 v) { return (u8)(v < 0 ? 0 : v > 255 ? 255 : v); }
static inline i8 sat_sb(i32 v) { return (i8)(v < -128 ? -128 : v > 127 ? 127 : v); }
static inline i16 sat_sw(i32 v) { return (i16)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
V2(packuswb, 16, b[k] = sat_ub(k < 8 ? x.sw[k] : y.sw[k - 8])) V2(packsswb, 16, sb[k] = sat_sb(k < 8 ? x.sw[k] : y.sw[k - 8])) V2(packssdw, 8, sw[k] = sat_sw(k < 4 ? x.i[k] : y.i[k - 4]))
V2(pcmpeqb, 16, b[k] = x.b[k] == y.b[k] ? 0xFF : 0) V2(pcmpeqw, 8, w[k] = x.w[k] == y.w[k] ? 0xFFFF : 0) V2(pcmpeqd, 4, u[k] = x.u[k] == y.u[k] ? ~0u : 0)
V2(pcmpgtb, 16, b[k] = x.sb[k] > y.sb[k] ? 0xFF : 0) V2(pcmpgtw, 8, w[k] = x.sw[k] > y.sw[k] ? 0xFFFF : 0) V2(pcmpgtd, 4, u[k] = x.i[k] > y.i[k] ? ~0u : 0)
V2(pmaddwd, 4, u[k] = (u32)(x.sw[2 * k] * y.sw[2 * k]) + (u32)(x.sw[2 * k + 1] * y.sw[2 * k + 1]))
V2(pmulhw, 8, w[k] = (u16)((x.sw[k] * y.sw[k]) >> 16)) V2(pmulhuw, 8, w[k] = (u16)(((u32)x.w[k] * y.w[k]) >> 16)) V2(pmuludq, 2, q[k] = (u64)x.u[2 * k] * y.u[2 * k])
V2(pmaxsw, 8, sw[k] = x.sw[k] > y.sw[k] ? x.sw[k] : y.sw[k]) V2(pminsw, 8, sw[k] = x.sw[k] < y.sw[k] ? x.sw[k] : y.sw[k])
V2(pmaxub, 16, b[k] = x.b[k] > y.b[k] ? x.b[k] : y.b[k]) V2(pminub, 16, b[k] = x.b[k] < y.b[k] ? x.b[k] : y.b[k])
V2(pmaxsd, 4, i[k] = x.i[k] > y.i[k] ? x.i[k] : y.i[k]) V2(pminsd, 4, i[k] = x.i[k] < y.i[k] ? x.i[k] : y.i[k])
V2(pmaxud, 4, u[k] = x.u[k] > y.u[k] ? x.u[k] : y.u[k]) V2(pminud, 4, u[k] = x.u[k] < y.u[k] ? x.u[k] : y.u[k])
V2(paddusb, 16, b[k] = sat_ub(x.b[k] + y.b[k])) V2(psubusb, 16, b[k] = sat_ub(x.b[k] - y.b[k]))
V2(paddusw, 8, w[k] = (u16)(x.w[k] + y.w[k] > 65535 ? 65535 : x.w[k] + y.w[k])) V2(psubusw, 8, w[k] = (u16)(x.w[k] > y.w[k] ? x.w[k] - y.w[k] : 0))
V2(pavgb, 16, b[k] = (u8)((x.b[k] + y.b[k] + 1) >> 1)) V2(pshufb, 16, b[k] = y.b[k] & 128 ? 0 : x.b[y.b[k] & 15])
static inline V v_psadbw(V x, V y) { V r = {{0}}; EACH(16) r.q[k / 8] += (u64)(x.b[k] > y.b[k] ? x.b[k] - y.b[k] : y.b[k] - x.b[k]); return r; }
V1(cvtdq2ps, 4, f[k] = (float)x.i[k]) V1(cvttps2dq, 4, i[k] = to_i32(x.f[k])) V1(cvtps2dq, 4, i[k] = round_i32(x.f[k]))
V1(cvtdq2pd, 2, d[k] = (double)x.i[k]) V1(cvtps2pd, 2, d[k] = (double)x.f[k]) V1(cvtpd2ps, 2, f[k] = (float)x.d[k])
V1(cvttpd2dq, 2, i[k] = to_i32(x.d[k])) V1(cvtpd2dq, 2, i[k] = round_i32(x.d[k])) V1(sqrtps, 4, f[k] = sqrtf(x.f[k])) V1(sqrtpd, 2, d[k] = sqrt(x.d[k]))
#define VS(name, n, lim, set) static inline V v_##name(V x, u32 s) { V r = {{0}}; if (s < (lim)) EACH(n) r.set; return r; }
VS(psllw, 8, 16, w[k] = (u16)(x.w[k] << s)) VS(pslld, 4, 32, u[k] = x.u[k] << s) VS(psllq, 2, 64, q[k] = x.q[k] << s)
VS(psrlw, 8, 16, w[k] = (u16)(x.w[k] >> s)) VS(psrld, 4, 32, u[k] = x.u[k] >> s) VS(psrlq, 2, 64, q[k] = x.q[k] >> s)
static inline V v_psraw(V x, u32 s) { V r; if (s > 15) s = 15; EACH(8) r.sw[k] = (i16)(x.sw[k] >> s); return r; }
static inline V v_psrad(V x, u32 s) { V r; if (s > 31) s = 31; EACH(4) r.i[k] = x.i[k] >> s; return r; }
static inline V v_pslldq(V x, int n) { V r = {{0}}; for (int k = n; k < 16; ++k) r.b[k] = x.b[k - n]; return r; }
static inline V v_psrldq(V x, int n) { V r = {{0}}; for (int k = 0; k + n < 16; ++k) r.b[k] = x.b[k + n]; return r; }
static inline u32 v_mask(V x) { u32 r = 0; EACH(16) r |= (u32)(x.b[k] >> 7) << k; return r; }
#endif
