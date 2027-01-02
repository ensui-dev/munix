/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T51: how the battery's voltage moves from full to empty and back (docs/t51.md). It waits until the charger says full; when the cable
 * is pulled it logs once a minute, always under the same load, with short load steps every ten minutes; at 3450 mV it switches off.
 * With the cable in again it logs the charge. The log goes to the internal flash, to sectors 1024 to 1535 of MUNIX's area and nowhere
 * else, and never below BAT_WRITE_MV on the cell. The SD card isn't touched.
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
#include "munix/area.h"
#include "munix/battery.h"
#include "munix/board.h"
#include "munix/cfgstore.h"
#include "munix/console.h"
#include "munix/coreb_proto.h"
#include "munix/cs43198.h"
#include "munix/kernel.h"
#include "munix/panel.h"
#include "munix/part.h"
#include "munix/port.h"
#include "munix/rk_adc.h"
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/rk_dmac.h"
#include "munix/rk_i2c.h"
#include "munix/rk_i2s.h"
#include "munix/rk_kport.h"
#include "munix/rk_mshc.h"
#include "munix/rk_vop.h"
#include "munix/sdcard.h"
#include "rec.h"

#define MS K_TICKS_PER_MS
#define SPEED ((uint32_t)CFG_T51_SPEED)
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 100000u
#define DMA_CH 5u                                /* the channel stock uses for I2S1 TX */
#define VOL_DB 50u                               /* below the tone's -6 dBFS: nothing should be plugged in, but somebody may forget */
_Static_assert(AREA_BATLOG_COUNT == BL_SECTORS, "the log's place");
#define LOG_SECTOR AREA_BATLOG_SECTOR

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)frame; (void)exc_return; (void)ipsr; rk_reboot(0); }
void irq_unexpected(uint32_t ipsr) { (void)ipsr; rk_reboot(0); }

static void busy_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}
/* waits inside the DAC driver: sleep when it is long enough to matter */
static void dac_sleep(uint32_t us)
{
    if (us >= 2000u)
        k_sleep((us / 1000u) * MS);
    else
        busy_us(us);
}

/* ---- sine ---------------------------------------------------------------------------------- */
/* sin(2 pi p / 2^32) in Q31, Taylor series on the folded quarter wave (error < 1e-6) */
static int32_t sin_q31(uint32_t p)
{
    int neg = p >= 0x80000000u;
    p &= 0x7FFFFFFFu;
    if (p > 0x40000000u)
        p = 0x80000000u - p;                     /* 0 .. pi/2 as 0 .. 2^30 */
    /* x = p * pi / 2^31 in Q30 */
    int64_t x = (int64_t)(((uint64_t)p * 3373259426u) >> 31);       /* pi * 2^30 = 3373259426 */
    int64_t x2 = (x * x) >> 30, t = x, s = x;
    /* 2^30 / ((2k)(2k+1)) for k = 1..6: no signed 64-bit division in this runtime */
    static const int32_t inv[6] = { 178956971, 53687091, 25565282, 14913081, 9761289, 6882960 };
    for (int k = 0; k < 6; k++) {
        t = -((((t * x2) >> 30) * inv[k]) >> 30);
        s += t;
    }
    if (s > 0x40000000) s = 0x40000000;
    int32_t r = (int32_t)(s > 0x3FFFFFFF ? 0x7FFFFFFF : s << 1);
    return neg ? -r : r;
}

/* ---- rates, ring ---------------------------------------------------------------------------- */
#define RING_FRAMES 1920u                        /* a whole number of tone periods at every rate below */
#define RING_BLOCKS 4u
static uint32_t ring[RING_FRAMES * 2u] __attribute__((aligned(32)));
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));

struct rate { uint32_t fs; uint8_t sprate; uint16_t period; };   /* period = frames per tone period */
static const struct rate rates[] = {
    { 44100u, 1, 40 },                           /* 1102.5 Hz */
};
#define TONE_DBFS_GAIN 0x40000000                /* -6 dBFS in Q31 */

static void fill_ring(unsigned period)
{
    uint32_t step = 0xFFFFFFFFu / period + 1u;
    for (uint32_t i = 0; i < RING_FRAMES; i++) {
        int32_t s = (int32_t)(((int64_t)sin_q31(step * (i % period)) * TONE_DBFS_GAIN) >> 31);
        uint32_t w = (uint32_t)s & 0xFFFFFF00u;  /* 24-bit audio, MSB-aligned in the 32-bit word */
        ring[2u * i] = w;
        ring[2u * i + 1u] = w;
    }
    cpu_dsb();
}

static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;

static void audio_lines_stock_on(void)
{
    gpio_set_output(BOARD_PIN_DAC_MUTE, 1);
    gpio_set_output(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    busy_us(2000);
    gpio_set_output(BOARD_PIN_DAC_POWER, 1);
    busy_us(1000);
    gpio_set_output(BOARD_PIN_AMP_ENABLE, 1);
    busy_us(8000);
    k_sleep(10u * MS);
}

/* stock unmute order, about 0.5 s after the start */
static void unmute_lines(void)
{
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);
    k_sleep(10u * MS);
    gpio_write(BOARD_PIN_DAC_MUTE, 0);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 0);
}

/* I2S stream on at rates[0]: clock, format, ring, DMA, start. Returns 0 or a negative step number. */
static int stream_start(void)
{
    const struct rate *r = &rates[0];
    uint32_t lu = 0;
    uint32_t mclk = rk_clk_audio_set(r->fs, &lu);
    if (!mclk)
        return -1;
    struct rk_i2s_fmt f = { 32u, mclk / (64u * r->fs), 64u };
    if (rk_i2s1_config(&f))
        return -2;
    fill_ring(r->period);
    static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 }   /* burst 8, I2S on master 2: as stock */;
    rk_i2s1_dma(1, 16u);                         /* request line on first: the ring fills the FIFO, then waits */
    int dma_rc = rk_dma_m2p_ring(DMA_CH, &p, ring, RING_FRAMES * 2u, lli, RING_BLOCKS);
    if (dma_rc)
        return -3;
    k_sleep(20u * MS);                           /* FIFO filled before the clocks start */
    rk_i2s1_clear_underrun();
    rk_i2s1_start();
    return 0;
}

static int tone_on(void)
{
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    audio_lines_stock_on();
    int ok = 0;
    for (int i = 0; i < 5 && ok != 1; i++) { ok = cs43198_identify(&dac, &id); if (ok != 1) k_sleep(20u * MS); }
    if (ok != 1) return 0;
    struct cs43198_play pc = { rates[0].sprate, 0x02u, 1u, 0x02u, (uint8_t)(2u * VOL_DB), 0x20u };
    int rc = cs43198_play_setup(&dac, &pc, dac_sleep, &tr);
    rk_dmac1_init();
    rk_i2s1_init();
    if (rc >= 0) rc = stream_start();
    if (rc >= 0) rc = cs43198_output_on(&dac, dac_sleep, &tr);
    if (rc < 0) return 0;
    k_sleep(500u * MS);
    unmute_lines();
    return 1;
}
static void tone_off(void)
{
    gpio_write(BOARD_PIN_DAC_MUTE, 1);
    k_sleep(20u * MS);
    board_amp_off();
    rk_i2s1_stop();
}

/* ---- the log ------------------------------------------------------------------------------------------------------------------ */
static struct sd_card fl;
static struct part_int0 map;
static uint32_t scratch[256];
static struct bl_sector cur;
static uint32_t log_base, at, used, start_ms, ds_from;
static int log_ok, lost;

static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    const struct part_int0 *m = ctx;
    uint32_t a = part_munix_base(m) + LOG_SECTOR;
    return part_write_allowed_munix(m, lba, n) == PART_ALLOW && n == 1u && lba >= a && lba - a < BL_SECTORS;
}
static void flash_clock(int on)                  /* off between the writes: the load stays what it is */
{
    cru_gate(CLK_HCLK_EMMC, !on);
    cru_gate(CLK_EMMC, !on);
    cpu_dsb();
}
static uint32_t crc_of(const struct bl_sector *s) { return cfg_crc32(s, sizeof *s - 4u, 0); }
static int newest = -1;
static struct bl_sector last;
static int log_open(void)
{
    flash_clock(1);
    if (sd_identify(&fl, MSHC_EMMC)) return 0;
    if (fl.is_sd && sd_set_width4(&fl) == 0) sd_set_clock(&fl, 24000000u);
    if (sd_read(&fl, 64, 2, scratch) || !part_map_int0(&map, (const uint8_t *)scratch, (const uint8_t *)scratch + 512, fl.sectors) || !map.valid) return 0;
    mshc_set_write_guard(MSHC_EMMC, guard, &map);
    log_base = part_munix_base(&map) + LOG_SECTOR;
    for (uint32_t i = 0; i < BL_SECTORS; i++) {
        const struct bl_sector *s = (const struct bl_sector *)scratch;
        if (sd_read(&fl, log_base + i, 1, scratch)) return 0;
        if (s->magic != BL_MAGIC || s->version != 1u || s->count > BL_RECORDS || s->crc != crc_of(s)) continue;
        if (newest < 0 || bl_newer(s, &last)) { newest = (int)i; last = *s; }
    }
    at = bl_next(newest);
    flash_clock(0);
    return 1;
}
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static uint32_t since(void) { return (now_ms() - start_ms) * SPEED; }    /* the part's own time: ms */
static void log_part(unsigned part, unsigned run, unsigned seq, uint32_t from, uint32_t boot)
{
    cur.magic = BL_MAGIC; cur.version = 1; cur.speed = (uint8_t)SPEED;
    cur.part = (uint8_t)part; cur.run = (uint16_t)run; cur.seq = (uint16_t)seq; cur.count = 0;
    cur.boot = boot;
    ds_from = from;
    start_ms = now_ms();
}

/* ---- readings ----------------------------------------------------------------------------------------------------------------- */
struct reading { uint16_t sum, lo, hi; };
static uint32_t mv_of(uint32_t sum) { return sum * 5000u / 16u / 1024u; }
static struct reading read_ch(unsigned ch, unsigned n)   /* n a power of two up to 64 */
{
    uint32_t sum = 0, got = 0;
    struct reading r = { 0, 0x3FF, 0 };
    for (unsigned i = 0; i < n + 8u && got < n; i++) {
        int v = rk_adc_read(ch);
        if (v < 0) { rk_adc_init(); continue; }
        sum += (uint32_t)v; got++;
        if (v < r.lo) r.lo = (uint16_t)v;
        if (v > r.hi) r.hi = (uint16_t)v;
        if (SPEED == 1u && n == 64u) k_sleep(MS);
    }
    r.sum = got == n ? (uint16_t)(sum * 16u / n) : 0u;       /* 0: the converter didn't answer */
    return r;
}
static struct bat bat;
static uint32_t last_mv;
static void flush(void)
{
    if (!cur.count) return;
    int ok = 0;
    if (log_ok && used < BL_RUN_MAX && (board_usb_power() || last_mv >= BAT_WRITE_MV)) {
        for (unsigned i = cur.count; i < BL_RECORDS; i++) cur.r[i] = (struct bl_rec){ 0 };
        cur.crc = crc_of(&cur);
        flash_clock(1);
        for (int k = 0; k < 2 && !ok; k++) {
            ok = !sd_write(&fl, log_base + at, 1, &cur) && !sd_read(&fl, log_base + at, 1, scratch) && ((struct bl_sector *)scratch)->crc == cur.crc
                 && crc_of((struct bl_sector *)scratch) == cur.crc;
            at = (at + 1u) % BL_SECTORS;
            used++;
        }
        flash_clock(0);
    }
    if (!ok) lost++;
    cur.seq++;
    cur.count = 0;
}
static void put(unsigned kind, unsigned step, struct reading r)
{
    struct bl_rec *e = &cur.r[cur.count++];
    e->ds = ds_from + since() / 100u;
    e->sum = r.sum;
    e->lo = (uint16_t)(r.lo | (board_usb_power() ? 0x8000u : 0u));
    e->hi = (uint16_t)(r.hi | (board_charging() ? 0x8000u : 0u));
    e->what = (uint8_t)(kind | step << 4);
    e->level = bat.level;
    if (cur.count == BL_RECORDS) flush();
}
static void event(unsigned what)
{
    struct reading r = read_ch(0, 64);
    if (r.sum) last_mv = mv_of(r.sum);
    put(BL_EVENT, what, r);
    flush();
}

/* ---- loads -------------------------------------------------------------------------------------------------------------------- */
extern const uint32_t t51_coreb[], t51_coreb_end[];
enum { L_BASE, L_SCREEN, L_CORE_A, L_CORE_B, L_ALL, L_MUSIC, LOADS };
static volatile int a_busy, b_beat;
static void core_b(int on)
{
    uint32_t t;
    if (!on) { rk_coreb_hold(); (void)rk_coreb_power_off(10u * MS, &t); return; }
    if (rk_coreb_power_on(10u * MS, &t)) return;
    rk_coreb_set_clock(100000000u);
    rk_mbox_init();
    volatile uint32_t *d = (volatile uint32_t *)COREB_EXEC_ADDR;
    for (uint32_t i = 0; i < (uint32_t)(t51_coreb_end - t51_coreb); i++) d[i] = t51_coreb[i];
    *(volatile uint32_t *)0x01021000u = 0x12345u; *(volatile uint32_t *)0x01021004u = 0x6789Bu;
    cpu_dsb();
    rk_coreb_release();
}
static void screen(int percent)
{
    if (percent) { panel_sleep(0); board_backlight((unsigned)percent); }
    else { board_backlight(0); panel_sleep(1); }
}
static void load(unsigned l, int on)
{
    if (l == L_SCREEN || l == L_ALL) { if (on) panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, RGB565(128, 128, 128)); screen(on ? 50 : 0); }
    if (l == L_CORE_B || l == L_ALL || l == L_MUSIC) { if (!on) { b_beat = 0; k_sleep(15u * MS); } core_b(on); if (on && l == L_MUSIC) b_beat = 1; }
    if (l == L_CORE_A || l == L_ALL) a_busy = on;
}
/* below the test's task: core A's work; for "music", a tenth of core A and 4 of 10 ms of core B */
static uint32_t work[64];
static void spin(uint32_t us)
{
    for (k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US; port_now() < end; )
        for (unsigned i = 0; i < 64u; i++) work[i] = work[i] * 5u + work[(i + 7u) & 63u];
}
static void work_entry(void *arg)
{
    (void)arg;
    for (;;) {
        if (a_busy) { spin(1000u); port_wd_kick(); }
        else if (b_beat) { rk_coreb_release(); spin(1000u); k_sleep(3u * MS); rk_coreb_hold(); k_sleep(6u * MS); }
        else k_sleep(5u * MS);
    }
}

/* ---- the screen's words ------------------------------------------------------------------------------------------------------- */
static void line(int y, const char *s, uint16_t c)
{
    int n = 0;
    while (s[n]) n++;
    con_text((PANEL_W - 6 * n) / 2, y, s, c, 0, 1);
}
#define WHITE RGB565(255, 255, 255)
#define GREY  RGB565(150, 150, 150)
static void words(const char *a, const char *b, const char *c)
{
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, 0);
    line(40, "T51: BATTERY LOG", GREY);
    line(96, a, WHITE);
    line(120, b, WHITE);
    line(144, c, GREY);
    if (!log_ok) line(190, "THE INTERNAL FLASH DOESN'T ANSWER", WHITE);
    else if (lost) line(190, "A PART OF THE LOG IS MISSING", WHITE);
    screen(30);
}
static void show_mv(uint32_t mv)
{
    char t[12];
    panel_fill(100, 168, 200, 176, 0);
    line(168, con_dec(t, mv, 4), GREY);
}
static int key(void) { int v = rk_adc_read(1); return v >= 0 && v < 950; }       /* any key of the ladder */
static void __attribute__((noreturn)) to_loader(void)
{
    tone_off();
    words("BOOT LOADER", "LEAVE THE CABLE IN", "IF IT CAME OUT: HOLD POWER FOR 8 SECONDS");
    board_backlight(100);                        /* a plain level: nothing of it depends on a clock */
    k_sleep(50u * MS);
    rk_reboot(PMU_MARK_LOADER_REQ);
}
static void switch_off(void)
{
    tone_off();
    screen(0);
    board_power_drop();
    k_sleep(3000u * MS);                         /* (with USB power it stays on) */
}

/* USB power there or not, for at least 100 ms: a plug bounces (T48) */
static int usb_steady(int was)
{
    for (unsigned i = 0; i < 10u; i++) {
        if (board_usb_power() == was) return was;
        k_sleep(10u * MS);
    }
    return !was;
}
static void second(uint32_t *next) { *next += 1000u / SPEED; int32_t d = (int32_t)(*next - now_ms()); if (d > 0) k_sleep((uint32_t)d * MS); else *next = now_ms(); }

/* until the charger has been done for a minute and the cable is pulled */
static void wait_full(void)
{
    uint32_t done = 0, alone = 0;
    int shown = -1, k = 0;
    for (;;) {
        uint32_t mv = mv_of(read_ch(0, 16).sum);
        int usb = usb_steady(1), full = done >= 60u, st = !usb ? 0 : full ? 2 : 1;
        if (full && !usb) return;
        if (usb) { done = !board_charging() && mv >= BAT_DONE_MV ? done + 1u : full ? done : 0; alone = 0; }
        else if (++alone > 300u || (mv && mv < BAT_OFF_MV)) { switch_off(); alone = 0; }
        if (st != shown) {
            shown = st;
            if (!st) words("PLUG THE CABLE IN", "IT HAS TO BE FULL FIRST", "");
            if (st == 1) words("CHARGING: LEAVE THE CABLE IN", "", "ANY KEY: BOOT LOADER");
            if (st == 2) words("FULL: UNPLUG EVERYTHING", "THEN LEAVE IT ALONE UNTIL IT IS OFF", "ANY KEY: BOOT LOADER");
        }
        show_mv(mv);
        k = key() ? k + 1 : 0;
        if (k >= 2 && usb) to_loader();
        /* the cable's going must be seen at once: it is time 0 */
        for (uint32_t t = now_ms(); now_ms() - t < 1000u / SPEED; ) { if (full && !board_usb_power()) break; k_sleep(MS); }
    }
}

static void channels(void) { for (unsigned c = 1; c < 8u; c++) put(BL_CHANNEL, c, read_ch(c, 16)); }
static void wait_ms(uint32_t ms) { k_sleep((uint64_t)ms * MS / SPEED); }

static void steps(void)
{
    for (unsigned l = 0; l < LOADS; l++) {
        put(BL_BEFORE, l, read_ch(0, 64));
        load(l, 1);
        wait_ms(1000u);
        put(BL_EARLY, l, read_ch(0, 64));
        wait_ms(19000u);
        put(BL_LATE, l, read_ch(0, 64));
        load(l, 0);
        wait_ms(10000u);
        if (board_usb_power() || last_mv < BAT_WRITE_MV) return;
    }
}

/* one of the two parts; part 1 ends with the player off, or with a cable that came too early */
static void part(unsigned p)
{
    uint32_t next = now_ms(), minute = 0, low = 0, low_floor = 0, low_mean = 0, done = 0, saved = 0;
    int stepped = 0, said_done = 0;
    for (;;) {
        struct reading r = read_ch(0, 16);
        uint32_t t = since(), mv = mv_of(r.sum);
        if (mv) last_mv = mv;
        (void)bat_sample(&bat, mv, p == 1u ? BAT_ON_CELL : board_charging() ? BAT_CHARGING : BAT_IDLE, t);
        int usb = usb_steady(p == 2u);
        if (t < 120000u) put(BL_BASE, 0, read_ch(0, 64));
        else if (t / 60000u != minute) {
            minute = t / 60000u;
            put(BL_BASE, 0, read_ch(0, 64));
            if (minute % 10u == 0u) {
                channels();
                if (p == 1u && !stepped) {
                    if (last_mv >= 3650u) { steps(); next = now_ms(); }
                    else { stepped = 1; event(BE_STEPS_OFF); }
                }
            }
            if (minute - saved >= 10u || (p == 1u && last_mv < 3650u)) { saved = minute; flush(); }
        }
        if (p == 1u) {
            if (usb) { event(BE_CABLE_IN); return; }
            low = mv && mv < BAT_OFF_MV ? low + 1u : 0;
            low_floor = mv && mv < BAT_FLOOR_MV ? low_floor + 1u : 0;
            low_mean = mv && mv < BAT_LAST_MV ? low_mean + 1u : mv > BAT_LAST_MV + 50u ? 0 : low_mean;
            if (low >= 20u || low_floor >= 2u || low_mean >= 1800u) {
                event(low_floor >= 2u ? BE_OFF_FLOOR : low >= 20u ? BE_OFF_LOW : BE_OFF_TIME);
                switch_off();
                return;                          /* (a cable came in that moment: the charge follows) */
            }
        } else {
            if (!usb) { event(BE_CABLE_OUT); return; }
            done = board_charging() ? 0 : done + 1u;
            if (done == 60u && !said_done) { said_done = 1; event(BE_DONE); }
            if (done >= 3600u || t >= 8u * 3600u * 1000u) return;
        }
        second(&next);
    }
}

static struct k_task t_test, t_work;
static uint32_t s_test[1024] __attribute__((aligned(8))), s_work[384] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 };
    k_sleep(300u * MS);
    rk_vop_init();
    rk_vop_timing(4, 16, 4);
    uint32_t s = port_crit_enter();
    (void)rk_clk_set(&c200, 0);
    port_crit_exit(s);
    panel_init();
    rk_adc_init();
    bat_init(&bat);
    log_ok = log_open();
    int tone = tone_on(), todo = log_ok && newest >= 0 && last.speed == SPEED ? bl_resume(&last) : BD_FRESH;
    unsigned run = newest >= 0 ? last.run : 0u, seq = newest >= 0 ? last.seq + 1u : 0u;
    uint32_t boot = newest >= 0 ? last.boot + 1u : 1u, ds = newest >= 0 && last.count ? last.r[last.count - 1u].ds : 0u;
    used = seq;
    if (!tone) { words("THE TONE DIDN'T START", "PLEASE START IT AGAIN", ""); for (;;) { if (key() && board_usb_power()) to_loader(); k_sleep(100u * MS); } }
    if (todo == BD_DISCHARGE && usb_steady(1)) {     /* a restart, and by now a cable: the charge begins */
        log_part(1, run, seq, ds, boot);
        event(BE_CABLE_IN);
        seq = cur.seq;
        ds = 0;
        todo = BD_CHARGE;
    } else if (todo == BD_FRESH) {
        run++; seq = 0; used = 0;
        wait_full();
        screen(0);
        log_part(1, run, seq, 0, boot);
        event(BE_START);
        part(1);
        seq = cur.seq;
        ds = 0;
        todo = BD_CHARGE;
    } else if (todo == BD_DISCHARGE) {
        screen(0);
        log_part(1, run, seq, ds, boot);
        event(BE_RESTART);
        part(1);
        seq = cur.seq;
        ds = 0;
        todo = BD_CHARGE;
    } else if (last.part != 2u) ds = 0;
    /* the charge */
    if (!usb_steady(1)) {
        words("PLUG THE CABLE IN", "THEN LEAVE IT ALONE", "");
        for (unsigned i = 0; !usb_steady(0); i++) { if (i > 60000u / 100u) { switch_off(); i = 0; } k_sleep(100u * MS); }
    }
    int again = todo == BD_CHARGE && last.part == 2u && newest >= 0 && run == last.run;
    log_part(2, run, seq, ds, boot);
    screen(0);
    event(again ? BE_RESTART : BE_START);
    part(2);
    event(BE_END);
    tone_off();
    words("DONE. CABLE TO THE COMPUTER,", "THEN ANY KEY: BOOT LOADER", "");
    for (unsigned k = 0, alone = 0;;) {
        k_sleep(100u * MS);
        k = key() ? k + 1u : 0u;
        if (k >= 3u && board_usb_power()) to_loader();
        alone = board_usb_power() ? 0 : alone + 1u;
        if (alone > 3000u) { switch_off(); alone = 0; }
    }
}
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 10 };
static const struct k_task_def work_def = { "work", work_entry, 0, s_work, 384, 5 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *es)
{
    (void)es;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) { REG32(NVIC_ICER(i)) = 0xFFFFFFFFu; REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu; }
    cpu_dsb();
    cpu_isb();
    board_early_init();
    rk_kport_time_init();
    k_init();
    k_task_create(&t_test, &test_def);
    k_task_create(&t_work, &work_def);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}
