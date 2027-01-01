/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's theme files: the list and the reading (services/appsrv/theme) run in the browser's task, whose volumes
   and buffers they use; the chosen theme's file is kept in MUNIX's area behind the settings (UI backlog S-9). */
#include "config.h"
#include "munix/hooks.h"
#include "munix/kernel.h"
#include "munix/part.h"
#include "munix/settings.h"
#include "munix/appsrv.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_theme.h"
#include "ap30_player.h"

_Static_assert(CFG_BUF_AP30_THEMES_LIST_SIZE >= THM_MAX * sizeof(struct thmapp_ref), "theme list");
_Static_assert(PART_THEME_SECTOR >= PART_CFG_SLOTS * PART_CFG_SLOT_SECT &&
               PART_THEME_SECTOR + THMAPP_KEEP_SECTORS <= PART_MUNIX_SECTORS, "behind the settings, in the area");
_Static_assert(SET_THEME_NAMEC == THM_NAME, "the setting's name is a theme file's");

static struct thmapp app;
static void chosen(char name[THM_NAME])
{
    struct settings *s = ap30_settings();
    s->lock(s->lock_ctx);
    __builtin_memcpy(name, s->v.theme_file, THM_NAME);
    s->unlock(s->lock_ctx);
}
_Static_assert(CFG_BUF_AP30_THEMES_KEEP_SIZE >= 512u, "one sector");
static struct thmapp_keep keep = { .chosen = chosen, .buf = (uint32_t *)CFG_BUF_AP30_THEMES_KEEP_BASE };
static int kept;                                 /* there is an area for the copy */

static const struct ui_thm *card_theme(void *buf)
{
    static struct ui_thm th;
    char name[THM_NAME];
    chosen(name);
    return kept && thmapp_keep_load(&keep.io, keep.lba, name, BOARD_DISPLAY_FB_COLUMNS_RTL, buf, &th) == 0 ? &th : 0;
}

/* the system service's task, while the app waits for its reply */
static void setting(void *ctx, uint16_t key)
{
    (void)ctx;
    if (key != SET_K_THEME_FILE || !kept) return;
    k_msg_t m = { { (APP_CAP_MUSIC + 1u) << 24 | THMAPP_KEEP, 0, 0, 0, 0, 0 } };
    (void)k_call(&ap30_browser()->srv->ep, &m, &m);
}
static struct svc_hook hook = { .setting = setting };

static SVC_ONCE void early(void)
{
    if (ap30_own_area(&keep.io, &keep.lba)) { keep.lba += PART_THEME_SECTOR; kept = 1; }
    ap30_card_theme(card_theme);
}
static SVC_ONCE void start(void)
{
    thmapp_init(&app, ap30_browser(), (struct thmapp_ref *)CFG_BUF_AP30_THEMES_LIST_BASE, THM_MAX, BOARD_DISPLAY_FB_COLUMNS_RTL);
    if (kept) thmapp_keep_in(&app, &keep);
    hooks_add(&hook);
}
SVC_PART(themes_early, PART_EARLY, early);
SVC_PART(themes, PART_READY, start);
