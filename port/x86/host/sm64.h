/* port/x86/host/sm64.h -- the files of port/wasm/host_* read the program's memory through host_common/hostmem.h, which wants a
   wasm module to be there. Here that is the 4 GB of cpu.h. */
#ifndef X86_HOST_SM64_H
#define X86_HOST_SM64_H
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef struct { struct { uint8_t *data; uint64_t size; } w2c_memory; } w2c_sm64;
/* host.c needs it: the end of a text in the program's memory is where its 0 is */
#endif
