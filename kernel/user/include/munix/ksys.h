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
void k_cap_revoke_all(struct k_task *t);

/* 1 if [p, p + n) lies inside t's region */
int k_user_range(const struct k_task *t, uintptr_t p, uint32_t n);

/* SYS_LOG lines go here (set by the system; NULL drops them) */
extern void (*k_sys_log)(struct k_task *t, const char *text, uint32_t len);

#endif
