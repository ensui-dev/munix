/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* the player's FLAC decoder for core A, with both channels in its own data and blocks of at most 1024 samples (T46) */
#define MODULE_ALONE
#define MAX_BLOCK 1024u
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"   /* gcc 13 about the seek, which this test never calls */
#include "flac.c"
