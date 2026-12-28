/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The library's song records and their order: see munix/librec.h. */
#include "munix/librec.h"

_Static_assert(sizeof(struct lib_rec) == 32, "a record as stored");

int lr_pack(struct lib_rec *r, const struct lib_song *s)
{
    if (s->title > LR_TITLE_MAX || s->format > 15u || s->cluster >> 30) return -1;
    uint32_t y = s->year > 1900u && s->year <= 1900u + 254u ? s->year - 1900u : 0u;
    r->cluster = s->cluster | s->title >> 20 << 30;
    r->where = (s->title & 0xFFFFFu) | (uint32_t)s->format << 20 | y << 24;
    r->pos = (uint16_t)((s->track < 1024u ? s->track : 0u) | (s->disc < 32u ? s->disc : 0u) << 10 | (s->contiguous ? 0x8000u : 0u));
    return 0;
}

void lr_unpack(const struct lib_rec *r, struct lib_song *s)
{
    s->title = lr_title(r);
    s->cluster = r->cluster & 0x3FFFFFFFu;
    s->format = r->where >> 20 & 15u;
    s->year = (uint16_t)(r->where >> 24 ? 1900u + (r->where >> 24) : 0u);
    s->track = r->pos & 1023u;
    s->disc = r->pos >> 10 & 31u;
    s->contiguous = r->pos >> 15;
}

static const uint16_t rates[] = { 80, 110, 120, 160, 220, 240, 320, 441, 480, 882, 960, 1764, 1920, 3528 };     /* / 100 */
#define NRATES (sizeof rates / sizeof rates[0])
unsigned lr_sound(uint32_t rate, unsigned ch)
{
    unsigned i = 0;
    while (rate && i < NRATES && rate / 100u != rates[i]) i++;
    return (rate ? i + 1u : 0u) | (ch > 2u ? 16u : 0u);
}
void lr_sound_of(unsigned sound, uint32_t *rate, unsigned *ch)
{
    unsigned i = sound & 15u;
    *rate = !i ? 0u : i > NRATES ? 1u : rates[i - 1u] == 110u ? 11025u : rates[i - 1u] == 220u ? 22050u : rates[i - 1u] * 100u;
    *ch = sound & 16u ? 3u : 2u;
}

static uint8_t *put16(uint8_t *k, uint32_t v)
{
    k[0] = (uint8_t)(v >> 8);
    k[1] = (uint8_t)v;
    return k + 2;
}

void lr_key(const struct lr_place *p, unsigned order, uint8_t key[LR_KEY])
{
    uint8_t *k = key;
    if (order == LR_GENRES) k = put16(k, p->genre);
    if (order != LR_ALBUMS) {
        k = put16(k, p->artist);
        *k++ = p->album_year > 1900u && p->album_year <= 1900u + 254u ? (uint8_t)(p->album_year - 1900u) : 255u;
    }
    k = put16(k, p->album);
    uint32_t disc = p->disc && p->disc < 32u ? p->disc : 1u, track = p->track && p->track < 1024u ? p->track : 1024u;
    k = put16(k, disc << 11 | track);
    for (unsigned i = 0; k < key + LR_KEY; i++) *k++ = p->file[i];
}
