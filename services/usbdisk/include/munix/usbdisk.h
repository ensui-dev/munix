/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * USB storage mode: with USB power the device shows up on a computer as read-only disks (writes fail as
 * write-protected). The firmware reads the same media meanwhile: readers only, so nothing has to stop. A charger never
 * takes the transfer buffers. The Rockchip vendor command asks for the boot loader's USB mode.
 */
#ifndef MUNIX_USBDISK_H
#define MUNIX_USBDISK_H

#include <stdint.h>
#include "munix/usbmsc.h"
#include "munix/lend.h"

struct usbdisk_conf {
    struct usbmsc_lun *luns;                     /* present and blocks as they are at the start; read() is called in the
                                                    reader's task */
    int nluns;                                   /* at most USBDISK_LUNS */
    const char *serial;                          /* 12 or more hex digits (BOT 4.1.1) */
    /* in the USB task; any may be NULL. up 1: called before the device starts (the core must not run slower from here
       on); up 0: after it stopped. computer: one has configured it */
    void (*state)(int up, int computer);
    void (*loader)(void);                        /* the computer's command: the boot loader, please. Return at once; end and save
                                                    everything in a task of your own, then call usbdisk_loader(). Not done after
                                                    USBDISK_LOADER_MS: it goes there without. NULL: at once */
    void (*log)(const char *text);
    struct lend *bufs;                           /* the two transfer buffers: USBMSC_BUF_BYTES, word-aligned. This side is the
                                                    owner and sets tell; another part may borrow them (munix/lend.h) */
};
#define USBDISK_LUNS 4
#define USBDISK_LOADER_MS 10000u

void usbdisk_start(const struct usbdisk_conf *c);        /* from a task; c stays */
void usbdisk_media(unsigned lun, uint32_t blocks);       /* a medium came, changed or went (0 blocks); any task */
uint32_t usbdisk_more(void);                             /* in a disk's read(): the blocks that this command reads after these */
void usbdisk_stop(void);                                 /* before the power goes: off the bus */
/* the one way into the boot loader's USB mode; any task, and it returns: the USB task does it. lit: a picture is up that says so,
   and its light stays on; 0: a dark screen. No USB power any more: a plain restart, as the loader would hang there */
void usbdisk_loader(int lit);

#endif
