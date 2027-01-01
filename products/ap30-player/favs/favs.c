/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's favourites (F-001): the store (services/appsrv/favs) answers in the folders' task and shows on the player's
   page; what changed is written in the main task, in MUNIX's area of the internal flash. */
#include "config.h"
#include "munix/hooks.h"
#include "munix/kernel.h"
#include "munix/cfgstore.h"
#include "munix/area.h"
#include "munix/part.h"
#include "munix/libid.h"
#include "munix/settings.h"
#include "munix/svc_system.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_favs.h"
#include "ap30_player.h"

#define A (*(struct favapp *)CFG_BUF_AP30_FAVS_BASE)
_Static_assert(sizeof(struct favapp) <= CFG_BUF_AP30_FAVS_SIZE, "the favourites' store");
_Static_assert(FAVAPP_YES == PL_FAV_YES && FAVAPP_WAITS == PL_FAV_WAITS && FAVAPP_NEVER == PL_FAV_UNKEPT &&
               FAVAPP_UNKNOWN == PL_FAV_UNKNOWN, "the page's bits are the store's");

static int song(void *ctx, struct favapp_song *s)
{
    (void)ctx;
    static struct player_track x;                /* off the folders' task's stack */
    uint32_t path[SET_RES_DEPTH];
    unsigned depth;
    struct fs_vol *v;
    if (!ap30_playing_song(&x, path, &depth, &v, &s->c_track)) return 0;
    uint64_t id = LIB_ROOT_ID;
    for (unsigned i = 0; i < depth; i++) id = lib_folder_id(id, path[i]);
    s->rec = (struct fav_rec){ .id = lib_song_id(id, x.hash), .name = x.hash, .size = x.size, .vol = v->serial };
    return 1;
}
static int may(void *ctx, const struct k_task *t) { (void)ctx; return ap30_may_change(t); }
static void nap(void *ctx) { (void)ctx; k_sleep(1u * K_TICKS_PER_MS); }
static const struct favapp_ops ops = { song, may, nap, 0 };
static uint8_t page(void *ctx, uint16_t c_track, uint8_t *changes) { return favapp_state(ctx, c_track, changes); }

static struct cfg_io io;
static int rd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; return io.read(io.ctx, lba, n, b); }
/* only the main task writes; moving the whole list before switching off is about 150 slow writes in one go */
static int wr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; k_wd_checkin(); return io.write(io.ctx, lba, n, b); }

/* every 100 ms: one step of writing in a pause of the keys, as the settings; a step of moving the whole list not while
   the internal volume plays more than 48 kHz: its buffers don't last through a slow write (M-061). Except for a change
   that finds the log full: it is only safe once the list has moved, and that goes before the sound (M-068). Without
   any move the log fills up, and switching off then takes the whole list's time */
static void tick(void *ctx, uint32_t t)
{
    static uint32_t hold;                        /* after a refusal: not before */
    static uint8_t tidy = 1;                     /* a move may wait */
    (void)ctx;
    if (ap30_keys_in_use() || (hold && (int32_t)(t - hold) < 0)) return;
    hold = 0;
    if (!fav_unkept(&A.st) && (!tidy || (player_st.vol && !player_st.paused && ap30_player_app()->page.rate > 48000u))) return;
    int r = favapp_work(&A);
    if (r == FAV_RETRY) hold = (t + 1000u) | 1u;
    tidy = r != FAV_IDLE && r != FAV_NEVER;
}
static void keep_now(void *ctx)
{
    (void)ctx;
    for (int i = 0; A.taken && i < 200; i++) nap(0);     /* (a lookup under way) */
    if (!favapp_flush(&A)) ap30_log("FAVOURITES: NOT SAVED");
}
static struct svc_hook hook = { .tick = tick, .every_ms = 100, .keep = keep_now };

static SVC_ONCE void start(void)
{
    static struct area ar;
    static struct area_flash fl = { .io_read = rd, .io_write = wr, .first = AREA_FAV_SECTOR, .count = AREA_FAV_COUNT };
    uint32_t lba;
    fl.map = ap30_own_area(&io, &lba) ? ap30_map() : 0;  /* (no area: favourites last until switching off) */
    area_open(&ar, &fl);
    favapp_init(&A, ap30_browser(), &ar, &ops);
    plapp_fav(ap30_player_app(), page, &A);
    if (A.st.rdonly) ap30_log("FAVOURITES: NOT KEPT");
    hooks_add(&hook);
    ap30_can(SYSI_CAN_FAVS);
}
struct favapp *ap30_favs(void) { return &A; }
SVC_PART(favs, PART_READY, start);
