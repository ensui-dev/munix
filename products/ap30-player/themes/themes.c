/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's theme files: the list and the reading (services/appsrv/theme) run in the browser's task, whose volumes
   and buffers they use. */
#include "config.h"
#include "munix/hooks.h"
#include "munix/appsrv.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_theme.h"
#include "ap30_player.h"

_Static_assert(CFG_BUF_AP30_THEMES_LIST_SIZE >= THM_MAX * sizeof(struct thmapp_ref), "theme list");

static struct thmapp app;
static SVC_ONCE void start(void)
{
    thmapp_init(&app, ap30_browser(), (struct thmapp_ref *)CFG_BUF_AP30_THEMES_LIST_BASE, THM_MAX, BOARD_DISPLAY_FB_COLUMNS_RTL);
}
SVC_PART(themes, PART_READY, start);
