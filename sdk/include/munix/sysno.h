/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * MUNIX syscall numbers, app ABI 1.5 (specs architecture.md § 5.3). Shared by the kernel and the apps' libsys.
 * Stable: numbers are only ever appended, never reused. Calling convention (ARMv7-M): SVC #0, the number in r12,
 * arguments in r0-r3, results in r0 (status or value) and r1.
 */
#ifndef MUNIX_SYSNO_H
#define MUNIX_SYSNO_H

#include <stdint.h>

#define SYS_ABI_VERSION 0x00010005u     /* major.minor = 1.5 (1.5: an app's own data, munix/svc_data.h; 1.4: memory that is got and given back; 1.3: badges, the frame-buffer lease, the service
                                           capabilities of munix/svc_*.h; 1.2: the start block's launch data) */

enum {
    SYS_ABI = 0,        /* -> r0 = SYS_ABI_VERSION */
    SYS_EXIT = 1,       /* (code): never returns */
    SYS_YIELD = 2,
    SYS_SLEEP = 3,      /* (ms) */
    SYS_TIME = 4,       /* -> r0:r1 = microseconds since boot (low, high) */
    SYS_WAIT = 5,       /* (mask, timeout ms or SYS_FOREVER) -> r0 = status, r1 = bits received */
    SYS_CALL = 6,       /* (cap, const sys_msg *req, sys_msg *rep) -> status; IPC to a granted endpoint */
    SYS_LOG = 7,        /* (const char *text, len) -> status; a line for the system log */
    /* 1.1 */
    SYS_TIME_MS = 8,    /* -> r0 = milliseconds since boot (wraps after 49 days; no 64-bit division in apps) */
    /* 1.4: memory beside the app's own (MAPP_F_POOL). All three may answer SYS_ENOSYS: a system without it */
    SYS_MEM_GET = 9,    /* (bytes, SYS_MEM_*) -> r0 = status, r1 = the piece: whole KiB, cleared. SYS_ENOMEM at once if there
                           is no room; every app has to run without */
    SYS_MEM_PUT = 10,   /* (piece, bytes): given back, whole or any whole KiB of it; not touched again. SYS_EINVAL: not all
                           of it is the app's, nothing happened. What an app holds at its end goes back by itself */
    SYS_MEM_INFO = 11,  /* (struct sys_mem_info *) -> status */
    SYS_COUNT
};

#define SYS_FOREVER     0xFFFFFFFFu
/* ABI 1.3: a request's word 0 = the request number in bits 0-23; bits 24-31 are the kernel's: it writes there the
   badge of the capability the call went through, so an app leaves them 0 (whatever it writes is overwritten) */
#define SYS_REQ_MASK    0x00FFFFFFu
#define SYS_REQ_BADGE(w0) ((uint32_t)(w0) >> 24)
#define SYS_MSG_WORDS   6u
#define SYS_CAPS        8u              /* capability slots per task */

/* status values (negative), as the kernel's K_E* */
#define SYS_OK          0
#define SYS_ETIMEOUT    (-1)
#define SYS_EINVAL      (-2)
#define SYS_ESTATE      (-3)
#define SYS_EFAULT      (-4)
#define SYS_ENOSYS      (-5)
#define SYS_ENOMEM      (-6)

#define SYS_MEM_ASK     0x1u            /* no room: others are asked to give back (APP_EV_MEMORY); try again later */
#define SYS_MEM_BRIEF   0x2u            /* given back soon: from the other end, so that it leaves no hole between pieces kept longer */
struct sys_mem_info {
    uint32_t free, largest;             /* bytes nobody has, and the largest piece of them */
    uint32_t held;                      /* the app's own pieces */
    uint32_t wanted;                    /* somebody would like this much: give back what is missed least, until it is 0 */
};

#endif
