/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The piece of memory of ap30_workram.h. */
#include "ap30_workram.h"

static struct lend ram = { .p = (void *)CFG_BUF_AP30_PLAYER_WORKRAM_BASE, .bytes = AP30_WORKRAM_BYTES };
struct lend *ap30_workram(void) { return &ram; }
