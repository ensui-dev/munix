/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The integrity monitor in the player: its code, read-only data and vector table, a 4 KiB piece every 100 ms (a round takes
   a few seconds), and every task struct each time. Damage ends in a restart that goes on with the music. */
#include "munix/hooks.h"
#include "munix/kguard.h"
#include "munix/prio.h"
#include "munix/port_watch.h"
#include "rknanod/entry.h"
#include "ap30_player.h"

extern const uint8_t __text_start[], __text_end[];

#define WATCH_BASE 0x03053000                    /* code below it isn't watched at once: soc/rknanod/ld/sections.ld puts only
                                                    what runs once there, and the link fails if that isn't enough */
#define TEXT_(x) #x
#define TEXT(x) TEXT_(x)
__asm(".global guard_watch_base\n.set guard_watch_base, " TEXT(WATCH_BASE));

static SVC_ONCE void start(void)
{
    (void)kg_add(__text_start, (uint32_t)(__text_end - __text_start));
    (void)kg_add(rk_boot_vectors, (16u + 41u) * 4u);
    /* and at once, by the core itself: a store by an app into the first 32 vectors or into the part of the code with the
       scheduler, the system calls and the storage driver. Whole powers of two that hold nothing but code */
    _Static_assert(CFG_IMAGE_CODE_BASE <= WATCH_BASE, "code only");
    (void)port_watch_stores(1, (uint32_t)(uintptr_t)rk_boot_vectors, 7);
    (void)port_watch_stores(2, WATCH_BASE, 12);
    (void)port_watch_stores(3, 0x03054000u, 14);
    (void)kg_start(K_PRIO_GUARD, 100);           /* one step above the apps: none can keep it from looking */
}
SVC_PART(guard, PART_LATE, start);
