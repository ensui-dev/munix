/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The resource store (specs architecture.md § 8.1): blobs mkimage puts into the firmware slot after the code
 * (tools/mkimage.py --res), which the loader does not copy. The kernel reads them from the slot it booted from
 * (PMU_SYS_REG3: FW1 or FW2), through any sector reader. The slot's header names the store (its "unk" group entry
 * 1: offset and size); the store starts with a table of contents; every blob starts on a sector, so a blob is read
 * straight into its destination in whole sectors. Nothing here checks a blob's bytes: its consumer does (an app
 * container's SHA-256, a module's CRC-32), so a load is one pass over the data.
 * Portable C (host-tested: tools/tests/test_res_host.py).
 */
#ifndef MUNIX_RES_H
#define MUNIX_RES_H

#include <stdint.h>

#define RES_MAGIC   0x5345524Du                  /* "MRES" */
#define RES_VERSION 1u
#define RES_NAMEC   16u

enum {
    RES_OK = 0,
    RES_EIO = -1,                                /* the reader failed */
    RES_ENONE = -2,                              /* the slot holds no image, or the image no store */
    RES_EFORMAT = -3,                            /* the store's head or an entry is inconsistent */
    RES_ENOENT = -4,                             /* no blob of that name */
    RES_ESIZE = -5,                              /* the destination is smaller than the blob's whole sectors */
    RES_ECRC = -6,                               /* res_verify: the bytes are not the blob's */
};

typedef int (*res_read_fn)(void *ctx, uint32_t lba, uint32_t n, void *dst);

struct res_store {
    res_read_fn read;
    void *ctx;
    uint32_t lba;                                /* the store's first sector */
    uint32_t bytes;                              /* its size */
    uint16_t count;
};

struct res_blob {
    char name[RES_NAMEC];
    uint32_t offset, size, crc;                  /* from the store's start; crc: CRC-32 (IEEE) of its bytes */
    uint32_t lba;                                /* its first sector */
};

/* the store of the image in the slot at slot_lba (its header sector); sect = a 512-byte buffer (DMA-capable if the
   reader needs it), used only during the call */
int res_open(struct res_store *s, res_read_fn read, void *ctx, uint32_t slot_lba, void *sect);
/* 0 if buf (b->size bytes, as res_load read them) has the blob's CRC-32 (a byte table, ~11 cycles a byte),
   RES_ECRC if not */
int res_verify(const struct res_blob *b, const void *buf);
/* the blob called name (NUL-terminated, < RES_NAMEC bytes) */
int res_find(const struct res_store *s, const char *name, struct res_blob *b, void *sect);
/* the blob into dst (max bytes, at least its size rounded up to whole sectors); returns its size, or < 0 */
int32_t res_load(const struct res_store *s, const struct res_blob *b, void *dst, uint32_t max);

#endif
