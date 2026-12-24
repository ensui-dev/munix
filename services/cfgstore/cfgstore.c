/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Settings store: a ring of checksummed slots. See munix/cfgstore.h. */
#include <stdint.h>
/* no <string.h>: a freestanding build has no C library headers; the compiler's builtins inline or call the image's own
   memcpy / memmove / memcmp / memset (soc/rknanod/src/libc.c) */
#include "munix/cfgstore.h"

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, v); wr16(p + 2, v >> 16); }

/* CRC-32 (IEEE 802.3, reflected 0xEDB88320), four bits at a time; crc = 0 to start */
uint32_t cfg_crc32(const void *p, uint32_t n, uint32_t crc)
{
    static const uint32_t t[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    const uint8_t *b = (const uint8_t *)p;
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        crc = (crc >> 4) ^ t[crc & 15u];
        crc = (crc >> 4) ^ t[crc & 15u];
    }
    return ~crc;
}

static uint32_t cap(const struct cfg_store *s) { return s->slot_sectors * 512u - CFG_HDR; }

/* entries well formed: every length inside the image, no key 0 */
static int image_ok(const uint8_t *im, uint32_t len)
{
    uint32_t o = 0;
    while (o < len) {
        if (len - o < 4u || rd16(im + o) == 0)
            return 0;
        uint32_t l = rd16(im + o + 2);
        if (l > len - o - 4u)
            return 0;
        o += 4u + l;
    }
    return 1;
}

/* the slot in s->slot: 1 = valid (version, length, CRC, entries), *seq and *ver set */
static int slot_valid(const struct cfg_store *s, uint32_t *seq, uint32_t *ver)
{
    const uint8_t *b = (const uint8_t *)s->slot;
    if (rd32(b) != CFG_MAGIC)
        return 0;
    uint32_t len = rd16(b + 6);
    if (len > cap(s))
        return 0;
    uint32_t crc = cfg_crc32(b, 12u, 0);
    crc = cfg_crc32(b + CFG_HDR, len, crc);
    if (crc != rd32(b + 12))
        return 0;
    *ver = rd16(b + 4);
    *seq = rd32(b + 8);
    if (*seq == 0)
        return 0;
    if (*ver == CFG_VERSION && !image_ok(b + CFG_HDR, len))
        return 0;
    return 1;
}

int cfg_open(struct cfg_store *s, const struct cfg_io *io, uint32_t base, uint32_t nslots, uint32_t slot_sectors)
{
    if (!io || !io->read || !io->write || nslots < 2u || slot_sectors < 1u || slot_sectors > CFG_SLOT_MAX ||
        base + nslots * slot_sectors < base)
        return CFG_EPARAM;
    __builtin_memset(s, 0, sizeof *s);
    s->io = *io;
    s->base = base;
    s->nslots = nslots;
    s->slot_sectors = slot_sectors;
    uint32_t best = 0, best_slot = 0, best_ver = 0;
    uint32_t unread = 0;
    for (uint32_t i = 0; i < nslots; i++) {
        uint32_t seq, ver;
        uint32_t lba = base + i * slot_sectors;
        if (s->io.read(s->io.ctx, lba, slot_sectors, s->slot) &&
            s->io.read(s->io.ctx, lba, slot_sectors, s->slot)) {   /* one retry */
            unread++;
            continue;
        }
        if (!slot_valid(s, &seq, &ver)) {
            if (rd32((const uint8_t *)s->slot) == CFG_MAGIC)
                s->skipped_bad++;
            continue;
        }
        if (seq <= best)
            continue;
        best = seq;
        best_slot = i;
        best_ver = ver;
        if (ver == CFG_VERSION) {
            const uint8_t *b = (const uint8_t *)s->slot;
            s->len = (uint16_t)rd16(b + 6);
            __builtin_memcpy(s->image, b + CFG_HDR, s->len);
        }
    }
    s->good = nslots;
    s->unreadable = unread;
    /* nothing readable at all: a driver or card failure, not a torn write; write nothing over what we can't see */
    if (unread == nslots) {
        s->len = 0;
        s->rdonly = 1;
        return CFG_EIO;
    }
    /* A slot that can't be read is what a card whose FTL reports a torn sector as uncorrectable leaves after a power
       cut during a commit: it is skipped like a torn slot and rewritten when the ring comes round to it. It might
       still hold a record newer than the best one (the commit in flight, or one that later went bad), so the
       sequence jumps past anything it could hold: a record is never more than nslots tries ahead (CFG_SEQ_JUMP). */
    uint32_t jump = unread ? CFG_SEQ_JUMP(nslots) : 0u;
    if (best == 0) {
        s->len = 0;
        s->next = 0;
        s->seq = jump;
        return CFG_FRESH;
    }
    s->seq = best + jump;
    s->good = best_slot;
    s->next = (best_slot + 1u) % nslots;
    if (best_ver != CFG_VERSION) {               /* newer format (or older, unknown): keep it, write nothing */
        s->len = 0;
        s->rdonly = 1;
        return CFG_ERDONLY;
    }
    return CFG_OK;
}

static int find(const struct cfg_store *s, uint16_t key, uint32_t *off)
{
    uint32_t o = 0;
    while (o + 4u <= s->len) {
        uint32_t l = rd16(s->image + o + 2);
        if (rd16(s->image + o) == key) {
            *off = o;
            return 1;
        }
        o += 4u + l;
    }
    return 0;
}

int cfg_get(const struct cfg_store *s, uint16_t key, void *out, uint16_t max)
{
    uint32_t o;
    if (!key || !find(s, key, &o))
        return CFG_ENOENT;
    uint32_t l = rd16(s->image + o + 2);
    if (out)
        __builtin_memcpy(out, s->image + o + 4u, l < max ? l : max);
    return (int)l;
}

uint32_t cfg_get_u32(const struct cfg_store *s, uint16_t key, uint32_t def)
{
    uint8_t b[4];
    return cfg_get(s, key, b, 4) == 4 ? rd32(b) : def;
}

int cfg_del(struct cfg_store *s, uint16_t key)
{
    uint32_t o;
    if (!key || !find(s, key, &o))
        return CFG_ENOENT;
    uint32_t n = 4u + rd16(s->image + o + 2);
    __builtin_memmove(s->image + o, s->image + o + n, s->len - o - n);
    s->len = (uint16_t)(s->len - n);
    s->dirty = 1;
    return CFG_OK;
}

int cfg_set(struct cfg_store *s, uint16_t key, const void *val, uint16_t len)
{
    if (!key || (len && !val))
        return CFG_EPARAM;
    uint32_t o;
    if (find(s, key, &o)) {
        uint32_t old = rd16(s->image + o + 2);
        if (old == len && (len == 0 || __builtin_memcmp(s->image + o + 4u, val, len) == 0))
            return CFG_OK;                       /* unchanged: no write needed */
        if (s->len - old + len > cap(s))
            return CFG_ENOSPC;
        (void)cfg_del(s, key);                   /* re-added at the end */
    } else if (s->len + 4u + len > cap(s)) {
        return CFG_ENOSPC;
    }
    uint8_t *p = s->image + s->len;
    wr16(p, key);
    wr16(p + 2, len);
    if (len)
        __builtin_memcpy(p + 4, val, len);
    s->len = (uint16_t)(s->len + 4u + len);
    s->dirty = 1;
    return CFG_OK;
}

int cfg_set_u32(struct cfg_store *s, uint16_t key, uint32_t v)
{
    uint8_t b[4];
    wr32(b, v);
    return cfg_set(s, key, b, 4);
}

/* header + image + zero padding for sequence seq into s->slot */
static void build(struct cfg_store *s, uint32_t seq)
{
    uint8_t *b = (uint8_t *)s->slot;
    __builtin_memset(b, 0, s->slot_sectors * 512u);
    wr32(b, CFG_MAGIC);
    wr16(b + 4, CFG_VERSION);
    wr16(b + 6, s->len);
    wr32(b + 8, seq);
    __builtin_memcpy(b + CFG_HDR, s->image, s->len);
    uint32_t crc = cfg_crc32(b, 12u, 0);
    wr32(b + 12, cfg_crc32(b + CFG_HDR, s->len, crc));
}

int cfg_commit(struct cfg_store *s)
{
    if (s->rdonly)
        return CFG_ERDONLY;
    if (!s->dirty)
        return CFG_OK;
    /* the slot of the image last written (or read) is never the target: a failed try can't destroy it */
    uint32_t cur = s->good;
    uint32_t tries = s->nslots - 1u < 3u ? s->nslots - 1u : 3u;
    int err = CFG_EVERIFY;
    for (uint32_t t = 0; t < tries; t++) {
        uint32_t i = s->next;
        if (i == cur)
            i = (i + 1u) % s->nslots;
        uint32_t seq = s->seq + 1u + t;
        uint32_t lba = s->base + i * s->slot_sectors;
        s->next = (i + 1u) % s->nslots;
        build(s, seq);
        if (s->io.write(s->io.ctx, lba, s->slot_sectors, s->slot)) {
            err = CFG_EIO;
            s->verify_retries++;
            continue;
        }
        uint32_t rseq, rver;
        if (s->io.read(s->io.ctx, lba, s->slot_sectors, s->slot) || !slot_valid(s, &rseq, &rver) ||
            rseq != seq || rver != CFG_VERSION || rd16((const uint8_t *)s->slot + 6) != s->len ||
            __builtin_memcmp((const uint8_t *)s->slot + CFG_HDR, s->image, s->len) != 0) {
            err = CFG_EVERIFY;
            s->verify_retries++;
            continue;
        }
        s->seq = seq;
        s->good = i;
        s->dirty = 0;
        s->commits++;
        return CFG_OK;
    }
    /* every try failed: later tries use higher sequences, so a slot that did land late is still ordered */
    s->seq += tries;
    return err;
}
