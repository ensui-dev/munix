/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M13a: USB mass storage, read-only (specs peripherals.md § 2.1 attach, § 2.3 File Transfer, § 2.7 registers).
 *  - LUN 0 = the internal user volume (part 2 of the partition map: the stock firmware's LUN 0), LUN 1 = the
 *    microSD (the whole card, as the stock firmware's LUN 1); both read-only: writes fail with DATA PROTECT and
 *    the storage driver has no write path at all;
 *  - attach: VBUS stable for 0.5 s, then the controller connects; VBUS gone: disconnect, PHY off;
 *  - the microSD may come and go while attached (UNIT ATTENTION, then the new card);
 *  - the Rockchip vendor command FF E0 FFFFFFFE with a non-zero parameter reboots into loader USB mode after its
 *    status has gone (tools/usbreboot.py); the MaskROM variant is refused;
 *  - the screen shows the controller's FIFO-size and hardware-configuration registers after reset (the open
 *    question of § 2.3), the link state and the transfer counters.
 *  - experiments (docs/design_review.md): A switches the reads between overlapped (the next 64 KiB fill runs in the
 *    reader task while the USB task sends the current one) and one at a time (U3); B makes the next connect use a
 *    core reset without the three writes of unknown meaning (U7); every VBUS change is sampled for its bounce (U5).
 * Nothing is written to any storage. Leave with the 8 s Power hold, or unplug and hold Power.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/pmu.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/rk_usbd.h"
#include "munix/usbmsc.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_USB   2u
#define DMA_CH 1u

/* ---- lines / log ---------------------------------------------------------------------- */
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }

#define LOG_N 6u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static void log_msg(const char *s)
{
    uint32_t i = log_head % LOG_N, k = 0;
    for (; s[k] && k < LINE_CH; k++) logbuf[i][k] = s[k];
    logbuf[i][k] = 0;
    log_head++;
}
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }

/* ---- storage --------------------------------------------------------------------------- */
static struct sd_card card[2];                   /* [0] internal, [1] microSD */
static struct part_int0 pmap;
static int int_ok, sd_ok;

static int int_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (lba >= pmap.user_end - pmap.user || n > pmap.user_end - pmap.user - lba)
        return -1;
    return sd_read(&card[0], pmap.user + lba, n, buf);
}
static int sd_lun_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    return sd_read(&card[1], lba, n, buf);
}

static struct usbmsc_lun luns[2] = {
    { "AP30 INTERNAL", 0, 0, int_read, 0 },
    { "AP30 MICROSD", 0, 0, sd_lun_read, 0 },
};

static void identify(unsigned i, unsigned host)
{
    struct sd_card *c = &card[i];
    if (sd_identify(c, host))
        return;
    if (c->is_sd && sd_set_width4(c) == 0) {
        sd_set_clock(c, 25000000u);
        if (sd_set_high_speed(c) == 0)
            sd_set_clock(c, 50000000u);
    }
    if (i == 0) {
        static uint32_t idb[256];
        if (sd_read(c, 64, 2, idb) == 0 && part_map_int0(&pmap, (const uint8_t *)idb, (const uint8_t *)idb + 512,
                                                         c->sectors) && pmap.valid) {
            int_ok = 1;
            luns[0].blocks = pmap.user_end - pmap.user;
            luns[0].present = 1;
        }
    } else {
        sd_ok = 1;
        luns[1].blocks = c->sectors;
        luns[1].present = 1;
    }
}

/* serial: 12 hex digits from the internal flash's CID (BOT 4.1.1); shown nowhere */
static char serial[13];
static void make_serial(void)
{
    uint32_t h = 0x811C9DC5u, g = 0x01000193u;
    for (unsigned i = 0; i < 4u; i++)
        for (unsigned b = 0; b < 4u; b++) {
            uint8_t v = (uint8_t)(card[0].cid[i] >> (8u * b));
            h = (h ^ v) * 0x01000193u;
            g = (g ^ v) * 0x811C9DC5u;
        }
    static const char hx[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < 8u; i++) serial[i] = hx[(h >> (28u - 4u * i)) & 15u];
    for (unsigned i = 0; i < 4u; i++) serial[8u + i] = hx[(g >> (12u - 4u * i)) & 15u];
    serial[12] = 0;
}

/* ---- USB --------------------------------------------------------------------------------- */
static struct usbmsc *const mscp = (struct usbmsc *)CFG_BUF_M13A_MSC_BASE;
#define msc (*mscp)
#define MSC_BUFS 0x400u                          /* the state, then the two transfer buffers */
_Static_assert(sizeof(struct usbmsc) <= MSC_BUFS && MSC_BUFS + USBMSC_BUF_BYTES <= CFG_BUF_M13A_MSC_SIZE, "msc buffer");
static struct k_task t_usb, t_ui, t_rd;
#define BIT_READ_REQ  1u                         /* to the reader */
#define BIT_CARD_REQ  2u
#define BIT_READ_DONE 4u                         /* to the USB task */
#define BIT_CARD_DONE 8u

/* the reader task owns the storage: start-up identification, the fills the USB class asks for, card swaps. Its
   reads sleep while the DMA moves the data (S2), so the USB task keeps sending the other buffer meanwhile (U3). */
static volatile struct { unsigned lun; uint32_t lba, n; void *buf; int err; } rq;
static int read_start(unsigned lun, uint32_t lba, uint32_t n, void *buf)
{
    rq.lun = lun; rq.lba = lba; rq.n = n; rq.buf = buf;
    k_signal(&t_rd, BIT_READ_REQ);
    return 0;
}
static struct usbmsc_io io = {
    rk_usbd_ep0_in, rk_usbd_ep0_status, rk_usbd_ep0_stall, rk_usbd_set_address, rk_usbd_ep_open,
    rk_usbd_ep_close_all, rk_usbd_ep_write, rk_usbd_ep_arm, rk_usbd_ep_stall, rk_usbd_ep_stalled, rk_usbd_ep_flush,
    read_start, USBMSC_CHUNK * 512u, 0,
};
static volatile int card_in, card_changed;
static volatile unsigned mode_serial, mode_skip;    /* experiment keys: A = no overlap, B = minimal core reset (U7) */
static volatile unsigned mode_single;                /* Up: one packet per IN transfer, as R1 (U10) */
static const struct usbd_ops ops = {
    usbmsc_reset, usbmsc_enum_done, usbmsc_setup, usbmsc_out, usbmsc_in_done, usbmsc_suspend,
};
static volatile int vbus, usb_on, storage_done;
static volatile uint32_t kbs, kbs_max, attach_ms, vbus_edges, vbus_last;
#define VBUS_STABLE_MS 100u                      /* the host debounces 100 ms itself (USB 2.0 7.1.7.3) */
static uint32_t blocks_then, ms_then;

static void reboot_to_loader(void)
{
    log_msg("REBOOT TO LOADER: LEAVE THE CABLE IN");
    k_sleep(400u * MS);                          /* the host has the CSW; the page shows the line (250 ms redraw) */
    rk_usbd_stop();
    gpio_write(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);  /* black screen: the cue, as stock */
    k_sleep(50u * MS);
    rk_reboot(PMU_MARK_LOADER_REQ);              /* clocks, resets and the PHY back to reset values first */
}

static void rd_entry(void *arg)
{
    (void)arg;
    rk_dmac1_init();
    mshc_use_dma((int)DMA_CH);
    mshc_sleep_while_waiting(1);                 /* design_review S2 */
    identify(0, MSHC_EMMC);
    log_msg(int_ok ? "INTERNAL USER VOLUME OK" : "INTERNAL: NO MAP");
    card_in = gpio_read(BOARD_PIN_CARD_DETECT) == 0;
    if (card_in)
        identify(1, MSHC_SDMMC);
    log_msg(!card_in ? "MICROSD: NO CARD" : sd_ok ? "MICROSD OK" : "MICROSD: NO ANSWER");
    make_serial();
    storage_done = 1;
    k_signal(&t_usb, BIT_CARD_DONE);
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_READ_REQ | BIT_CARD_REQ, 200u * MS, &got);
        if (got & BIT_READ_REQ) {
            struct usbmsc_lun *l = &luns[rq.lun & 1u];
            rq.err = l->present ? l->read(l->ctx, rq.lba, rq.n, rq.buf) : -1;
            k_signal(&t_usb, BIT_READ_DONE);
        }
        int in = gpio_read(BOARD_PIN_CARD_DETECT) == 0;    /* card swaps */
        if (in != card_in) {
            card_in = in;
            if (in) {
                k_sleep(100u * MS);
                sd_ok = 0;
                identify(1, MSHC_SDMMC);
                log_msg(sd_ok ? "MICROSD IN" : "MICROSD IN, NO ANSWER");
            } else {
                sd_ok = 0;
                luns[1].present = 0;
                luns[1].blocks = 0;
                log_msg("MICROSD OUT");
            }
            card_changed = 1;
            k_signal(&t_usb, BIT_CARD_DONE);
        }
    }
}

/* T22 part 4, a cable pull: Down arms it; the driver stamps the last SOF, USBSUSP and SESENDDET, this task VBUS
   falling (polled every 1 ms while armed: no interrupt for it) */
static volatile int pull_armed;
static volatile uint32_t pull_vbus;              /* TIMER ch1 low word when VBUS read 0, 0 = not yet */
static volatile uint32_t pull_last;              /* and the last SOF before it: a new connection stamps the next ones */
static void usb_entry(void *arg)
{
    (void)arg;
    uint32_t got0;
    while (!storage_done)
        (void)k_wait(BIT_CARD_DONE, 100u * MS, &got0);
    usbmsc_init(&msc, &io, luns, 2, serial);
    (void)usbmsc_buffers(&msc, (void *)(CFG_BUF_M13A_MSC_BASE + MSC_BUFS));

    uint32_t vbus_since = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_USB | BIT_READ_DONE | BIT_CARD_DONE, (pull_armed ? 1u : msc.retry ? 2u : 20u) * MS, &got);
        uint32_t t = now_ms();
        if (got & BIT_USB)
            rk_usbd_service();
        if (got & BIT_READ_DONE)
            usbmsc_read_done(&msc, rq.err);
        if (card_changed) {
            card_changed = 0;
            usbmsc_media_changed(&msc, 1);
        }
        (void)usbmsc_retry(&msc);
        msc.no_prefetch = (uint8_t)mode_serial;
        io.max_in = mode_single ? 0u : USBMSC_CHUNK * 512u;
        if (msc.reboot_loader && msc.state == MSC_IDLE)
            reboot_to_loader();

        int v = rk_usbd_vbus();
        if (pull_armed && !v && vbus && !pull_vbus) {
            uint32_t now = REG32(0x400E0028u);   /* TIMER ch1 low word */
            struct rk_usbd_info u;
            rk_usbd_info(&u);
            pull_last = u.pull_sof;
            pull_vbus = now ? now : 1u;
        }
        if (v != vbus) {
            /* the bounce, measured (design_review U5): the line sampled every 1 ms for 300 ms, edges counted */
            unsigned edges = 0, last = 0;
            for (unsigned ms = 1; ms <= 300u; ms++) {
                k_sleep(1u * MS);
                int x = rk_usbd_vbus();
                if (x != v) { edges++; last = ms; v = x; }
            }
            vbus = v;
            vbus_since = t;
            vbus_edges = edges;
            vbus_last = last;
            struct line l;
            l_init(&l); l_str(&l, v ? "VBUS ON" : "VBUS OFF"); l_str(&l, ", BOUNCE: "); l_dec(&l, edges, 1);
            l_str(&l, " EDGES, LAST AT "); l_dec(&l, last, 1); l_str(&l, " MS");
            log_msg(l.s);
        }
        if (v && !usb_on && t - vbus_since >= VBUS_STABLE_MS) {   /* design_review U5 (stock: 500 ms) */
            rk_usbd_set_skip(mode_skip ? USBD_SKIP_PCGCCTL | USBD_SKIP_GRSTCTL3 : 0u);   /* GAHBCFG bit 7 is
                                                                 NPTxFEmpLvl, needed by multi-packet IN: kept */
            rk_usbd_start(&ops, &msc, &t_usb, BIT_USB);
            rk_usbd_timing(1);
            usb_on = 1;
            attach_ms = t;
            log_msg(mode_skip ? "USB CONNECT (MINIMAL RESET)" : "USB CONNECT");
        } else if (!v && usb_on) {
            rk_usbd_stop();
            msc.config = 0;                      /* not usbmsc_reset(): the controller's clock is off now */
            msc.state = MSC_OFF;
            usb_on = 0;
            log_msg("USB DISCONNECT");
        }
        if (t - ms_then >= 1000u) {                         /* read rate over the last second */
            uint32_t b = msc.stats.read_blocks;
            kbs = (b - blocks_then) / 2u * 1000u / (t - ms_then);
            if (kbs > kbs_max)
                kbs_max = kbs;                  /* the best second: still readable after the transfer */
            blocks_then = b;
            ms_then = t;
        }
    }
}

/* ---- screen ----------------------------------------------------------------------------------- */
static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 10;
}

/* the stack headroom of every task (k_stack_unused): bytes never touched so far, for design review D2 */
static void stack_rows(void)
{
    struct line l;
    l_init(&l); l_str(&l, "STACK FREE:");
    for (unsigned i = 0; i < K_MAX_TASKS; i++) {
        const struct k_task *t = k_task_at(i);
        if (!t) continue;
        if (l.n + 1 + (int)K_NAME_LEN + 1 + 5 > LINE_CH) { row(&l, GREY); l_init(&l); l_str(&l, "  "); }
        l_str(&l, " ");
        for (unsigned k = 0; k < K_NAME_LEN && t->name[k]; k++) {
            char c = t->name[k];
            char s[2] = { c >= 'a' && c <= 'z' ? (char)(c - 32) : c, 0 };
            l_str(&l, s);
        }
        l_str(&l, " "); l_dec(&l, k_stack_unused(t), 1);
    }
    row(&l, GREY);
}

static void draw(void)
{
    struct line l;
    struct rk_usbd_info u;
    rk_usbd_info(&u);
    row_y = 6;
    l_init(&l); l_str(&l, "M13A USB MASS STORAGE (READ-ONLY)"); row(&l, YELLOW);
    l_init(&l); l_str(&l, "VBUS "); l_dec(&l, (uint32_t)vbus, 1);
    l_str(&l, !usb_on ? "  OFF" : msc.config ? "  CONFIGURED" : u.connected ? "  ENUMERATED" : "  WAITING");
    if (u.connected) l_str(&l, u.speed == USBD_SPEED_HIGH ? " HIGH" : u.speed == USBD_SPEED_FULL ? " FULL" : " LOW");
    if (u.suspended) l_str(&l, " SUSPENDED");
    l_str(&l, " ADDR "); l_dec(&l, u.address, 1);
    row(&l, msc.config ? GREEN : WHITE);
    l_init(&l); l_str(&l, "RESETS "); l_dec(&l, u.resets, 1); l_str(&l, " ENUMS "); l_dec(&l, u.enums, 1);
    l_str(&l, " SETUPS "); l_dec(&l, u.setups, 1); l_str(&l, " STALLS "); l_dec(&l, u.stalls, 1);
    l_str(&l, " INFAIL "); l_dec(&l, u.in_fail, 1); row(&l, WHITE);
    for (unsigned i = 0; i < 2u; i++) {
        l_init(&l); l_str(&l, i ? "LUN 1 MICROSD  " : "LUN 0 INTERNAL ");
        if (luns[i].present) { l_dec(&l, luns[i].blocks / 2048u, 1); l_str(&l, " MIB"); }
        else l_str(&l, storage_done ? "NO MEDIUM" : "...");
        row(&l, luns[i].present ? GREEN : GREY);
    }
    l_init(&l); l_str(&l, "CBW "); l_dec(&l, msc.stats.cbws, 1); l_str(&l, " BAD "); l_dec(&l, msc.stats.bad_cbws, 1);
    l_str(&l, " READS "); l_dec(&l, msc.stats.reads, 1); l_str(&l, " BLOCKS "); l_dec(&l, msc.stats.read_blocks, 1);
    row(&l, WHITE);
    l_init(&l); l_str(&l, "READ ERR "); l_dec(&l, msc.stats.read_errors, 1); l_str(&l, " WRITES REFUSED ");
    l_dec(&l, msc.stats.writes_refused, 1); l_str(&l, " UNKNOWN "); l_dec(&l, msc.stats.unknown, 1);
    row(&l, msc.stats.read_errors ? RED : WHITE);
    l_init(&l); l_str(&l, "OP "); l_hex(&l, msc.stats.last_op, 2); l_str(&l, " KB/S NOW "); l_dec(&l, kbs, 1);
    l_str(&l, " MAX "); l_dec(&l, kbs_max, 1); l_str(&l, "  BOT RST "); l_dec(&l, msc.stats.resets, 1); row(&l, CYAN);
    l_init(&l); l_str(&l, "A: READS "); l_str(&l, mode_serial ? "ONE AT A TIME" : "OVERLAPPED");
    l_str(&l, "  B: RESET "); l_str(&l, mode_skip ? "MINIMAL" : "FULL"); row(&l, YELLOW);
    l_init(&l); l_str(&l, "UP: IN TRANSFERS "); l_str(&l, mode_single ? "ONE PACKET" : "64 KIB MULTI-PACKET");
    { struct rk_usbd_info ui; rk_usbd_info(&ui); l_str(&l, "  N "); l_dec(&l, ui.multi, 1); }
    row(&l, YELLOW);
    /* R3 (ap30emu's request): microseconds, min / mean / max since the mode was set: storing a full 512-byte packet
       into the FIFO, and from the last store of a transfer to its XferCompl being taken */
    l_init(&l); l_str(&l, "PKT STORE ");
    l_dec(&l, u.st_n ? u.st_min / 24u : 0u, 1); l_str(&l, "/"); l_dec(&l, u.st_n ? (uint32_t)(u.st_sum / u.st_n / 24u) : 0u, 1);
    l_str(&l, "/"); l_dec(&l, u.st_max / 24u, 1);
    l_str(&l, " DONE "); l_dec(&l, u.done_n ? u.done_min / 24u : 0u, 1); l_str(&l, "/");
    l_dec(&l, u.done_n ? (uint32_t)(u.done_sum / u.done_n / 24u) : 0u, 1); l_str(&l, "/"); l_dec(&l, u.done_max / 24u, 1);
    l_str(&l, " US");
    row(&l, CYAN);
    /* T22 part 4: the times after the last SOF (TIMER ch1 counts down), in microseconds; - = not seen. Without a
       SOF (no host frames seen) they count from the earliest of the three, marked "1ST" */
    l_init(&l); l_str(&l, pull_armed ? "PULL: " : "DOWN ARMS PULL: ");
    {
        const uint32_t ev[3] = { u.pull_susp, u.pull_sesend, pull_vbus };
        static const char *const nm[3] = { "SUSP ", " SESEND ", " VBUS " };
        uint32_t ref = pull_vbus ? pull_last : u.pull_sof;
        if (!ref)                                /* the earliest = the largest down-counter value seen (no wrap here) */
            for (int k = 0; k < 3; k++) if (ev[k] && ev[k] > ref) ref = ev[k];
        for (int k = 0; k < 3; k++) {
            l_str(&l, nm[k]);
            if (!ref || !ev[k]) l_str(&l, "-");
            else l_dec(&l, (ref - ev[k]) / 24u, 1);
        }
        l_str(&l, u.pull_sof ? " US" : " US (1ST)");
    }
    row(&l, pull_armed ? YELLOW : GREY);
    l_init(&l); l_str(&l, "SNPSID "); l_hex(&l, u.snpsid, 8); l_str(&l, " RXF "); l_hex(&l, u.grxfsiz, 8); l_str(&l, " NPTXSTS "); l_hex(&l, u.gnptxsts, 8);
    row(&l, GREY);
    l_init(&l); l_str(&l, "NPTXF "); l_hex(&l, u.gnptxfsiz, 8); l_str(&l, " TXF1-3 "); l_hex(&l, u.dieptxf[0], 8);
    row(&l, GREY);
    l_init(&l); l_str(&l, "       "); l_hex(&l, u.dieptxf[1], 8); l_str(&l, " "); l_hex(&l, u.dieptxf[2], 8); row(&l, GREY);
    l_init(&l); l_str(&l, "HWCFG "); l_hex(&l, u.hwcfg[0], 8); l_str(&l, " "); l_hex(&l, u.hwcfg[1], 8); row(&l, GREY);
    l_init(&l); l_str(&l, "      "); l_hex(&l, u.hwcfg[2], 8); l_str(&l, " "); l_hex(&l, u.hwcfg[3], 8); row(&l, GREY);
    stack_rows();
    row_y += 4;
    uint32_t h = log_head, nlog = h < LOG_N ? h : LOG_N;
    uint32_t fit = row_y < PANEL_H - 12 ? (uint32_t)(PANEL_H - 12 - row_y) / 9u : 0u;
    if (nlog > fit) nlog = fit;
    for (uint32_t k = h - nlog; k < h; k++) {
        l_init(&l); l_str(&l, logbuf[k % LOG_N]); row(&l, GREY);
    }
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);                     /* 1/1/1 drew right in M4 / M4D (design_review C1) */
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_A) mode_serial = !mode_serial;
            if (e.key == KEY_UP) { mode_single = !mode_single; rk_usbd_timing(1); }   /* the timers per mode */
            if (e.key == KEY_DOWN) { pull_vbus = 0; pull_armed = !pull_armed; rk_usbd_pull_watch(pull_armed); }
            if (e.key == KEY_B) mode_skip = !mode_skip;          /* used at the next connect (re-plug) */
        }
        draw();
    }
}

static uint32_t s_usb[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static uint32_t s_rd[768] __attribute__((aligned(8)));
static const struct k_task_def usb_def = { "usb", usb_entry, 0, s_usb, 1024, 12 };
static const struct k_task_def rd_def = { "reader", rd_entry, 0, s_rd, 768, 11 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;

    for (uint32_t i = 0; i < sizeof(struct usbmsc) / 4u; i++)      /* the buffer region is not zeroed at boot */
        ((volatile uint32_t *)mscp)[i] = 0;
    rk_kport_time_init();
    k_init();
    k_task_create(&t_usb, &usb_def);
    k_task_create(&t_rd, &rd_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return; (void)ipsr;
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    (void)ipsr;
    cpu_system_reset();
}
