/* port/wasm/host_common/hostmem.h -- the module's memory, seen from the host.
 *
 * Every access a host makes to it goes through these. The module is little endian. On a
 * little endian host its address a is the byte data + a. On a big endian one (the PS3)
 * wasm2c keeps the memory turned round: an object of n bytes at address a lies at
 * data_end - a - n, where its bytes are in the host's own order. One number is then read
 * and written as it is; a run of bytes (text, a file, a struct) has to be turned round,
 * which mem_out and mem_in do. */
#ifndef PORT_WASM_HOSTMEM_H
#define PORT_WASM_HOSTMEM_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "sm64.h"
#include "sm64-bias.h"   /* SM64_TABLE_BIAS: function pointer = table slot + bias */

extern w2c_sm64 g_inst;

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define HOST_BIG_ENDIAN 1
#if !defined(WABT_BIG_ENDIAN) || !WABT_BIG_ENDIAN
#error "a big endian host needs -DWABT_BIG_ENDIAN=1 for the module's code and for its own"
#endif
#else
#define HOST_BIG_ENDIAN 0
#endif

static inline int mem_ok(uint32_t a, uint64_t n)
{
    return (uint64_t)a + n <= g_inst.w2c_memory.size;
}

/* the n bytes at a (one object, or bytes whose order does not matter) */
static inline uint8_t *mem_at(uint32_t a, size_t n)
{
#if HOST_BIG_ENDIAN
    return g_inst.w2c_memory.data_end - a - n;
#else
    (void)n;
    return g_inst.w2c_memory.data + a;
#endif
}

static inline uint8_t ld8(uint32_t a) { return *mem_at(a, 1); }
static inline uint16_t ld16(uint32_t a) { uint16_t v; memcpy(&v, mem_at(a, 2), 2); return v; }
static inline uint32_t ld32(uint32_t a) { uint32_t v; memcpy(&v, mem_at(a, 4), 4); return v; }
static inline uint64_t ld64(uint32_t a) { uint64_t v; memcpy(&v, mem_at(a, 8), 8); return v; }
static inline void st8(uint32_t a, uint8_t v) { *mem_at(a, 1) = v; }
static inline void st16(uint32_t a, uint16_t v) { memcpy(mem_at(a, 2), &v, 2); }
static inline void st32(uint32_t a, uint32_t v) { memcpy(mem_at(a, 4), &v, 4); }
static inline void st64(uint32_t a, uint64_t v) { memcpy(mem_at(a, 8), &v, 8); }

#if HOST_BIG_ENDIAN
static inline void mem_turn(uint8_t *dst, const uint8_t *src, size_t n)
{
    src += n;
    for (; n >= 8; n -= 8) {
        uint64_t v;
        src -= 8;
        memcpy(&v, src, 8);
        v = __builtin_bswap64(v);
        memcpy(dst, &v, 8);
        dst += 8;
    }
    while (n--) *dst++ = *--src;
}
#endif

/* host bytes -> the module */
static inline void mem_out(uint32_t a, const void *src, size_t n)
{
#if HOST_BIG_ENDIAN
    mem_turn(mem_at(a, n), src, n);
#else
    memcpy(mem_at(a, n), src, n);
#endif
}

/* the module -> host bytes */
static inline void mem_in(void *dst, uint32_t a, size_t n)
{
#if HOST_BIG_ENDIAN
    mem_turn(dst, mem_at(a, n), n);
#else
    memcpy(dst, mem_at(a, n), n);
#endif
}

static inline void mem_zero(uint32_t a, size_t n) { memset(mem_at(a, n), 0, n); }

/* Copies a NUL-terminated string of the module (at most cap-1 bytes) into buf. */
static inline const char *mem_cstr(uint32_t a, char *buf, size_t cap)
{
    size_t n = 0;
    while (n + 1 < cap && mem_ok(a + (uint32_t)n, 1) && ld8(a + (uint32_t)n)) {
        buf[n] = (char)ld8(a + (uint32_t)n);
        ++n;
    }
    buf[n] = 0;
    return buf;
}

#endif
