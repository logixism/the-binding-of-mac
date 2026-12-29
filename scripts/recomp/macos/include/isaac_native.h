/* isaac_native.h -- the arm64 macOS target: game v1.9.7.22, guest at a base.
 *
 * Included by isaac_host.h when ISAAC_NATIVE is defined, in place of the web
 * layout.
 *
 * ADDRESSING. arm64 macOS keeps the low 4 GiB unmapped, so a guest address
 * cannot be a host pointer. The guest's whole 32-bit space is reserved at
 * ISAAC_MEM_BASE, whose low 32 bits are zero. Therefore
 *     host pointer = ISAAC_MEM_BASE | va        isaac_g(va)
 *     va           = (uint32_t)host pointer     isaac_va(p)
 * and the second line is only true for pointers INTO the guest: truncating the
 * address of a C local, a static or a malloc block yields a guest address that
 * names something else. Memory the guest will see comes from isaac_guest_alloc.
 *
 * Guest structs hold 4-byte pointers. Never overlay a C struct that contains a
 * pointer, size_t or long on guest memory; read fields with isaac_r32. */
#ifndef ISAAC_NATIVE_H
#define ISAAC_NATIVE_H

#define ISAAC_MEM_BASE        0x200000000000ull

/* ---- the executable, tools/isaac-ng.v1.9.7.22.exe ------------------------ */
#define ISAAC_IMAGE_BASE      0x00400000u
#define ISAAC_IMAGE_SIZE      0x0092f000u
#define ISAAC_IMAGE_END       (ISAAC_IMAGE_BASE + ISAAC_IMAGE_SIZE)
#define ISAAC_TEXT_VA         0x00401000u
#define ISAAC_RDATA_VA        0x00b43000u
#define ISAAC_DATA_VA         0x00c29000u
#define ISAAC_IAT_VA          0x00b43000u
#define ISAAC_ENTRY_VA        0x00b18c24u
#define ISAAC_SCRT_MAIN_VA    0x00b18aa2u
#define ISAAC_MAIN_VA         0x0094cec0u
#define ISAAC_XI_START_VA     0x00b43c90u
#define ISAAC_XI_END_VA       0x00b43ca4u
#define ISAAC_XC_START_VA     0x00b43aa8u
#define ISAAC_XC_END_VA       0x00b43c84u
#define ISAAC_TLS_CB_VA       0x00b43cacu
#define ISAAC_TLS_INDEX_VA    0x00ca35e8u

/* ---- Lua5.3.3r.dll, lifted too and rebased here from 0x10000000 ---------- */
#define ISAAC_LUA_BASE        0x00d80000u
#define ISAAC_LUA_SIZE        0x00037000u

/* ---- the rest of the guest ----------------------------------------------- */
#define ISAAC_STACK_TOP_VA    0x02000000u
#define ISAAC_STACK_SIZE      0x00800000u
#define ISAAC_TEB_VA          0x02000000u
#define ISAAC_PEB_VA          0x02001000u
#define ISAAC_TLS_ARRAY_VA    0x02002000u
#define ISAAC_TLS_BLOCK_VA    0x02003000u
#define ISAAC_TLS_BLOCK_SIZE  0x400u
#define ISAAC_MODULE_BASE     0x02010000u
#define ISAAC_MODULE_STRIDE   0x1000u
#define ISAAC_HANDLE_BASE     0x02040000u
#define ISAAC_HANDLE_STRIDE   16u
#define ISAAC_SHIM_BASE       0x02080000u
#define ISAAC_SHIM_STRIDE     16u
#define ISAAC_NTOKEN_BASE     0x02100000u      /* isaac_native_token           */
#define ISAAC_NTOKEN_MAX      4096u
#define ISAAC_HEAP_VA         0x10000000u
#define ISAAC_HEAP_SIZE       0x60000000u
#define ISAAC_GUEST_LIMIT_VA  0x70000000u
#define ISAAC_GUARD_VA        0x70000000u
#define ISAAC_GUARD_SIZE      0x00100000u
#define ISAAC_HOST_BASE_VA    0x80000000u      /* nothing host-owned is in here */

#endif
