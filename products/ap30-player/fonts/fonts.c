/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's font files, for the font service (services/appsrv/font), which runs in the folders' task:
   - the image's own (D-039, UI backlog F-5): large.mfnt in the slot, the Large text sizes as complete strikes; checked
     against its CRC once, then read a sector at a time. Missing or damaged: none, Large falls back to Normal;
   - one on a volume (F-006): the first .mfnt in FS_HOME/fonts, the internal volume first, then the microSD. */
#include "config.h"
#include "munix/hooks.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/crc32.h"
#include "munix/fs.h"
#include "munix/res.h"
#include "munix/fontfile.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_font.h"
#include "ap30_player.h"

#define EXTENTS 16u
#define CACHE   4u
struct vol_font {
    struct fontfile ff;
    struct fs_extent ext[EXTENTS];
    struct ff_sector cache[CACHE];
};
struct image_font {
    struct fontfile ff;
    struct ff_sector cache[CACHE];
};
#define F (*(struct vol_font *)CFG_BUF_AP30_FONTS_FILE_BASE)
#define I (*(struct image_font *)CFG_BUF_AP30_FONTS_IMAGE_BASE)
_Static_assert(CFG_BUF_AP30_FONTS_FILE_SIZE >= sizeof(struct vol_font), "font buffer");
_Static_assert(CFG_BUF_AP30_FONTS_IMAGE_SIZE >= sizeof(struct image_font), "image font buffer");

static struct fontapp app;
static uint32_t used;                            /* extents used */
static struct fs_vol *volatile on;               /* the volume the file is on, NULL: none is open */
static volatile uint32_t card_gen;               /* + 1 at each card-out: a lookup on the card that saw an older value
                                                    does not hand its file over (a pull during the lookup) */
static uint32_t image_lba;

/* sector n of the file, through its extents */
static int file_read(void *ctx, uint32_t n, uint8_t *buf)
{
    (void)ctx;
    struct fs_vol *v = on;
    for (uint32_t i = 0; v && i < used; i++) {
        if (n < F.ext[i].sectors) return v->read(v->ctx, F.ext[i].lba + n, 1, buf);
        n -= F.ext[i].sectors;
    }
    return -1;
}
static int name_is(const char *a, const char *b)  /* without case (ASCII) */
{
    for (; *a && *b; a++, b++)
        if ((*a | 0x20) != (*b | 0x20)) return 0;
    return !*a && !*b;
}
/* the first .mfnt in FS_HOME/fonts of volume v: opened and given to the font service (1), else 0 */
static int look(struct fs_vol *v)
{
    uint32_t gen = card_gen;
    int card = v == ap30_card();
    struct fs_dir *dp = ap30_dir();
    static struct fs_entry e;
    struct fs_entry at = { .cluster = 0 };
    static const char *const path[2] = { FS_HOME, "FONTS" };
    for (unsigned k = 0; k < 2; k++) {
        int found = 0;
        if (fs_opendir(v, dp, &at)) return 0;
        while (!found && fs_readdir(dp, &e) > 0)
            found = (e.attr & FS_ATTR_DIR) && name_is(e.name, path[k]);
        if (!found) return 0;
        at = e;
    }
    if (fs_opendir(v, dp, &at)) return 0;
    while (fs_readdir(dp, &e) > 0) {
        unsigned n = 0;
        while (e.name[n]) n++;
        if ((e.attr & FS_ATTR_DIR) || n < 6 || !name_is(e.name + n - 5, ".mfnt")) continue;
        uint32_t total = 0;
        if (fs_extents(v, &e, F.ext, EXTENTS, &used, &total) || !used) continue;
        on = v;
        if (ff_open(&F.ff, file_read, 0, (uint32_t)((e.size + 511u) / 512u), F.cache, CACHE) ||
            !F.ff.columns) {                     /* (made for a display drawn in rows) */
            on = 0;
            continue;
        }
        /* handed over only if the card is the one looked at: either this runs before gone()'s critical section (which
           then takes it back) or it sees the new generation and gives up */
        uint32_t k = port_crit_enter();
        int ok = !card || (ap30_card_read() && card_gen == gen);
        if (ok) fontapp_set(&app, &F.ff);
        else on = 0;
        port_crit_exit(k);
        if (!ok) return 0;
        ap30_log(card ? "FONTS: MICROSD" : "FONTS: INTERNAL");
        return 1;
    }
    return 0;
}
/* the service's finder (in the folders' task after fontapp_rescan): the card's file, if none is open */
static void find(void *ctx)
{
    (void)ctx;
    struct fs_vol *v = ap30_browser()->vol[0];
    if (!on && ap30_card_read() && v) (void)look(v);
}
static void gone(void)
{
    uint32_t k = port_crit_enter();
    card_gen++;                                  /* a lookup on the card still running gives up */
    int was_card = on == ap30_card();
    if (was_card) fontapp_set(&app, 0);
    port_crit_exit(k);
    while (fontapp_busy(&app)) k_sleep(5u * K_TICKS_PER_MS);     /* (a request or a lookup in the folders' task) */
    if (was_card) on = 0;
}
static void card(void *ctx, int in)
{
    (void)ctx;
    if (in) fontapp_rescan(&app);
    else gone();
}
static struct svc_hook hook = { .card = card };

static int image_read(void *ctx, uint32_t n, uint8_t *buf)
{
    const struct res_store *s = ctx;
    return s->read(s->ctx, image_lba + n, 1, buf);
}
static const char *image_font(void)              /* what is wrong with it, NULL: nothing */
{
    const struct res_store *s = ap30_slot();
    uint8_t *b = I.cache[0].b;                   /* (no file is open on it yet) */
    struct res_blob f;
    if (!s || res_find(s, "large.mfnt", &f, b)) return "IMAGE FONT: NOT IN THE SLOT";
    uint32_t n = (f.size + 511u) / 512u, crc = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (s->read(s->ctx, f.lba + i, 1, b)) return "IMAGE FONT: READ ERROR";
        crc = munix_crc32(crc, b, i + 1u < n ? 512u : f.size - 512u * i);
    }
    if (crc != f.crc) return "IMAGE FONT: CRC MISMATCH";
    image_lba = f.lba;
    if (ff_open(&I.ff, image_read, (void *)(uintptr_t)s, n, I.cache, CACHE)) return "IMAGE FONT: NOT A FONT FILE";
    fontapp_set_image(&app, &I.ff);
    return 0;
}

static SVC_ONCE void start(void)
{
    fontapp_init(&app, ap30_browser()->srv);
    const char *e = image_font();
    if (e) ap30_log(e);
    struct fs_vol *v = ap30_internal(0);
    int have = v && look(v);
    k_wd_checkin();                              /* each look has its own time (main.c, walk_late) */
    if (!have && ap30_card_read()) (void)look(ap30_card());
    fontapp_finder(&app, find, 0);
    hooks_add(&hook);
}
SVC_PART(fonts, PART_READY, start);
