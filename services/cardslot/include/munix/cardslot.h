/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The slot of a memory card, as the device of a block server (munix/blk.h). Every access to the card runs in that
 * server's task, its identification too, so that a card can be swapped while others read. While it is out, or not
 * identified, reads fail at once instead of waiting for the driver's time limit.
 *
 *   blk_srv_start(&blk, stack, words, prio, cardslot_read, &slot);
 *   cardslot_identify(&slot, &blk)     then slot.map says where the volume is: mount it
 *
 * A card that stops answering while it is in the slot (a contact opened briefly, so the card restarted) counts as
 * out, to each of its two watchers: each sees the slot empty for 100 ms from its own first look after that, whenever
 * the look comes (M-012). To them it is a short removal, and an identification brings the card back; a dead card
 * fails that and isn't read again. A place where it went silent twice isn't read any more (munix/deadspot.h).
 *
 * A removal so short that only the system saw it (a contact open for a few ms) is shown to the reader in the same way,
 * from the system's cardslot_gone() on: its view of the volume is gone, so it has to hold and attach the card (M-104).
 *
 * The watchers: CARDSLOT_SYSTEM takes the old view of the card away from everyone; CARDSLOT_READER (a player) holds
 * and goes on when the card is back. A firmware with one of them uses only that one's calls.
 *
 *   the system, now and then:          the reader, now and then:
 *     in = cardslot_in(SYSTEM)           cardslot_reader()  0: hold; 1: in, let it settle; 2: attach it now
 *     it went: cardslot_gone(), then
 *     everyone lets go of the volume,
 *     then cardslot_released()
 *
 * Writing, only with the option files (else there is no write code): cardslot_writable() after each mount. A write runs in
 * the server's task as a step of munix/fsw.h, which looks first whether the volume is still the one it was opened on
 * (FSW_ESTALE); here it must also lie inside the card's volume, past its boot sector, and the driver's guard asks once
 * more. With the card out, let go of or identified again nothing is written until the next cardslot_writable().
 */
#ifndef MUNIX_CARDSLOT_H
#define MUNIX_CARDSLOT_H

#include <stdint.h>
#include "munix/blk.h"
#include "munix/deadspot.h"
#include "munix/fsw.h"
#include "munix/part.h"
#include "munix/sdcard.h"
#include "munix/volwr.h"

#if defined(CFG_CARDSLOT_FILES) && CFG_CARDSLOT_FILES
#define CARDSLOT_FILES 1
#else
#define CARDSLOT_FILES 0
#endif

enum { CARDSLOT_READER = 0, CARDSLOT_SYSTEM = 1 };

struct cardslot_conf {
    unsigned host;                               /* the controller (MSHC_*) */
    int (*in_slot)(void);                        /* the slot's contact: 1 = a card is in */
    int (*dma_ok)(const void *dst);              /* 1 = the DMA controller reaches this buffer */
    uint32_t (*ms)(void);
    void (*log)(const char *text);
    uint32_t *sect;                              /* 512 bytes the DMA controller reaches, during an identification */
    const uint32_t *more;                        /* the block server's (munix/blk.h), or NULL */
};

struct cardslot {                                /* zeroed, conf set before the block server starts */
    const struct cardslot_conf *conf;
    volatile uint8_t ok;                         /* identified, with a partition map: card and map are valid */
    volatile uint8_t answers;                    /* the last identification could read its first sector, whatever it held */
    struct sd_card card, pio;                    /* the same card: data by DMA, and by the CPU for other buffers */
    struct part_sd0 map;
    struct deadspot dead;
    struct blk_watch watch;                      /* told how long each read and write took */
    uint32_t silent_from[2];                     /* each watcher's first look since, 0 = not yet */
    volatile uint8_t silent;                     /* bit per watcher that has still to see the silent card as out */
    volatile uint8_t restart;                    /* 1 = it went silent, 2 = and the system has let go of it */
    volatile uint8_t stayed;                     /* went silent and wasn't seen leaving the slot since (M-064) */
#if CARDSLOT_FILES
    struct volwr vol;                            /* .shut before switching off; .busy: the last write is under way */
#endif
};

/* the block server's read function, ctx = the slot */
int cardslot_read(void *ctx, uint32_t lba, uint32_t n, void *dst);
/* any task but the server's: identify the card and read its partition map; 0 = ok */
int cardslot_identify(struct blk_srv *b);
int cardslot_in(struct cardslot *s, unsigned who);
/* 0 out; 1 in; 2 in again without having left the slot: no contacts have to settle; 3 the same, but not to be
   attached at once: the system still has its old view, or an identification has failed since */
int cardslot_reader(struct cardslot *s);
/* the system saw it go: no read reaches it from now on, and the reader sees it as out too, if only for 100 ms */
void cardslot_gone(struct cardslot *s);
void cardslot_released(struct cardslot *s);
#if CARDSLOT_FILES
/* how fsw.h writes to the card's volume, ctx = the slot. 0 = ok, else nothing or not everything was written. A card pulled
   during a write: an error after about 0.6 s, 3 s if every limit of the driver runs out */
int cardslot_write(void *ctx, uint32_t lba, uint32_t n, const void *src);
/* the system, each time it has mounted the card's volume: cardslot_write may write there. 0: no card, or no volume */
int cardslot_writable(struct cardslot *s);
#endif

#endif
