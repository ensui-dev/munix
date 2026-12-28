/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's favourites as a list of its music library (munix/library_favs.h). */
#include "munix/hooks.h"
#include "munix/library_favs.h"
#include "munix/library_task.h"
#include "ap30_player.h"
#include "config.h"

#define F ((struct library_favs *)CFG_BUF_AP30_LIBRARY_FAVS_BASE)
_Static_assert(sizeof(struct library_favs) <= CFG_BUF_AP30_LIBRARY_FAVS_SIZE, "the list of favourites");

static void start(void) { library_favs_init(F, ap30_favs(), &ap30_library()->app); }
SVC_PART(library_favs, PART_LATE, start);        /* after "library": it starts by clearing what this sets */
