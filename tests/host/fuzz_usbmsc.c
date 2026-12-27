/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer target for the USB mass-storage class (services/usb/msc.c): the input is a stream of events a host and
 * the controller could produce, in any order: SETUP packets, OUT packets of any length, IN completions, bus resets,
 * enumeration at either speed, media changes, a full FIFO, a failing storage read. The fake controller
 * (usbmsc_fake.h) traps on any broken invariant: an oversized or overlapping IN packet, a read outside a LUN.
 */
#include <stdint.h>
#include <stddef.h>
#include "munix/usbmsc.h"
#include "usbmsc_fake.h"

void fake_fail(const char *f, int line) { (void)f; (void)line; __builtin_trap(); }

static struct usbmsc m;

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    static struct usbmsc_lun luns[2];
    memset(&F, 0, sizeof F);
    luns[0] = (struct usbmsc_lun){ "A", 4096, 1, f_read, (void *)0 };
    luns[1] = (struct usbmsc_lun){ "B", 70, 1, f_read, (void *)1 };
    fake_m = &m;
    usbmsc_init(&m, fake_io_for(n ? d[0] : 0u), luns, 2, "0123456789AB");
    if (!(n && d[0] & 4u)) (void)usbmsc_buffers(&m, fake_buf);
    usbmsc_enum_done(&m, 0);
    size_t i = 0;
    while (i < n) {
        uint8_t op = d[i++];
        switch (op % 10u) {
        case 0:                                  /* SETUP */
            if (n - i < 8) return 0;
            usbmsc_setup(&m, d + i);
            i += 8;
            break;
        case 1: case 2: case 3: {                /* an OUT packet: a mutated CBW most of the time */
            if (n - i < 1) return 0;
            unsigned len = d[i++];
            if (op & 0x10u) len = 31;
            if (len > F.mps[0] && F.mps[0]) len = F.mps[0];
            if (n - i < len) return 0;
            if (F.out_armed && !F.stalled_out) {
                F.out_armed = 0;
                usbmsc_out(&m, 1, d + i, len);
            }
            i += len;
            break;
        }
        case 4: case 5: case 6:                  /* the host takes the queued IN packet */
            if (F.in_queued && !F.stalled_in) {
                F.in_queued = 0;
                usbmsc_in_done(&m, 1);
            }
            break;
        case 7:
            if (op & 0x80u) { usbmsc_reset(&m); usbmsc_enum_done(&m, op & 0x40u ? 1u : 0u); }
            else usbmsc_media_changed(&m, op & 1u);
            break;
        case 8:
            if (op & 0x40u) (void)usbmsc_buffers(&m, m.buf ? 0 : fake_buf);   /* lent, given back */
            else if (op & 0x80u) luns[1].present = !luns[1].present;
            else F.fifo_full = op & 3u;
            (void)usbmsc_retry(&m);
            break;
        case 9:
            if (op & 0x20u) (void)fake_complete();          /* the storage task finishes a fill */
            else F.read_fail_at = F.reads + 1u + (op >> 6);
            break;
        }
    }
    return 0;
}
