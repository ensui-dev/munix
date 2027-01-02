/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/lend/lend.c: every order of up to eight calls of owner and borrower. The piece never has two holders, the
 * borrower is asked exactly when the owner waits, the owner is told exactly once when it comes back, and nobody waits
 * for a piece that is free. Then with the USB class: a command that comes while its buffers are lent.
 */
#include <stdio.h>
#include <string.h>
#include "munix/lend.h"
#include "munix/port.h"
#include "usbmsc_fake.h"

static int checks, bad;
#define CHECK(c) do { checks++; if (!(c)) { if (bad++ < 10) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
void fake_fail(const char *f, int line) { printf("FAIL %s:%d\n", f, line); bad++; }
static int depth;
uint32_t port_crit_enter(void) { CHECK(depth == 0); depth++; return 7; }
void port_crit_exit(uint32_t k) { CHECK(k == 7 && depth == 1); depth--; }

static int told;
static void tell(void) { CHECK(depth == 0); told++; }
static uint32_t ram[2][USBMSC_CHUNK * 128u];

static void orders(void)
{
    for (unsigned n = 0; n < 1u << 16; n++) {
        struct lend l = { .p = ram, .bytes = sizeof ram, .tell = tell };
        volatile uint8_t stop = 9;
        int mine = 0, out = 0, waits = 0;
        told = 0;
        for (unsigned k = 0; k < 8; k++) {
            int t0 = told, had = mine || out;
            uint32_t turns = l.turns;
            void *p;
            switch (n >> (2 * k) & 3u) {
            case 0:                              /* the borrower asks (only while it has nothing) */
                if (out) break;
                p = lend_take(&l, &stop);
                CHECK((p != 0) == (!mine && !waits) && (!p || (p == ram && stop == 0)));
                out = p != 0;
                break;
            case 1:
                if (!out) break;
                lend_back(&l);
                CHECK(told == t0 + waits);
                out = 0;
                break;
            case 2:
                p = lend_own(&l);
                CHECK((p != 0) == !out && (!p || p == ram) && (!out || stop == 1));
                mine = p != 0;
                waits = !p;
                break;
            case 3:
                lend_free(&l);
                mine = waits = 0;
                break;
            }
            CHECK(!(mine && out) && depth == 0);
            CHECK(l.turns == turns + (!had && (mine || out)));
            CHECK(l.who == (mine ? LEND_OWNER : out ? LEND_OUT : LEND_FREE) && l.asked == waits);
        }
    }
}

/* as the player's USB task does it */
static struct lend l = { .p = ram, .bytes = sizeof ram, .tell = tell };
static struct usbmsc m;
static void serve(void)
{
    if (F.wants && !m.buf) {
        void *p = lend_own(&l);
        if (p) { F.wants = 0; CHECK(usbmsc_buffers(&m, p) == 0); }
    }
}
static void with_usb(void)
{
    static struct usbmsc_lun lun = { "A", 100, 1, f_read, (void *)0 };
    static const uint8_t conf[8] = { 0, 9, 1, 0, 0, 0, 0, 0 };
    uint8_t c[31] = "USBC\1\2\3\4";
    c[8] = 36; c[12] = 0x80; c[14] = 6; c[15] = 0x12; c[19] = 36;                      /* INQUIRY */
    volatile uint8_t stop;
    memset(&F, 0, sizeof F);
    told = 0;
    fake_m = &m;
    usbmsc_init(&m, fake_io_for(0), &lun, 1, "0123456789AB");
    usbmsc_reset(&m);
    usbmsc_enum_done(&m, 0);
    usbmsc_setup(&m, conf);
    uint8_t *b = lend_take(&l, &stop);
    CHECK(b && m.config == 1);
    memset(b, 0x77, l.bytes);
    usbmsc_out(&m, 1, c, 31);
    serve();
    CHECK(stop == 1 && !F.in_queued && !told && !m.buf);
    for (int i = 0; i < 3; i++) serve();         /* the USB task goes on looking: no harm */
    unsigned same = 1;
    for (uint32_t i = 0; i < l.bytes; i++) same &= b[i] == 0x77;
    CHECK(same && !F.in_queued);
    lend_back(&l);
    CHECK(told == 1 && !F.in_queued);
    serve();
    CHECK(F.in_queued && F.in_len == 36 && !memcmp(F.in + 16, "A   ", 4) && !lend_take(&l, &stop));
    usbmsc_reset(&m);                            /* the computer has gone */
    CHECK(usbmsc_buffers(&m, 0) == 0);
    lend_free(&l);
    CHECK(lend_take(&l, &stop) == (void *)ram && stop == 0);
}

int main(void)
{
    orders();
    with_usb();
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
