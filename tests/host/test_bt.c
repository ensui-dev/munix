/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/bt/bt.c against a module that answers as the stock firmware expects (peripherals.md § 3), then against one
   that says anything: with an argument, that many random bursts and calls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/bt.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { if (bad++ < 12) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static struct bt b;
static int pw, changes, keys, lastkey, sends;
static uint8_t sent[10];
static uint32_t nsent, t;
static void power(int on) { pw = on; }
static void send(const uint8_t *p, uint32_t n)
{
    CHECK(pw == 1 && n >= 5 && n <= 10 && p[0] == 'C');       /* nothing is driven into a module that is off */
    memcpy(sent, p, n); nsent = n; sends++;
}
static void changed(void) { changes++; }
static void key(unsigned k) { keys++; lastkey = (int)k; }
static const struct bt_ops ops = { power, send, changed, key };
static void rx(const char *s) { bt_rx(&b, (const uint8_t *)s, (uint32_t)strlen(s), t); }
static void run(uint32_t ms) { for (uint32_t e = t + ms; t != e;) { t += 100; bt_tick(&b, t); } }
static int was(const char *s, uint32_t n) { int r = nsent == n && !memcmp(sent, s, n); nsent = 0; return r; }
static const struct bt_dev A = { { 1, 2, 3, 'C', 5, 6 }, "Ear" }, B = { { 1, 2, 3, 6, 5, 'C' }, "" };

static void start(uint32_t t0, const struct bt_dev *last)
{
    t = t0; pw = 1; keys = 0; nsent = 0;
    bt_init(&b, &ops);
    bt_on(&b, last, t);
    CHECK(pw == 0 && b.state == BT_RESET);
    run(100);
    CHECK(pw == 1 && b.state == BT_STARTING && !nsent);
    rx("CQI"); rx("CH");
    CHECK(b.state == BT_STARTING);
    rx("CV1");
}
static void link(void) { CHECK(bt_connect(&b, &A, t) == 0); rx("CLOK"); CHECK(b.state == BT_CONNECTED); }

static void talk(uint32_t t0)
{
    char f[64];
    /* no module: off again after 6 s */
    t = t0; bt_init(&b, &ops); bt_on(&b, 0, t); run(6000);
    CHECK(b.state == BT_STARTING);
    run(200);
    CHECK(b.state == BT_OFF && b.fail == BT_F_SILENT && pw == 0);
    CHECK(bt_scan(&b, t) < 0 && bt_connect(&b, &A, t) < 0 && bt_disconnect(&b, t) < 0);

    start(t0, 0);
    CHECK(b.state == BT_IDLE && !nsent);
    CHECK(bt_scan(&b, t) == 0 && was("CS00\0", 5) && bt_scan(&b, t) < 0);
    /* two devices in one burst, an address with a 'C' in it; one again, now with a name; one twice */
    bt_rx(&b, (const uint8_t *)"CS09\1\2\3C\5\6EarCS06\1\2\3\6\5C", 23, t);
    CHECK(b.nfound == 2 && !memcmp(&b.found[0], &A, sizeof A) && !memcmp(&b.found[1], &B, sizeof B) && !b.bad);
    bt_rx(&b, (const uint8_t *)"CS09\1\2\3\6\5CTwoCS09\1\2\3C\5\6Ear", 26, t);
    CHECK(b.nfound == 2 && !strcmp(b.found[1].name, "Two"));
    /* a name too long, cut at a whole character; a control character; more devices than fit */
    memcpy(f, "CS39\7\7\7\7\7\7", 10); memset(f + 10, 'x', 30); memcpy(f + 40, "\xC3\xA9z", 3); f[12] = 7;
    bt_rx(&b, (const uint8_t *)f, 43, t);
    CHECK(b.nfound == 3 && strlen(b.found[2].name) == 30 && b.found[2].name[2] == '?');
    for (int i = 0; i < 9; i++) { memcpy(f, "CS06\11\1\1\1\1", 9); f[9] = (char)i; bt_rx(&b, (const uint8_t *)f, 10, t); }
    CHECK(b.nfound == BT_FOUND_MAX && !b.bad);
    rx("CSEN");
    CHECK(b.state == BT_IDLE && b.nfound == BT_FOUND_MAX);
    /* a scan without an end */
    bt_scan(&b, t); run(29900); CHECK(b.state == BT_SCANNING && was("CS00\0", 5));
    run(100); CHECK(b.state == BT_IDLE && was("CP00\0", 5));
    bt_scan(&b, t); rx("CSER"); CHECK(b.state == BT_IDLE && b.fail == BT_F_SCAN);

    /* connecting: asked again after 5 s, given up after 30 */
    nsent = 0; CHECK(bt_connect(&b, &A, t) == 0 && was("CL06\1\2\3C\5\6", 10));
    int saw = 0;
    for (int i = 0; i < 299; i++) { run(100); if (nsent == 10) saw += was("CH06\1\2\3C\5\6", 10); if (nsent == 5 && sent[1] == 'Q') rx("CQL"); }
    CHECK(saw == 1 && b.state == BT_CONNECTING);
    run(100); CHECK(b.state == BT_IDLE && b.fail == BT_F_TIMEOUT && was("CT00\0", 5));
    bt_connect(&b, &A, t); rx("CLER"); CHECK(b.state == BT_IDLE && b.fail == BT_F_CONNECT);
    bt_connect(&b, &A, t); rx("CQI"); CHECK(b.state == BT_CONNECTING);
    nsent = 0; rx("CLOK"); CHECK(b.state == BT_CONNECTED && was("CY0\0\0", 5));
    bt_playing(&b, 1); CHECK(was("CY0\x14\0", 5));
    bt_playing(&b, 1); CHECK(!nsent);
    /* the headphones' keys, two in one burst */
    rx("CP"); CHECK(keys == 1 && lastkey == BT_K_PLAY);
    rx("CACB"); CHECK(keys == 3 && lastkey == BT_K_PREV && !b.bad);
    /* the poll, and a name that comes with its answer */
    int c0 = changes; run(3000); CHECK(was("CQ00\0", 5));
    bt_rx(&b, (const uint8_t *)"CQO10\1\2\3C\5\6Ears", 15, t); CHECK(!strcmp(b.dev.name, "Ears") && changes == c0 + 1);
    bt_rx(&b, (const uint8_t *)"CQO10\1\2\3C\5\6Ears", 15, t); CHECK(changes == c0 + 1);
    bt_rx(&b, (const uint8_t *)"CQO06\1\2\3C\5\6", 11, t); CHECK(!strcmp(b.dev.name, "Ears"));
    /* gone by itself; by us, with its last words late */
    rx("CQI"); CHECK(b.state == BT_IDLE && b.fail == BT_F_LOST);
    link(); rx("CL"); CHECK(b.state == BT_IDLE && b.fail == BT_F_LOST);
    link(); nsent = 0; CHECK(bt_disconnect(&b, t) == 0 && was("CT00\0", 5));
    bt_rx(&b, (const uint8_t *)"CQO06\1\2\3C\5\6", 11, t); CHECK(b.state == BT_LEAVING);
    rx("CTOK"); CHECK(b.state == BT_IDLE && b.fail == BT_F_NONE);
    link(); bt_disconnect(&b, t); run(3000); CHECK(b.state == BT_IDLE && !b.fail);
    /* the module started again; the module went deaf */
    link(); rx("CV1"); CHECK(b.state == BT_IDLE && b.fail == BT_F_LOST);
    link(); run(20000); CHECK(b.state == BT_OFF && b.fail == BT_F_LOST && pw == 0);
    /* nobody connects: off after 45 s, not while its screen is open */
    start(t0, 0);
    for (int i = 0; i < 449; i++) { run(100); if (nsent) { nsent = 0; rx("CQI"); } }
    CHECK(b.state == BT_IDLE); run(100); CHECK(b.state == BT_OFF && !b.fail);
    start(t0, 0); b.stay = 1;
    for (int i = 0; i < 900; i++) { run(100); if (nsent) { nsent = 0; rx("CQI"); } }
    CHECK(b.state == BT_IDLE);
    /* the last device by itself; a device that connected while a scan ran */
    start(t0, &A); CHECK(b.state == BT_CONNECTING && was("CL06\1\2\3C\5\6", 10));
    rx("CHOK"); CHECK(b.state == BT_CONNECTED); bt_off(&b); CHECK(pw == 0 && b.state == BT_OFF);
    rx("CP"); CHECK(b.state == BT_OFF);
    start(t0, 0); bt_scan(&b, t); bt_rx(&b, (const uint8_t *)"CQO09\1\2\3C\5\6Ear", 14, t);
    CHECK(b.state == BT_CONNECTED && !strcmp(b.dev.name, "Ear"));
    /* not understood: counted, and what follows is */
    uint32_t bad0 = b.bad;
    rx("??CS99zzCP"); CHECK(b.bad == bad0 + 1 && keys == 1);          /* (one run of them) */
}

static uint32_t rs = 1;
static uint32_t rnd(uint32_t n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs % n; }
static void anything(uint32_t n)
{
    static const char *const w[] = { "CV1", "CSEN", "CSER", "CLER", "CLOK", "CHOK", "CHER", "CTOK", "CQI", "CQS", "CQL", "CKKK", "CH", "CL",
                                     "CP", "CC", "CA", "CB", "CS", "CQO", "CS09\1\2\3C\5\6Ear", "CQO07\1\1\1\1\1\1x", "C" };
    start(0xFFFFF000u, 0);
    while (n--) {
        uint32_t len = 0;
        uint8_t *p = malloc(BT_BURST);                         /* (its end is watched by ASan) */
        uint8_t q[BT_BURST + 32];
        for (uint32_t k = rnd(4) + 1; k--;) {
            if (rnd(3)) { const char *s = w[rnd(sizeof w / sizeof *w)]; memcpy(q + len, s, strlen(s)); len += (uint32_t)strlen(s); }
            else for (uint32_t j = rnd(12); j--;) q[len++] = (uint8_t)(rnd(2) ? rnd(256) : (uint32_t)"C0369SQOL"[rnd(9)]);
        }
        free(p); p = malloc(len + !len); memcpy(p, q, len);
        bt_rx(&b, p, len, t);
        free(p);
        switch (rnd(12)) {
        case 0: bt_on(&b, rnd(2) ? &A : 0, t); break;
        case 1: if (!rnd(20)) bt_off(&b); break;
        case 2: bt_scan(&b, t); break;
        case 3: bt_connect(&b, b.nfound ? &b.found[rnd(b.nfound)] : &B, t); break;
        case 4: bt_disconnect(&b, t); break;
        case 5: bt_scan_stop(&b, t); break;
        case 6: bt_playing(&b, (int)rnd(2)); break;
        default: run(100 * rnd(40)); break;
        }
        int up = b.state != BT_OFF && b.state != BT_RESET;
        CHECK(pw == up && b.nfound <= BT_FOUND_MAX && !b.dev.name[BT_NAME - 1] && b.state <= BT_LEAVING);
        for (unsigned i = 0; i < b.nfound; i++) {
            CHECK(!b.found[i].name[BT_NAME - 1]);
            for (unsigned j = 0; j < i; j++) CHECK(memcmp(b.found[i].addr, b.found[j].addr, 6) != 0);
        }
        if (bad) return;
    }
}

int main(int argc, char **argv)
{
    talk(1000);
    talk(0xFFFFF000u);                                         /* over the clock's end */
    anything(argc > 1 ? (uint32_t)atoi(argv[1]) : 200000u);
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
