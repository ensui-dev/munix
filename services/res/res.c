/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The resource store: munix/res.h. The layout is tools/mkimage.py's. */
#include <stdint.h>
#include "munix/res.h"
#include "munix/crc32.h"

#define SECTOR 512u
#define HDR_SIZE_OFF 0x1F4u                      /* RKnanoFW header: offset of the header copy */
#define HDR_MAGIC_OFF 0x1F8u
#define HDR_UNK_OFF 0x19Cu                       /* the "unk" group: u32 count, then {offset, size} pairs */
#define HEAD 32u                                /* the store's head; entries follow, 32 bytes each */
#define ENTRY 32u

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int res_open(struct res_store *s, res_read_fn read, void *ctx, uint32_t slot_lba, void *sect)
{
    const uint8_t *b = (const uint8_t *)sect;
    s->read = read;
    s->ctx = ctx;
    s->count = 0;
    if (read(ctx, slot_lba, 1, sect)) return RES_EIO;
    static const char magic[8] = { 'R', 'K', 'n', 'a', 'n', 'o', 'F', 'W' };
    for (unsigned i = 0; i < 8u; i++)
        if (b[HDR_MAGIC_OFF + i] != (uint8_t)magic[i]) return RES_ENONE;
    uint32_t copy = rd32(b + HDR_SIZE_OFF);
    if (rd32(b + HDR_UNK_OFF) < 2u) return RES_ENONE;
    uint32_t off = rd32(b + HDR_UNK_OFF + 12u), bytes = rd32(b + HDR_UNK_OFF + 16u);
    if (!bytes) return RES_ENONE;
    if ((off % SECTOR) || bytes < HEAD || off > copy || bytes > copy - off) return RES_EFORMAT;
    s->lba = slot_lba + off / SECTOR;
    s->bytes = bytes;
    if (read(ctx, s->lba, 1, sect)) return RES_EIO;
    uint16_t n = rd16(b + 6);
    if (rd32(b) != RES_MAGIC || rd16(b + 4) != RES_VERSION || rd32(b + 8) != bytes || HEAD + ENTRY * (uint32_t)n > bytes)
        return RES_EFORMAT;
    s->count = n;
    return RES_OK;
}

int res_find(const struct res_store *s, const char *name, struct res_blob *out, void *sect)
{
    const uint8_t *b = (const uint8_t *)sect;
    uint32_t have = UINT32_MAX;                  /* the table sector in sect */
    for (uint32_t k = 0; k < s->count; k++) {
        uint32_t at = HEAD + ENTRY * k, sec = at / SECTOR;
        if (sec != have) {
            if (s->read(s->ctx, s->lba + sec, 1, sect)) return RES_EIO;
            have = sec;
        }
        const uint8_t *e = b + at % SECTOR;     /* an entry never straddles a sector: 32 + 32 k, and 32 divides 512 */
        unsigned i = 0;
        while (i < RES_NAMEC && name[i] && e[i] == (uint8_t)name[i]) i++;
        if (i == RES_NAMEC || name[i] || e[i]) continue;
        uint32_t off = rd32(e + 16), size = rd32(e + 20);
        if ((off % SECTOR) || off > s->bytes || size > s->bytes - off) return RES_EFORMAT;
        for (i = 0; i < RES_NAMEC; i++) out->name[i] = (char)e[i];
        out->offset = off;
        out->size = size;
        out->crc = rd32(e + 24);
        out->lba = s->lba + off / SECTOR;
        return RES_OK;
    }
    return RES_ENOENT;
}

int32_t res_load(const struct res_store *s, const struct res_blob *b, void *dst, uint32_t max)
{
    uint32_t n = (b->size + SECTOR - 1u) / SECTOR;
    if (b->size > 0x7FFFFFFFu || n * SECTOR > max) return RES_ESIZE;
    if (n && s->read(s->ctx, b->lba, n, dst)) return RES_EIO;
    return (int32_t)b->size;
}

/* the blob's CRC-32 (IEEE 802.3) through the base's one routine (munix/crc32.h: a byte table in code memory read a
   word at a time, ~11 cycles a byte in ap30emu against ~93 for the SHA-256, design review K5) */
int res_verify(const struct res_blob *b, const void *buf)
{
    return munix_crc32(0, buf, b->size) == b->crc ? 0 : RES_ECRC;
}
