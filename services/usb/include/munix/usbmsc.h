/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * USB mass-storage device, read-only (M13a): the device's descriptors and standard requests (USB 2.0 ch 9), the
 * Bulk-Only Transport (USB Mass Storage Class Bulk-Only Transport 1.0) and the SCSI commands a host needs for a
 * read-only disk (SPC / SBC: INQUIRY, TEST UNIT READY, REQUEST SENSE, READ CAPACITY, READ FORMAT CAPACITIES,
 * MODE SENSE with the write-protect bit, READ(10)). Every write command fails with DATA PROTECT; its data is taken
 * and dropped. Plus the Rockchip vendor command that reboots into loader USB mode (MUNIX specs peripherals.md
 * § 2.3): it only sets a flag, the caller reboots after the status has gone.
 *
 * Hardware-free: the controller is reached through struct usbmsc_io (rk_usbd_* on the device, a fake in the host
 * tests); the callbacks of struct usbd_ops map onto usbmsc_* below. Everything runs in one task. The CBW and every
 * CDB come from the host and are untrusted: lengths and block ranges are checked before use.
 */
#ifndef MUNIX_USBMSC_H
#define MUNIX_USBMSC_H

#include <stdint.h>

#define USBMSC_MAX_LUN   4u
/* sectors read from storage at a time, and the size of each of the two transfer buffers: the image option
   service-usb-msc.chunk_sectors (default 32 = 16 KiB; design_review U8: the card reads 55 % faster in 64 KiB pieces
   [AP30 T11]). The host tests build it both ways. */
#if defined(__has_include)
#if __has_include("config.h")
#include "config.h"
#endif
#endif
#ifndef USBMSC_CHUNK
#ifdef CFG_SERVICE_USB_MSC_CHUNK_SECTORS
#define USBMSC_CHUNK     ((unsigned)CFG_SERVICE_USB_MSC_CHUNK_SECTORS)
#else
#define USBMSC_CHUNK     32u
#endif
#endif
#define USBMSC_EP_IN     0x81u
#define USBMSC_EP_OUT    0x01u

struct usbmsc_io {
    void (*ep0_in)(const void *data, unsigned len);
    void (*ep0_status)(void);
    void (*ep0_stall)(void);
    void (*set_address)(unsigned addr);
    void (*ep_open)(unsigned ep_addr, unsigned type, unsigned mps);
    void (*ep_close_all)(void);
    int (*ep_write)(unsigned ep, const void *data, unsigned len);
    void (*ep_arm)(unsigned ep);
    void (*ep_stall)(unsigned ep_addr, int on);
    int (*ep_stalled)(unsigned ep_addr);
    void (*ep_flush)(unsigned ep_addr);         /* drop a queued IN packet (Bulk-Only reset) */
    /* optional: start filling buf with n blocks of lun from lba in another task; it ends with usbmsc_read_done()
       in the owner task. NULL: the LUN's read callback, synchronously. 0 = started. */
    int (*read_start)(unsigned lun, uint32_t lba, uint32_t n, void *buf);
    /* most bytes one ep_write may take (a multi-packet transfer; the buffer stays untouched until in_done);
       0 = one packet. Data is passed in whole packets except at the end of the data phase. */
    unsigned max_in;
    /* optional: a command came while the class has no transfer buffers (usbmsc_buffers): whoever borrowed them is to
       give them back. The command waits; the host sees a slow device, not an error. Called for each such command. */
    void (*buf_want)(void);
};

struct usbmsc_lun {
    const char *product;                         /* INQUIRY product, up to 16 characters */
    uint32_t blocks;                             /* 512-byte blocks */
    int present;
    int (*read)(void *ctx, uint32_t lba, uint32_t n, void *buf);   /* 0 = ok; buf 4-byte aligned */
    void *ctx;
};

struct usbmsc_stats {
    uint32_t cbws, bad_cbws, reads, read_blocks, read_errors, writes_refused, unknown, resets, configs;
    uint8_t last_op;
};

enum { MSC_OFF, MSC_IDLE, MSC_DATA_IN, MSC_WAIT_CLEAR, MSC_DATA_OUT, MSC_CSW, MSC_NEED_RESET };

struct usbmsc {
    const struct usbmsc_io *io;
    struct usbmsc_lun *lun;
    unsigned nlun;
    uint8_t speed, config, state, reboot_loader;
    uint16_t mps;
    char serial[13];                             /* 12 upper-case hex digits (BOT 4.1.1) */
    /* the command in progress */
    uint32_t tag, host_len, done, residue;
    uint8_t status, host_in, cur_lun;
    uint8_t sense_key, asc, ascq;
    uint8_t sense[USBMSC_MAX_LUN][3];
    /* data phase IN: from buf[cur] at buf_pos; a READ fills the buffers as it goes (two, one fill at a time) */
    uint32_t buf_pos, data_left;                 /* data_left: bytes the host still gets in this phase */
    uint32_t rd_lba, rd_left;                    /* READ: next block, blocks not yet requested */
    uint32_t blen[2];                            /* bytes in each buffer */
    uint8_t bst[2], cur, fill_buf;               /* buffer states (empty / filling / full), the one sent, the one filled */
    uint8_t reading, rd_err, wait_fill, abandoned;
    uint8_t no_prefetch;                         /* experiment knob: fill only when a buffer runs dry (no overlap) */
    uint8_t pending[31], pending_len, have_pending;   /* a CBW that came while an abandoned fill still ran */
    uint8_t stall_after;                         /* end the data phase with a STALL (BOT 6.7.2) */
    uint8_t retry;                               /* a packet found no FIFO space: usbmsc_retry() */
    uint8_t csw[13];
    uint8_t ep0[64];
    struct usbmsc_stats stats;
    uint32_t (*buf)[USBMSC_CHUNK * 128u];        /* two of them, the caller's: usbmsc_buffers(); NULL: lent out */
};
#define USBMSC_BUF_BYTES (2u * USBMSC_CHUNK * 512u)

/* serial: 12 hex digits (the caller derives them from the device), luns: up to USBMSC_MAX_LUN */
void usbmsc_init(struct usbmsc *m, const struct usbmsc_io *io, struct usbmsc_lun *luns, unsigned nlun,
                 const char *serial);
/* the two transfer buffers, USBMSC_BUF_BYTES, word-aligned: after usbmsc_init the class has none. A command that waited
   for them runs from here. NULL takes them away, to use them for something else while no computer reads: 0 = done,
   -1 = in use now (a command or a fill under way; nothing has changed). In the class's task */
int usbmsc_buffers(struct usbmsc *m, void *buf);
/* struct usbd_ops callbacks (ctx = the struct usbmsc) */
void usbmsc_reset(void *ctx);
void usbmsc_enum_done(void *ctx, unsigned speed);
void usbmsc_setup(void *ctx, const uint8_t req[8]);
void usbmsc_out(void *ctx, unsigned ep, const uint8_t *data, unsigned len);
void usbmsc_in_done(void *ctx, unsigned ep);
void usbmsc_suspend(void *ctx, int suspended);
/* send a packet that found no FIFO space; call on every wake-up (1 = there was one) */
int usbmsc_retry(struct usbmsc *m);
/* the fill started by io->read_start has ended (0 = ok) */
void usbmsc_read_done(struct usbmsc *m, int err);
/* a LUN's medium changed (card in or out): the next command reports UNIT ATTENTION / NOT READY */
void usbmsc_media_changed(struct usbmsc *m, unsigned lun);

#endif
