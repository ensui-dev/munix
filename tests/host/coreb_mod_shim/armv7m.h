/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host stand-in for armv7m.h for tests/host/test_coreb_mod.c (-Itests/host/coreb_mod_shim): the placer needs only cpu_dsb(). */
#ifndef MUNIX_ARCH_ARMV7M_H
#define MUNIX_ARCH_ARMV7M_H
static inline void cpu_dsb(void) { }
#endif
