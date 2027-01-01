/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer target for the favourites' store (services/favs/favs.c) over an area whose CRCs are right, as a writer of
 * the area could leave it. Input: the area's sectors from 0 on (both halves; zero after the input). A header whose first
 * byte is 'M' gets the header magic, mostly the known version, its count folded to FAV_MAX, its record CRC and its own
 * CRC; a log sector whose first byte is 'M' gets the log magic, mostly its own place, and its CRC. Then fav_open, every
 * place, fav_find, fav_set on and off with fav_work to idle, fav_flush, and a second fav_open.
 * Checks beyond the sanitizers: fav_places stays within what library_favs.c's show[] holds (FAV_MAX + FAV_LOG + FAV_PEND).
 *
 * Known, not a memory fault: a log record whose order is 0xFFFFFFFF wraps the next order to 0 (order only sorts).
 */
#include <stdint.h>
#include <string.h>
#include "munix/crc32.h"
#include "munix/favs.h"

#define N AREA_FAV_COUNT
static uint8_t fl[N][512] __attribute__((aligned(8)));
static int a_read(void *c, uint32_t s, uint32_t n, void *b)
{
    (void)c;
    if (!n || n > AREA_MAX || s >= N || n > N - s || ((uintptr_t)b & 3u)) __builtin_trap();
    memcpy(b, fl[s], n * 512u);
    return AREA_OK;
}
static int a_write(void *c, uint32_t s, uint32_t n, const void *b)
{
    (void)c;
    if (!n || n > AREA_MAX || s >= N || n > N - s) __builtin_trap();
    memcpy(fl[s], b, n * 512u);
    return AREA_OK;
}
static const struct area A = { N, a_read, a_write, 0 };
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static struct fav_store f;
static uint32_t buf[128] __attribute__((aligned(8)));
static void walk(void)
{
    if (fav_places(&f) > FAV_MAX + FAV_LOG + FAV_PEND) __builtin_trap();
    uint32_t have = ~0u, pos = 0;
    struct fav_rec r;
    for (uint32_t i = 0; i < fav_places(&f); i++) (void)fav_place(&f, i, &r, buf, &have);
    while (fav_next(&f, &pos, &r, buf) > 0) { }
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    memset(fl, 0, sizeof fl);
    memcpy(fl, d, n < sizeof fl ? n : sizeof fl);
    for (int h = 0; h < 2; h++) {
        uint8_t *k = fl[h * FAV_HALF];
        if (k[0] == 'M') {
            wr32(k, 0x5646584du);
            if ((k[4] & 3u) != 3u) wr32(k + 4, FAV_VERSION);           /* mostly the version known */
            uint32_t count = rd32(k + 12) % (FAV_MAX + 1u);
            wr32(k + 12, count);
            uint32_t crc = 0;
            for (uint32_t i = 0; i < count; i += FAV_PER_SECT) {
                uint32_t m = count - i < FAV_PER_SECT ? count - i : FAV_PER_SECT;
                crc = munix_crc32(crc, fl[h * FAV_HALF + 1u + i / FAV_PER_SECT], m * 32u);
            }
            wr32(k + 16, crc);
            wr32(k + 508, munix_crc32(0, k, 508u));
        }
        for (uint32_t i = 0; i < FAV_LOG; i++) {
            uint8_t *g = fl[h * FAV_HALF + 1u + FAV_MAX / FAV_PER_SECT + i];
            if (g[0] != 'M') continue;
            wr32(g, 0x4c46584du);
            if (g[8] & 0x80u) wr32(g + 8, i);                     /* mostly in its own place */
            wr32(g + 508, munix_crc32(0, g, 508u));
        }
    }
    fav_open(&f, &A);
    walk();
    struct fav_rec song[4];
    memset(song, 0, sizeof song);
    for (unsigned i = 0; i < 4u && n >= 32u * (i + 1u); i++) memcpy(&song[i], d + n - 32u * (i + 1u), 32);
    uint32_t is;
    (void)fav_find(&f, song, 4, &is, buf);
    for (unsigned i = 0; i < 4u; i++) {
        (void)fav_set(&f, &song[i], (int)(i & 1u) ^ 1, buf);
        walk();
        for (int t = 0; t < 400 && fav_work(&f) != FAV_IDLE; t++) { }
        walk();
    }
    (void)fav_flush(&f);
    fav_open(&f, &A);
    walk();
    return 0;
}
