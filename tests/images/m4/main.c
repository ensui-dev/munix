/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M4 self-test: the display (specs architecture.md § 11 M4; test_images.md T2).
 *
 * Revision 11 (docs/m4.md). VOP driver as found in R3-R6 (windows in byte
 * mode, pixels in two- or four-phase mode, FIFO drained at every mode change).
 *  1. force_jtag off, VOP up, stock panel init, screen cleared, backlight on
 *  2. full-frame times, 2-phase and 4-phase CPU writes, 4 strobe widths (DI-4)
 *  3. result screen (8 s): write modes, byte reference, half-word blocks
 *     (DI-5), edge frame (DI-14), frame times, timing patches
 *  4. moving bars (tearing, panel refresh), hardware scroll, idle mode and
 *     sleep / wake, backlight near both ends, 30 s random-window soak
 *  5. then forever: layout check for corner radius 61 / 58 / 64 (15 s each),
 *     corner pixel map, colour ramps, 10-px grid (20 s each)
 * Never touches storage. Times in TIMER ch1 ticks (24 MHz), shown in us.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/rk_pwm.h"

/* ---- PMU-SRAM record (survives resets) --------------------------------------- */
#define PERSIST_MAGIC 0x4D345242u                /* "M4RB" (R11) */
struct persist { uint32_t magic, boots, code; };
static volatile struct persist *const persist = (volatile struct persist *)0x03090000u;
static uint32_t prev_code;

static void record(uint32_t code)
{
    persist->magic = PERSIST_MAGIC;
    persist->code = code;
    cpu_dsb();
}

/* ---- colours and layout -------------------------------------------------------- */
#define BLACK RGB565(0, 0, 0)
#define WHITE RGB565(255, 255, 255)
#define RED   RGB565(255, 0, 0)
#define GREEN RGB565(0, 255, 0)
#define BLUE  RGB565(0, 0, 255)
#define GREY  RGB565(160, 160, 160)

#define BAR_X0 56                                /* even: the 1-pixel columns start on red */
#define BAR_X1 291
#define MS K_TICKS_PER_MS

static void text(int x, int y, const char *s) { con_text(x, y, s, WHITE, BLACK, 1); }

/* ---- DI-4: full-frame times ------------------------------------------------------ */
static const uint8_t timings[4][3] = { {1, 1, 1}, {1, 2, 1}, {1, 4, 1}, {1, 8, 1} };
static uint32_t t_frame[2][4];                   /* [0] 2-phase, [1] 4-phase */

static uint32_t frame_time(int four_phase, uint16_t c)
{
    panel_window(0, 0, PANEL_W - 1, PANEL_H - 1);
    rk_vop_mode(four_phase ? RK_VOP_PIX32 : RK_VOP_PIX16);
    k_time_t t0 = port_now();
    if (four_phase) {
        uint32_t w = ((uint32_t)c << 16) | c;
        for (uint32_t i = 0; i < PANEL_W * PANEL_H / 2; i++)
            rk_vop_data(w);
    } else {
        for (uint32_t i = 0; i < PANEL_W * PANEL_H; i++)
            rk_vop_data(c);
    }
    rk_vop_drain(240u * MS);                     /* end to end: until the FIFO is empty */
    uint32_t t = (uint32_t)(port_now() - t0);
    rk_vop_mode(RK_VOP_PIX16);
    return t;
}

static void measure(void)
{
    static const uint16_t col[4] = { RED, GREEN, BLUE, GREY };
    for (unsigned k = 0; k < 4; k++) {
        rk_vop_timing(timings[k][0], timings[k][1], timings[k][2]);
        t_frame[0][k] = frame_time(0, col[k]);
        t_frame[1][k] = frame_time(1, col[k]);
    }
    rk_vop_timing(2, 8, 2);                      /* back to the conservative value */
}

/* ---- DI-5: one band per write mode -------------------------------------------------- */
static void band(int y, const char *label, enum rk_vop_mode m)
{
    static const uint16_t bars[4] = { RED, GREEN, BLUE, WHITE };
    int bw = (BAR_X1 - BAR_X0 + 1) / 4;          /* 59 */
    text(8, y + 8, label);
    for (int b = 0; b < 4; b++) {                /* solid bars: byte order */
        int x0 = BAR_X0 + b * bw, x1 = x0 + bw - 1;
        x0 &= ~1;                                /* even start, even width: whole words */
        x1 |= 1;
        panel_window(x0, y, x1, y + 23);
        rk_vop_mode(m);
        uint32_t n = (uint32_t)(x1 - x0 + 1) * 24u;
        if (m == RK_VOP_BYTE)
            while (n--) {
                rk_vop_data(bars[b] >> 8);
                rk_vop_data(bars[b] & 0xFFu);
            }
        else if (m == RK_VOP_PIX16)
            while (n--)
                rk_vop_data(bars[b]);
        else
            for (n /= 2; n--;)
                rk_vop_data(((uint32_t)bars[b] << 16) | bars[b]);
        rk_vop_mode(RK_VOP_PIX16);
    }
    /* 1-pixel columns, red at even x and blue at odd x when the mode is right:
     * stock layout = even pixel in the upper half-word; with the swap bit the
     * natural layout = even pixel in the lower half-word */
    panel_window(BAR_X0, y + 25, BAR_X1 | 1, y + 32);
    rk_vop_mode(m);
    uint32_t n = (uint32_t)((BAR_X1 | 1) - BAR_X0 + 1) * 8u;
    if (m == RK_VOP_BYTE)
        for (uint32_t i = 0; i < n; i++) {
            uint16_t c = i & 1u ? BLUE : RED;
            rk_vop_data(c >> 8);
            rk_vop_data(c & 0xFFu);
        }
    else if (m == RK_VOP_PIX16)
        for (uint32_t i = 0; i < n; i++)
            rk_vop_data(i & 1u ? BLUE : RED);
    else if (m == RK_VOP_PIX32)
        for (n /= 2; n--;)
            rk_vop_data(((uint32_t)RED << 16) | BLUE);
    else
        for (n /= 2; n--;)
            rk_vop_data(((uint32_t)BLUE << 16) | RED);
    rk_vop_mode(RK_VOP_PIX16);
}

/* ---- DI-5, unambiguous: which half-word goes out second ------------------------------ */
/* Every pixel of the block gets its own 1x1 window and one 32-bit word with
 * red in the upper and blue in the lower half. The panel wraps inside the
 * window, so the pixel keeps the half sent second: a blue block means the
 * upper half goes first, a red block the lower half. (The 1-pixel strips
 * above are too fine for a photo.) */
static void hw_block(int x, int y, enum rk_vop_mode m)
{
    for (int yy = y; yy < y + 12; yy++)
        for (int xx = x; xx < x + 26; xx++) {
            panel_window(xx, yy, xx, yy);
            rk_vop_mode(m);
            rk_vop_data(((uint32_t)RED << 16) | BLUE);
            rk_vop_mode(RK_VOP_PIX16);
        }
}

/* ---- DI-14: edge test ----------------------------------------------------------------- */
static void edges(void)
{
    panel_fill(0, 0, PANEL_W - 1, 0, WHITE);
    panel_fill(0, PANEL_H - 1, PANEL_W - 1, PANEL_H - 1, WHITE);
    panel_fill(0, 0, 0, PANEL_H - 1, WHITE);
    panel_fill(PANEL_W - 1, 0, PANEL_W - 1, PANEL_H - 1, WHITE);
    panel_pixel(0, 0, RED);
    panel_pixel(PANEL_W - 1, 0, RED);
    panel_pixel(0, PANEL_H - 1, RED);
    panel_pixel(PANEL_W - 1, PANEL_H - 1, RED);
    /* green just outside the logical frame: controller columns 23 and 320 */
    static const int cols[2] = { PANEL_XOFF - 1, PANEL_XOFF + PANEL_W };
    for (int k = 0; k < 2; k++) {
        panel_window_raw(cols[k], 100, cols[k], 140);
        for (int i = 0; i < 41; i++)
            panel_put(GREEN);
    }
}

/* ---- DI-14 in detail: glass outline --------------------------------------------------- */
/* White field with a 1-pixel grid every 10 px (blue every 50 px). The outermost
 * rows and columns stay white, so in a straight-on photo the edge of the lit
 * area is the glass edge; the grid maps photo positions to pixels, which gives
 * the corner radius and whether the outer pixel rows are fully visible. */
static void grid_screen(void)
{
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, WHITE);
    for (int x = 10; x < PANEL_W - 1; x += 10)
        panel_fill(x, 1, x, PANEL_H - 2, x % 50 ? BLACK : BLUE);
    for (int y = 10; y < PANEL_H - 1; y += 10)
        panel_fill(1, y, PANEL_W - 2, y, y % 50 ? BLACK : BLUE);
    con_text(112, 113, "GRID 10 PX", BLACK, WHITE, 1);
    con_text(112, 123, "M4 R11", BLACK, WHITE, 1);
}

/* ---- results --------------------------------------------------------------------------- */
static void results(void)
{
    char a[12], b[12];
    int y = 151;
    text(8, y, "FULL FRAME, CPU WRITES, csrw/rwpw/rwcs:");
    for (unsigned k = 0; k < 4; k++) {
        y += 9;
        char t[40];
        int n = 0;
        const char *p;
        t[n++] = (char)('0' + timings[k][0]); t[n++] = '/';
        p = con_dec(a, timings[k][1], 1);
        while (*p) t[n++] = *p++;
        t[n++] = '/'; t[n++] = (char)('0' + timings[k][2]); t[n] = 0;
        text(8, y, t);
        text(56, y, "2PH");
        text(80, y, con_dec(a, t_frame[0][k] / 24u, 6));
        text(118, y, "us   4PH");
        text(170, y, con_dec(b, t_frame[1][k] / 24u, 6));
        text(208, y, "us");
    }
    y += 10;
    text(8, y, "VOP VER");
    text(56, y, con_hex(a, VOP_REG(VOP_MCU_VERSION), 8));
    text(110, y, "PREV REC");
    text(164, y, con_hex(b, prev_code, 2));
}

/* One patch per strobe width, label and bars drawn at that width: a patch
 * that shows noise or wrong colours marks a width the panel cannot take. */
static void timing_patches(void)
{
    static const uint16_t col[4] = { RED, GREEN, BLUE, WHITE };
    for (unsigned k = 0; k < 4; k++) {
        int x = 20 + (int)k * 68;
        rk_vop_timing(timings[k][0], timings[k][1], timings[k][2]);
        char t[2] = { (char)('1' + k), 0 };
        con_text(x, 208, t, WHITE, BLACK, 1);
        for (int b = 0; b < 4; b++)
            panel_fill(x + 8 + b * 12, 207, x + 17 + b * 12, 215, col[b]);
    }
    rk_vop_timing(2, 8, 2);
}

/* ---- R10: panel features ----------------------------------------------------------------- */
#define YELLOW  RGB565(255, 255, 0)
#define MAGENTA RGB565(255, 0, 255)
#define CYAN    RGB565(0, 255, 255)
#define DGREY   RGB565(96, 96, 96)

static void ms_sleep(uint32_t ms) { k_sleep(ms * MS); }

/* raw panel command with parameter bytes (byte mode; rk_vop_mode drains) */
static void pcmd(uint8_t c, const uint8_t *p, unsigned n)
{
    rk_vop_mode(RK_VOP_BYTE);
    rk_vop_cmd(c);
    while (n--)
        rk_vop_data(*p++);
    rk_vop_mode(RK_VOP_PIX16);
}

static void label(int x, int y, const char *s) { con_text(x, y, s, WHITE, BLACK, 1); }

/* Corner pixel map: in a 64 x 64 box at each corner, a 1-pixel checkerboard
 * (white / red) with green ruler lines on every 10th row and column, counted
 * from the outer edge (so rows / columns 0, 10, 20 ... are green, the outermost
 * included). A close-up shows for every row which pixels are fully visible,
 * cut or hidden: the exact visibility mask, and a circle fit gives the radius. */
#define CB 64
static void corner_screen(void)
{
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, DGREY);
    for (int k = 0; k < 4; k++) {
        int right = k & 1, bottom = k >> 1;
        int x0 = right ? PANEL_W - CB : 0, y0 = bottom ? PANEL_H - CB : 0;
        panel_window(x0, y0, x0 + CB - 1, y0 + CB - 1);
        for (int y = y0; y < y0 + CB; y++) {
            int dy = bottom ? PANEL_H - 1 - y : y;
            for (int x = x0; x < x0 + CB; x++) {
                int dx = right ? PANEL_W - 1 - x : x;
                uint16_t c = (dx % 10 == 0 || dy % 10 == 0) ? GREEN : ((dx + dy) & 1) ? RED : WHITE;
                panel_put(c);
            }
        }
        k_sleep(MS);
    }
    con_text(82, 96, "CORNER PIXEL MAP", WHITE, DGREY, 1);
    con_text(82, 108, "GREEN EVERY 10TH ROW/COL", GREEN, DGREY, 1);
    con_text(82, 118, "FROM THE EDGE (0 = OUTERMOST)", WHITE, DGREY, 1);
    con_text(82, 130, "M4 R11", WHITE, DGREY, 1);
}

/* Layout check for a corner radius R: every pixel is coloured by its signed
 * distance d from the modelled visible outline (straight edges half a pixel
 * outside pixel 0 and 295 / 239, corners circles of radius R tangent to them).
 * Inside: red d in (-1, 0], yellow (-2, -1], magenta (-3, -2]; outside (should
 * be hidden): green [0, 1), cyan [1, 2), blue [2, 3); a white line at 6 px inside
 * as a UI card outline. Right model: red hugs the glass edge, no green shows. */
static uint32_t isqrt(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v)
        b >>= 2;
    while (b) {
        if (v >= r + b) {
            v -= r + b;
            r = (r >> 1) + b;
        } else {
            r >>= 1;
        }
        b >>= 2;
    }
    return r;
}

static int32_t outline_d16(int x, int y, int R)
{
    int qx = x < PANEL_W - 1 - x ? x : PANEL_W - 1 - x;
    int qy = y < PANEL_H - 1 - y ? y : PANEL_H - 1 - y;
    if (2 * qx + 1 < 2 * R && 2 * qy + 1 < 2 * R) {      /* corner quadrant */
        int32_t dx = (2 * qx + 1 - 2 * R) * 8, dy = (2 * qy + 1 - 2 * R) * 8;   /* 1/16 px */
        return (int32_t)isqrt((uint32_t)(dx * dx + dy * dy)) - 16 * R;
    }
    int q = qx < qy ? qx : qy;
    return -(16 * q + 8);
}

static void layout_screen(int R)
{
    static const uint16_t out_c[3] = { GREEN, CYAN, BLUE };
    static const uint16_t in_c[3] = { RED, YELLOW, MAGENTA };
    panel_window(0, 0, PANEL_W - 1, PANEL_H - 1);
    for (int y = 0; y < PANEL_H; y++) {
        for (int x = 0; x < PANEL_W; x++) {
            int32_t d = outline_d16(x, y, R);
            uint16_t c = DGREY;
            if (d >= 0) {
                c = d < 48 ? out_c[d >> 4] : BLACK;
            } else {
                int32_t k = (-d - 1) >> 4;
                if (k < 3) c = in_c[k];
                else if (k == 6) c = WHITE;
            }
            panel_put(c);
        }
        if ((y & 15) == 15)
            k_sleep(MS);
    }
    char a[12];
    con_text(76, 70, "LAYOUT TEST  R =", WHITE, DGREY, 1);
    con_text(178, 64, con_dec(a, (uint32_t)R, 2), WHITE, DGREY, 3);
    con_text(52, 100, "INSIDE:  RED 0-1  YELLOW 1-2  MAG 2-3", WHITE, DGREY, 1);
    con_text(52, 112, "OUTSIDE: GREEN 0-1 CYAN 1-2 BLUE 2-3", WHITE, DGREY, 1);
    con_text(52, 124, "WHITE LINE: 6 PX INSIDE (UI CARD)", WHITE, DGREY, 1);
    con_text(52, 136, "RIGHT R: RED AT THE EDGE, NO GREEN", WHITE, DGREY, 1);
    con_text(52, 156, "M4 R11", WHITE, DGREY, 1);
}

/* Colour ramps: red 32, green 64, blue 32 levels, grey 32 (green doubled). */
static void ramp_screen(const char *title)
{
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    label(80, 6, title);
    static const char *names[4] = { "R", "G", "B", "W" };
    for (int k = 0; k < 4; k++) {
        int y = 24 + k * 50;
        label(12, y + 16, names[k]);
        panel_window(20, y, 275, y + 39);
        for (int row = 0; row < 40; row++)
            for (int x = 0; x < 256; x++) {
                uint16_t c;
                if (k == 0) c = (uint16_t)((x >> 3) << 11);
                else if (k == 1) c = (uint16_t)((x >> 2) << 5);
                else if (k == 2) c = (uint16_t)(x >> 3);
                else { uint32_t l = (uint32_t)x >> 3; c = (uint16_t)((l << 11) | ((l << 1) << 5) | l); }
                panel_put(c);
            }
        k_sleep(MS);
    }
}

/* Tearing / refresh: a 16-px bar moving 1 px per ms, vertical bar left to
 * right, then horizontal bar top to bottom, each for 5 s. Film in slow motion. */
static void moving_bars(void)
{
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    for (int dir = 0; dir < 2; dir++) {
        int len = dir ? PANEL_H : PANEL_W;
        k_time_t t0 = port_now();
        int pos = 0;
        panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
        while (port_now() - t0 < 5000u * MS) {
            /* erase the column / row behind, draw one in front */
            int back = pos, front = (pos + 16) % len;
            if (dir == 0) {
                panel_fill(back, 0, back, PANEL_H - 1, BLACK);
                panel_fill(front, 0, front, PANEL_H - 1, WHITE);
            } else {
                panel_fill(0, back, PANEL_W - 1, back, BLACK);
                panel_fill(0, front, PANEL_W - 1, front, WHITE);
            }
            pos = (pos + 1) % len;
            /* sleep (not spin) to the next 1 ms slot, so the idle task runs and
             * kicks the watchdog; a 1-tick sleep would expire before idle ran
             * (R10 first run: watchdog reset in this loop) */
            k_time_t now = port_now(), next = t0 + (k_time_t)(now - t0 + MS) / MS * MS;
            k_sleep(next - now > MS / 10u ? (uint32_t)(next - now) : MS / 10u);
        }
    }
}

/* Hardware vertical scroll (VSCRDEF 0x33 / VSCSAD 0x37): whole 320-line area,
 * start address stepped 0..319 twice in ~3 s, then back to 0 and NORON. */
static void scroll_test(void)
{
    ramp_screen("HW SCROLL 0x33/0x37");
    label(80, 226, "SCROLL TEST");
    ms_sleep(1000);
    static const uint8_t def[6] = { 0, 0, 0x01, 0x40, 0, 0 };       /* TFA 0, VSA 320, BFA 0 */
    pcmd(0x33, def, 6);
    for (int pass = 0; pass < 2; pass++)
        for (int a = 0; a < 320; a += 4) {
            uint8_t sa[2] = { (uint8_t)(a >> 8), (uint8_t)a };
            pcmd(0x37, sa, 2);
            ms_sleep(20);
        }
    static const uint8_t zero[2] = { 0, 0 };
    pcmd(0x37, zero, 2);
    pcmd(0x13, 0, 0);                            /* NORON: leave scroll mode */
    ms_sleep(500);
}

/* Idle mode (8 colours) and sleep / wake with content check. */
static void idle_sleep_test(void)
{
    ramp_screen("IDLE MODE 3 S, THEN SLEEP 2 S");
    ms_sleep(1500);
    pcmd(0x39, 0, 0);                            /* IDMON */
    ms_sleep(3000);
    pcmd(0x38, 0, 0);                            /* IDMOFF */
    ms_sleep(1500);
    panel_sleep(1);                              /* DISPOFF, SLPIN, 120 ms */
    ms_sleep(2000);
    panel_sleep(0);                              /* SLPOUT, 120 ms, DISPON; no redraw */
    ms_sleep(2000);
    label(80, 226, "WOKE, NOT REDRAWN");
    ms_sleep(2000);
}

/* Backlight: DUTY (= off time) near both ends, 15 kHz nominal, 1 s each. */
#define PCLK_HZ 24000000u
static void backlight_fine(void)
{
    static const uint16_t d[] = { 10, 20, 50, 100, 200, 400, 600, 800, 900, 950, 970, 980, 990 };
    char a[12];
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, WHITE);
    con_text(70, 100, "BL OFF-TIME PERMILLE", BLACK, WHITE, 1);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0300u, 0x0100u);   /* GPIO2_A4 = pwm0_out */
    uint32_t period = 0;
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) {
        panel_fill(100, 114, 200, 135, WHITE);
        con_text(110, 114, con_dec(a, d[i], 3), BLACK, WHITE, 3);
        if (!period)
            period = rk_pwm_start(0, 0, PCLK_HZ, 15000u, d[i], 0);
        else
            rk_pwm_duty(0, 0, period, d[i]);
        ms_sleep(1000);
    }
    rk_pwm_stop(0, 0);
    gpio_set_output(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0300u, 0x0000u);
}

/* Soak: 8 x 8 tiles of 36 x 30, redrawn for 30 s in random order and with a
 * random write mode each (two-phase, four-phase, four-phase + swap, byte).
 * The picture never changes; any flicker or wrong tile in the video is a
 * driver fault. */
static uint32_t rng = 0x12345678u;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

static void soak(void)
{
    static const uint16_t pal[8] = { RED, GREEN, BLUE, WHITE, YELLOW, MAGENTA, CYAN, DGREY };
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    k_time_t t0 = port_now();
    uint32_t windows = 0;
    while (port_now() - t0 < 30000u * MS) {
        for (int n = 0; n < 64; n++) {
            uint32_t t = rnd() % 64u, i = t % 8u, j = t / 8u, m = rnd() % 4u;
            uint16_t c = pal[(i * 3u + j * 5u) % 8u];
            int x0 = 4 + (int)i * 36, y0 = (int)j * 30;
            panel_window(x0, y0, x0 + 35, y0 + 29);
            uint32_t npx = 36u * 30u;
            if (m == 0) {
                while (npx--) rk_vop_data(c);
            } else if (m == 3) {
                rk_vop_mode(RK_VOP_BYTE);
                while (npx--) { rk_vop_data(c >> 8); rk_vop_data(c & 0xFFu); }
            } else {
                rk_vop_mode(m == 1 ? RK_VOP_PIX32 : RK_VOP_PIX32_HWS);
                for (npx /= 2; npx--;) rk_vop_data(((uint32_t)c << 16) | c);
            }
            rk_vop_mode(RK_VOP_PIX16);
            windows++;
        }
        k_sleep(MS);
    }
    char a[12];
    label(110, 116, con_dec(a, windows, 6));
    label(160, 116, "WINDOWS");
    ms_sleep(2000);
}

/* ---- tasks ---------------------------------------------------------------------------------- */
static struct k_task t_test;
static uint32_t s_test[512] __attribute__((aligned(8)));

static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);

    measure();
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    text(8, 4, "MUNIX M4 DISPLAY TEST R11");
    band(14, "A 2PH", RK_VOP_PIX16);
    band(48, "B 4PH", RK_VOP_PIX32);
    band(82, "C 4PH+S", RK_VOP_PIX32_HWS);
    band(116, "R BYTE", RK_VOP_BYTE);
    results();
    timing_patches();
    hw_block(232, 186, RK_VOP_PIX32);
    hw_block(264, 186, RK_VOP_PIX32_HWS);
    text(242, 199, "B");
    text(274, 199, "C");
    edges();
    text(236, 4, "WAIT");
    ms_sleep(8000);
    moving_bars();
    scroll_test();
    idle_sleep_test();
    backlight_fine();
    soak();
    for (;;) {                                   /* photo screens, alternating */
        static const int radii[3] = { 61, 58, 64 };
        for (int i = 0; i < 3; i++) {
            layout_screen(radii[i]);
            ms_sleep(15000);
        }
        corner_screen();
        ms_sleep(20000);
        ramp_screen("RAMPS R32 G64 B32 W32   M4 R11");
        ms_sleep(20000);
        grid_screen();
        ms_sleep(20000);
    }
}

void rk_irq8_handler(void)
{
    record(0x10);                                /* watchdog pre-warning */
    REG32(NVIC_ICER(0)) = 1u << 8;
}

static const struct k_task_def defs[] = {
    { "test", test_entry, 0, s_test, 512, 20 },
};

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

    /* POWERHOLD high, Bluetooth off, backlight off until the panel is cleared */
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);   /* GPIO2_A4, A5, A7 = gpio */
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    /* force_jtag off (GRF_INTER_CON0 bit 0, masked: bit 8 noc_remap untouched),
     * GPIO2_B6 / B7 (GPIO2_14, LCD reset) = gpio */
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        persist->boots++;
    } else {
        prev_code = 0;
        persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;

    rk_kport_time_init();
    k_init();
    k_task_create(&t_test, &defs[0]);

    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);

    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return;
    record(0x20u | (ipsr & 15u));
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    record(0x30u | ((ipsr - 16u) & 15u));
    cpu_system_reset();
}
