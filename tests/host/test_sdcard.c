/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* soc/rknanod/mshc/sdcard.c: what follows a failed read (M-063, M-065). The card here refuses data for one sector and then
   either stays in its data state until a CMD12, or is ready again at once; while it (and the host) waits for the data,
   every command but CMD12 times out. A timed-out read is MSHC_ENODATA when the card still answers, and stays a timeout
   when it does not (gone silent: the caller identifies it again). */
#include <stdio.h>
#include <string.h>
#include "munix/port.h"
#include "munix/kernel.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

enum { STAYS, READY, GONE };
static int model, gone, stuck, illegal, fail_with, fails_left, cmds, stops;
static uint32_t bad_sector = 100;
int mshc_cmd(unsigned id, struct mshc_cmd *c)
{
    (void)id;
    cmds++;
    c->rintsts = 0x4u;
    if (gone) { c->rintsts = 0x100u; return MSHC_ETIMEOUT; }
    if (c->idx == 12u) {
        stops++;
        if (!stuck) { illegal = 1; c->rintsts = 0x100u; return MSHC_ETIMEOUT; }
        stuck = 0;
        c->r[0] = 5u << 9;
        return MSHC_OK;
    }
    if (stuck) { c->rintsts = 0; return MSHC_ETIMEOUT; }
    if (c->idx == 13u) {
        c->r[0] = 4u << 9 | (illegal ? 1u << 22 : 0u);
        illegal = 0;
        return MSHC_OK;
    }
    if (c->idx == 17u || c->idx == 18u) {
        if (c->arg <= bad_sector && bad_sector < c->arg + c->nblk && fails_left) {
            fails_left--;
            stuck = model == STAYS;
            gone = model == GONE;
            c->rintsts = 0x200u;
            return fail_with;
        }
        memset(c->buf, 0x5A, (size_t)c->blksz * c->nblk);
        return MSHC_OK;
    }
    return MSHC_OK;
}
uint32_t mshc_set_clock(unsigned id, uint32_t hz) { (void)id; return hz; }
void mshc_set_width(unsigned id, unsigned bits) { (void)id; (void)bits; }
static k_time_t now;
k_time_t port_now(void) { return now += 100u; }
void k_sleep(uint32_t ticks) { now += ticks; }
int mshc_init(unsigned id) { (void)id; return MSHC_OK; }

int main(void)
{
    static uint32_t buf[8 * 128];
    static const int errs[3] = { MSHC_ETIMEOUT, MSHC_EDATA, MSHC_ECRC };
    for (model = STAYS; model <= READY; model++)
        for (int e = 0; e < 3; e++)
            for (uint32_t n = 1; n <= 8; n += 7) {
                struct sd_card c = { .present = 1, .is_sd = 1, .ccs = 1, .sectors = 1000, .rca = 1 };
                int want = errs[e] == MSHC_ETIMEOUT ? MSHC_ENODATA : errs[e];    /* (it still answers) */
                fail_with = errs[e];
                fails_left = 1000;               /* never readable: the error comes back, the next read works */
                CHECK(sd_read(&c, 100, n, buf) == want);
                CHECK(c.err == want && c.err_cmd == (n == 1 ? 17 : 18) && c.err_rint == 0x200u);
                CHECK(!stuck && !illegal);
                CHECK(sd_read(&c, 200, n, buf) == MSHC_OK && buf[0] == 0x5A5A5A5Au);
                fails_left = 1000;
                CHECK(sd_read_multi(&c, 100, n, buf) == want && !stuck && !illegal);
                CHECK(sd_read(&c, 200, n, buf) == MSHC_OK);
                fails_left = 1;                  /* readable the second time: retried, except after a timeout */
                CHECK(sd_read(&c, 100, n, buf) == (errs[e] == MSHC_ETIMEOUT ? MSHC_ENODATA : MSHC_OK));
            }
    for (int multi = 0; multi < 2; multi++) {    /* a card that stops answering: a timeout */
        struct sd_card g = { .present = 1, .is_sd = 1, .ccs = 1, .sectors = 1000, .rca = 1 };
        model = GONE;
        fail_with = MSHC_ETIMEOUT;
        fails_left = 1000;
        CHECK((multi ? sd_read_multi : sd_read)(&g, 100, 8, buf) == MSHC_ETIMEOUT && g.err == MSHC_ETIMEOUT);
        gone = 0;
    }
    struct sd_card c = { .present = 1, .is_sd = 1, .ccs = 1, .sectors = 1000, .rca = 1 };
    fails_left = 0;                              /* a good read sends nothing extra */
    cmds = stops = 0;
    CHECK(sd_read(&c, 5, 8, buf) == MSHC_OK && cmds == 1 && stops == 0);
    CHECK(sd_read(&c, 999, 2, buf) == MSHC_EPARAM && cmds == 1);
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
