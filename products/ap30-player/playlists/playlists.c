/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The card's playlists in the player's music library (munix/playlists.h). */
#include "munix/hooks.h"
#include "munix/library_task.h"
#include "munix/playlists.h"
#include "ap30_player.h"

static void start(void) { ap30_library()->app.q.lists = &playlists; }
SVC_PART(playlists, PART_LATE, start);           /* after "library": it starts by clearing what this sets */
