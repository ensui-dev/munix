/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* mshc.c and sdcard.c together, against a model of the controller and a card: what follows a write command whose answer is
   lost, and a card that programs for longer than it should. Two rules: a card that took a write command and got no data
   is sent a CMD12, and no CMD0 reaches a card that is still programming (it "may destroy the data contents"). */
#include <stdio.h>
#include <string.h>
#include "model.h"
#include "munix/sdcard.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static uint32_t reg[0x300 / 4];
static k_time_t now;
static int late_end, state, lose, taken, resets_busy, cmd0s, stops, ignored, writes;       /* state: the card's (4 tran, 6 rcv, 7 prg) */
static uint32_t words;
static k_time_t free_at, program_ms = 1, longest_step, last_beat;
#define MS K_TICKS_PER_MS
/* late_end: the controller reports the end of the data only after the busy phase */
static void settle(void) { if (state == 7 && now >= free_at) { state = 4; if (late_end) reg[0x44 / 4] |= 1u << 3; } }
k_time_t port_now(void) { now += 20u; settle(); return now; }
void k_sleep(uint32_t t) { now += t; }
void k_wd_checkin(void) { if (now - last_beat > longest_step) longest_step = now - last_beat; last_beat = now; }
struct k_task *k_self(void) { return (struct k_task *)&now; }

uint32_t model_read(unsigned id, uint32_t off)
{
    (void)id;
    settle();
    if (off == 0x48u) return (state == 7 ? 1u << 9 : 0u) | 0u << 17;      /* STATUS */
    return reg[off / 4];
}
static void answer(uint32_t r0, int ok)
{
    reg[0x30 / 4] = r0;
    reg[0x44 / 4] |= ok ? 1u << 2 : 1u << 8;                             /* CD or RTO */
}
void model_write(unsigned id, uint32_t off, uint32_t v)
{
    (void)id;
    settle();
    if (off == 0x44u) { reg[off / 4] &= ~v; return; }                    /* RINTSTS: write 1 to clear */
    if (off == 0x00u) { reg[0] = v & ~7u; return; }                      /* the resets are over at once */
    if (off == 0x200u) {                                                 /* the FIFO */
        words++;
        if (state == 6 && words >= reg[0x20 / 4] / 4u) { state = 7; free_at = now + program_ms * MS; if (!late_end) reg[0x44 / 4] |= 1u << 3; }
        return;
    }
    reg[off / 4] = v;
    if (off != 0x2Cu || !(v & 0x80000000u)) return;
    reg[off / 4] = v & 0x7FFFFFFFu;
    if (v & 1u << 21) return;                                            /* clock update */
    unsigned idx = v & 63u;
    if (idx == 0u) {
        cmd0s++;
        if (state == 7) resets_busy++;
        state = 4;
        reg[0x44 / 4] |= 1u << 2;
    } else if (idx == 12u) {
        stops++;
        if (state == 6) { state = 7; free_at = now + program_ms * MS; answer(6u << 9, 1); }
        else answer(0, state == 7);
    } else if (state == 6) { ignored++; answer(0, 0); }                  /* it waits for data: deaf to all but CMD12 */
    else if (idx == 13u) answer((uint32_t)state << 9, 1);
    else if (idx == 24u || idx == 25u) {
        writes++;
        if (lose == 2) { answer(0, 0); return; }                         /* the command itself got lost */
        state = 6;
        taken++;
        if (words >= reg[0x20 / 4] / 4u) { state = 7; free_at = now + program_ms * MS; }
        if (lose) { answer(0, 0); if (state == 7) state = 6; return; }   /* only its answer did */
        answer(4u << 9, 1);
        if (state == 7 && !late_end) reg[0x44 / 4] |= 1u << 3;
    } else answer(4u << 9, idx != 55u);                                  /* (no SD, no MMC: identification ends early) */
}
int rk_dma_p2m_start(unsigned ch, const struct rk_dma_p2m *p, void *d, uint32_t n, struct rk_dma_lli *l, uint32_t nl)
{ (void)ch; (void)p; (void)d; (void)n; (void)l; (void)nl; return -1; }
int rk_dma_busy(unsigned ch) { (void)ch; return 0; }
int rk_dma_wait_poll(unsigned ch, uint32_t t) { (void)ch; (void)t; return 0; }
void rk_dma_on_done(unsigned ch, rk_dma_done_fn fn) { (void)ch; (void)fn; }
void rk_dma_abort(unsigned ch) { (void)ch; }
void k_unpark(struct k_task *t) { (void)t; }
int k_park(uint32_t timeout) { (void)timeout; return 0; }
static int allow(void *c, uint32_t l, uint32_t n) { (void)c; (void)l; (void)n; return 1; }

static struct sd_card fresh(void)
{
    state = 4; words = 0; cmd0s = stops = ignored = taken = resets_busy = writes = 0;
    memset(reg, 0, sizeof reg);
    return (struct sd_card){ .present = 1, .is_sd = 1, .ccs = 1, .sectors = 1000, .rca = 1, .host = MSHC_SDMMC };
}

int main(void)
{
    static uint32_t buf[8 * 128];
    mshc_set_write_guard(MSHC_SDMMC, allow, 0);
    mshc_sleep_while_waiting(1);
    for (uint32_t n = 1; n <= 8; n += 7) {
        struct sd_card c = fresh();
        lose = 0;
        CHECK(sd_write(&c, 10, n, buf) == MSHC_OK && state == 4 && taken == 1);
        c = fresh();
        lose = 1;                                /* the card took the command, its answer got lost */
        CHECK(sd_write(&c, 10, n, buf) == MSHC_EDATA && stops >= 1 && !ignored && state == 4);
        lose = 0;
        words = 0;
        CHECK(sd_write(&c, 10, n, buf) == MSHC_OK);
        c = fresh();
        lose = 2;                                /* it never took it: the CMD12 does no harm */
        CHECK(sd_write(&c, 10, n, buf) == MSHC_EDATA && state == 4 && !cmd0s);
        lose = 0;
        words = 0;
        CHECK(sd_write(&c, 10, n, buf) == MSHC_OK);
    }
    static const k_time_t busy[] = { 400, 900, 1100, 1500, 2600, 3500, 20000 };
    for (late_end = 0; late_end < 2; late_end++)
    for (unsigned i = 0; i < sizeof busy / sizeof busy[0]; i++) {        /* a card that programs for long */
        struct sd_card c = fresh();
        program_ms = busy[i];
        last_beat = now;
        longest_step = 0;
        int e = sd_write(&c, 10, 1, buf), tries = 0;
        /* 3500: done while its state was asked for, so not silent, but this write is not known to be good */
        CHECK(e == (busy[i] <= 2600 ? MSHC_OK : busy[i] == 3500 ? MSHC_EDATA : MSHC_ETIMEOUT));
        k_wd_checkin();                          /* (the main task, between its calls) */
        CHECK(longest_step < 1000u * MS);
        k_time_t t0 = now;
        program_ms = 1;
        while ((e = sd_identify(&c, MSHC_SDMMC)) == MSHC_EBUSY && ++tries < 20) k_wd_checkin();
        k_wd_checkin();
        CHECK(tries < 20 && longest_step < 1900u * MS);                  /* the watchdog's 2 s are never close */
        CHECK(!resets_busy && (cmd0s >= 1) == (busy[i] != 20000));       /* never reset while busy, not even one that hangs */
        CHECK(now - t0 < 6000u * MS);
        if (busy[i] == 20000) {
            struct sd_card h = c;
            sd_go_idle(&h);
            CHECK(!cmd0s && !resets_busy);       /* leaving: the same rule */
            state = 4;
        }
    }
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
