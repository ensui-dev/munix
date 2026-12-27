/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A fake USB device controller for services/usb/msc.c on the host (test_usbmsc.c, fuzz_usbmsc.c): records what the
 * class sends, checks the invariants every caller of the controller must keep (an IN write never larger than the
 * endpoint's max packet size, or than max_in for the multi-packet variants, and then word-aligned in whole packets, no IN packet queued before the last one completed, storage reads inside the LUN and
 * inside the transfer buffer), and serves LUN reads from a pattern.
 */
#ifndef USBMSC_FAKE_H
#define USBMSC_FAKE_H

#include <stdint.h>
#include <string.h>
#include "munix/usbmsc.h"

#define FAKE_FAIL(...) fake_fail(__FILE__, __LINE__)
void fake_fail(const char *f, int line);

static struct {
    uint8_t ep0[4096];
    unsigned ep0_len, ep0_count, status_count, ep0_stalls;
    unsigned address;
    unsigned mps[4];                             /* opened bulk endpoints */
    uint8_t in[USBMSC_CHUNK * 512u];             /* one IN write: a packet, or a multi-packet transfer */
    unsigned in_len, in_queued;                  /* an IN packet waits for in_done */
    unsigned out_armed;
    unsigned stalled_in, stalled_out;
    unsigned fifo_full;                          /* next ep_write fails */
    unsigned reads, read_fail_at;                /* fail read number read_fail_at (0 = never) */
    unsigned rq_pending, rq_lun, rq_lba, rq_n;   /* an asynchronous fill waiting to be completed */
    void *rq_buf;
    unsigned wants;                              /* calls of buf_want */
} F;
static uint32_t fake_buf[2][USBMSC_CHUNK * 128u];   /* the transfer buffers */
static void f_buf_want(void) { F.wants++; }

static void f_ep0_in(const void *d, unsigned len)
{
    if (len > sizeof F.ep0) FAKE_FAIL();
    memcpy(F.ep0, d, len);
    F.ep0_len = len;
    F.ep0_count++;
}
static void f_ep0_status(void) { F.status_count++; }
static void f_ep0_stall(void) { F.ep0_stalls++; }
static void f_set_address(unsigned a) { if (a > 127u) FAKE_FAIL(); F.address = a; }
static void f_ep_open(unsigned ep, unsigned type, unsigned mps)
{
    if (type != 2u || (mps != 64u && mps != 512u) || ((ep & 0x7Fu) != 1u)) FAKE_FAIL();
    F.mps[(ep & 0x80u) ? 1 : 0] = mps;
}
static void f_ep_close_all(void) { F.mps[0] = F.mps[1] = 0; F.in_queued = 0; F.out_armed = 0; }
static unsigned fake_max_in;                     /* the io in use: 0 or its max_in */
static int f_ep_write(unsigned ep, const void *d, unsigned len)
{
    if (ep != 1u || !F.mps[1] || F.in_queued) FAKE_FAIL();
    if (len > F.mps[1] && (len > fake_max_in || ((uintptr_t)d & 3u))) FAKE_FAIL();   /* multi-packet rules */
    if (F.fifo_full) { F.fifo_full--; return -1; }
    memcpy(F.in, d, len);
    F.in_len = len;
    F.in_queued = 1;
    return 0;
}
static void f_ep_arm(unsigned ep) { if (ep != 1u || !F.mps[0]) FAKE_FAIL(); F.out_armed = 1; }
static void f_ep_stall(unsigned ep, int on)
{
    if (ep == 0x81u) F.stalled_in = (unsigned)on;
    else if (ep == 0x01u) F.stalled_out = (unsigned)on;
    else FAKE_FAIL();
}
static void f_ep_flush(unsigned ep) { if (ep != 0x81u) FAKE_FAIL(); F.in_queued = 0; }
static int f_ep_stalled(unsigned ep) { return ep == 0x81u ? (int)F.stalled_in : ep == 0x01u ? (int)F.stalled_out : 0; }

static const struct usbmsc_io fake_io = {
    f_ep0_in, f_ep0_status, f_ep0_stall, f_set_address, f_ep_open, f_ep_close_all, f_ep_write, f_ep_arm,
    f_ep_stall, f_ep_stalled, f_ep_flush, 0, 0, f_buf_want,
};

/* LUN data: byte i of block b = (b * 7 + i + lun * 13) & 0xFF */
static uint8_t fake_byte(unsigned lun, uint32_t b, unsigned i) { return (uint8_t)(b * 7u + i + lun * 13u); }
static struct usbmsc *fake_m;
static int f_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    unsigned lun = (unsigned)(uintptr_t)ctx;
    if (!n || n > USBMSC_CHUNK || lba >= fake_m->lun[lun].blocks || n > fake_m->lun[lun].blocks - lba) FAKE_FAIL();
    if (!fake_m->buf || (buf != (void *)fake_buf[0] && buf != (void *)fake_buf[1])) FAKE_FAIL();
    if (++F.reads == F.read_fail_at) return -1;
    uint8_t *p = buf;
    for (uint32_t k = 0; k < n; k++)
        for (unsigned i = 0; i < 512u; i++)
            p[k * 512u + i] = fake_byte(lun, lba + k, i);
    return 0;
}

/* the asynchronous variant: read_start records the request; fake_complete() serves it later */
static int f_read_start(unsigned lun, uint32_t lba, uint32_t n, void *buf)
{
    if (F.rq_pending || lun > 1u) FAKE_FAIL();
    F.rq_pending = 1; F.rq_lun = lun; F.rq_lba = lba; F.rq_n = n; F.rq_buf = buf;
    return 0;
}
static int fake_complete(void)
{
    if (!F.rq_pending) return 0;
    F.rq_pending = 0;
    int e = f_read((void *)(uintptr_t)F.rq_lun, F.rq_lba, F.rq_n, F.rq_buf);
    usbmsc_read_done(fake_m, e);
    return 1;
}
static const struct usbmsc_io fake_io_async = {
    f_ep0_in, f_ep0_status, f_ep0_stall, f_set_address, f_ep_open, f_ep_close_all, f_ep_write, f_ep_arm,
    f_ep_stall, f_ep_stalled, f_ep_flush, f_read_start, 0, f_buf_want,
};
/* the same with multi-packet IN transfers (a whole 16 KiB buffer per write) */
static const struct usbmsc_io fake_io_multi = {
    f_ep0_in, f_ep0_status, f_ep0_stall, f_set_address, f_ep_open, f_ep_close_all, f_ep_write, f_ep_arm,
    f_ep_stall, f_ep_stalled, f_ep_flush, 0, USBMSC_CHUNK * 512u, f_buf_want,
};
static const struct usbmsc_io fake_io_async_multi = {
    f_ep0_in, f_ep0_status, f_ep0_stall, f_set_address, f_ep_open, f_ep_close_all, f_ep_write, f_ep_arm,
    f_ep_stall, f_ep_stalled, f_ep_flush, f_read_start, USBMSC_CHUNK * 512u, f_buf_want,
};
/* mode bit 0: asynchronous reads, bit 1: multi-packet IN */
static const struct usbmsc_io *fake_io_for(unsigned mode)
{
    static const struct usbmsc_io *const t[4] = { &fake_io, &fake_io_async, &fake_io_multi, &fake_io_async_multi };
    fake_max_in = t[mode & 3u]->max_in;
    return t[mode & 3u];
}

#endif
