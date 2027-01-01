/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Kernel side of the syscall layer (M10). A user task (K_TASK_USER) reaches the kernel only through k_syscall(),
 * which the port calls in thread mode, privileged, on the task's own stack, so blocking calls work as in any task.
 * Every pointer must lie inside the task's region; endpoints are reached only through its capability table.
 */
#ifndef MUNIX_KSYS_H
#define MUNIX_KSYS_H

#include <stdint.h>
#include "munix/kernel.h"
#include "munix/sysno.h"

/* the port's syscall entry: arguments as the task passed them, the number from r12; returns r0 | r1 << 32 */
uint64_t k_syscall(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uint32_t nr);   /* uintptr_t: the
   register width on the device (32 bits), wide enough for host-test pointers */

/* grant endpoint ep in capability slot `cap` of user task t (NULL revokes); before or while it runs */
int k_cap_grant(struct k_task *t, unsigned cap, struct k_endpoint *ep);
/* the same with a badge (1..255): every request through this slot arrives with the badge in bits 24-31 of word 0
   (SYS_REQ_BADGE), stamped by the kernel over whatever the app wrote there. One server endpoint can then serve
   several services and still know which capability each request came through (as seL4's badged endpoints). */
int k_cap_grant_badge(struct k_task *t, unsigned cap, struct k_endpoint *ep, uint8_t badge);
/* SYS_CALL's lookup: the endpoint of t's slot `cap` (NULL: none or revoked). t's next k_call() reaches the server with the
   slot's badge, put in as the request is copied */
struct k_endpoint *k_cap_stamp(struct k_task *t, unsigned cap);
void k_cap_revoke_all(struct k_task *t);

/* 1 if [p, p + n) lies inside t's region, or inside memory it got by SYS_MEM_GET */
int k_user_range(const struct k_task *t, uintptr_t p, uint32_t n);

/* What the system adds to the calls, each defined at link time (a pointer in RAM would be a way into privileged code).
   SYS_LOG lines go here; without it they are dropped */
void k_sys_log_line(struct k_task *t, const char *text, uint32_t len);

/* SYS_MEM_*: by a part of the system that knows about pools (services/appmem); without it, and before it has started:
   K_ENOSYS (owns: 0). Called in the app's task, whose pointers are already checked */
int k_mem_get(struct k_task *t, uint32_t bytes, uint32_t flags, uintptr_t *piece);
int k_mem_put(struct k_task *t, uintptr_t piece, uint32_t bytes);
int k_mem_info(struct k_task *t, struct sys_mem_info *i);
int k_mem_owns(const struct k_task *t, uintptr_t p, uint32_t n);

#endif
