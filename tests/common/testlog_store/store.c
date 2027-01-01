/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A saved log is 32 sectors: a header, then the pages' lines as plain text. Seven fit; the oldest is written over. The
 * text goes first and the header last, so that a log cut short is never taken for a whole one. docs/testlog.md.
 */
#include "config.h"
#include "munix/area.h"
#include "munix/cfgstore.h"
#include "munix/part.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/testlog.h"

#define SLOT  32u
#define SLOTS (AREA_TEST_COUNT / SLOT)
#define ROOM  ((SLOT - 1u) * 512u)
#define MAGIC 0x474F4C54u                        /* "TLOG" */
struct head { uint32_t magic, version; char image[12]; uint32_t code_crc, run, bytes, text_crc, finished, ok, starts, cut, head_crc; };
_Static_assert(sizeof(struct head) == 56u, "docs/testlog.md and tools/testlog.py say so");

static uint32_t text[(SLOT - 1u) * 128u], sect[128];
static struct sd_card fl;
static struct part_int0 map;

static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    const struct part_int0 *m = ctx;
    uint32_t a = part_munix_base(m) + AREA_TEST_SECTOR;
    return part_write_allowed_munix(m, lba, n) == PART_ALLOW && lba >= a && n <= AREA_TEST_COUNT && lba - a <= AREA_TEST_COUNT - n;
}

static uint32_t head_crc(const struct head *h) { return cfg_crc32(h, sizeof *h - 4u, 0); }

static int put(uint32_t lba, const uint32_t *w, uint32_t n)
{
    for (uint32_t k; n; lba += k, w += k * 128u, n -= k) {
        k = n < MSHC_WRITE_MAX ? n : MSHC_WRITE_MAX;
        if (sd_write(&fl, lba, k, w)) return 0;
    }
    return 1;
}

static int save(void)
{
    if (sd_identify(&fl, MSHC_EMMC)) return 0;
    if (fl.is_sd && sd_set_width4(&fl) == 0) sd_set_clock(&fl, 24000000u);
    if (sd_read(&fl, 64, 2, text) || !part_map_int0(&map, (const uint8_t *)text, (const uint8_t *)text + 512, fl.sectors) || !map.valid) return 0;
    mshc_set_write_guard(MSHC_EMMC, guard, &map);
    uint32_t base = part_munix_base(&map) + AREA_TEST_SECTOR, at = 0, low = 0xFFFFFFFFu, high = 0;
    for (uint32_t i = 0; i < SLOTS; i++) {
        const struct head *h = (const struct head *)sect;
        if (sd_read(&fl, base + i * SLOT, 1, sect)) return 0;
        uint32_t run = h->magic == MAGIC && h->head_crc == head_crc(h) ? h->run : 0;
        if (run < low) { low = run; at = i; }
        if (run > high) high = run;
    }
    const struct tl_log *l = tl_get();
    char line[52], *t = (char *)text;
    uint32_t n = 0, cut = 0;
    for (unsigned i = 0; tl_text(i, line); i++) {
        unsigned k = 0;
        while (line[k]) k++;
        if (n + k + 1u > ROOM) { cut++; continue; }
        for (unsigned j = 0; j < k; j++) t[n++] = line[j];
        t[n++] = '\n';
    }
    uint32_t sectors = (n + 511u) / 512u;
    for (uint32_t i = n; i < sectors * 512u; i++) t[i] = 0;
    for (unsigned i = 0; i < 128u; i++) sect[i] = 0;
    struct head *h = (struct head *)sect;
    *h = (struct head){ .magic = MAGIC, .version = 1, .code_crc = l->code_crc, .run = high + 1u, .bytes = n, .text_crc = cfg_crc32(text, n, 0),
                        .finished = l->finished, .ok = l->ok, .starts = l->boots, .cut = cut };
    for (unsigned i = 0; i < sizeof h->image; i++) h->image[i] = l->image[i];
    h->head_crc = head_crc(h);
    struct head want = *h;
    base += at * SLOT;
    if (!put(base + 1u, text, sectors) || !put(base, sect, 1)) return 0;
    if (sd_read(&fl, base, 1, sect) || h->head_crc != want.head_crc || h->head_crc != head_crc(h)) return 0;
    if (sd_read(&fl, base + 1u, sectors, text) || cfg_crc32(text, n, 0) != want.text_crc) return 0;
    tl_run = want.run;
    return 1;
}

int tl_save(void)
{
    int ok = save();
    tl_saved = ok ? TL_SAVED : TL_SAVE_FAILED;
    return ok;
}
