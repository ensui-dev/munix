/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Search in the player's music library (munix/libsearch.h). */
#include "munix/hooks.h"
#include "munix/library_task.h"
#include "munix/libsearch.h"
#include "ap30_player.h"

static void start(void) { ap30_library()->app.q.search = ls_rows; }
SVC_PART(search, PART_LATE, start);              /* after "library": it starts by clearing what this sets */
