/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* mshc.c and sdcard.c together, against a model of the controller and a card: reads, and above all a transfer that stays open
   between two of them (rk_mshc.h `more`). Three rules: every block that is reported as read is the right one; a card that sends
   data gets no command but CMD12; a damaged block is never taken for a good one, also when it came while nobody was reading. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "model.h"
#include "munix/sdcard.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define MS K_TICKS_PER_MS
#define BLOCKS 4096u
#define FIFO 256u                                /* words */

static uint32_t reg[0x300 / 4], fifo[FIFO], head, count;
static k_time_t now, next_word, full_since;
static int sending, cmd18s, stops, rude, writes;
static uint32_t at, word, left;                  /* the card's next block and word; the words the controller still takes */
static uint32_t hurt[BLOCKS];                    /* how often this block still comes damaged */
static uint32_t *dma_to, dma_left;
static k_time_t sum_at;                          /* when the damaged block's checksum has come: after its last word */

static uint32_t pattern(uint32_t lba, uint32_t w) { return (lba * 128u + w) * 2654435761u ^ lba; }
static void step(void)
{
    if (sum_at && now >= sum_at) { sum_at = 0; reg[0x44 / 4] |= 1u << 7; }                  /* DCRC */
    while (sending && left && now >= next_word) {
        if (count == FIFO) {                     /* full: the card's clock stands still */
            if (!full_since) full_since = now;
            if (now - full_since > 300u * MS) reg[0x44 / 4] |= 1u << 10;                   /* HTO */
            next_word = now;
            break;
        }
        full_since = 0;
        fifo[(head + count++) % FIFO] = pattern(at, word) ^ (hurt[at % BLOCKS] && word == 127u ? 16u : 0u);
        left--;
        next_word += 4u;
        if (++word == 128u) {
            word = 0;
            next_word += 12u;
            if (hurt[at % BLOCKS]) { hurt[at % BLOCKS]--; if (left) sum_at = next_word; else reg[0x44 / 4] |= 1u << 7; }
            at++;
            if (!left) reg[0x44 / 4] |= 1u << 3; /* DTO */
        }
    }
}
static uint32_t take(void)
{
    if (!count) { CHECK(!"the FIFO is empty"); return 0; }
    uint32_t v = fifo[head];
    head = (head + 1u) % FIFO;
    count--;
    return v;
}
k_time_t port_now(void) { now += 6u; step(); return now; }
void k_sleep(uint32_t t) { now += t; step(); }
int k_park(uint32_t t) { if (t) { now += 30u; step(); } return 0; }
void k_unpark(struct k_task *t) { (void)t; }
void k_wd_checkin(void) { }
struct k_task *k_self(void) { return (struct k_task *)&now; }

uint32_t model_read(unsigned id, uint32_t off)
{
    (void)id;
    now++;
    step();
    if (off == 0x48u) return count << 17;
    return off == 0x200u ? take() : reg[off / 4];
}
static void answer(int ok) { reg[0x30 / 4] = (sending ? 5u : 4u) << 9; reg[0x44 / 4] |= ok ? 1u << 2 : 1u << 8; }
void model_write(unsigned id, uint32_t off, uint32_t v)
{
    (void)id;
    step();
    if (off == 0x44u) { reg[off / 4] &= ~v; return; }
    if (off == 0x00u) { if (v & 2u) count = head = 0; reg[0] = v & ~7u; return; }
    if (off == 0x200u) return;
    reg[off / 4] = v;
    if (off != 0x2Cu || !(v & 0x80000000u)) return;
    reg[off / 4] = v & 0x7FFFFFFFu;
    if (v & 1u << 21) return;
    unsigned idx = v & 63u;
    if (sending && idx != 12u) { rude++; answer(0); return; }
    if (idx == 12u) { stops++; answer(sending); sending = 0; left = 0; sum_at = 0; return; }
    if (idx == 17u || idx == 18u) {
        cmd18s += idx == 18u;
        answer(1);
        at = reg[0x28 / 4];
        word = 0;
        left = reg[0x20 / 4] / 4u;
        sending = idx == 18u;
        next_word = now + 2400u;
        if (idx == 17u) { sending = 1; while (left) { now = next_word; step(); } sending = 0; }
        return;
    }
    if (idx == 24u || idx == 25u) { writes++; answer(1); reg[0x44 / 4] |= 1u << 3; return; }
    answer(idx == 0u || idx == 13u || idx == 8u);
}
static void dma_run(void) { step(); while (dma_left && count) { *dma_to++ = take(); dma_left--; } }
int rk_dma_p2m_start(unsigned ch, const struct rk_dma_p2m *p, void *d, uint32_t n, struct rk_dma_lli *l, uint32_t nl)
{ (void)ch; (void)p; (void)l; (void)nl; CHECK(!dma_left); dma_to = d; dma_left = n; return 0; }
int rk_dma_busy(unsigned ch) { (void)ch; dma_run(); return dma_left != 0; }
int rk_dma_wait_poll(unsigned ch, uint32_t t) { (void)ch; (void)t; dma_run(); return dma_left != 0; }
void rk_dma_on_done(unsigned ch, rk_dma_done_fn fn) { (void)ch; (void)fn; }
void rk_dma_abort(unsigned ch) { (void)ch; dma_left = 0; }
static int allow(void *c, uint32_t l, uint32_t n) { (void)c; (void)l; (void)n; return 1; }

static struct sd_card c;
static uint32_t buf[64u * 128u];
static void fresh(int dma)
{
    memset(reg, 0, sizeof reg);
    memset(hurt, 0, sizeof hurt);
    mshc_close(MSHC_SDMMC);
    sending = cmd18s = stops = rude = writes = 0;
    count = head = left = dma_left = 0;
    sum_at = 0;
    c = (struct sd_card){ .present = 1, .is_sd = 1, .ccs = 1, .dma = (uint8_t)dma, .sectors = BLOCKS, .rca = 1, .host = MSHC_SDMMC };
}
static int rd(uint32_t lba, uint32_t n, uint32_t more)
{
    memset(buf, 0xEE, sizeof buf);
    c.more = more;
    int e = sd_read(&c, lba, n, buf);
    for (uint32_t i = 0; !e && i < n * 128u; i++)
        if (buf[i] != pattern(lba + i / 128u, i % 128u)) { CHECK(!"the right data"); return -99; }
    return e;
}

int main(void)
{
    mshc_use_dma(0);
    mshc_sleep_while_waiting(1);
    mshc_set_write_guard(MSHC_SDMMC, allow, 0);
    for (int dma = 0; dma < 2; dma++) {
        fresh(dma);                              /* a run of eight: one command, one stop */
        for (uint32_t i = 0; i < 8u; i++) CHECK(rd(100u + 16u * i, 16, 112u - 16u * i) == MSHC_OK);
        CHECK(cmd18s == 1 && stops == 1 && !rude && !sending);
        fresh(dma);                              /* without an announcement: a command for each */
        for (uint32_t i = 0; i < 8u; i++) CHECK(rd(100u + 16u * i, 16, 0) == MSHC_OK);
        CHECK(cmd18s == 8 && stops == 8 && !rude);

        fresh(dma);                              /* somebody else reads in between */
        CHECK(rd(100, 16, 48) == MSHC_OK && sending);
        CHECK(rd(2000, 8, 0) == MSHC_OK && !sending);
        CHECK(rd(116, 16, 32) == MSHC_OK && rd(132, 32, 0) == MSHC_OK);
        CHECK(cmd18s == 3 && stops == 3 && !rude);
        CHECK(rd(100, 16, 48) == MSHC_OK && rd(7, 1, 0) == MSHC_OK && !rude);      /* (a single block) */
        CHECK(rd(100, 16, 48) == MSHC_OK && rd(116, 64, 0) == MSHC_OK && !rude);   /* more than was announced */
        CHECK(rd(100, 16, 48) == MSHC_OK && rd(132, 16, 0) == MSHC_OK && !rude);   /* further on */

        fresh(dma);                              /* a long rest: the FIFO full, the controller says so, and nothing is lost */
        CHECK(rd(100, 16, 48) == MSHC_OK);
        now += 900u * MS;
        CHECK(rd(116, 48, 0) == MSHC_OK && cmd18s == 1 && !rude);

        for (uint32_t h = 100; h < 164u; h++) {  /* one damaged block, wherever it lies: read again, never passed on */
            fresh(dma);
            hurt[h] = 1;
            for (uint32_t i = 0; i < 4u; i++) {
                CHECK(rd(100u + 16u * i, 16, 48u - 16u * i) == MSHC_OK);
                now += 5u * MS;                  /* (blocks arrive while nobody reads) */
            }
            CHECK(c.retried == 1 && !rude && !sending);
        }
        fresh(dma);                              /* damaged each time: an error, and the next read is a new one */
        hurt[120] = 99;
        CHECK(rd(100, 16, 48) == MSHC_OK && rd(116, 16, 32) == MSHC_EDATA && !sending && !rude);
        hurt[120] = 0;
        CHECK(rd(116, 16, 32) == MSHC_OK && !rude);

        fresh(dma);                              /* a write, a new clock, an identification, a close */
        CHECK(rd(100, 16, 48) == MSHC_OK && sd_write(&c, 10, 1, buf) == MSHC_OK && writes == 1 && !rude && !sending);
        CHECK(rd(100, 16, 48) == MSHC_OK && mshc_set_clock(MSHC_SDMMC, 24000000u) && !rude && !sending);
        CHECK(rd(100, 16, 48) == MSHC_OK && sending);
        (void)sd_identify(&c, MSHC_SDMMC);
        CHECK(!rude && !sending);
        fresh(dma);
        CHECK(rd(100, 16, 48) == MSHC_OK);
        mshc_close(MSHC_SDMMC);
        CHECK(!sending && !rude && stops == 1);

        fresh(dma);                              /* never past the card's end, never with byte addresses, never for one block */
        CHECK(rd(BLOCKS - 32u, 16, 17) == MSHC_OK && !sending);
        CHECK(rd(BLOCKS - 32u, 16, 16) == MSHC_OK && sending && rd(BLOCKS - 16u, 16, 0) == MSHC_OK && !sending && !rude);
        CHECK(rd(5, 1, 7) == MSHC_OK && !sending);

        fresh(dma);                              /* anything after anything */
        srand(7);
        uint32_t lba = 0, more = 0;
        for (int i = 0; i < 20000; i++) {
            uint32_t n = 1u + (uint32_t)rand() % 64u;
            if (!more || n > more || rand() % 8 == 0) { lba = (uint32_t)rand() % (BLOCKS - 400u); more = (uint32_t)rand() % 300u + n; }
            if (rand() % 16 == 0) hurt[lba + (uint32_t)rand() % 80u] = 1u + (uint32_t)rand() % 2u;
            more -= n;
            int e = rd(lba, n, more);
            CHECK(e == MSHC_OK || e == MSHC_EDATA);
            lba += n;
            if (rand() % 4 == 0) now += (uint32_t)rand() % (4u * MS);
        }
        CHECK(!rude && cmd18s < 20000);
    }
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}
