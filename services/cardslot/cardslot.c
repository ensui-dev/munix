/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A memory card's slot as a block server's device. See munix/cardslot.h. */
#include "munix/cardslot.h"
#include "munix/port.h"

#define IDENTIFY 0xFFFFFFFFu                     /* a read of 0 sectors here: identify the card, in the server's task */
#define HIDDEN_MS 100u                           /* a silent card is out for this long, to each watcher */
_Static_assert(MSHC_ENODATA == BLK_ENODATA, "a card's unreadable place, as blk_read's callers know it");

static int identify(struct cardslot *s)          /* the block server's task only */
{
    s->ok = 0;
    s->restart = 0;
    if (!s->conf->in_slot()) return -1;
    struct sd_card *c = &s->card;
    int e = sd_identify(c, s->conf->host);
    if (!e && c->is_sd && sd_set_width4(c) == 0) {
        sd_set_clock(c, 25000000u);
        if (sd_set_high_speed(c) == 0) sd_set_clock(c, 50000000u);
    }
    c->dma = 1;
    if (e) return -1;
    s->pio = *c;
    s->pio.dma = 0;
    if (sd_read(c, 0, 1, s->conf->sect) || !part_map_sd0(&s->map, (const uint8_t *)s->conf->sect, c->sectors)) return -1;
    s->ok = 1;
    dead_back(&s->dead);
    s->silent = 0;                               /* identified again: the silent card is over for everyone */
    return 0;
}

int cardslot_identify(struct blk_srv *b)
{
    uint32_t none;
    return blk_read(b, IDENTIFY, 0, &none);
}

int cardslot_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    struct cardslot *s = ctx;
    if (lba == IDENTIFY && !n) return identify(s);
    if (!s->ok || !s->conf->in_slot()) return -1;
    if (dead_check(&s->dead, lba, n)) return BLK_ENODATA;
    int e = sd_read(s->conf->dma_ok(dst) ? &s->card : &s->pio, lba, n, dst);
    if (e == MSHC_ETIMEOUT && s->conf->in_slot()) {    /* gone silent, still in the slot (design review S5) */
        s->ok = 0;
        dead_silent(&s->dead, lba, n);
        uint32_t c = port_crit_enter();
        s->silent_from[0] = s->silent_from[1] = 0;
        s->silent = 1u << CARDSLOT_READER | 1u << CARDSLOT_SYSTEM;
        s->restart = 1;
        s->stayed = 1;
        port_crit_exit(c);
        s->conf->log("MICROSD SILENT: INIT AGAIN");
    }
    return e;
}

int cardslot_in(struct cardslot *s, unsigned who)
{
    const uint8_t bit = (uint8_t)(1u << who);
    if (s->silent & bit) {
        uint32_t now = s->conf->ms() | 1u, c = port_crit_enter();
        int out = 0;
        if (s->silent & bit) {                   /* (checked again inside: a read may have set it again) */
            if (!s->silent_from[who]) s->silent_from[who] = now;
            if (now - s->silent_from[who] < HIDDEN_MS) out = 1;
            else s->silent &= (uint8_t)~bit;
        }
        port_crit_exit(c);
        if (out) return 0;
    }
    return s->conf->in_slot();
}

int cardslot_reader(struct cardslot *s)
{
    if (!s->conf->in_slot()) {                         /* it did leave: an insertion, with its settling time */
        s->restart = s->stayed = 0;
        dead_forget(&s->dead);
    }
    if (!cardslot_in(s, CARDSLOT_READER)) return 0;
    return s->restart == 2u ? 2 : s->stayed ? 3 : 1;
}

void cardslot_released(struct cardslot *s)
{
    if (!s->conf->in_slot()) dead_forget(&s->dead);
    if (s->restart == 1u) s->restart = 2;
}
