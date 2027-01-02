/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's USB storage mode: LUN 0 the internal user volume, LUN 1 the microSD (services/usbdisk). */
#include "munix/hooks.h"
#include "munix/usbdisk.h"
#include "ap30_player.h"
#include "ap30_workram.h"

static int rd(void *ctx, uint32_t lba, uint32_t n, void *buf) { return ap30_vol_read((unsigned)(uintptr_t)ctx, lba, n, buf, usbdisk_more()); }
static struct usbmsc_lun luns[2] = {
    { "AP30 INTERNAL", 0, 0, rd, (void *)AP30_VOL_INTERNAL },
    { "AP30 MICROSD", 0, 0, rd, (void *)AP30_VOL_CARD },
};
static char serial[13];
static void make_serial(void)                    /* 12 hex digits from the internal flash's CID (BOT 4.1.1) */
{
    uint32_t h = 0x811C9DC5u, g = 0x01000193u;
    for (unsigned i = 0; i < 4u; i++)
        for (unsigned b = 0; b < 4u; b++) {
            uint8_t v = (uint8_t)(ap30_flash_cid()[i] >> (8u * b));
            h = (h ^ v) * 0x01000193u;
            g = (g ^ v) * 0x811C9DC5u;
        }
    static const char hx[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < 8u; i++) serial[i] = hx[(h >> (28u - 4u * i)) & 15u];
    for (unsigned i = 0; i < 4u; i++) serial[8u + i] = hx[(g >> (12u - 4u * i)) & 15u];
}

static struct usbdisk_conf conf = { luns, 2, serial, ap30_usb_state, ap30_loader, ap30_log, 0 };
_Static_assert(AP30_WORKRAM_BYTES >= USBMSC_BUF_BYTES, "the transfer buffers");

static uint32_t seen;
static void tick(void *ctx, uint32_t t_ms)       /* a card swap: LUN 1 follows */
{
    (void)ctx; (void)t_ms;
    uint32_t n = ap30_card_changes();
    if (n == seen) return;
    seen = n;
    usbdisk_media(1, ap30_vol_blocks(AP30_VOL_CARD));
}
static void off(void *ctx) { (void)ctx; usbdisk_stop(); }
static struct svc_hook hook = { .tick = tick, .off = off };

static SVC_ONCE void start(void)
{
    make_serial();
    seen = ap30_card_changes();
    for (unsigned v = 0; v < 2u; v++) { luns[v].blocks = ap30_vol_blocks(v); luns[v].present = luns[v].blocks != 0u; }
    hooks_add(&hook);
    ap30_loader_way(usbdisk_loader);
    conf.bufs = ap30_workram();
    usbdisk_start(&conf);
}
SVC_PART(usb, PART_READY, start);
