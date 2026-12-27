/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The AP30's Bluetooth module (MUNIX specs peripherals.md § 3): a chip of its own that does the radio and the codec and
 * takes the DAC's analog output. The host talks to it in short ASCII frames at 115200 baud. A frame has no checksum and
 * no terminator: it ends where the line falls idle, so this file is given what came between two pauses.
 *
 * Everything runs in one task: bt_rx() with a burst, bt_tick() about every 100 ms, and the calls below. Nothing waits.
 * What the module does is known from the stock firmware's side only, not yet from the module itself (T20).
 */
#ifndef MUNIX_BT_H
#define MUNIX_BT_H

#include <stdint.h>

#define BT_NAME 32u                              /* UTF-8 with its end, as stock keeps it */
#define BT_FOUND_MAX 6u
#define BT_BURST 128u

enum bt_state { BT_OFF, BT_RESET, BT_STARTING, BT_IDLE, BT_SCANNING, BT_CONNECTING, BT_CONNECTED, BT_LEAVING };
enum bt_fail { BT_F_NONE, BT_F_SILENT /* the module never got ready */, BT_F_SCAN, BT_F_CONNECT, BT_F_TIMEOUT, BT_F_LOST };
enum bt_key { BT_K_PLAY = 1, BT_K_NEXT, BT_K_PREV };

struct bt_dev { uint8_t addr[6]; char name[BT_NAME]; };

struct bt_ops {
    void (*power)(int on);                       /* on: the UART set up, then the power pin; off: all three pins low */
    void (*send)(const uint8_t *b, uint32_t n);  /* n <= 10 */
    void (*changed)(void);                       /* state, fail, the device or the list */
    void (*key)(unsigned k);                     /* BT_K_*: a key of the headphones */
};

struct bt {
    const struct bt_ops *ops;
    uint8_t state, fail, nfound, playing;
    uint8_t want;                                /* the module is ready: connect to dev (else stay idle) */
    uint8_t stay;                                /* the image: its Bluetooth screen is open, don't switch off for want of a device */
    uint8_t tries, unanswered;
    uint32_t since, polled;                      /* ms: the state's start, the last poll */
    struct bt_dev dev;                           /* connected to, or being connected to */
    struct bt_dev found[BT_FOUND_MAX];
    uint32_t bad;                                /* bursts or parts of one that were not understood */
};

void bt_init(struct bt *b, const struct bt_ops *ops);
/* last: the device to connect to once the module is ready, or NULL */
void bt_on(struct bt *b, const struct bt_dev *last, uint32_t now);
void bt_off(struct bt *b);
int bt_scan(struct bt *b, uint32_t now);         /* these: 0, or -1 in a state where it makes no sense */
int bt_scan_stop(struct bt *b, uint32_t now);
int bt_connect(struct bt *b, const struct bt_dev *d, uint32_t now);
int bt_disconnect(struct bt *b, uint32_t now);
void bt_playing(struct bt *b, int on);           /* the music runs / is paused: the module streams or rests */
void bt_rx(struct bt *b, const uint8_t *p, uint32_t n, uint32_t now);
void bt_tick(struct bt *b, uint32_t now);

#endif
