/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/storage/area.c: every request of every size around a piece's edges; what reaches the driver is exactly
   the piece, and a wrong request never does. */
#include <stdio.h>
#include <string.h>
#include "munix/area.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint8_t flash[PART_MUNIX_SECTORS][512];
static uint32_t base, calls, last_lba, last_n;
static int fail;
static int frd(void *c, uint32_t lba, uint32_t n, void *b)
{
    calls++; last_lba = lba; last_n = n;
    if (c != &base || fail) return -5;
    memcpy(b, flash[lba - base], n * 512u);
    return 0;
}
static int fwr(void *c, uint32_t lba, uint32_t n, const void *b)
{
    calls++; last_lba = lba; last_n = n;
    if (c != &base || fail) return -5;
    memcpy(flash[lba - base], b, n * 512u);
    return 0;
}

int main(void)
{
    static uint32_t buf[(AREA_MAX + 1u) * 128u], back[AREA_MAX * 128u];
    struct part_int0 m = { .valid = 1, .fw1 = 0x2000u, .sys_end = 0x20000u, .cfg = 0x20000u, .cfg_end = 0x84000u,
                           .user = 0x84000u, .user_end = 0xEE000u };
    base = part_munix_base(&m);
    static const uint32_t piece[3][2] = { { AREA_BASE_SECTOR, AREA_BASE_COUNT }, { AREA_FAV_SECTOR, AREA_FAV_COUNT },
                                          { AREA_INDEX_SECTOR, AREA_INDEX_COUNT } };
    for (int p = 0; p < 3; p++) {
        struct area_flash f = { &base, frd, fwr, &m, piece[p][0], piece[p][1] };
        struct area a;
        area_open(&a, &f);
        CHECK(a.sectors == piece[p][1]);
        for (uint32_t s = 0; s <= a.sectors + 2u; s++)
            for (uint32_t n = 0; n <= AREA_MAX + 1u; n++) {
                int ok = n >= 1u && n <= AREA_MAX && s + n <= a.sectors;
                calls = 0;
                int r = a.write(a.ctx, s, n, buf);
                CHECK(r == (ok ? AREA_OK : AREA_ERANGE) && calls == (uint32_t)ok);
                CHECK(!ok || (last_lba == base + piece[p][0] + s && last_n == n));
                calls = 0;
                r = a.read(a.ctx, s, n, buf);
                CHECK(r == (ok ? AREA_OK : AREA_ERANGE) && calls == (uint32_t)ok);
                CHECK(!ok || (last_lba == base + piece[p][0] + s && last_n == n));
            }
        calls = 0;                               /* numbers that wrap, a buffer off its alignment */
        CHECK(a.write(a.ctx, 0xFFFFFFFFu, 2, buf) == AREA_ERANGE && a.read(a.ctx, 1, 0xFFFFFFFFu, buf) == AREA_ERANGE);
        CHECK(a.write(a.ctx, 0, 1, (uint8_t *)buf + 2) == AREA_ERANGE && calls == 0);
    }
    /* the whole favourites piece written: nothing outside it changes, and it reads back */
    memset(flash, 0xA5, sizeof flash);
    struct area_flash f = { &base, frd, fwr, &m, AREA_FAV_SECTOR, AREA_FAV_COUNT };
    struct area a;
    area_open(&a, &f);
    for (uint32_t s = 0; s < a.sectors; s += AREA_MAX) {
        for (uint32_t i = 0; i < AREA_MAX * 128u; i++) buf[i] = s * 1024u + i;
        CHECK(a.write(a.ctx, s, AREA_MAX, buf) == AREA_OK);
        CHECK(a.read(a.ctx, s, AREA_MAX, back) == AREA_OK && !memcmp(buf, back, sizeof back));
    }
    for (uint32_t s = 0; s < PART_MUNIX_SECTORS; s++) {
        int in = s >= AREA_FAV_SECTOR && s < AREA_FAV_SECTOR + AREA_FAV_COUNT, same = 1;
        for (int i = 0; i < 512; i++) same &= flash[s][i] == 0xA5;
        CHECK(same == !in);
    }
    fail = 1;
    CHECK(a.write(a.ctx, 0, 1, buf) == AREA_EIO && a.read(a.ctx, 0, 1, buf) == AREA_EIO);
    fail = 0;
    /* no area in this run: no map, an unusable one, a piece past the end */
    struct part_int0 no = m;
    no.valid = 0;
    struct area_flash g[4] = { { &base, frd, fwr, 0, 128, 8 }, { &base, frd, fwr, &no, 128, 8 },
                               { &base, frd, fwr, &m, PART_MUNIX_SECTORS - 4u, 8 }, { &base, frd, fwr, &m, 4000u, 1 } };
    for (int i = 0; i < 4; i++) {
        area_open(&a, &g[i]);
        calls = 0;
        CHECK(a.sectors == 0 && a.read(a.ctx, 0, 1, buf) == AREA_ENONE && a.write(a.ctx, 0, 1, buf) == AREA_ENONE);
        CHECK(calls == 0);
    }
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
