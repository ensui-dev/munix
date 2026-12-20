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
static struct usbmsc msc;
static const struct usbmsc_io io = {
    rk_usbd_ep0_in, rk_usbd_ep0_status, rk_usbd_ep0_stall, rk_usbd_set_address, rk_usbd_ep_open,
    rk_usbd_ep_close_all, rk_usbd_ep_write, rk_usbd_ep_arm, rk_usbd_ep_stall, rk_usbd_ep_stalled, rk_usbd_ep_flush,
};
static const struct usbd_ops ops = {
    usbmsc_reset, usbmsc_enum_done, usbmsc_setup, usbmsc_out, usbmsc_in_done, usbmsc_suspend,
};
static volatile int vbus, usb_on, storage_done;
static volatile uint32_t kbs, attach_ms;
static uint32_t blocks_then, ms_then;

static struct k_task t_usb, t_ui;

static void reboot_to_loader(void)
{
    log_msg("REBOOT TO LOADER USB MODE");
    k_sleep(100u * MS);                          /* the host has the CSW; let it see the detach */
    rk_usbd_stop();
    k_sleep(50u * MS);
    PMU_REG(PMU_SYS_REG(3)) = 0xFFFF0000u | PMU_MARK_LOADER_REQ;
    cpu_system_reset();
}

static void usb_entry(void *arg)
{
    (void)arg;
    rk_dmac1_init();
    mshc_use_dma((int)DMA_CH);
    identify(0, MSHC_EMMC);
    log_msg(int_ok ? "INTERNAL USER VOLUME OK" : "INTERNAL: NO MAP");
    int card_in = gpio_read(BOARD_PIN_CARD_DETECT) == 0;
    if (card_in)
        identify(1, MSHC_SDMMC);
    log_msg(!card_in ? "MICROSD: NO CARD" : sd_ok ? "MICROSD OK" : "MICROSD: NO ANSWER");
    make_serial();
    usbmsc_init(&msc, &io, luns, 2, serial);
    storage_done = 1;

    uint32_t vbus_since = 0, last_card = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_USB, (msc.retry ? 2u : 20u) * MS, &got);
        uint32_t t = now_ms();
        if (got & BIT_USB)
            rk_usbd_service();
        (void)usbmsc_retry(&msc);
        if (msc.reboot_loader && msc.state == MSC_IDLE)
            reboot_to_loader();

        int v = rk_usbd_vbus();
        if (v != vbus) {
            vbus = v;
            vbus_since = t;
            log_msg(v ? "VBUS ON" : "VBUS OFF");
        }
        if (v && !usb_on && t - vbus_since >= 500u) {      /* § 2.1: stable for 0.5 s */
            rk_usbd_start(&ops, &msc, &t_usb, BIT_USB);
            usb_on = 1;
            attach_ms = t;
            log_msg("USB CONNECT");
        } else if (!v && usb_on) {
            rk_usbd_stop();
            msc.config = 0;                      /* not usbmsc_reset(): the controller's clock is off now */
            msc.state = MSC_OFF;
            usb_on = 0;
            log_msg("USB DISCONNECT");
        }
        if (t - last_card >= 200u) {                        /* card swaps */
            last_card = t;
            int in = gpio_read(BOARD_PIN_CARD_DETECT) == 0;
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
                usbmsc_media_changed(&msc, 1);
            }
        }
        if (t - ms_then >= 1000u) {                         /* read rate over the last second */
            uint32_t b = msc.stats.read_blocks;
            kbs = (b - blocks_then) / 2u * 1000u / (t - ms_then);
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
    l_init(&l); l_str(&l, "LAST OP "); l_hex(&l, msc.stats.last_op, 2); l_str(&l, "  READ RATE "); l_dec(&l, kbs, 1);
    l_str(&l, " KB/S  BOT RESETS "); l_dec(&l, msc.stats.resets, 1); row(&l, CYAN);
    l_init(&l); l_str(&l, "SNPSID "); l_hex(&l, u.snpsid, 8); l_str(&l, " RXF "); l_hex(&l, u.grxfsiz, 8); row(&l, GREY);
    l_init(&l); l_str(&l, "NPTXF "); l_hex(&l, u.gnptxfsiz, 8); l_str(&l, " TXF1-3 "); l_hex(&l, u.dieptxf[0], 8);
    row(&l, GREY);
    l_init(&l); l_str(&l, "       "); l_hex(&l, u.dieptxf[1], 8); l_str(&l, " "); l_hex(&l, u.dieptxf[2], 8); row(&l, GREY);
    l_init(&l); l_str(&l, "HWCFG "); l_hex(&l, u.hwcfg[0], 8); l_str(&l, " "); l_hex(&l, u.hwcfg[1], 8); row(&l, GREY);
    l_init(&l); l_str(&l, "      "); l_hex(&l, u.hwcfg[2], 8); l_str(&l, " "); l_hex(&l, u.hwcfg[3], 8); row(&l, GREY);
    row_y += 4;
    uint32_t h = log_head;
    for (uint32_t k = h > LOG_N ? h - LOG_N : 0; k < h; k++) {
        l_init(&l); l_str(&l, logbuf[k % LOG_N]); row(&l, GREY);
    }
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        while (input_get(&e)) { }
        draw();
    }
}

static uint32_t s_usb[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def usb_def = { "usb", usb_entry, 0, s_usb, 1024, 12 };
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

    rk_kport_time_init();
    k_init();
    k_task_create(&t_usb, &usb_def);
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
