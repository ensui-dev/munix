/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * USB storage mode: with USB power the device shows up on a computer as read-only disks (writes fail as
 * write-protected). The firmware reads the same media meanwhile: readers only, so nothing has to stop. A charger never
 * takes the transfer buffers. The Rockchip vendor command reboots into the loader's USB mode.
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
    void (*before_loader)(int dark);             /* the reboot into loader mode: 0 end apps and sound, 1 the light goes */
    void (*log)(const char *text);
    struct lend *bufs;                           /* the two transfer buffers: USBMSC_BUF_BYTES, word-aligned. This side is the
                                                    owner and sets tell; another part may borrow them (munix/lend.h) */
};
#define USBDISK_LUNS 4

void usbdisk_start(const struct usbdisk_conf *c);        /* from a task; c stays */
void usbdisk_media(unsigned lun, uint32_t blocks);       /* a medium came, changed or went (0 blocks); any task */
uint32_t usbdisk_more(void);                             /* in a disk's read(): the blocks that this command reads after these */
void usbdisk_stop(void);                                 /* before the power goes: off the bus */

#endif
