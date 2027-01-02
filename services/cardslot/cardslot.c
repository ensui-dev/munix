/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A memory card's slot as a block server's device. See munix/cardslot.h. */
#include "munix/cardslot.h"
#include "munix/port.h"
#include "munix/rk_mshc.h"

#if CARDSLOT_FILES && !MSHC_WRITES
#error "cardslot.files needs soc-rknanod-mshc.writes"
#endif

#define IDENTIFY 0xFFFFFFFFu                     /* a read of 0 sectors here: identify the card, in the server's task */
#define HIDDEN_MS 100u                           /* a silent card is out for this long, to each watcher */
_Static_assert(MSHC_ENODATA == BLK_ENODATA, "a card's unreadable place, as blk_read's callers know it");

static int identify(struct cardslot *s)          /* the block server's task only */
{
    s->ok = s->answers = 0;
#if CARDSLOT_FILES
    s->vol.sectors = 0;                          /* perhaps another card: not written until cardslot_writable */
#endif
    s->restart = 0;
    if (!s->conf->in_slot()) return -1;
    struct sd_card *c = &s->card;
    int e = sd_identify(c, s->conf->host);
    if (!e && c->is_sd && sd_set_width4(c) == 0) {
        sd_set_clock(c, 25000000u);
        if (sd_set_high_speed(c) == 0) sd_set_clock(c, 50000000u);
    }
    c->dma = 1;
    if (e) return e == MSHC_EBUSY ? e : -1;
    s->pio = *c;
    s->pio.dma = 0;
    if (sd_read(c, 0, 1, s->conf->sect)) return -1;
    s->answers = 1;
    if (!part_map_sd0(&s->map, (const uint8_t *)s->conf->sect, c->sectors)) return -1;
    s->ok = 1;
    dead_back(&s->dead);
    s->silent = 0;                               /* identified again: the silent card is over for everyone */
    return 0;
}

int cardslot_identify(struct blk_srv *b)
{
    uint32_t none;
    int e;
    while ((e = blk_read(b, IDENTIFY, 0, &none)) == MSHC_EBUSY) k_wd_checkin();   /* 3 s at most (mshc_ready) */
    return e;
}

static void silent(struct cardslot *s)           /* no answer, still in the slot (design review S5) */
{
    s->ok = 0;
    uint32_t c = port_crit_enter();
    s->silent_from[0] = s->silent_from[1] = 0;
    s->silent = 1u << CARDSLOT_READER | 1u << CARDSLOT_SYSTEM;
    s->restart = 1;
    s->stayed = 1;
    port_crit_exit(c);
    s->conf->log("MICROSD SILENT: INIT AGAIN");
}

int cardslot_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    struct cardslot *s = ctx;
    if (lba == IDENTIFY && !n) return identify(s);
    if (!s->ok || !s->conf->in_slot()) return -1;
    if (dead_check(&s->dead, lba, n)) return BLK_ENODATA;
    k_time_t t0 = k_now();
    struct sd_card *c = s->conf->dma_ok(dst) ? &s->card : &s->pio;
    c->more = s->conf->more ? *s->conf->more : 0u;
    int e = sd_read(c, lba, n, dst);
    if (!e) blk_took(&s->watch, 0, t0);
    if (e == MSHC_ETIMEOUT && s->conf->in_slot()) {
        dead_silent(&s->dead, lba, n);
        silent(s);
    }
    return e;
}

#if CARDSLOT_FILES
/* the driver asks before every write, whoever it comes from */
static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    const struct cardslot *s = ctx;
    const struct part_sd0 *m = &s->map;
    return s->ok && m->valid && n && lba > m->start && lba - m->start < m->sectors && n <= m->sectors - (lba - m->start);
}
static int dev_write(void *ctx, uint32_t lba, uint32_t n, const void *src)
{
    struct cardslot *s = ctx;
    if (!s->ok || !s->conf->in_slot()) return -1;
    k_time_t t0 = k_now();
    int e = sd_write(s->conf->dma_ok(src) ? &s->card : &s->pio, lba, n, src);
    if (!e) blk_took(&s->watch, 1, t0);
    if (e == MSHC_ETIMEOUT && s->conf->in_slot()) silent(s);
    return e;
}
int cardslot_write(void *ctx, uint32_t lba, uint32_t n, const void *src)
{
    return volwr_write(&((struct cardslot *)ctx)->vol, lba, n, src);
}
int cardslot_writable(struct cardslot *s)
{
    if (!s->ok || !s->map.valid) return 0;
    mshc_set_write_guard(s->conf->host, guard, s);
    s->vol.raw = dev_write;
    s->vol.ctx = s;
    s->vol.start = s->map.start;
    s->vol.sectors = s->map.sectors;
    return 1;
}
#endif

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

void cardslot_gone(struct cardslot *s)
{
    uint32_t c = port_crit_enter();              /* both at once: a read that fails from here on finds the card out */
    if (!s->restart) {                           /* (silent() has told the reader already) */
        s->silent_from[CARDSLOT_READER] = 0;
        s->silent |= 1u << CARDSLOT_READER;
    }
    s->ok = 0;
    port_crit_exit(c);
}

void cardslot_released(struct cardslot *s)
{
    if (!s->conf->in_slot()) dead_forget(&s->dead);
    if (s->restart == 1u) s->restart = 2;
}
