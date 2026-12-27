/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host test of the USB mass-storage class (services/usb/msc.c) over the fake controller (usbmsc_fake.h): a scripted
 * host checks the descriptors and standard requests (USB 2.0 ch 9), the Bulk-Only Transport's cases and reset
 * recovery (BOT 1.0) and the SCSI answers of a read-only disk. Driven by tools/tests/test_usbmsc_host.py; prints
 * "ok N" and exits 0, or names the first failed check.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/usbmsc.h"
#include "usbmsc_fake.h"

void fake_fail(const char *f, int line) { fprintf(stderr, "fake controller invariant broken at %s:%d\n", f, line); exit(2); }

static int checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static struct usbmsc m;
static struct usbmsc_lun luns[2];

static void setup(uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len)
{
    uint8_t r[8] = { type, req, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)index, (uint8_t)(index >> 8),
                     (uint8_t)len, (uint8_t)(len >> 8) };
    F.ep0_count = F.status_count = F.ep0_stalls = 0;
    usbmsc_setup(&m, r);
}

/* one BOT command: data collected into out[], returns the CSW status (-1: none, -2: the IN pipe stalled before the
   CSW and stays stalled after CLEAR_FEATURE) */
static uint8_t data[(2u * USBMSC_CHUNK * 512u > 65536u ? 2u * USBMSC_CHUNK * 512u : 65536u) + 512u];
static uint32_t data_len, residue;
static int stalled_seen;
static int cmd(unsigned lun, const uint8_t *cdb, unsigned cblen, uint32_t len, int in, const uint8_t *out)
{
    uint8_t c[31] = { 0x55, 0x53, 0x42, 0x43, 9, 0, 0, 0 };
    c[8] = (uint8_t)len; c[9] = (uint8_t)(len >> 8); c[10] = (uint8_t)(len >> 16); c[11] = (uint8_t)(len >> 24);
    c[12] = in ? 0x80 : 0;
    c[13] = (uint8_t)lun;
    c[14] = (uint8_t)cblen;
    memcpy(c + 15, cdb, cblen);
    data_len = 0;
    stalled_seen = 0;
    CHECK(F.out_armed);
    F.out_armed = 0;
    usbmsc_out(&m, 1, c, 31);
    if (!in && len) {                            /* send the OUT data while the device takes it */
        uint32_t sent = 0;
        while (sent < len && F.out_armed && !F.stalled_out) {
            unsigned k = len - sent < F.mps[0] ? len - sent : F.mps[0];
            F.out_armed = 0;
            usbmsc_out(&m, 1, out + sent, k);
            sent += k;
        }
        if (F.stalled_out) { stalled_seen = 1; setup(0x02, 1, 0, 0x01, 0); }
    }
    for (int guard = 0; guard < 100000; guard++) {
        if (F.stalled_in && !F.in_queued) {
            stalled_seen = 1;
            setup(0x02, 1, 0, 0x81, 0);          /* CLEAR_FEATURE(ENDPOINT_HALT) on the IN endpoint */
            if (F.stalled_in) return -2;
            continue;
        }
        if (!F.in_queued) {
            if (usbmsc_retry(&m)) continue;      /* a packet that found the FIFO full */
            if (fake_complete()) continue;       /* an asynchronous fill: the storage task finishes it */
            return -1;
        }
        F.in_queued = 0;
        if (m.state == MSC_CSW) {                /* the queued packet is the CSW */
            if (F.in_len != 13 || memcmp(F.in, "USBS", 4)) return -1;
            residue = (uint32_t)F.in[8] | (uint32_t)F.in[9] << 8 | (uint32_t)F.in[10] << 16 | (uint32_t)F.in[11] << 24;
            usbmsc_in_done(&m, 1);
            return F.in[12];
        }
        memcpy(data + data_len, F.in, F.in_len);
        data_len += F.in_len;
        usbmsc_in_done(&m, 1);
    }
    return -1;
}

static int sense(unsigned lun, uint8_t *key, uint8_t *asc)
{
    uint8_t cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    int st = cmd(lun, cdb, 6, 18, 1, 0);
    *key = data[2] & 15u;
    *asc = data[12];
    return st;
}

static void read10(uint8_t *cdb, uint32_t lba, uint16_t n)
{
    memset(cdb, 0, 10);
    cdb[0] = 0x28;
    cdb[2] = (uint8_t)(lba >> 24); cdb[3] = (uint8_t)(lba >> 16); cdb[4] = (uint8_t)(lba >> 8); cdb[5] = (uint8_t)lba;
    cdb[7] = (uint8_t)(n >> 8); cdb[8] = (uint8_t)n;
}

static int pattern_ok(unsigned lun, uint32_t lba, uint32_t n)
{
    for (uint32_t k = 0; k < n; k++)
        for (unsigned i = 0; i < 512u; i++)
            if (data[k * 512u + i] != fake_byte(lun, lba + k, i))
                return 0;
    return 1;
}

static void run(unsigned speed, int async)
{
    memset(&F, 0, sizeof F);
    luns[0] = (struct usbmsc_lun){ "AP30 INTERNAL", 442368, 1, f_read, (void *)0 };
    luns[1] = (struct usbmsc_lun){ "AP30 MICROSD", 1000, 1, f_read, (void *)1 };
    fake_m = &m;
    usbmsc_init(&m, fake_io_for((unsigned)async), luns, 2, "0123456789AB");
    CHECK(usbmsc_buffers(&m, fake_buf) == 0);
    usbmsc_reset(&m);
    usbmsc_enum_done(&m, speed);
    unsigned mps = speed ? 64u : 512u;

    /* chapter 9 */
    setup(0x80, 6, 0x0100, 0, 64);
    CHECK(F.ep0_len == 18 && F.ep0[0] == 18 && F.ep0[1] == 1 && F.ep0[7] == 64);
    setup(0x80, 6, 0x0100, 0, 8);
    CHECK(F.ep0_len == 8);                       /* cut to wLength */
    setup(0x00, 5, 7, 0, 0);
    CHECK(F.address == 7 && F.status_count == 1);
    setup(0x80, 6, 0x0200, 0, 255);
    CHECK(F.ep0_len == 32 && F.ep0[1] == 2 && F.ep0[2] == 32 && F.ep0[9 + 5] == 0x08 && F.ep0[9 + 6] == 0x06 &&
          F.ep0[9 + 7] == 0x50 && (unsigned)(F.ep0[22] | F.ep0[23] << 8) == mps);
    setup(0x80, 6, 0x0700, 0, 255);              /* other-speed configuration: the other packet size */
    CHECK(F.ep0_len == 32 && F.ep0[1] == 7 && (unsigned)(F.ep0[22] | F.ep0[23] << 8) == (speed ? 512u : 64u));
    setup(0x80, 6, 0x0600, 0, 10);
    CHECK(F.ep0_len == 10 && F.ep0[1] == 6);
    setup(0x80, 6, 0x0303, 0x0409, 255);
    CHECK(F.ep0_len == 26 && F.ep0[2] == '0' && F.ep0[24] == 'B');
    setup(0x80, 6, 0x0309, 0x0409, 255);
    CHECK(F.ep0_stalls == 1);
    setup(0x80, 6, 0x2200, 0, 255);              /* an unknown descriptor */
    CHECK(F.ep0_stalls == 1);
    setup(0x00, 9, 2, 0, 0);                     /* no configuration 2 */
    CHECK(F.ep0_stalls == 1);
    setup(0x00, 9, 1, 0, 0);
    CHECK(F.status_count == 1 && F.mps[0] == mps && F.mps[1] == mps && F.out_armed);
    setup(0x80, 8, 0, 0, 1);
    CHECK(F.ep0_len == 1 && F.ep0[0] == 1);
    setup(0xA1, 0xFE, 0, 0, 1);                  /* GET MAX LUN */
    CHECK(F.ep0_len == 1 && F.ep0[0] == 1);
    setup(0xA1, 0xFE, 0, 1, 1);                  /* wrong interface */
    CHECK(F.ep0_stalls == 1);

    /* SCSI over BOT */
    uint8_t cdb[16], k, a;
    uint8_t inq[6] = { 0x12, 0, 0, 0, 36, 0 };
    CHECK(cmd(0, inq, 6, 36, 1, 0) == 0 && data_len == 36 && !memcmp(data + 8, "MUNIX   AP30 INTERNAL   ", 24));
    inq[4] = 255;                                /* Hi > Di, not a multiple of the packet: a short packet ends it */
    CHECK(cmd(0, inq, 6, 255, 1, 0) == 0 && data_len == 36 && residue == 219 && !stalled_seen);
    uint8_t cap[10] = { 0x25 };
    CHECK(cmd(1, cap, 10, 8, 1, 0) == 0 && data_len == 8 && data[2] == 0x03 && data[3] == 0xE7 && data[6] == 2);
    uint8_t ms[6] = { 0x1A, 0, 0x3F, 0, 192, 0 };
    CHECK(cmd(1, ms, 6, 192, 1, 0) == 0 && data_len == 4 && (data[2] & 0x80));
    uint8_t tur[6] = { 0 };
    CHECK(cmd(1, tur, 6, 0, 1, 0) == 0);
    /* READ(10): across a refill (32 blocks per storage read) and the last block */
    read10(cdb, 3, 100);
    CHECK(cmd(1, cdb, 10, 100 * 512, 1, 0) == 0 && data_len == 100 * 512 && residue == 0 && pattern_ok(1, 3, 100));
    read10(cdb, 999, 1);
    CHECK(cmd(1, cdb, 10, 512, 1, 0) == 0 && pattern_ok(1, 999, 1));
    read10(cdb, 999, 2);                         /* past the end */
    CHECK(cmd(1, cdb, 10, 1024, 1, 0) == 1);
    CHECK(sense(1, &k, &a) == 0 && k == 5 && a == 0x21);
    /* Hi > Di as a multiple of the packet size: data, then a STALL, then the CSW (BOT case 5) */
    read10(cdb, 0, 2);
    CHECK(cmd(0, cdb, 10, 4096, 1, 0) == 0 && data_len == 1024 && residue == 3072 && stalled_seen);
    /* Hi < Di: the host's length, phase error (case 7) */
    read10(cdb, 0, 4);
    CHECK(cmd(0, cdb, 10, 1024, 1, 0) == 2 && data_len == 1024);
    /* a storage error in the middle: the data ends with a STALL, status 1, MEDIUM ERROR */
    F.read_fail_at = F.reads + 2u;
    read10(cdb, 0, 2u * USBMSC_CHUNK);           /* the second chunk's read fails: one chunk arrives */
    CHECK(cmd(0, cdb, 10, 2u * USBMSC_CHUNK * 512u, 1, 0) == 1 && data_len == USBMSC_CHUNK * 512u && stalled_seen);
    CHECK(sense(0, &k, &a) == 0 && k == 3 && a == 0x11);
    /* writes: refused, data taken and dropped, the whole length as residue */
    static uint8_t wdata[4096];
    uint8_t w10[10] = { 0x2A, 0, 0, 0, 0, 0, 0, 0, 8, 0 };
    CHECK(cmd(0, w10, 10, 4096, 0, wdata) == 1 && residue == 4096);
    CHECK(sense(0, &k, &a) == 0 && k == 7 && a == 0x27);
    uint8_t unk[6] = { 0xC7 };
    CHECK(cmd(0, unk, 6, 0, 1, 0) == 1);
    CHECK(sense(0, &k, &a) == 0 && k == 5 && a == 0x20);
    /* the device has data for a host that expects to send (case 10): phase error */
    read10(cdb, 0, 1);
    CHECK(cmd(0, cdb, 10, 512, 0, wdata) == 2 && stalled_seen);
    /* a FIFO without space: the packet goes out on the retry */
    F.fifo_full = 3;
    read10(cdb, 5, 3);
    CHECK(cmd(1, cdb, 10, 3 * 512, 1, 0) == 0 && pattern_ok(1, 5, 3));
    /* a card swap: UNIT ATTENTION once, then NOT READY while it is out, then the new card */
    usbmsc_media_changed(&m, 1);
    CHECK(cmd(1, tur, 6, 0, 1, 0) == 1);
    CHECK(sense(1, &k, &a) == 0 && k == 6 && a == 0x28);
    luns[1].present = 0;
    CHECK(cmd(1, tur, 6, 0, 1, 0) == 1);
    CHECK(sense(1, &k, &a) == 0 && k == 2 && a == 0x3A);
    luns[1].present = 1;
    CHECK(cmd(1, tur, 6, 0, 1, 0) == 0);
    /* an invalid CBW: both pipes stall, CLEAR_FEATURE does not help, the Bulk-Only reset does */
    uint8_t bad[31] = { 'X' };
    F.out_armed = 0;
    usbmsc_out(&m, 1, bad, 31);
    CHECK(F.stalled_in && F.stalled_out);
    setup(0x02, 1, 0, 0x81, 0);
    CHECK(F.stalled_in);
    F.in_queued = 1;                             /* a packet left over from before: the reset must drop it */
    setup(0x21, 0xFF, 0, 0, 0);
    CHECK(F.status_count == 1 && !F.stalled_in && !F.stalled_out && !F.in_queued && F.out_armed);
    CHECK(cmd(0, tur, 6, 0, 1, 0) == 0);
    /* LUN out of range: an invalid CBW too */
    uint8_t c[31] = { 0x55, 0x53, 0x42, 0x43 };
    c[13] = 2; c[14] = 6;
    F.out_armed = 0;
    usbmsc_out(&m, 1, c, 31);
    CHECK(F.stalled_in && F.stalled_out);
    setup(0x21, 0xFF, 0, 0, 0);
    /* the vendor reboot: answered, then the flag */
    uint8_t vr[10] = { 0xFF, 0xE0, 0xFF, 0xFF, 0xFF, 0xFE, 0, 1 };
    CHECK(cmd(0, vr, 10, 0, 1, 0) == 0 && m.reboot_loader);
    m.reboot_loader = 0;
    uint8_t mr[10] = { 0xFF, 0xE0, 0xFF, 0xFF, 0xFF, 0xFE, 0, 0 };   /* MaskROM: refused */
    CHECK(cmd(0, mr, 10, 0, 1, 0) == 1 && !m.reboot_loader);
    /* a bus reset closes everything */
    usbmsc_reset(&m);
    CHECK(!F.mps[0] && !F.mps[1] && m.config == 0);
}

/* the transfer buffers lent to somebody else: a command waits for them, and nothing touches them meanwhile */
static void cbw_raw(uint8_t *c, uint32_t lba, uint16_t n)
{
    memset(c, 0, 31);
    memcpy(c, "USBC\x11\x22\x33\x44", 8);
    c[8] = (uint8_t)(n * 512u); c[9] = (uint8_t)((n * 512u) >> 8); c[10] = (uint8_t)((n * 512u) >> 16);
    c[12] = 0x80; c[14] = 10;
    read10(c + 15, lba, n);
}
static void lent(int mode)
{
    memset(&F, 0, sizeof F);
    luns[0] = (struct usbmsc_lun){ "AP30 INTERNAL", 442368, 1, f_read, (void *)0 };
    luns[1] = (struct usbmsc_lun){ "AP30 MICROSD", 1000, 1, f_read, (void *)1 };
    fake_m = &m;
    usbmsc_init(&m, fake_io_for((unsigned)mode), luns, 2, "0123456789AB");
    usbmsc_reset(&m);
    usbmsc_enum_done(&m, 0);
    setup(0x00, 9, 1, 0, 0);                     /* configured without buffers: chapter 9 needs none */
    CHECK(F.out_armed && m.config == 1 && F.wants == 0);
    memset(fake_buf, 0x5A, sizeof fake_buf);
    uint8_t c[31];
    cbw_raw(c, 40, 3);
    F.out_armed = 0;
    usbmsc_out(&m, 1, c, 31);
    CHECK(F.wants == 1 && !F.in_queued && !F.reads && !F.rq_pending && !F.stalled_in && !F.stalled_out);
    CHECK(usbmsc_buffers(&m, 0) == -1);          /* a command waits */
    unsigned same = 1;
    for (unsigned i = 0; i < sizeof fake_buf; i++) same &= ((uint8_t *)fake_buf)[i] == 0x5Au;
    CHECK(same);
    CHECK(usbmsc_buffers(&m, fake_buf) == 0);    /* given back: the command runs, with its own tag */
    CHECK(usbmsc_buffers(&m, 0) == -1 && m.buf);
    uint32_t got = 0;
    for (int g = 0; g < 1000 && m.state != MSC_CSW; g++) {
        if (!F.in_queued) { if (!usbmsc_retry(&m) && !fake_complete()) break; continue; }
        for (unsigned i = 0; i < F.in_len; i++, got++) if (F.in[i] != fake_byte(0, 40u + got / 512u, got % 512u)) same = 0;
        F.in_queued = 0;
        usbmsc_in_done(&m, 1);
    }
    CHECK(same && got == 1536u && F.in_len == 13 && !memcmp(F.in, "USBS\x11\x22\x33\x44", 8) && F.in[12] == 0);
    F.in_queued = 0;
    usbmsc_in_done(&m, 1);
    while (fake_complete()) ;
    CHECK(m.state == MSC_IDLE && usbmsc_buffers(&m, 0) == 0 && !m.buf);

    /* the host gives up on the waiting command: a Bulk-Only reset, or the bus: it does not come back later */
    F.out_armed = 0;
    usbmsc_out(&m, 1, c, 31);
    CHECK(F.wants == 2);
    setup(0x21, 0xFF, 0, 0, 0);
    CHECK(!m.have_pending && usbmsc_buffers(&m, 0) == 0);
    unsigned reads = F.reads;
    CHECK(usbmsc_buffers(&m, fake_buf) == 0 && !F.in_queued && F.reads == reads && !F.rq_pending);
    CHECK(usbmsc_buffers(&m, 0) == 0);
    usbmsc_out(&m, 1, c, 31);
    usbmsc_reset(&m);
    CHECK(usbmsc_buffers(&m, fake_buf) == 0 && !F.in_queued && F.reads == reads && !F.rq_pending && m.state == MSC_OFF);
}

int main(void)
{
    for (int mode = 0; mode < 4; mode++) {       /* bit 0 asynchronous reads, bit 1 multi-packet IN */
        lent(mode);
        run(0, mode);                            /* high speed, 512-byte packets */
        run(1, mode);                            /* full speed, 64-byte packets */
    }
    printf("ok %d\n", checks);
    return 0;
}
