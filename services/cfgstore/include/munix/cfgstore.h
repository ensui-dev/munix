/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Settings store (alpha gate A-6; decisions D-017 stage 1, D-018). MUNIX specs storage.md § Settings store.
 *
 * A ring of slots on raw sectors (the internal flash's part 1 on the AP30). Every commit writes the whole settings
 * image into the next slot with a higher sequence number and a CRC-32; nothing is ever overwritten in place except
 * the oldest slot. Opening picks the valid slot with the highest sequence, so a power cut during a commit costs at
 * most that commit: the slot being written is the oldest, and the newest good one stays.
 *
 * The image is a list of entries {u16 key, u16 length, bytes}. Keys this firmware doesn't know are kept and written
 * back unchanged, so a newer firmware's settings survive a round trip through an older one. A slot of a later
 * format version makes the store read-only (defaults in RAM, no writes) instead of overwriting it. A slot that can't
 * be read (a card reporting a torn sector as uncorrectable) is skipped like a torn one; only when no slot reads at
 * all does the store stay read-only.
 *
 * Portable C, no kernel calls: the caller supplies sector I/O and decides when to commit (never during a track
 * transition; storage.md). Host-tested with torn writes at every byte (tools/tests/test_cfgstore_host.py).
 */
#ifndef MUNIX_CFGSTORE_H
#define MUNIX_CFGSTORE_H

#include <stdint.h>

#define CFG_MAGIC        0x5453584Du             /* "MXST" as stored, little-endian */
#define CFG_VERSION      1u
#define CFG_HDR          16u                     /* magic, u16 version, u16 length, u32 seq, u32 crc */
#define CFG_SLOT_MAX     4u                      /* sectors per slot, at most */
/* sequence step after an unreadable slot: past anything it could hold (commits try at most 3 slots each) */
#define CFG_SEQ_JUMP(nslots) (4u * (nslots))
#define CFG_IMAGE_MAX    (CFG_SLOT_MAX * 512u - CFG_HDR)

#define CFG_OK        0
#define CFG_FRESH     1                          /* open: no valid slot (first boot or erased): empty image */
#define CFG_ENOSPC   (-1)                        /* set: the image would not fit a slot */
#define CFG_ENOENT   (-2)                        /* get / del: no such key */
#define CFG_EIO      (-3)                        /* sector read or write failed; open: no slot readable at all */
#define CFG_EVERIFY  (-4)                        /* commit: read-back differed on every try */
#define CFG_ERDONLY  (-5)                        /* a slot of a newer format version was found */
#define CFG_EPARAM   (-6)

struct cfg_io {
    void *ctx;
    /* absolute sectors; 0 = ok. buf is 4-byte aligned, n <= CFG_SLOT_MAX */
    int (*read)(void *ctx, uint32_t lba, uint32_t n, void *buf);
    int (*write)(void *ctx, uint32_t lba, uint32_t n, const void *buf);
};

struct cfg_store {
    struct cfg_io io;
    uint32_t base, nslots, slot_sectors;
    uint32_t seq;                                /* of the image in RAM (0 = never written) */
    uint32_t next;                               /* slot the next commit writes */
    uint32_t good;                               /* slot holding the image last read or written (nslots = none) */
    uint16_t len;                                /* bytes used in image[] */
    uint8_t dirty, rdonly;
    uint32_t commits, verify_retries, skipped_bad;   /* counters for the report */
    uint32_t unreadable;                         /* slots that failed to read at open (skipped) */
    uint32_t slot[CFG_SLOT_MAX * 128u];          /* one slot: header + image (sector buffer) */
    uint8_t image[CFG_IMAGE_MAX];
};

/* nslots >= 2, slot_sectors 1..CFG_SLOT_MAX; reads every slot's first sector, then the best candidates in full */
int cfg_open(struct cfg_store *s, const struct cfg_io *io, uint32_t base, uint32_t nslots, uint32_t slot_sectors);
/* copies up to max bytes of the key's value; returns the value's full length, or CFG_ENOENT */
int cfg_get(const struct cfg_store *s, uint16_t key, void *out, uint16_t max);
/* the value of a fixed-size key, or def when it is missing or has another length */
uint32_t cfg_get_u32(const struct cfg_store *s, uint16_t key, uint32_t def);
/* adds or replaces; marks the store dirty only when the bytes change */
int cfg_set(struct cfg_store *s, uint16_t key, const void *val, uint16_t len);
int cfg_set_u32(struct cfg_store *s, uint16_t key, uint32_t v);
int cfg_del(struct cfg_store *s, uint16_t key);
/* writes the image if dirty: next slot, read back and compared; a bad slot is skipped (up to 3 tries) */
int cfg_commit(struct cfg_store *s);

uint32_t cfg_crc32(const void *p, uint32_t n, uint32_t crc);

#endif
