/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/storage/pace.c on the host: when work that can wait may begin, beside music whose buffers empty at different
   speeds, on cards that pause for different times. */
#include <stdio.h>
#include "munix/pace.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad = 1; } } while (0)

static struct pace_hand now_hand;
static uint32_t ms, naps, stop_at = 0xFFFFFFFFu, fills_at = 0xFFFFFFFFu;
static const int A, B, C;                        /* who asks */
static void hand(void *ctx, struct pace_hand *h) { CHECK(ctx == &ms); *h = now_hand; }
static uint32_t clock_ms(void) { return ms; }
static void nap(uint32_t n) { CHECK(n && n <= 10u); ms += n; naps++; if (ms - 1000u >= fills_at) now_hand.us = now_hand.full_us; }
static int stop(void) { return ms - 1000u >= stop_at; }
static int ask(unsigned what, uint32_t us, uint32_t full, uint32_t slowest)
{
    struct pace p = { .hand = hand, .ctx = &ms, .slow = { { slowest }, { 0, slowest } }, .since = 1000u };
    now_hand = (struct pace_hand){ us, full };
    int r = pace_try(&p, &A, what, 1000u);
    CHECK((p.turn != 0) == (r == PACE_GO));
    return r;
}

/* music beside a card, a minute in steps of 0.1 ms: buffers of `full` ms; a read of the music's brings `read` ms of sound and
   takes 1 ms; the block server takes the music's read first, but one piece that already waits there after each. `workers`
   write pieces; two in a row of every 50 take `slow` ms, or only the 50th piece ever (odd) */
static void minute(uint32_t full, uint32_t slow, unsigned workers, int odd, uint32_t minutes, uint32_t *gaps, uint32_t n[2])
{
    static const int *const who[2] = { &A, &B };
    struct pace p = { .hand = hand, .ctx = &ms };
    double have = full, left = 0, took = 0, read = full > 400u ? 93 : full > 100u ? 28 : 14;
    int cur = -1, sent[2] = { 0, 0 }, dry = 0, music_last = 0, first = 0;
    uint32_t wake[2] = { 0, 0 }, nr = 0;
    *gaps = n[0] = n[1] = 0;
    for (uint32_t t = 0; t < minutes * 600000u; t++) {
        now_hand = (struct pace_hand){ (uint32_t)(have * 1000), full * 1000u };
        uint32_t now = 1000u + t / 10u;
        if (left <= 0) {
            if (cur >= 0) { pace_saw(&p, PACE_WRITE, (uint32_t)(took * 1000), now); pace_done(&p, who[cur]); n[cur]++; }
            cur = -1;
        }
        for (unsigned k = 0; k < workers; k++)
            if (!sent[k] && cur != (int)k && t >= wake[k]) {
                if (pace_try(&p, who[k], PACE_WRITE, now) == PACE_GO) sent[k] = 1;
                else wake[k] = t + 50u;
            }
        if (left <= 0) {
            int any = sent[0] || sent[1];
            if (have < full - 4 && !(music_last && any)) {
                music_last = 1; left = 1; have += 1 + read;
                if (have > full) have = full;
            } else if (any) {
                music_last = 0;
                cur = sent[first] ? first : !first;
                first = !cur; sent[cur] = 0;
                took = left = (odd ? nr == 50u : nr % 50u < 2u) ? slow : 0.5;
                nr++;
            }
        }
        left -= 0.1; have -= 0.1;
        if (have <= 0) { have = 0; *gaps += !dry; dry = 1; } else dry = 0;
    }
}

int main(void)
{
    struct pace none = { 0 };
    CHECK(pace_try(&none, &A, PACE_WRITE, 5u) == PACE_GO && pace_busy(&none, 5u));  /* nobody plays: one at a time all the same */
    CHECK(pace_try(&none, &B, PACE_READ, 6u) == PACE_WAIT);
    pace_done(&none, &A); CHECK(!pace_busy(&none, 6u) && pace_try(&none, &B, PACE_READ, 6u) == PACE_GO);
    CHECK(ask(PACE_WRITE, PACE_FREE, PACE_FREE, 900000u) == PACE_GO);
    CHECK(ask(PACE_READ, 0, PACE_FREE, 0) == PACE_WAIT);                          /* not known yet */
    /* large buffers */
    CHECK(ask(PACE_WRITE, 249999u, 520000u, 0) == PACE_WAIT);
    CHECK(ask(PACE_WRITE, 250000u, 520000u, 0) == PACE_GO);
    CHECK(ask(PACE_READ, 99999u, 520000u, 0) == PACE_WAIT);
    CHECK(ask(PACE_READ, 100000u, 520000u, 0) == PACE_GO);
    CHECK(ask(PACE_WRITE, 384999u, 520000u, 300000u) == PACE_WAIT);               /* one took longer than that */
    CHECK(ask(PACE_WRITE, 385000u, 520000u, 300000u) == PACE_GO);
    /* short buffers: nearly full, as long as that covers what was seen */
    CHECK(ask(PACE_WRITE, 69999u, 80000u, 26000u) == PACE_WAIT);
    CHECK(ask(PACE_WRITE, 70000u, 80000u, 26000u) == PACE_GO);
    CHECK(ask(PACE_WRITE, 70000u, 80000u, 48000u) == PACE_GO);
    CHECK(ask(PACE_WRITE, 80000u, 80000u, 49000u) == PACE_NEVER);
    CHECK(ask(PACE_WRITE, 57000u, 57000u, 0) == PACE_NEVER);                      /* top 49.9 ms */
    CHECK(ask(PACE_WRITE, 58000u, 58000u, 0) == PACE_GO);
    CHECK(ask(PACE_WRITE, 0xF0000000u, 0xF0000000u, 0xFFFFFFFEu) == PACE_GO);
    CHECK(ask(PACE_WRITE, 1000000u, 1000000u, 0xFFFFFFFEu) == PACE_NEVER);
    CHECK(ask(PACE_WRITE, 1000000u, 1000000u, 3435973837u) == PACE_NEVER);        /* (and a quarter more: past 32 bits) */

    /* what is known of the device counts for its writes; what was seen, each for its own kind */
    struct pace k = { .hand = hand, .ctx = &ms, .known_us = 95000u, .since = 1000u };
    CHECK(pace_slowest(&k, PACE_WRITE) == 95000u && pace_slowest(&k, PACE_READ) == 0u);
    pace_saw(&k, PACE_READ, 700u, 1000u); pace_saw(&k, PACE_READ, 26000u, 1000u); pace_saw(&k, PACE_READ, 600u, 1000u);
    CHECK(k.pieces == 0u && pace_slowest(&k, PACE_READ) == 26000u && pace_slowest(&k, PACE_WRITE) == 95000u);
    /* kept for ten minutes, forgotten after twenty; known_us never */
    pace_saw(&k, PACE_WRITE, 200000u, 1000u + PACE_KEEP_MS - 1u);
    pace_saw(&k, PACE_READ, 1u, 1000u + PACE_KEEP_MS);
    CHECK(pace_slowest(&k, PACE_WRITE) == 200000u && pace_slowest(&k, PACE_READ) == 26000u);
    pace_saw(&k, PACE_READ, 1u, 1000u + 2u * PACE_KEEP_MS);
    CHECK(pace_slowest(&k, PACE_WRITE) == 95000u && pace_slowest(&k, PACE_READ) == 1u);
    pace_saw(&k, PACE_WRITE, 300000u, 1000u + 2u * PACE_KEEP_MS);
    now_hand = (struct pace_hand){ 200000u, 200000u };
    CHECK(pace_try(&k, &A, PACE_WRITE, 2000u + 2u * PACE_KEEP_MS) == PACE_NEVER);
    CHECK(pace_try(&k, &A, PACE_WRITE, 2000u + 5u * PACE_KEEP_MS) == PACE_GO);    /* (nobody asked for long) */
    pace_done(&k, &A); CHECK(k.pieces == 1u);
    pace_saw(&k, PACE_WRITE, 300000u, 2000u + 5u * PACE_KEEP_MS);
    pace_forget(&k);
    CHECK(pace_slowest(&k, PACE_WRITE) == 95000u && pace_slowest(&k, PACE_READ) == 0u);

    /* a card that may take 500 ms is asked for that, as far as the buffers hold it */
    struct pace x = { .hand = hand, .ctx = &ms, .since = 1000u, .write_us = PACE_WRITE_XC_US };
    now_hand = (struct pace_hand){ 454999u, 520000u }; CHECK(pace_try(&x, &A, PACE_WRITE, 1000u) == PACE_WAIT);
    now_hand.us = 455000u; CHECK(pace_try(&x, &A, PACE_WRITE, 1001u) == PACE_GO); pace_done(&x, &A);
    now_hand = (struct pace_hand){ 499999u, 900000u }; CHECK(pace_try(&x, &A, PACE_WRITE, 1002u) == PACE_WAIT);
    now_hand.us = 500000u; CHECK(pace_try(&x, &A, PACE_WRITE, 1003u) == PACE_GO); pace_done(&x, &A);
    now_hand.us = 100000u; CHECK(pace_try(&x, &A, PACE_READ, 1004u) == PACE_GO);

    /* one turn, in order */
    struct pace p = { .hand = hand, .ctx = &ms, .since = 1000u };
    now_hand = (struct pace_hand){ 520000u, 520000u };
    CHECK(pace_try(&p, &A, PACE_WRITE, 1000u) == PACE_GO);
    CHECK(pace_try(&p, &B, PACE_WRITE, 1001u) == PACE_WAIT);
    pace_done(&p, &C);                                                          /* (nobody's turn) */
    CHECK(pace_try(&p, &B, PACE_WRITE, 1002u) == PACE_WAIT);
    pace_done(&p, &A);
    CHECK(pace_try(&p, &A, PACE_WRITE, 1003u) == PACE_WAIT);                      /* B found it taken: B first */
    CHECK(pace_try(&p, &B, PACE_WRITE, 1004u) == PACE_GO);
    CHECK(pace_try(&p, &A, PACE_WRITE, 1004u) == PACE_WAIT);                      /* (the same, even, millisecond) */
    pace_done(&p, &B);
    CHECK(pace_try(&p, &B, PACE_WRITE, 1005u) == PACE_WAIT && pace_try(&p, &A, PACE_WRITE, 1006u) == PACE_GO);
    CHECK(pace_try(&p, &B, PACE_WRITE, 1007u) == PACE_WAIT);
    pace_done(&p, &A);
    CHECK(pace_try(&p, &A, PACE_WRITE, 1056u) == PACE_WAIT);
    CHECK(pace_try(&p, &A, PACE_WRITE, 1057u) == PACE_GO);                        /* B gave up */
    CHECK(pace_try(&p, &B, PACE_WRITE, 1057u + PACE_LOST_MS - 1u) == PACE_WAIT && pace_busy(&p, 1057u + PACE_LOST_MS - 1u));
    CHECK(!pace_busy(&p, 1057u + PACE_LOST_MS) && pace_busy(&p, 1056u));          /* (a clock read just before the turn began) */
    CHECK(pace_try(&p, &B, PACE_WRITE, 1057u + PACE_LOST_MS) == PACE_GO);         /* A never came back */
    pace_done(&p, &A);                                     /* late: not A's turn any more */
    CHECK(pace_try(&p, &C, PACE_WRITE, 7000u) == PACE_WAIT);
    pace_done(&p, &B);
    CHECK(pace_try(&p, &C, PACE_WRITE, 7001u) == PACE_GO);
    pace_done(&p, &C);
    /* one that needs more than there is waits in its place: a read may pass it, another write may not */
    now_hand.us = 150000u;
    CHECK(pace_try(&p, &A, PACE_WRITE, 8000u) == PACE_WAIT && pace_try(&p, &C, PACE_WRITE, 8001u) == PACE_WAIT && !p.turn);
    CHECK(pace_try(&p, &B, PACE_READ, 8001u) == PACE_GO);
    /* it finds the read's turn taken: now it is really next, so reads can't pass it for ever */
    CHECK(pace_try(&p, &A, PACE_WRITE, 8002u) == PACE_WAIT); pace_done(&p, &B);
    CHECK(pace_try(&p, &B, PACE_READ, 8003u) == PACE_WAIT);
    CHECK(pace_try(&p, &A, PACE_WRITE, 8004u) == PACE_WAIT && !p.turn);           /* still too little: reads may again */
    now_hand.us = 90000u;
    CHECK(pace_try(&p, &B, PACE_READ, 8005u) == PACE_WAIT && !p.turn);            /* too little for a read too: A keeps its place */
    now_hand.us = 520000u;
    CHECK(pace_try(&p, &C, PACE_WRITE, 8006u) == PACE_WAIT && pace_try(&p, &A, PACE_WRITE, 8006u) == PACE_GO);
    pace_done(&p, &A);
    /* one that can never go holds up nobody */
    now_hand.us = 150000u; CHECK(pace_try(&p, &A, PACE_WRITE, 8007u) == PACE_WAIT);
    now_hand = (struct pace_hand){ 50000u, 50000u };
    CHECK(pace_try(&p, &A, PACE_WRITE, 8008u) == PACE_NEVER);
    now_hand = (struct pace_hand){ 520000u, 520000u };
    CHECK(pace_try(&p, &C, PACE_WRITE, 8009u) == PACE_GO);

    const struct pace_time t = { clock_ms, nap, stop }, t2 = { clock_ms, nap, 0 };
    p = (struct pace){ .hand = hand, .ctx = &ms, .since = 1000u };
    ms = 1000u; now_hand = (struct pace_hand){ 300000u, 520000u };
    CHECK(pace_wait(&p, &A, PACE_WRITE, 100, &t) == PACE_GO && !naps && !p.waits);
    pace_done(&p, &A);
    now_hand.us = 1000u; fills_at = 40u;
    CHECK(pace_wait(&p, &A, PACE_WRITE, 100, &t) == PACE_GO && ms >= 1040u && ms < 1050u && p.waits == 1u);
    pace_done(&p, &A);
    now_hand.us = 1000u; fills_at = 0xFFFFFFFFu; ms = 1000u;
    CHECK(pace_wait(&p, &A, PACE_WRITE, 100, &t2) == PACE_WAIT && ms >= 1100u && ms < 1110u);
    ms = 1000u; stop_at = 20u;
    CHECK(pace_wait(&p, &A, PACE_WRITE, 100, &t) == PACE_WAIT && ms >= 1020u && ms < 1030u);
    ms = 1000u; now_hand = (struct pace_hand){ 1000u, 40000u }; naps = 0;
    CHECK(pace_wait(&p, &A, PACE_WRITE, 100, &t2) == PACE_NEVER && !naps);

    /* a change to the file system: a turn for each write; without one after most_ms it goes ahead, and gives nothing back */
    p = (struct pace){ .hand = hand, .ctx = &ms, .since = 1000u };
    struct pace_steps st = { .p = &p, .t = &t2, .most_ms = 100u };
    ms = 1000u; now_hand = (struct pace_hand){ 520000u, 520000u };
    pace_step(&st, 1); CHECK(pace_busy(&p, ms) && p.holder == &st && ms == 1000u);
    pace_step(&st, 0); CHECK(!pace_busy(&p, ms) && p.pieces == 1u);
    CHECK(pace_try(&p, &A, PACE_WRITE, ms) == PACE_GO);
    pace_step(&st, 1); CHECK(ms >= 1100u && ms < 1110u && p.holder == &A);
    pace_step(&st, 0); CHECK(pace_busy(&p, ms) && p.pieces == 1u);
    pace_done(&p, &A);
    pace_step(&st, 1); CHECK(p.holder == &st); pace_step(&st, 0); CHECK(!pace_busy(&p, ms) && p.pieces == 3u);

    /* full (ms), slow (ms), the gaps allowed, pieces wanted at least of each */
    static const uint16_t w[][4] = {
        { 517, 26, 0, 5000 }, { 517, 95, 0, 3000 }, { 517, 250, 0, 1000 },        /* CD quality without compression */
        { 159, 26, 0, 5000 }, { 159, 95, 0, 1000 }, { 159, 250, 1, 0 },           /* 96 kHz, 24 bit */
        { 60, 26, 0, 1000 }, { 60, 95, 1, 0 }, { 60, 250, 1, 0 },                 /* 192 kHz, 24 bit */
    };
    for (unsigned i = 0; i < sizeof w / sizeof *w; i++)
        for (unsigned two = 0; two < 2u; two++) {
            uint32_t g, n[2];
            minute(w[i][0], w[i][1], 1u + two, 0, 1, &g, n);
            if (g > w[i][2] || n[0] < w[i][3] || (two && n[1] < w[i][3])) {
                printf("full %u slow %u: %u gaps, %u + %u pieces\n", w[i][0], w[i][1], g, n[0], n[1]);
                bad = 1;
            }
        }
    /* one odd pause in half an hour: a gap where the buffers are short, then the work goes on after a while */
    uint32_t g, n[2];
    minute(159, 400, 1, 1, 30, &g, n);
    if (g != 1u || n[0] < 100000u) { printf("an odd pause: %u gaps, %u pieces\n", g, n[0]); bad = 1; }
    if (!bad) puts("ok");
    return bad;
}
