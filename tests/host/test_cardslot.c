/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/cardslot with a card, a slot and a clock made here: what each watcher sees when it goes, comes or falls silent. */
#include <stdio.h>
#include <string.h>
#include "munix/cardslot.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static int in_slot = 1, pull, answers = 1, id_e, read_e, map_ok = 1, reads, pio_reads, said, is_sd = 1, hs_ok = 1;
static uint32_t now = 1000, clock_hz;
static uint32_t sect[128], buf[512], cpu_buf[128];
int sd_identify(struct sd_card *c, unsigned host)
{
    memset(c, 0, sizeof *c); c->host = host; c->is_sd = (uint8_t)is_sd; c->sectors = 5000; CHECK(host == 7);
    return answers ? id_e : MSHC_ETIMEOUT;
}
int sd_set_width4(struct sd_card *c) { c->width = 4; return 0; }
int sd_set_high_speed(struct sd_card *c) { (void)c; return hs_ok ? 0 : -1; }
uint32_t sd_set_clock(struct sd_card *c, uint32_t hz) { (void)c; return clock_hz = hz; }
int sd_read(struct sd_card *c, uint32_t lba, uint32_t n, void *b)
{
    (void)lba; (void)n; (void)b;
    reads++;
    if (pull) in_slot = pull = 0;                /* pulled while it reads */
    if (!c->dma) pio_reads++;
    return answers ? read_e : MSHC_ETIMEOUT;
}
int part_map_sd0(struct part_sd0 *m, const uint8_t s[512], uint32_t n) { CHECK(s == (const uint8_t *)sect && n == 5000); m->start = 63; m->sectors = 4000; return map_ok; }
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t c) { (void)c; }
static int here(void) { return in_slot; }
static int dma_ok(const void *p) { return p != cpu_buf; }
static uint32_t ms(void) { return now; }
static void log_it(const char *t) { (void)t; said++; }
static const struct cardslot_conf conf = { 7, here, dma_ok, ms, log_it, sect };
static struct cardslot s = { .conf = &conf };
int blk_read(struct blk_srv *b, uint32_t lba, uint32_t n, void *d) { CHECK(b && d && !n); return cardslot_read(&s, lba, n, d); }
static struct blk_srv blk;
static int rd(uint32_t lba) { return cardslot_read(&s, lba, 1, buf); }
#define SYS cardslot_in(&s, CARDSLOT_SYSTEM)

int main(void)
{
    /* not identified: no read reaches the card */
    CHECK(rd(100) == -1 && !reads && cardslot_reader(&s) == 1 && SYS == 1);
    CHECK(cardslot_identify(&blk) == 0 && s.ok && s.map.start == 63 && clock_hz == 50000000u);
    CHECK(rd(100) == 0 && !pio_reads && cardslot_read(&s, 100, 1, cpu_buf) == 0 && pio_reads == 1);
    /* what can fail */
    hs_ok = 0; CHECK(cardslot_identify(&blk) == 0 && clock_hz == 25000000u); hs_ok = 1;
    is_sd = 0; clock_hz = 0; CHECK(cardslot_identify(&blk) == 0 && !clock_hz); is_sd = 1;
    map_ok = 0; CHECK(cardslot_identify(&blk) == -1 && !s.ok && rd(1) == -1); map_ok = 1;
    id_e = -3; CHECK(cardslot_identify(&blk) == -1 && !s.ok); id_e = 0;
    in_slot = 0; CHECK(cardslot_identify(&blk) == -1 && !s.ok); in_slot = 1;
    CHECK(cardslot_identify(&blk) == 0);
    /* an error that isn't silence changes nothing */
    read_e = MSHC_EDATA; CHECK(rd(5) == MSHC_EDATA && s.ok && !said); read_e = 0;
    /* pulled: reads fail before anyone noticed; the reader counts it as an insertion when it is back */
    in_slot = 0; reads = 0; CHECK(rd(5) == -1 && !reads && SYS == 0 && cardslot_reader(&s) == 0);
    cardslot_gone(&s); cardslot_released(&s); in_slot = 1;
    CHECK(rd(5) == -1 && !reads && cardslot_reader(&s) == 1 && cardslot_identify(&blk) == 0 && rd(5) == 0);
    /* pulled during a read: a removal, not silence */
    answers = 0; pull = 1; CHECK(rd(6) == MSHC_ETIMEOUT && !said && !in_slot && !s.silent); in_slot = 1;
    /* silent in the slot: out for 100 ms to each, from its own first look */
    CHECK(rd(6) == MSHC_ETIMEOUT && !s.ok && said == 1);
    answers = 1; now += 5000;
    CHECK(SYS == 0); now += 60; CHECK(cardslot_reader(&s) == 0); now += 39; CHECK(SYS == 0); now += 1; CHECK(SYS == 1);
    CHECK(cardslot_reader(&s) == 0); now += 60;
    CHECK(cardslot_reader(&s) == 3);             /* back, but the system still has its old view */
    cardslot_gone(&s); cardslot_released(&s); CHECK(cardslot_reader(&s) == 2);
    /* an identification that fails: with time to settle from then on; one that works: in, never left */
    answers = 0; CHECK(cardslot_identify(&blk) == -1 && cardslot_reader(&s) == 3); answers = 1;
    CHECK(cardslot_identify(&blk) == 0 && cardslot_reader(&s) == 3 && rd(7) == 0);
    /* identified before a watcher looked: nothing to see any more */
    answers = 0; CHECK(rd(2000) == MSHC_ETIMEOUT); answers = 1; CHECK(cardslot_identify(&blk) == 0 && SYS == 1 && cardslot_reader(&s) == 3);
    /* silent twice at one place: not read again, others are */
    answers = 0; CHECK(rd(2000) == MSHC_ETIMEOUT); answers = 1; CHECK(cardslot_identify(&blk) == 0);
    reads = 0; CHECK(rd(2000) == BLK_ENODATA && !reads && rd(9) == 0);
    /* it left: a new card, every place gets its chance; the system alone, without a reader, does the same */
    in_slot = 0; CHECK(cardslot_reader(&s) == 0); in_slot = 1; CHECK(cardslot_reader(&s) == 1 && cardslot_identify(&blk) == 0 && rd(2000) == 0);
    for (int i = 0; i < 2; i++) { answers = 0; (void)rd(3000); answers = 1; CHECK(cardslot_identify(&blk) == 0); }
    CHECK(rd(3000) == BLK_ENODATA); in_slot = 0; cardslot_released(&s); in_slot = 1; CHECK(cardslot_identify(&blk) == 0 && rd(3000) == 0);
    /* still in the slot when let go: the place stays closed */
    for (int i = 0; i < 2; i++) { answers = 0; (void)rd(4000); answers = 1; CHECK(cardslot_identify(&blk) == 0); }
    cardslot_released(&s); CHECK(rd(4000) == BLK_ENODATA);
    /* the clock at 0 and around its end */
    answers = 0; now = 0; CHECK(rd(20) == MSHC_ETIMEOUT); CHECK(SYS == 0); now = 98; CHECK(SYS == 0); now = 101; CHECK(SYS == 1);
    if (bad) return 1;
    printf("CARDSLOT OK\n");
    return 0;
}
