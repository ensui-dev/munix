/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/librec.c, driven by tools/tests/test_librec_host.py: records there and back with every
 * field at its edges, and the keys against the lists' rules written out as comparisons. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/collate.h"
#include "munix/librec.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static uint32_t rnd_s = 7;
static uint32_t rnd(uint32_t n) { rnd_s = rnd_s * 1103515245u + 12345u; return (rnd_s >> 8) % n; }
static int by(uint32_t a, uint32_t b) { return a < b ? -1 : a > b; }
static uint32_t year(uint32_t y) { return y ? y : 9999u; }

static const char *const files[] = { "01 a.mp3", "02 b.flac", "a.mp3", "B.mp3", "\xE3\x81\x82.opus", "z" };
static uint8_t keys[6][COL_KEY];
static int rule(const struct lr_place *a, const struct lr_place *b, unsigned order)
{
    int c = 0;
    if (order == LR_GENRES) c = by(a->genre, b->genre);
    if (!c && order != LR_ALBUMS && !(c = by(a->artist, b->artist))) c = by(year(a->album_year), year(b->album_year));
    if (!c) c = by(a->album, b->album);
    if (!c) c = by(a->disc ? a->disc : 1u, b->disc ? b->disc : 1u);
    if (!c) c = by(a->track ? a->track : 5000u, b->track ? b->track : 5000u);
    return c ? c : col_cmp(files[(a->file - keys[0]) / COL_KEY], files[(b->file - keys[0]) / COL_KEY]);
}

int main(void)
{
    static const uint16_t years[] = { 0, 1899, 1900, 1901, 1999, 2026, 2154, 2155, 65535 };
    for (unsigned y = 0; y < 9; y++)
        for (uint32_t n = 0; n < 2000; n++) {
            struct lib_song s = { rnd(LR_TITLE_MAX + 1u), rnd(1u << 30), years[y], (uint16_t)rnd(1100), (uint8_t)rnd(40), (uint8_t)rnd(16), (uint8_t)rnd(2) }, t;
            if (n == 0) s.title = LR_TITLE_MAX, s.cluster = 0x3FFFFFFFu;
            struct lib_rec r;
            memset(&r, 0xA5, sizeof r);
            CHECK(!lr_pack(&r, &s));
            CHECK(r.name == 0xA5A5A5A5u && r.genre == 0xA5A5u && r.len_s == 0xA5A5u);    /* the others are the caller's */
            lr_unpack(&r, &t);
            CHECK(lr_title(&r) == s.title && t.cluster == s.cluster && t.title == s.title && t.format == s.format && t.contiguous == s.contiguous);
            CHECK(t.year == (s.year > 1900 && s.year < 2155 ? s.year : 0));
            CHECK(t.track == (s.track < 1024 ? s.track : 0) && t.disc == (s.disc < 32 ? s.disc : 0));
        }
    struct lib_rec r;
    struct lib_song bad = { LR_TITLE_MAX + 1u, 0, 0, 0, 0, 0, 0 };
    CHECK(lr_pack(&r, &bad) == -1);
    bad.title = 0; bad.cluster = 1u << 30;
    CHECK(lr_pack(&r, &bad) == -1);
    bad.cluster = 0; bad.format = 16;
    CHECK(lr_pack(&r, &bad) == -1);

    static const uint32_t rates[] = { 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800 };
    uint32_t used = 0, fs;
    unsigned ch;
    for (unsigned i = 0; i < 16; i++)
        for (unsigned c = 1; c <= 8; c++) {
            uint32_t want = i < 14 ? rates[i] : i == 14 ? 0 : 37800;
            unsigned k = lr_sound(want, c);
            CHECK(k <= LR_SOUND);
            used |= 1u << k;
            lr_sound_of(k, &fs, &ch);
            CHECK(fs == (i == 15 ? 1 : want) && ch == (c > 2 ? 3 : 2));
        }
    CHECK(used == 0xFFFFFFFFu && lr_sound(384000, 2) == lr_sound(64000, 2) && lr_sound(1, 1) == 15);

    for (unsigned i = 0; i < 6; i++) col_key(files[i], keys[i]);
    static const uint16_t ids[] = { 0, 1, 255, 256, 19999, LR_NONE }, ys[] = { 0, 1901, 1970, 2154 };
    static const uint16_t discs[] = { 0, 1, 2, 31 }, tracks[] = { 0, 1, 2, 255, 256, 1023 };
    for (uint32_t n = 0; n < 400000; n++) {
        struct lr_place p[2];
        for (int i = 0; i < 2; i++)
            p[i] = (struct lr_place){ ids[rnd(6)], ids[rnd(6)], ids[rnd(6)], ys[rnd(4)], discs[rnd(4)], tracks[rnd(6)], keys[rnd(6)] };
        if (n & 1) p[1].artist = p[0].artist, p[1].genre = p[0].genre;
        if (n & 2) p[1].album = p[0].album, p[1].album_year = p[0].album_year;
        if (n & 4) p[1].disc = p[0].disc, p[1].track = p[0].track;
        for (unsigned o = LR_ARTISTS; o <= LR_GENRES; o++) {
            uint8_t a[LR_KEY + 1], b[LR_KEY + 1];
            a[LR_KEY] = b[LR_KEY] = 0x5C;
            lr_key(&p[0], o, a);
            lr_key(&p[1], o, b);
            int k = memcmp(a, b, LR_KEY), w = rule(&p[0], &p[1], o);
            CHECK(a[LR_KEY] == 0x5C && (k < 0) == (w < 0) && (k > 0) == (w > 0));
        }
    }
    puts("ok");
    return 0;
}
