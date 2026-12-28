/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The only way to write to a volume (munix/fsw.h): inside its bounds, whatever the caller believes, and not at all until
 * they are set. The boot sector is never written. A driver's own guard asks the same once more. No kernel calls;
 * host-tested: tools/tests/test_volwr_host.py.
 */
#ifndef MUNIX_VOLWR_H
#define MUNIX_VOLWR_H

#include <stdint.h>

struct volwr {                                   /* zeroed: nothing may be written */
    int (*raw)(void *ctx, uint32_t lba, uint32_t n, const void *src);       /* the device, 0 = ok */
    void *ctx;
    uint32_t start, sectors;                     /* the volume: its boot sector, its length */
    volatile uint8_t shut;                       /* set from any task: no write begins any more */
    volatile uint8_t busy;                       /* a write is under way: with shut set, the last one */
};

/* in the device's task only, one write at a time. 0 = ok, else nothing or not everything was written */
int volwr_write(struct volwr *w, uint32_t lba, uint32_t n, const void *src);

#endif
