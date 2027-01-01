/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer target for the settings store (services/cfgstore/cfgstore.c) and the settings parse
 * (services/settings/settings.c) over slots whose CRC is right, as a writer of the area could leave them.
 * Input: byte 0 = slot sectors - 1 (bits 0-1) and slots - 2 (bits 2-3), then the slots' raw sectors (zero after the input).
 * A slot that begins with "MX" gets the full magic, its length folded into the slot's room, and its CRC; then cfg_open,
 * settings_load, gets, puts, a delete, a commit, and a second open + load of what was written.
 * Checks beyond the sanitizers: the loaded values are inside their documented ranges, and the store's length fits.
 *
 * Known, not a memory fault: a slot with sequence 0xFFFFFFFF makes the next commit's sequence wrap to 0, which
 * slot_valid refuses, so the commit goes on with 1. The forged slot keeps winning at every open until the ring
 * comes round to it (nslots - 1 commits later). The area is written by the firmware alone.
 */
#include <stdint.h>
#include <string.h>
#include "munix/cfgstore.h"
#include "munix/settings.h"

#define MAXS (5u * CFG_SLOT_MAX)
static uint8_t disk[MAXS * 512u] __attribute__((aligned(4)));
static uint32_t nsect;
static int rd(void *c, uint32_t lba, uint32_t n, void *buf)
{
    (void)c;
    if (!n || n > CFG_SLOT_MAX || lba >= nsect || n > nsect - lba) __builtin_trap();     /* outside the store */
    memcpy(buf, disk + lba * 512u, n * 512u);
    return 0;
}
static int wr(void *c, uint32_t lba, uint32_t n, const void *buf)
{
    (void)c;
    if (!n || n > CFG_SLOT_MAX || lba >= nsect || n > nsect - lba) __builtin_trap();
    memcpy(disk + lba * 512u, buf, n * 512u);
    return 0;
}
static const struct cfg_io io = { 0, rd, wr };

static void ranges(const struct set_values *v)
{
    if (v->vol_level > SET_VOL_MAX || v->vol_limit < 1 || v->vol_limit > SET_VOL_MAX || v->vol_level > v->vol_limit ||
        v->nkeymap > SET_KEYMAP_MAX || v->eq_n > SET_EQ_BANDS || v->res_depth > SET_RES_DEPTH || v->accent >= SET_ACCENTS ||
        v->backlight < SET_BL_MIN || v->backlight > 100 || !memchr(v->theme_file, 0, sizeof v->theme_file))
        __builtin_trap();
}

static struct cfg_store st;
static struct settings se;

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    if (n < 1) return 0;
    uint32_t ss = 1u + (d[0] & 3u), ns = 2u + (d[0] >> 2 & 3u);
    nsect = ss * ns;
    memset(disk, 0, sizeof disk);
    memcpy(disk, d + 1, n - 1 < nsect * 512u ? n - 1 : nsect * 512u);
    for (uint32_t i = 0; i < ns; i++) {
        uint8_t *b = disk + i * ss * 512u;
        if (b[0] != 'M' || b[1] != 'X') continue;
        b[2] = 'S'; b[3] = 'T';
        uint32_t len = (uint32_t)(b[6] | b[7] << 8) % (ss * 512u - CFG_HDR + 1u);
        b[6] = (uint8_t)len; b[7] = (uint8_t)(len >> 8);
        uint32_t crc = cfg_crc32(b + CFG_HDR, len, cfg_crc32(b, 12u, 0));
        b[12] = (uint8_t)crc; b[13] = (uint8_t)(crc >> 8); b[14] = (uint8_t)(crc >> 16); b[15] = (uint8_t)(crc >> 24);
    }
    (void)cfg_open(&st, &io, 0, ns, ss);
    if (st.len > CFG_IMAGE_MAX) __builtin_trap();
    settings_load(&se, &st);
    ranges(&se.v);

    uint8_t out[CFG_IMAGE_MAX];
    for (uint32_t k = 0; k < 8u; k++) {
        uint16_t key = (uint16_t)(k < 4u ? 0x0100u + k * 0x10u : (n > 2u * k ? (uint32_t)d[n - 1u - k] | 0x100u : k));
        (void)cfg_get(&st, key, out, (uint16_t)(k * 37u));
    }
    uint8_t val[SET_VALUE_BYTES], got[SET_VALUE_BYTES];
    for (unsigned i = 0; i < sizeof val; i++) val[i] = (uint8_t)(n > i + 1u ? d[n - 1u - i] : i);
    static const uint16_t keys[] = { SET_K_THEME_FILE, SET_K_KEYMAP, SET_K_EQ, SET_K_SCREEN_OFF, SET_K_ACCENT, 0x7777 };
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++)
        (void)settings_put_key(&se, keys[i], val, (unsigned)(val[i] % (sizeof val + 1u)), 1000u);
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) (void)settings_get_key(&se, keys[i], got, sizeof got);
    ranges(&se.v);
    (void)cfg_set(&st, 0x4242, val, (uint16_t)(val[0] % (sizeof val + 1u)));
    (void)cfg_del(&st, (uint16_t)(0x0100u | val[1]));
    (void)settings_flush(&se, 99999u);
    (void)cfg_commit(&st);

    (void)cfg_open(&st, &io, 0, ns, ss);         /* the round trip */
    if (st.len > CFG_IMAGE_MAX) __builtin_trap();
    settings_load(&se, &st);
    ranges(&se.v);
    return 0;
}
