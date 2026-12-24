/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* T22 part 3: card read latency by pattern (docs/t22.md). Read-only. */
#ifndef T22_CARD_H
#define T22_CARD_H
#include <stdint.h>

#define CARD_N 256u                              /* commands per pattern */
#define CARD_PATTERNS 5
/* A 256 x CMD17 consecutive; B the same with a CMD17 1 MiB away between each two (only the consecutive ones kept);
   C 256 x CMD17 1 MiB apart; D 256 x CMD17 of the same sector; E 256 x CMD18 of one sector, consecutive */
struct card_pat {
    uint16_t us[CARD_N];                         /* every command's own time, microseconds (capped at 65535) */
    uint16_t min, p10, p50, p90, max, mean;
    uint16_t off_mean[16];                       /* A and B: the mean by LBA mod 16 */
    uint16_t far_mean, far_max;                  /* B: the reads 1 MiB away */
    int err;                                     /* 0, or the first failing read's error */
};
struct card_res {
    int state;                                   /* 0 not run, 1 running, 2 done, < 0: no card / no answer */
    uint8_t mid;
    uint16_t oid;
    char pnm[6];
    uint32_t sectors, clk_hz, base;
    uint8_t width, hs;
    struct card_pat pat[CARD_PATTERNS];
};
extern struct card_res card_res;
/* runs every pattern (the caller's task; the card read through DMAC1 channel dma_ch, DMAC1 initialised) */
void card_run(unsigned dma_ch);

#endif
