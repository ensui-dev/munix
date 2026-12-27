/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host test of the favourites' service (services/appsrv/favs/favs_app.c) through the browser's service, over a FAT32
 * volume and a piece of flash in RAM: rows and the playing song, changes that are out of date or not allowed, marks of
 * a page across a chunk's border, the page's state, restarts, a flash that fails.
 *
 *   test_favsapp CARD.img      driven by tools/tests/test_favsapp_host.py: /Album with 100 songs and a folder; b.flac
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/appsrv_favs.h"
#include "munix/libid.h"
#include "munix/svc_browser.h"

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static appsrv_fn served;
static void *served_ctx;
void appsrv_add(struct appsrv *s, unsigned cap, appsrv_fn fn, void *ctx) { (void)s; if (cap == APP_CAP_MUSIC) { served = fn; served_ctx = ctx; } }
static struct brs_item items[16];
int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n) { (void)c; (void)p; return n <= sizeof items; }
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t old) { (void)old; }

static uint8_t *card, flash[2 * FAV_HALF * 512];
static uint32_t card_len;
static int flash_bad;
static int rd(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    if (((uint64_t)lba + n) * 512u > card_len) return -1;
    memcpy(b, card + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int frd(void *c, uint32_t s, uint32_t n, void *b)
{
    (void)c;
    if (flash_bad) return AREA_EIO;
    memcpy(b, flash + s * 512u, n * 512u);
    return 0;
}
static int fwr(void *c, uint32_t s, uint32_t n, const void *b)
{
    (void)c;
    if (flash_bad) return AREA_EIO;
    memcpy(flash + s * 512u, b, n * 512u);
    return 0;
}

static struct brapp bra;
static struct favapp fa;
static struct favapp_song song;
static int has_song, allowed = 1, naps;
static int playing(void *c, struct favapp_song *s) { (void)c; *s = song; return has_song; }
static int may(void *c, const struct k_task *t) { (void)c; (void)t; return allowed; }
static void nap(void *c) { (void)c; if (++naps == 3) fa.taken = 0; }
static const struct favapp_ops ops = { playing, may, nap, 0 };
static struct k_task me, other;
static k_msg_t m;
static int32_t ask_as(struct k_task *t, uint32_t r, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    struct appsrv_caller who = { 0, t, 0 };
    m = (k_msg_t){ { r, a, b, c, d, 0 } };
    int32_t e = served(served_ctx, &who, &m);
    CHECK(!fa.taken);
    return e;
}
#define ask(...) ask_as(&me, __VA_ARGS__)
static uint32_t hash_of(uint32_t row)
{
    CHECK(ask(BRS_READ, row, 1, (uint32_t)(uintptr_t)items, sizeof items) == APP_OK && m.w[1] == 1);
    return items[0].hash;
}
static struct area ar = { 2 * FAV_HALF, frd, fwr, 0 };
static struct fs_vol vol;
static void start(int with)
{
    CHECK(fs_mount(&vol, rd, 0, 0, card_len / 512u) == 0);
    brapp_init(&bra, 0, &vol, 0);
    if (with) favapp_init(&fa, &bra, &ar, &ops);
}
static void write_all(void) { for (int i = 0; i < 2000 && favapp_work(&fa) != FAV_IDLE; i++) { } }

int main(int argc, char **argv)
{
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : 0;
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    card_len = (uint32_t)ftell(f);
    rewind(f);
    card = malloc(card_len);
    if (!card || fread(card, 1, card_len, f) != card_len) return 2;
    memset(flash, 0xA5, sizeof flash);
    uint8_t ch, ch0;

    start(0);                                    /* an image without favourites */
    CHECK(ask(BRS_FAV, 0, 0, 0, 0) == SYS_EINVAL && ask(BRS_FAVS, 0, 4, 0, 0) == SYS_EINVAL);
    start(1);
    CHECK(vol.serial != 0);
    CHECK(ask(BRS_FAV, 1, 0, 0, 0) == SYS_ESTATE && ask(BRS_FAVS, 0, 4, 0, 0) == SYS_ESTATE);    /* no session */
    CHECK(ask(BRS_FAV, 0, 0, 0, 0) == SYS_ESTATE);                                             /* nothing plays */
    CHECK(ask(BRS_ROOT, 0, 0, 0, 0) == APP_OK && m.w[1] == 2 && m.w[2] == 1);
    uint32_t album = hash_of(0);
    CHECK(ask(BRS_FAV, 1, 0, BRS_FAV_ADD, album) == SYS_EINVAL);                               /* a folder */
    CHECK(ask(BRS_FAV, 1, 0, BRS_FAV_ASK, album) == APP_OK && !m.w[1]);
    CHECK(ask(BRS_ENTER, 0, 0, 0, 0) == APP_OK && m.w[2] == 101 && m.w[3] == 1);
    uint32_t h5 = hash_of(5), size5 = items[0].size;
    CHECK(ask(BRS_FAV, 1, 5, BRS_FAV_ADD, h5 + 1) == SYS_ESTATE);                              /* another row by now */
    CHECK(ask(BRS_FAV, 1, 101, 0, 0) == SYS_ESTATE && ask(BRS_FAV, 2, 5, 0, h5) == SYS_EINVAL &&
          ask(BRS_FAV, 1, 5, 3, h5) == SYS_EINVAL && ask_as(&other, BRS_FAV, 1, 5, 0, h5) == SYS_ESTATE);
    allowed = 0;
    CHECK(ask(BRS_FAV, 1, 5, BRS_FAV_ADD, h5) == SYS_ENOSYS && ask(BRS_FAV, 1, 5, 0, h5) == APP_OK && !m.w[1]);
    allowed = 1;
    (void)favapp_state(&fa, 0, &ch0);
    CHECK(ask(BRS_FAV, 1, 5, BRS_FAV_ADD, h5) == APP_OK && m.w[1] == 1 && m.w[2] == BRS_FAV_OK);
    CHECK(ask(BRS_FAV, 1, 5, BRS_FAV_ADD, h5) == APP_OK && m.w[1] == 1);                       /* once more: no change */
    CHECK(favapp_state(&fa, 0, &ch) == (FAVAPP_UNKNOWN | FAVAPP_WAITS) && (uint8_t)(ch - ch0) == 1);

    /* the same song playing: its path gives the same identity */
    song.rec = (struct fav_rec){ .id = lib_song_id(lib_folder_id(LIB_ROOT_ID, album), h5), .name = h5, .size = size5,
                                 .vol = vol.serial };
    song.c_track = 7;
    has_song = 1;
    CHECK(ask(BRS_FAV, 0, 0, 0, 6) == SYS_ESTATE);
    CHECK(ask_as(&other, BRS_FAV, 0, 0, 0, 7) == APP_OK && m.w[1] == 1);                       /* (no session needed) */
    CHECK(favapp_state(&fa, 7, &ch) == (FAVAPP_YES | FAVAPP_WAITS) && favapp_state(&fa, 8, &ch) & FAVAPP_UNKNOWN);
    write_all();
    CHECK(favapp_state(&fa, 7, &ch) == FAVAPP_YES);

    /* marks: across the border of a chunk, with the folder's row, and past the end */
    for (uint32_t r = 60; r < 70; r += 3) {
        uint32_t h = hash_of(r);
        CHECK(ask(BRS_FAV, 1, r, BRS_FAV_ADD, h) == APP_OK && m.w[1] == 1);
        write_all();
    }
    CHECK(ask(BRS_FAVS, 58, 12, 0, 0) == APP_OK && m.w[1] == 0x924u && m.w[2] == 12 && m.w[3] == 0);
    CHECK(ask(BRS_FAVS, 0, 12, 0, 0) == APP_OK && m.w[1] == 0x20u);
    CHECK(ask(BRS_FAVS, 95, 12, 0, 0) == APP_OK && m.w[1] == 0 && m.w[2] == 6);
    CHECK(ask(BRS_FAVS, 0, 13, 0, 0) == SYS_EINVAL);
    song.c_track = 8;                            /* a page's marks look the playing song up too */
    CHECK(ask(BRS_FAVS, 20, 4, 0, 0) == APP_OK && m.w[1] == 0 && favapp_state(&fa, 8, &ch) == FAVAPP_YES);

    /* taken away through its row: the playing song's state is asked again */
    CHECK(ask(BRS_FAV, 1, 5, BRS_FAV_REMOVE, h5) == APP_OK && !m.w[1]);
    CHECK(favapp_state(&fa, 8, &ch) & FAVAPP_UNKNOWN);
    CHECK(ask(BRS_FAV, 0, 0, 0, 8) == APP_OK && !m.w[1]);
    CHECK(ask(BRS_FAV, 0, 0, BRS_FAV_ADD, 8) == APP_OK && m.w[1] == 1 && favapp_state(&fa, 8, &ch) & FAVAPP_YES);

    /* more changes than wait at a time; a step under way is waited for */
    unsigned busy = 0;
    for (uint32_t r = 10; r < 16; r++) {
        uint32_t h = hash_of(r);
        CHECK(ask(BRS_FAV, 1, r, BRS_FAV_ADD, h) == APP_OK);
        if (m.w[2] == BRS_FAV_BUSY) { busy++; CHECK(!m.w[1]); }
    }
    CHECK(busy > 0);
    fa.taken = 1;
    naps = 0;
    CHECK(favapp_work(&fa) == FAV_MORE && !favapp_flush(&fa));
    CHECK(ask(BRS_FAV, 0, 0, 0, 8) == APP_OK && naps == 3);

    /* switched off and on */
    CHECK(favapp_flush(&fa));
    uint32_t total = fa.st.total;
    start(1);
    CHECK(fa.st.total == total && total == 5 + 6 - busy);
    CHECK(ask(BRS_FAV, 0, 0, 0, 8) == APP_OK && m.w[1] == 1);

    /* the flash fails later, then from the start */
    flash_bad = 1;
    CHECK(ask(BRS_FAV, 0, 0, 0, 8) == APP_OK && m.w[2] == BRS_FAV_UNREAD);
    CHECK(ask(BRS_FAV, 0, 0, BRS_FAV_REMOVE, 8) == APP_OK && m.w[2] == BRS_FAV_UNREAD);
    CHECK(ask(BRS_ROOT, 0, 0, 0, 0) == APP_OK && ask(BRS_FAVS, 0, 2, 0, 0) == APP_OK && m.w[3] == BRS_FAV_UNREAD);
    start(1);
    CHECK(fa.st.rdonly);
    CHECK(ask(BRS_FAV, 0, 0, BRS_FAV_ADD, 8) == APP_OK && m.w[1] == 1 && m.w[2] == BRS_FAV_UNKEPT);
    CHECK(favapp_state(&fa, 8, &ch) == (FAVAPP_YES | FAVAPP_NEVER));
    flash_bad = 0;
    start(1);
    CHECK(fa.st.total == total);                 /* nothing was written over the list */
    fprintf(stderr, failures ? "%d checks, %d FAILED\n" : "ok %d checks\n", checks, failures);
    return failures != 0;
}
