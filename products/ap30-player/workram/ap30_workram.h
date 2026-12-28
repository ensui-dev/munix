/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's work memory, lent (munix/lend.h): its owner is the USB storage mode, its borrower the music library. An
   image may have only one of them. The CPU reads and writes it; no DMA controller has to. */
#ifndef AP30_WORKRAM_H
#define AP30_WORKRAM_H

#include "config.h"
#include "munix/lend.h"

#define AP30_WORKRAM_BYTES ((uint32_t)CFG_BUF_AP30_PLAYER_WORKRAM_SIZE)

struct lend *ap30_workram(void);

#endif
