/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Seeds for fuzz_cfg.c and fuzz_favs.c, written by the stores' own code (so they are what a firmware leaves):
 *   fuzz_stores_seeds DIR    -> DIR/cfg/{fresh,ring4x1,ring3x2} and DIR/favs/{one_half,both_halves}
 * cfg: byte 0 as fuzz_cfg.c reads it, then the slots. favs: the whole area (AREA_FAV_COUNT sectors).
 */
#include <stdio.h>
#include <string.h>
#include "munix/cfgstore.h"
#include "munix/favs.h"
#include "munix/settings.h"

static uint8_t disk[5u * CFG_SLOT_MAX * 512u] __attribute__((aligned(4)));
static int c_rd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; memcpy(b, disk + lba * 512u, n * 512u); return 0; }
static int c_wr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; memcpy(disk + lba * 512u, b, n * 512u); return 0; }
static const struct cfg_io cio = { 0, c_rd, c_wr };

static uint8_t fl[AREA_FAV_COUNT][512] __attribute__((aligned(8)));
static int f_rd(void *c, uint32_t s, uint32_t n, void *b) { (void)c; memcpy(b, fl[s], n * 512u); return AREA_OK; }
static int f_wr(void *c, uint32_t s, uint32_t n, const void *b) { (void)c; memcpy(fl[s], b, n * 512u); return AREA_OK; }
static const struct area A = { AREA_FAV_COUNT, f_rd, f_wr, 0 };

static int put(const char *dir, const char *name, const void *a, size_t na, const void *b, size_t nb)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "wb");
    if (!f) return 1;
    fwrite(a, 1, na, f);
    if (nb) fwrite(b, 1, nb, f);
    return fclose(f) != 0;
}

static int cfg_seed(const char *dir, const char *name, uint32_t ss, uint32_t ns, int commits)
{
    static struct cfg_store st;
    static struct settings se;
    uint8_t geo = (uint8_t)((ss - 1u) | (ns - 2u) << 2);
    memset(disk, 0, sizeof disk);
    cfg_open(&st, &cio, 0, ns, ss);
    settings_load(&se, &st);
    for (int i = 0; i < commits; i++) {
        uint8_t eq[4 + 9] = { 1, 1, 0, 0, 1, 0xE8, 0x03, 0, 0, 30, 0, 100, 0 };   /* on, one peak band: 1 kHz +3 dB Q 1 */
        (void)settings_put_key(&se, SET_K_THEME_FILE, "RETRO.THM", 9, 0);
        (void)settings_put_key(&se, SET_K_EQ, eq, sizeof eq, 0);
        uint8_t a = (uint8_t)(i % SET_ACCENTS);
        (void)settings_put_key(&se, SET_K_ACCENT, &a, 1, 0);
        settings_resume(&se, 0, 0, 0x1234u + (uint32_t)i, 0x5678u, 1000u * (uint32_t)i, 1, 1);
        if (settings_flush(&se, 100000u * (uint32_t)(i + 1))) return 1;
    }
    return put(dir, name, &geo, 1, disk, ss * ns * 512u);
}

static int favs_seed(const char *dir, const char *name, unsigned songs)
{
    static struct fav_store f;
    static uint32_t buf[128] __attribute__((aligned(8)));
    memset(fl, 0, sizeof fl);
    fav_open(&f, &A);
    for (unsigned i = 0; i < songs; i++) {
        struct fav_rec r = { .id = 0x1000u + i, .name = 0xA000u + i, .size = 4000000u + i, .vol = 0x1234ABCDu };
        if (fav_set(&f, &r, 1, buf)) return 1;
        for (int t = 0; t < 400 && fav_work(&f) != FAV_IDLE; t++) { }
    }
    if (songs > 3u) {                            /* and one taken away again: a removal in the log */
        struct fav_rec r = { .id = 0x1000u, .name = 0xA000u, .size = 4000000u, .vol = 0x1234ABCDu };
        if (fav_set(&f, &r, 0, buf)) return 1;
        for (int t = 0; t < 400 && fav_work(&f) != FAV_IDLE; t++) { }
    }
    fav_flush(&f);
    printf("%s: %u places, half %d, %u moves\n", name, fav_places(&f), f.cur, f.moves);
    return put(dir, name, fl, sizeof fl, 0, 0);
}

int main(int argc, char **argv)
{
    char d[400];
    if (argc < 2) return 2;
    snprintf(d, sizeof d, "%s/cfg", argv[1]);
    int e = cfg_seed(d, "fresh", 1, 2, 0) | cfg_seed(d, "ring4x1", 1, 4, 5) | cfg_seed(d, "ring3x2", 2, 3, 2);
    snprintf(d, sizeof d, "%s/favs", argv[1]);
    e |= favs_seed(d, "one_half", 3) | favs_seed(d, "both_halves", 40);
    return e;
}
