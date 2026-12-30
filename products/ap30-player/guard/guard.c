/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The integrity monitor in the player: its code, read-only data and vector table, a 4 KiB piece every 100 ms (a round takes
   a few seconds), and every task struct each time. Damage ends in a restart that goes on with the music. */
#include "munix/hooks.h"
#include "munix/kguard.h"
#include "rknanod/entry.h"
#include "ap30_player.h"

extern const uint8_t __text_start[], __text_end[];

static void start(void)
{
    (void)kg_add(__text_start, (uint32_t)(__text_end - __text_start));
    (void)kg_add(rk_boot_vectors, (16u + 41u) * 4u);
    (void)kg_start(6, 100);                      /* one step above the apps: none can keep it from looking */
}
SVC_PART(guard, PART_LATE, start);
