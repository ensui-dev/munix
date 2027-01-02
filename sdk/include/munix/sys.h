/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * libsys: the calls a MUNIX app makes (app ABI 1.5, munix/sysno.h). Inline wrappers around SVC #0: the number goes
 * in r12, arguments in r0-r3, results come back in r0 (status or value) and r1. r2, r3, r12 and the flags are
 * clobbered, as for any function call.
 *
 * Built for WebAssembly (__wasm__, the interpreted tier, M11b) the same calls are imports of module "munix" that
 * the VM provides; raw IPC (sys_call4, sys_ipc) does not exist there: a VM app reaches services only through the
 * VM's functions (munix/app.h).
 */
#ifndef MUNIX_SYS_H
#define MUNIX_SYS_H

#include <stdint.h>
#include "munix/sysno.h"

typedef struct { uint32_t w[SYS_MSG_WORDS]; } sys_msg;

#if defined(__wasm__)
#define SYS_WASM_IMPORT(n) __attribute__((import_module("munix"), import_name(n)))
SYS_WASM_IMPORT("abi") uint32_t sys_abi(void);
SYS_WASM_IMPORT("exit") __attribute__((noreturn)) void sys_exit(int32_t code);
SYS_WASM_IMPORT("yield") void sys_yield(void);
SYS_WASM_IMPORT("sleep") void sys_sleep(uint32_t ms);
SYS_WASM_IMPORT("time_us") uint64_t sys_time_us(void);
SYS_WASM_IMPORT("time_ms") uint32_t sys_time_ms(void);
SYS_WASM_IMPORT("wait") int32_t sys_wait_wasm(uint32_t mask, uint32_t timeout_ms, uint32_t *got);
/* memory that can go back, as for a native app: at most 8 pieces at a time. The module's own memory never shrinks */
SYS_WASM_IMPORT("mem_get") void *sys_mem_get(uint32_t bytes, uint32_t flags);
SYS_WASM_IMPORT("mem_put") int32_t sys_mem_put(void *piece, uint32_t bytes);
SYS_WASM_IMPORT("mem_info") int32_t sys_mem_info(struct sys_mem_info *i);
SYS_WASM_IMPORT("log") int32_t sys_log(const char *text, uint32_t len);
static inline int32_t sys_wait(uint32_t mask, uint32_t timeout_ms, uint32_t *got)
{
    uint32_t g = 0;
    int32_t r = sys_wait_wasm(mask, timeout_ms, &g);
    if (got) *got = g;
    return r;
}
#else

#if defined(__arm__)
static inline uint64_t sys_call4(uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    register uint32_t r0 __asm("r0") = a0;
    register uint32_t r1 __asm("r1") = a1;
    register uint32_t r2 __asm("r2") = a2;
    register uint32_t r3 __asm("r3") = a3;
    register uint32_t r12 __asm("r12") = nr;
#ifdef MUNIX_CONFINED                            /* (its stores all end in its own memory: none can fail late) */
    __asm volatile("svc #0" : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r12) : : "memory", "cc");
#else
    /* dsb: a store of the app that fails late still counts as the app's own, not as the system's (which would restart).
       inline: two lines, but no reason for the compiler to move the call into a function */
    __asm volatile inline("dsb\n\tsvc #0" : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r12) : : "memory", "cc");
#endif
    return r0 | (uint64_t)r1 << 32;
}
#else
/* host builds (tests, tools): whoever links the app code provides the call */
uint64_t sys_call4(uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
#endif

static inline int32_t sys_r0(uint64_t v) { return (int32_t)(uint32_t)v; }

static inline uint32_t sys_abi(void) { return (uint32_t)sys_call4(SYS_ABI, 0, 0, 0, 0); }
static inline __attribute__((noreturn)) void sys_exit(int32_t code)
{
    sys_call4(SYS_EXIT, (uint32_t)code, 0, 0, 0);
    for (;;)
        ;
}
static inline void sys_yield(void) { sys_call4(SYS_YIELD, 0, 0, 0, 0); }
static inline void sys_sleep(uint32_t ms) { sys_call4(SYS_SLEEP, ms, 0, 0, 0); }
static inline uint64_t sys_time_us(void) { return sys_call4(SYS_TIME, 0, 0, 0, 0); }
static inline uint32_t sys_time_ms(void) { return (uint32_t)sys_call4(SYS_TIME_MS, 0, 0, 0, 0); }   /* ABI 1.1 */
/* memory beside the app's own, got and given back while it runs (ABI 1.4; munix/sysno.h). NULL: no room, or a system without
   it; run on without. SYS_MEM_ASK asks others to make room: a later try may work. SYS_MEM_BRIEF for a piece
   that goes back soon: pieces kept longer then lie together, and what is free stays in one piece */
static inline void *sys_mem_get(uint32_t bytes, uint32_t flags)
{
    uint64_t v = sys_call4(SYS_MEM_GET, bytes, flags, 0, 0);
    return sys_r0(v) == SYS_OK ? (void *)(uintptr_t)(uint32_t)(v >> 32) : (void *)0;
}
static inline int32_t sys_mem_put(void *piece, uint32_t bytes)
{
    return sys_r0(sys_call4(SYS_MEM_PUT, (uint32_t)(uintptr_t)piece, bytes, 0, 0));
}
static inline int32_t sys_mem_info(struct sys_mem_info *i)
{
    return sys_r0(sys_call4(SYS_MEM_INFO, (uint32_t)(uintptr_t)i, 0, 0, 0));
}
/* wait for any of `mask` (timeout in ms, 0 = poll, SYS_FOREVER); *got = the bits received */
static inline int32_t sys_wait(uint32_t mask, uint32_t timeout_ms, uint32_t *got)
{
    uint64_t v = sys_call4(SYS_WAIT, mask, timeout_ms, 0, 0);
    if (got)
        *got = (uint32_t)(v >> 32);
    return sys_r0(v);
}
static inline int32_t sys_ipc(uint32_t cap, const sys_msg *req, sys_msg *rep)
{
    return sys_r0(sys_call4(SYS_CALL, cap, (uint32_t)(uintptr_t)req, (uint32_t)(uintptr_t)rep, 0));
}
static inline int32_t sys_log(const char *text, uint32_t len)
{
    return sys_r0(sys_call4(SYS_LOG, (uint32_t)(uintptr_t)text, len, 0, 0));
}

#endif /* __wasm__ */
#endif
