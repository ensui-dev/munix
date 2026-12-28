/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* USB storage mode: munix/usbdisk.h. The class state and the transfer buffers are read into by PIO (dma_dst). */
#include "config.h"
#include "munix/usbdisk.h"
#include "munix/kernel.h"
#include "munix/board.h"
#include "munix/rk_usbd.h"
#include "rknanod/pmu.h"

#define MS K_TICKS_PER_MS
#define BIT_USB       1u
#define BIT_READ_REQ  1u                         /* to the reader */
#define BIT_READ_DONE 4u                         /* to the USB task */
#define BIT_BUFS      8u                         /* to the USB task: its lent buffers are back */
#define VBUS_STABLE_MS 100u                      /* the host debounces 100 ms itself (USB 2.0 7.1.7.3) */
#define STACK_WORDS 256u
#define MSC_BUFS 0x400u                          /* the state, then the two transfer buffers */

static struct usbmsc *const mscp = (struct usbmsc *)CFG_BUF_USBDISK_MSC_BASE;
#define msc (*mscp)
_Static_assert(sizeof(struct usbmsc) <= MSC_BUFS && MSC_BUFS + USBMSC_BUF_BYTES <= CFG_BUF_USBDISK_MSC_SIZE, "msc buffer");
_Static_assert(CFG_BUF_USBDISK_STACKS_SIZE >= 2u * STACK_WORDS * 4u, "USB stacks");

static const struct usbdisk_conf *conf;
static struct k_task t_usb, t_rd;
static volatile int up;
static void bufs_back(void) { k_signal(&t_usb, BIT_BUFS); }
static struct lend bufs = { (void *)(CFG_BUF_USBDISK_MSC_BASE + MSC_BUFS), USBMSC_BUF_BYTES, bufs_back, 0, 0, 0 };
static uint8_t bufs_want;                        /* a command of the computer waits for them (USB task only) */
static void buf_want(void) { bufs_want = 1; }
static volatile struct { uint32_t blocks; uint8_t changed; } media[USBDISK_LUNS];

static volatile struct { unsigned lun; uint32_t lba, n; void *buf; int err; } rq;
static int read_start(unsigned lun, uint32_t lba, uint32_t n, void *buf)
{
    rq.lun = lun; rq.lba = lba; rq.n = n; rq.buf = buf;
    k_signal(&t_rd, BIT_READ_REQ);
    return 0;
}
static const struct usbmsc_io io = {
    rk_usbd_ep0_in, rk_usbd_ep0_status, rk_usbd_ep0_stall, rk_usbd_set_address, rk_usbd_ep_open,
    rk_usbd_ep_close_all, rk_usbd_ep_write, rk_usbd_ep_arm, rk_usbd_ep_stall, rk_usbd_ep_stalled, rk_usbd_ep_flush,
    read_start, USBMSC_CHUNK * 512u, buf_want,
};
static const struct usbd_ops ops = {
    usbmsc_reset, usbmsc_enum_done, usbmsc_setup, usbmsc_out, usbmsc_in_done, usbmsc_suspend,
};

/* the reader fills one transfer buffer while the USB task sends the other (M13a U3) */
static void rd_entry(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_READ_REQ, K_FOREVER, &got);
        const struct usbmsc_lun *l = rq.lun < (unsigned)conf->nluns ? &conf->luns[rq.lun] : 0;
        rq.err = l && l->present ? l->read(l->ctx, rq.lba, rq.n, rq.buf) : -1;
        k_signal(&t_usb, BIT_READ_DONE);
    }
}

static void say(const char *s) { if (conf->log) conf->log(s); }
static void tell(int u, int computer) { if (conf->state) conf->state(u, computer); }

static void reboot_to_loader(void)
{
    say("REBOOT TO LOADER: LEAVE THE CABLE IN");
    if (conf->before_loader) conf->before_loader(0);
    k_sleep(400u * MS);                          /* the host has the CSW */
    rk_usbd_stop();
    if (conf->before_loader) conf->before_loader(1);
    board_backlight(0);                          /* black screen: the cue, as stock (and the PWM stopped) */
    k_sleep(50u * MS);
    rk_reboot(PMU_MARK_LOADER_REQ);              /* clocks, resets and the PHY back to reset values first */
}

static void usb_entry(void *arg)
{
    (void)arg;
    usbmsc_init(&msc, &io, conf->luns, conf->nluns, conf->serial);
    int vbus = 0, computer = 0;
    uint32_t vbus_since = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_USB | BIT_READ_DONE | BIT_BUFS, (up ? (msc.retry ? 2u : 20u) : 200u) * MS, &got);
        uint32_t t = (uint32_t)(k_now() / MS);
        if (got & BIT_USB) rk_usbd_service();
        if (got & BIT_READ_DONE) usbmsc_read_done(&msc, rq.err);
        if (bufs_want) {                         /* now, or once BIT_BUFS says that the borrower has let go */
            void *p = lend_own(&bufs);
            if (p) { bufs_want = 0; (void)usbmsc_buffers(&msc, p); }
        } else if (!up && msc.buf && usbmsc_buffers(&msc, 0) == 0) lend_free(&bufs);
        for (unsigned i = 0; i < (unsigned)conf->nluns; i++) {
            if (!media[i].changed) continue;     /* UNIT ATTENTION, medium changed */
            media[i].changed = 0;                /* (first: one that comes meanwhile is seen in the next round) */
            conf->luns[i].blocks = media[i].blocks;
            conf->luns[i].present = conf->luns[i].blocks != 0u;
            if (up) usbmsc_media_changed(&msc, i);
        }
        if (up) (void)usbmsc_retry(&msc);
        if (msc.reboot_loader && msc.state == MSC_IDLE) reboot_to_loader();
        int v = rk_usbd_vbus();
        if (v != vbus) { vbus = v; vbus_since = t; }
        if (vbus && !up && t - vbus_since >= VBUS_STABLE_MS) {
            up = 1;
            tell(1, 0);
            rk_usbd_start(&ops, &msc, &t_usb, BIT_USB);
            say("USB CONNECT");
        } else if (!vbus && up) {
            rk_usbd_stop();
            msc.config = 0;                      /* not usbmsc_reset(): the controller's clock is off now */
            msc.state = MSC_OFF;
            msc.have_pending = 0;
            if (bufs_want) { bufs_want = 0; lend_free(&bufs); }
            up = 0;
            computer = 0;
            tell(0, 0);
            say("USB DISCONNECT");
        }
        if (up && !!msc.config != computer) { computer = !computer; tell(1, computer); }
    }
}

/* the stacks are in PMU-SRAM: neither runs a hot loop */
static const struct k_task_def usb_def = { "usb", usb_entry, 0, (uint32_t *)CFG_BUF_USBDISK_STACKS_BASE, STACK_WORDS, 15 };
static const struct k_task_def rd_def = { "usbrd", rd_entry, 0, (uint32_t *)CFG_BUF_USBDISK_STACKS_BASE + STACK_WORDS,
                                          STACK_WORDS, 12 };

void usbdisk_start(const struct usbdisk_conf *c)
{
    if (c->nluns > USBDISK_LUNS) return;
    conf = c;
    for (uint32_t i = 0; i < sizeof(struct usbmsc) / 4u; i++) ((volatile uint32_t *)mscp)[i] = 0;    /* PMU-SRAM is
                                                    not zeroed at boot */
    k_task_create(&t_rd, &rd_def);
    k_task_create(&t_usb, &usb_def);
}

void usbdisk_media(unsigned lun, uint32_t blocks)
{
    if (lun >= USBDISK_LUNS) return;
    media[lun].blocks = blocks;
    media[lun].changed = 1;
}

void usbdisk_stop(void) { if (up) rk_usbd_stop(); }
struct lend *usbdisk_buffer(void) { return &bufs; }
