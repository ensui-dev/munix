/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M8a: first playback, core A only (specs architecture.md M8, first half). WAV files from the microSD play through
 * the M7 audio path: the file's cluster runs are read with DMA into a staging buffer, converted to 24-in-32-bit
 * stereo words and written ahead of the DMA read position into a 16384-frame ring that loops on itself.
 *  - folder: "M8A" in the microSD root if present, otherwise the root; *.WAV sorted by name, played in a loop
 *  - formats: PCM 16 / 24 / 32 bit, mono or stereo, WAVE_FORMAT_PCM or EXTENSIBLE, at 44.1 / 48 / 88.2 / 96 /
 *    176.4 / 192 kHz; anything else, or a broken header, is skipped with the reason
 *  - tracks at the same rate follow each other with no gap; a rate change drains the ring, then re-clocks
 *  - measured: ring fill (now / minimum), the slowest read, underruns, read errors, the frame rate over 10 s
 *    windows, the DAC's ASP error bits, a soak timer ("30 MIN CLEAN", AU-A4) that only a re-clock restarts
 * Keys: Play = pause / resume, Right / Left = next / previous track, Up / Down = seek +10 / -10 s, A = repeat one,
 * B = DAC soft mute, wheel = volume (-80 .. -20 dB), Function = next page.
 *
 * Listening: headphones on the plug, NOT on the head; the level starts at -40 dB and cannot go above -20 dB.
 * Never touched: GPIO0_14 (USB switch), GPIO1_0 as GPIO, any flash write (the storage driver is read-only).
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
#include "munix/rk_clk.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/rk_i2s.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/fs.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 100000u
#define DMA_CH 5u                                /* I2S1 TX, as stock */
#define SD_DMA_CH 1u                             /* microSD reads */

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D384131u                /* "M8A1" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M8A_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

/* ---- colours, lines, log ---------------------------------------------------------- */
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
static void l_up(struct line *l, const char *s, int max)
{
    for (int i = 0; s[i] && i < max && l->n < LINE_CH; i++) {
        char c = s[i];
        l->s[l->n++] = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    }
    l->s[l->n] = 0;
}
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_err(struct line *l, int e)
{
    l_str(l, e == 0 ? "OK" : e == RK_I2C_ENAK ? "NAK" : e == RK_I2C_ETIMEOUT ? "TIMEOUT" : "ERR");
}
static void l_mmss(struct line *l, uint32_t s) { l_dec(l, s / 60u, 2); l_str(l, ":"); l_dec(l, s % 60u, 2); }

#define LOG_N 20u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static void log_line(struct line *l)
{
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }

static void busy_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}
static void dac_sleep(uint32_t us)
{
    if (us >= 2000u)
        k_sleep((us / 1000u) * MS);
    else
        busy_us(us);
}

/* ---- rates, ring ---------------------------------------------------------------------------- */
#define RING_FRAMES 16384u
#define RING_BLOCKS 16u                          /* 2048 words per LLI block */
static uint32_t *const ring = (uint32_t *)CFG_BUF_M8A_RING_BASE;
_Static_assert(CFG_BUF_M8A_RING_SIZE >= RING_FRAMES * 8u, "ring buffer");
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));
#define LEAD_FRAMES 1024u                        /* new data starts this far ahead of the read position */

#define STAGE_SECT 128u
static uint8_t *const stage = (uint8_t *)CFG_BUF_M8A_SECTORS_BASE;
_Static_assert(CFG_BUF_M8A_SECTORS_SIZE >= STAGE_SECT * 512u, "sector buffer");

struct rate { uint32_t fs; uint8_t sprate; };
static const struct rate rates[] = {
    { 44100u, 1 }, { 48000u, 2 }, { 88200u, 3 }, { 96000u, 4 }, { 176400u, 5 }, { 192000u, 6 },
};
#define NRATES (sizeof rates / sizeof rates[0])
static int rate_index(uint32_t fs) { for (unsigned i = 0; i < NRATES; i++) if (rates[i].fs == fs) return (int)i; return -1; }

/* ---- DAC state ------------------------------------------------------------------------------- */
static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static int id_rc = 99, setup_rc = 99, on_rc = 99;
static volatile unsigned cur = 0;                /* index into rates[] of the running stream */
static volatile int streaming, muted_dac, vol_db = 40;
static volatile uint32_t mclk_hz, lock_us;
static volatile int dma_rc = 99;
static volatile uint32_t underruns, i2s_underruns, int2_acc, dac_errs, ring_stops, reclocks;
static volatile uint32_t last_reclock_ms;

/* ---- play bookkeeping: frame counters since the stream (re)start --------------------------------------- */
static volatile uint32_t played;                 /* frames the DMA has taken */
static volatile uint32_t written;                /* frames written into the ring (ring index = written % RING) */
static uint32_t pos_last;
static volatile uint32_t fill_min_frames = RING_FRAMES, fill_now_frames;
static volatile uint32_t gaps;                   /* audio loop stalls long enough to lose track of the ring */

/* measured rate over 10 s windows (the DMA position moves in 8-frame bursts: 10 s keeps that under 20 ppm) */
#define MEAS_MS 10000u
static k_time_t meas_t0, meas_last;
static uint32_t meas_f0;
static int meas_windows;
static volatile uint32_t meas_fs_x100, meas_min_x100, meas_max_x100;

/* soak (AU-A4): restarted only by a re-clock */
#define SOAK_MS (30u * 60u * 1000u)
static volatile uint32_t soak_t0, soak_under0, soak_stops0, soak_int2;
static volatile int soak_logged;

/* ---- playlist ---------------------------------------------------------------------------------------- */
#define MAXTRK 64
#define NAMEC 40
struct track {
    char name[NAMEC];
    uint32_t cluster;
    uint64_t size;
    uint8_t contiguous;
    /* filled when opened */
    uint8_t opened, bad;
    const char *why;                             /* reason when bad */
    uint32_t fs;
    uint8_t ch, bits;
    uint32_t frames;                             /* total frames */
};
static struct track trk[MAXTRK];
static volatile int ntrk;
static char folder[16] = "-";

/* the track being read */
#define MAXRUNS 256
static struct fs_extent runs[MAXRUNS];
static uint32_t nruns;
static volatile int rd_trk = -1;                 /* index into trk[] */
static uint32_t rd_data_off, rd_data_end;        /* byte offsets of the PCM data in the file */
static uint32_t rd_pos;                          /* next byte to read (file offset) */
static uint32_t rd_bpf;                          /* bytes per frame */
static volatile int rd_done;                     /* the reading track reached its end */
static int draining;                             /* a rate change waits for the queued audio to play out */

/* boundaries: where in the ring counter each track starts (for the display and pause / seek) */
#define NBND 4
struct bnd { uint32_t at; int t; uint32_t frame0; };
static struct bnd bnd[NBND];
static int nbnd;

/* commands from the UI task */
static volatile int cmd_next, cmd_prev, cmd_seek, cmd_pause, cmd_mute = -1, cmd_repeat;
static volatile int paused, repeat_one;

/* storage stats */
static struct sd_card card;
static struct fs_vol vol;
static volatile int sd_err = 1, mount_err = 1;
static volatile uint32_t reads, read_errs, read_us_max, read_slow, skipped;
static volatile uint64_t read_bytes, read_us_sum;

/* ---- the audio lines and the DAC (M7) ---------------------------------------------------- */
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

static void unmute_lines(void)
{
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);
    k_sleep(10u * MS);
    gpio_write(BOARD_PIN_DAC_MUTE, 0);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 0);
}

static uint8_t vol_code(void) { return (uint8_t)(2 * vol_db); }

static void counters_reset(void)
{
    pos_last = 0;
    played = 0;
    written = LEAD_FRAMES;
    nbnd = 0;
    fill_min_frames = RING_FRAMES;
    meas_windows = 0;
    meas_t0 = meas_last = port_now();
    meas_f0 = 0;
    meas_fs_x100 = 0;
}

/* after a blocking step with a silent ring (DAC output on, the unmute wait): take the live DMA position as the
   new start, so no unseen ring turn is counted. Keeps played % RING_FRAMES == the DMA's ring index. */
static void ring_resync(void)
{
    uint32_t a = RING_FRAMES * 8u;
    for (int i = 0; i < 4 && a >= RING_FRAMES * 8u; i++)
        a = rk_dma_src_now(DMA_CH) - (uint32_t)(uintptr_t)ring;
    pos_last = a < RING_FRAMES * 8u ? a / 8u : 0u;
    played = pos_last;
    written = played + LEAD_FRAMES;
    nbnd = 0;
    fill_min_frames = RING_FRAMES;
    meas_windows = 0;
    meas_t0 = meas_last = port_now();
    meas_f0 = played;
    meas_fs_x100 = 0;
}

/* I2S stream on at rates[cur] with a silent ring. 0 or a negative step number. */
static int stream_start(void)
{
    const struct rate *r = &rates[cur];
    uint32_t lu = 0;
    uint32_t mclk = rk_clk_audio_set(r->fs, &lu);
    mclk_hz = mclk;
    lock_us = lu;
    if (!mclk)
        return -1;
    struct rk_i2s_fmt f = { 32u, mclk / (64u * r->fs), 64u };
    if (rk_i2s1_config(&f))
        return -2;
    for (uint32_t i = 0; i < RING_FRAMES * 2u; i++)
        ring[i] = 0;
    cpu_dsb();
    static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 };
    rk_i2s1_dma(1, 16u);
    dma_rc = rk_dma_m2p_ring(DMA_CH, &p, ring, RING_FRAMES * 2u, lli, RING_BLOCKS);
    if (dma_rc)
        return -3;
    k_sleep(20u * MS);
    rk_i2s1_clear_underrun();
    counters_reset();
    rk_i2s1_start();
    streaming = 1;
    return 0;
}

static void stream_stop(void)
{
    streaming = 0;
    rk_i2s1_stop();
    rk_i2s1_dma(0, 0);
    rk_dma_abort(DMA_CH);
}

static void soak_reset(void)
{
    soak_t0 = now_ms();
    soak_under0 = underruns + i2s_underruns;
    soak_stops0 = ring_stops;
    soak_int2 = 0;
    soak_logged = 0;
    meas_min_x100 = meas_max_x100 = 0;
}

static void log_rate(const char *what)
{
    struct line l;
    l_init(&l); l_str(&l, what); l_dec(&l, rates[cur].fs, 1); l_str(&l, " HZ MCLK "); l_dec(&l, mclk_hz / 1000u, 1);
    l_str(&l, "K LOCK "); l_dec(&l, lock_us, 1); l_str(&l, "US"); log_line(&l);
}

static int reclock(unsigned to)
{
    (void)cs43198_mute(&dac, 1);
    k_sleep(30u * MS);
    (void)cs43198_output_off(&dac, dac_sleep, &tr);
    stream_stop();
    cur = to;
    (void)cs43198_set_rate(&dac, rates[to].sprate);
    int e = stream_start();
    if (e) {
        struct line l; l_init(&l); l_str(&l, "STREAM START FAILED STEP "); l_dec(&l, (uint32_t)-e, 1); log_line(&l);
        return e;
    }
    on_rc = cs43198_output_on(&dac, dac_sleep, &tr);
    (void)cs43198_mute(&dac, muted_dac);
    ring_resync();
    reclocks++;
    last_reclock_ms = now_ms();
    soak_reset();
    log_rate("RATE ");
    return 0;
}

static int audio_start(void)
{
    struct line l;
    audio_lines_stock_on();
    for (int i = 0; i < 5 && id_rc != 1; i++) {
        id_rc = cs43198_identify(&dac, &id);
        if (id_rc != 1) k_sleep(20u * MS);
    }
    l_init(&l); l_str(&l, "DAC ID "); if (id_rc < 0) l_err(&l, id_rc); else { l_hex(&l, id.ab, 2); l_hex(&l, id.cd, 2);
    l_hex(&l, id.e, 2); l_str(&l, " REV "); l_hex(&l, id.rev, 2); } log_line(&l);
    if (id_rc != 1) { log_msg("NO CS43198"); return -1; }
    struct cs43198_play pc = { rates[cur].sprate, 0x02u, 1u, 0x02u, vol_code(), 0x20u };
    setup_rc = cs43198_play_setup(&dac, &pc, dac_sleep, &tr);
    l_init(&l); l_str(&l, "DAC SETUP "); l_str(&l, setup_rc == 0 ? "OK" : setup_rc == 1 ? "NO XTAL READY" : "I2C ERR");
    log_line(&l);
    if (setup_rc < 0) return -2;
    (void)cs43198_mute(&dac, 1);                 /* silent until the first track's data is in the ring */
    if (stream_start()) { log_msg("STREAM START FAILED"); return -3; }
    log_rate("I2S ON ");
    on_rc = cs43198_output_on(&dac, dac_sleep, &tr);
    k_sleep(500u * MS);
    unmute_lines();
    ring_resync();
    soak_reset();
    return 0;
}

/* ---- ring position, fill, rate ------------------------------------------------------------------------ */
static void write_silence(uint32_t n);

static void ring_poll(void)
{
    uint32_t a = rk_dma_src_now(DMA_CH) - (uint32_t)(uintptr_t)ring;
    k_time_t now = port_now();
    if (a >= RING_FRAMES * 8u)
        return;                                  /* between LLIs: skip this sample */
    uint32_t pos = a / 8u;
    uint32_t d = (pos + RING_FRAMES - pos_last) % RING_FRAMES;
    if (now - meas_last > 40u * MS) {
        /* the loop stalled: at 192 kHz the ring wraps in 85 ms, so a longer gap can hide a whole turn. Count it,
           restart the rate window; the frame count stays as seen (it may be one turn short). */
        if (rd_trk >= 0 && !paused && !draining) {
        gaps++;
        struct line l; l_init(&l); l_str(&l, "GAP "); l_dec(&l, (uint32_t)((now - meas_last) / MS), 1); l_str(&l, "MS PH ");
          l_hex(&l, persist->phase, 2); log_line(&l);
        }
        meas_t0 = now;
        meas_f0 = played + d;
    }
    meas_last = now;
    pos_last = pos;
    played += d;
    int32_t fill = (int32_t)(written - played);
    if (fill < 0) {
        /* only a shortfall while track data is due counts; idle / paused / draining rings hold silence */
        if (rd_trk >= 0 && !paused && !draining) {
            underruns++;
        { struct line l; l_init(&l); l_str(&l, "UNDERRUN BY "); l_dec(&l, (uint32_t)-fill, 1); l_str(&l, " PH ");
          l_hex(&l, persist->phase, 2); l_str(&l, " T "); l_dec(&l, now_ms(), 1); log_line(&l); }
        }
        written = played + 64u;                  /* resync ahead, silence instead of the old ring content */
        write_silence(LEAD_FRAMES - 64u);
        fill = LEAD_FRAMES;
    }
    fill_now_frames = (uint32_t)fill;
    if ((uint32_t)fill < fill_min_frames && rd_trk >= 0 && !paused) fill_min_frames = (uint32_t)fill;
    k_time_t dt = now - meas_t0;
    if (dt >= (k_time_t)MEAS_MS * MS) {
        uint64_t fr = played - meas_f0;
        if (meas_windows++) {
            meas_fs_x100 = (uint32_t)(fr * 100u * (1000u * MS) / dt);
            if (!meas_min_x100 || meas_fs_x100 < meas_min_x100) meas_min_x100 = meas_fs_x100;
            if (meas_fs_x100 > meas_max_x100) meas_max_x100 = meas_fs_x100;
        }
        meas_t0 = now;
        meas_f0 = played;
    }
}

/* ---- storage ------------------------------------------------------------------------------------- */
static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    struct sd_card *c = (struct sd_card *)ctx;
    uint8_t *p = (uint8_t *)dst;
    while (n) {
        uint32_t k = n > STAGE_SECT ? STAGE_SECT : n;
        if (sd_read(c, lba, k, p))
            return -1;
        lba += k;
        n -= k;
        p += k * 512u;
    }
    return 0;
}

/* timed read for the stream */
static int stream_read(uint32_t lba, uint32_t n, void *dst)
{
    k_time_t t0 = port_now();
    int e = sd_read(&card, lba, n, dst);
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    reads++;
    read_us_sum += us;
    read_bytes += (uint64_t)n * 512u;
    if (us > read_us_max) read_us_max = us;
    if (us > 10000u) read_slow++;
    if (e) read_errs++;
    return e;
}

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int name_cmp(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) { a++; b++; }
    return up(*a) - up(*b);
}
static int is_wav(const char *n)
{
    int k = 0;
    while (n[k]) k++;
    return k > 4 && n[k - 4] == '.' && up(n[k - 3]) == 'W' && up(n[k - 2]) == 'A' && up(n[k - 1]) == 'V';
}

static struct fs_dir dir;
static struct fs_entry ent;

static void scan(void)
{
    struct fs_entry root = { .cluster = 0 }, sub;
    int have_sub = 0;
    if (fs_opendir(&vol, &dir, &root) == 0) {
        while (fs_readdir(&dir, &ent) > 0)
            if ((ent.attr & FS_ATTR_DIR) && name_cmp(ent.name, "M8A") == 0) { sub = ent; have_sub = 1; break; }
    }
    const struct fs_entry *d = have_sub ? &sub : &root;
    folder[0] = 0;
    { const char *f = have_sub ? "/M8A" : "/ (ROOT)"; int i = 0; while (f[i] && i < 15) { folder[i] = f[i]; i++; } folder[i] = 0; }
    if (fs_opendir(&vol, &dir, d))
        return;
    int n = 0, r;
    while (n < MAXTRK && (r = fs_readdir(&dir, &ent)) > 0) {
        if ((ent.attr & FS_ATTR_DIR) || !is_wav(ent.name) || !ent.size)
            continue;
        /* insert sorted by name */
        int k = n;
        while (k > 0 && name_cmp(trk[k - 1].name, ent.name) > 0) { trk[k] = trk[k - 1]; k--; }
        struct track *t = &trk[k];
        int i = 0;
        for (; ent.name[i] && i < NAMEC - 1; i++) t->name[i] = ent.name[i];
        t->name[i] = 0;
        t->cluster = ent.cluster;
        t->size = ent.size;
        t->contiguous = ent.contiguous;
        t->opened = t->bad = 0;
        t->why = 0;
        n++;
    }
    ntrk = n;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }

/* file byte offset -> device LBA and sectors left in that run; 0 = beyond the runs */
static int file_lba(uint32_t off, uint32_t *lba, uint32_t *left)
{
    uint32_t s = off / 512u;
    for (uint32_t i = 0; i < nruns; i++) {
        if (s < runs[i].sectors) { *lba = runs[i].lba + s; *left = runs[i].sectors - s; return 1; }
        s -= runs[i].sectors;
    }
    return 0;
}

/* n <= 64 header bytes at file offset off (may cross a sector) */
static uint8_t hdr_sec[1024] __attribute__((aligned(4)));
static int file_bytes(uint32_t off, uint8_t *dst, uint32_t n)
{
    uint32_t lba, left;
    if (!file_lba(off, &lba, &left))
        return -1;
    uint32_t k = left >= 2u ? 2u : 1u;
    if (dev_read(&card, lba, k, hdr_sec))
        return -1;
    uint32_t o = off % 512u;
    if (o + n > k * 512u) {
        if (k == 2u || !file_lba(off + (512u - o), &lba, &left) || dev_read(&card, lba, 1, hdr_sec + 512))
            return -1;
    }
    for (uint32_t i = 0; i < n; i++) dst[i] = hdr_sec[o + i];
    return 0;
}

/* the track whose runs[] and rd_data_* are loaded (-1 = none): a re-open of the same track (a jump to the track the
 * feed loop just opened, a seek inside the playing one) needs no card reads. Before 2026-12-22 every jump re-read the
 * cluster chain: on a FAT32 card ~70 single-sector reads for a 35 MB file, one 44 ms stall of the loop (ap30emu). */
static int loaded = -1;

static int open_track(int i)
{
    struct track *t = &trk[i];
    if (loaded == i) {                           /* runs[], rd_data_*, t->fs ... are this track's */
        t->opened = 1;
        rd_pos = rd_data_off;
        return 0;
    }
    loaded = -1;
    struct fs_entry e = { .cluster = t->cluster, .size = t->size, .contiguous = t->contiguous };
    uint32_t total = 0;
    int r = fs_extents(&vol, &e, runs, MAXRUNS, &nruns, &total);
    t->opened = 1;
    t->bad = 1;
    if (r == FS_ENOSPC) { t->why = "TOO FRAGMENTED"; return -1; }
    if (r) { t->why = "CLUSTER CHAIN"; return -1; }
    if (t->size > 0xFFFFFFF0u) { t->why = "OVER 4 GB"; return -1; }
    uint8_t h[64];
    if (file_bytes(0, h, 12)) { t->why = "READ ERROR"; return -1; }
    if (rd32(h) != 0x46464952u || rd32(h + 8) != 0x45564157u) { t->why = "NOT RIFF WAVE"; return -1; }
    uint32_t off = 12, fsz = (uint32_t)t->size;
    int have_fmt = 0;
    uint16_t fmt = 0, ch = 0, bits = 0, align = 0;
    uint32_t fs = 0;
    for (int guard = 0; guard < 64 && off + 8u <= fsz; guard++) {
        if (file_bytes(off, h, 8)) { t->why = "READ ERROR"; return -1; }
        uint32_t cid = rd32(h), csz = rd32(h + 4);
        if (cid == 0x20746D66u) {                /* "fmt " */
            if (csz < 16u || file_bytes(off + 8u, h, csz >= 40u ? 40u : 16u)) { t->why = "BAD FMT"; return -1; }
            fmt = (uint16_t)rd16(h); ch = (uint16_t)rd16(h + 2); fs = rd32(h + 4); align = (uint16_t)rd16(h + 12);
            bits = (uint16_t)rd16(h + 14);
            if (fmt == 0xFFFEu) fmt = csz >= 40u ? (uint16_t)rd16(h + 24) : 0;   /* EXTENSIBLE: sub-format GUID */
            have_fmt = 1;
        } else if (cid == 0x61746164u) {         /* "data" */
            if (!have_fmt) { t->why = "DATA BEFORE FMT"; return -1; }
            if (fmt != 1u) { t->why = fmt == 3u ? "FLOAT: NOT YET" : "NOT PCM"; return -1; }
            if (ch < 1u || ch > 2u) { t->why = "CHANNELS"; return -1; }
            if (bits != 16u && bits != 24u && bits != 32u) { t->why = "BIT DEPTH"; return -1; }
            if (align != ch * bits / 8u) { t->why = "BLOCK ALIGN"; return -1; }
            if (rate_index(fs) < 0) { t->why = "RATE"; return -1; }
            uint32_t dstart = off + 8u, len = csz;
            if (!len || len == 0xFFFFFFFFu || dstart + len > fsz || dstart + len < dstart) len = fsz - dstart;
            rd_bpf = align;
            len -= len % rd_bpf;
            if (!len) { t->why = "NO AUDIO"; return -1; }
            rd_data_off = dstart;
            rd_data_end = dstart + len;
            rd_pos = dstart;
            t->fs = fs; t->ch = (uint8_t)ch; t->bits = (uint8_t)bits; t->frames = len / rd_bpf;
            t->bad = 0;
            t->why = 0;
            loaded = i;
            return 0;
        }
        off += 8u + csz + (csz & 1u);
        if (off < 12u) break;                    /* wrapped */
    }
    t->why = have_fmt ? "NO DATA CHUNK" : "NO FMT CHUNK";
    return -1;
}

/* convert n frames from src into the ring at ring index wi */
static void convert(const uint8_t *src, uint32_t n, uint32_t wi, const struct track *t)
{
    for (uint32_t k = 0; k < n; k++) {
        uint32_t l, r;
        if (t->bits == 16u) {
            l = (uint32_t)rd16(src) << 16; src += 2;
            if (t->ch == 2u) { r = (uint32_t)rd16(src) << 16; src += 2; } else r = l;
        } else if (t->bits == 24u) {
            l = (uint32_t)src[0] << 8 | (uint32_t)src[1] << 16 | (uint32_t)src[2] << 24; src += 3;
            if (t->ch == 2u) { r = (uint32_t)src[0] << 8 | (uint32_t)src[1] << 16 | (uint32_t)src[2] << 24; src += 3; } else r = l;
        } else {
            l = rd32(src); src += 4;
            if (t->ch == 2u) { r = rd32(src); src += 4; } else r = l;
        }
        ring[2u * wi] = l;
        ring[2u * wi + 1u] = r;
        if (++wi == RING_FRAMES) wi = 0;
    }
}

static void write_silence(uint32_t n)
{
    uint32_t wi = written % RING_FRAMES;
    for (uint32_t k = 0; k < n; k++) {
        ring[2u * wi] = 0;
        ring[2u * wi + 1u] = 0;
        if (++wi == RING_FRAMES) wi = 0;
    }
    written += n;
}

static void push_bnd(int t, uint32_t frame0)
{
    if (nbnd == NBND) { for (int i = 1; i < NBND; i++) bnd[i - 1] = bnd[i]; nbnd--; }
    bnd[nbnd].at = written; bnd[nbnd].t = t; bnd[nbnd].frame0 = frame0;
    nbnd++;
}

/* drop what is queued: new data starts LEAD_FRAMES ahead, with silence (not the old samples) in front of it.
   Only the first 64 frames after the read position keep old data; the DAC is muted while they play. */
static void flush(void)
{
    ring_poll();
    written = played + 64u;
    write_silence(LEAD_FRAMES - 64u);
    nbnd = 0;
}

/* the track and frame at the play head */
static int head(int *t, uint32_t *frame)
{
    for (int i = nbnd - 1; i >= 0; i--)
        if ((int32_t)(played - bnd[i].at) >= 0) {
            *t = bnd[i].t;
            uint32_t f = bnd[i].frame0 + (played - bnd[i].at);
            if (bnd[i].t >= 0 && f > trk[bnd[i].t].frames) f = trk[bnd[i].t].frames;
            *frame = f;
            return 1;
        }
    return 0;
}

/* one chunk of the reading track into the ring; 0 = nothing to do */
static int feed_chunk(uint32_t space)
{
    struct track *t = &trk[rd_trk];
    if (rd_pos >= rd_data_end) { rd_done = 1; return 0; }
    uint32_t lba, left;
    if (!file_lba(rd_pos, &lba, &left)) { rd_done = 1; t->bad = 1; t->why = "SHORT FILE"; return 0; }
    uint32_t o = rd_pos % 512u;
    uint32_t want = space * rd_bpf + o;          /* bytes wanted from the sector start */
    if (want > rd_data_end - rd_pos + o) want = rd_data_end - rd_pos + o;
    uint32_t ns = (want + 511u) / 512u;
    if (ns > STAGE_SECT) ns = STAGE_SECT;
    if (ns > left) ns = left;
    if (stream_read(lba, ns, stage)) {
        struct line l; l_init(&l); l_str(&l, "READ ERROR, SKIP "); l_up(&l, t->name, 30); log_line(&l);
        t->bad = 1; t->why = "READ ERROR MID-FILE";
        rd_done = 1;
        return 0;
    }
    uint32_t avail = ns * 512u - o;
    if (avail > rd_data_end - rd_pos) avail = rd_data_end - rd_pos;
    uint32_t n = avail / rd_bpf;
    if (n > space) n = space;
    if (!n) {                                    /* a frame across the run's last sector: read it in two parts */
        uint8_t tmp[8];
        if (file_bytes(rd_pos, tmp, rd_bpf)) { rd_done = 1; return 0; }
        convert(tmp, 1, written % RING_FRAMES, t);
        written += 1; rd_pos += rd_bpf;
        return 1;
    }
    uint32_t wi = written % RING_FRAMES;
    convert(stage + o, n, wi, t);
    written += n;
    rd_pos += n * rd_bpf;
    return 1;
}

/* start reading track i at frame f (the caller has placed `written`) */
static int begin_track(int i, uint32_t f)
{
    if (!trk[i].opened || !trk[i].bad) {
        if (open_track(i)) {
            struct line l; l_init(&l); l_str(&l, "SKIP "); l_up(&l, trk[i].name, 22); l_str(&l, ": ");
            l_str(&l, trk[i].why); log_line(&l);
            skipped++;
            return -1;
        }
    } else
        return -1;
    if (f >= trk[i].frames) f = 0;
    rd_pos = rd_data_off + f * rd_bpf;
    rd_trk = i;
    rd_done = 0;
    push_bnd(i, f);
    return 0;
}

/* next playable track after i (wrapping), -1 = none */
static int next_from(int i, int dir_)
{
    for (int k = 1; k <= ntrk; k++) {
        int j = ((i + dir_ * k) % ntrk + ntrk) % ntrk;
        if (!trk[j].opened || !trk[j].bad) return j;
    }
    return -1;
}

/* move playback to track t at frame f now: flush what is queued, re-clock if needed */
static void jump(int t, uint32_t f)
{
    for (int tries = 0; tries < ntrk && t >= 0; tries++) {
        if (!trk[t].opened && open_track(t)) {
            struct line l; l_init(&l); l_str(&l, "SKIP "); l_up(&l, trk[t].name, 22); l_str(&l, ": ");
            l_str(&l, trk[t].why); log_line(&l);
            skipped++;
            t = next_from(t, 1);
            continue;
        }
        if (trk[t].bad) { t = next_from(t, 1); continue; }
        int ri = rate_index(trk[t].fs);
        (void)cs43198_mute(&dac, 1);
        if ((unsigned)ri != cur) {
            if (reclock((unsigned)ri)) return;
            (void)cs43198_mute(&dac, 1);
        } else {
            k_sleep(30u * MS);                   /* soft ramp before the data under the head changes */
            flush();
        }
        trk[t].opened = 0;                       /* re-open: sets rd_* for this track */
        if (begin_track(t, f) == 0) {
            fill_min_frames = RING_FRAMES;
            if (!paused) {
                /* unmute once the first data is queued (the loop fills the ring right after) */
                while (feed_chunk(RING_FRAMES - 1u - (written - played))) { ring_poll(); if (written - played > RING_FRAMES / 2u) break; }
                (void)cs43198_mute(&dac, muted_dac);
            }
            struct line l; l_init(&l); l_str(&l, "PLAY "); l_up(&l, trk[t].name, 30); log_line(&l);
            return;
        }
        t = next_from(t, 1);
    }
    rd_trk = -1;
    log_msg("NOTHING PLAYABLE");
}

/* keep the ring full: next tracks at the same rate are appended without a gap */
static void feed(void)
{
    for (int iter = 0; iter < 6; iter++) {
        ring_poll();
        uint32_t fill = written - played;
        if (fill + 512u >= RING_FRAMES) return;
        uint32_t space = RING_FRAMES - 1u - fill;
        if (paused || rd_trk < 0) { write_silence(space > 4096u ? 4096u : space); continue; }
        if (!rd_done) { if (feed_chunk(space)) continue; }
        if (!rd_done) continue;
        /* the reading track ended: next one */
        int nt = repeat_one ? rd_trk : next_from(rd_trk, 1);
        if (nt < 0) { write_silence(space > 4096u ? 4096u : space); continue; }
        if (!trk[nt].opened) {
            if (open_track(nt)) {
                struct line l; l_init(&l); l_str(&l, "SKIP "); l_up(&l, trk[nt].name, 22); l_str(&l, ": ");
                l_str(&l, trk[nt].why); log_line(&l);
                skipped++;
                rd_trk = nt;                      /* move on past it next round */
                continue;
            }
        } else if (trk[nt].bad) { rd_trk = nt; continue; }
        if (rate_index(trk[nt].fs) == (int)cur) {
            trk[nt].opened = 0;
            if (begin_track(nt, 0) == 0) {        /* same rate: no gap */
                struct line l; l_init(&l); l_str(&l, "NEXT "); l_up(&l, trk[nt].name, 30); l_str(&l, " NO GAP"); log_line(&l);
            }
            continue;
        }
        /* rate change: let the queued audio play out, silence behind it, then re-clock */
        uint32_t end_at = written;
        draining = 1;
        while ((int32_t)(played - end_at) < 0) {
            uint32_t sp = RING_FRAMES - 1u - (written - played);
            write_silence(sp > 4096u ? 4096u : sp);
            k_sleep(5u * MS);
            ring_poll();
        }
        draining = 0;
        jump(nt, 0);
        return;
    }
}

static void do_seek(int dir_)
{
    int t; uint32_t f;
    if (!head(&t, &f) || t < 0) return;
    uint32_t step = trk[t].fs * 10u;
    if (dir_ > 0) {
        if (f + step >= trk[t].frames) { jump(next_from(t, 1), 0); return; }
        f += step;
    } else
        f = f > step ? f - step : 0;
    jump(t, f);
}

static void do_pause(void)
{
    int t; uint32_t f;
    if (!paused) {
        (void)cs43198_mute(&dac, 1);
        k_sleep(30u * MS);
        ring_poll();
        if (head(&t, &f) && t >= 0) { rd_trk = t; trk[t].opened = 0; (void)open_track(t); rd_pos = rd_data_off + f * rd_bpf; rd_done = 0; }
        flush();
        if (rd_trk >= 0) push_bnd(rd_trk, (rd_pos - rd_data_off) / rd_bpf);
        paused = 1;
        log_msg("PAUSE");
    } else {
        flush();
        paused = 0;
        if (rd_trk >= 0) push_bnd(rd_trk, (rd_pos - rd_data_off) / rd_bpf);
        while (feed_chunk(RING_FRAMES - 1u - (written - played))) { ring_poll(); if (written - played > RING_FRAMES / 2u) break; }
        (void)cs43198_mute(&dac, muted_dac);
        log_msg("RESUME");
    }
}

static void audio_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    rk_dmac1_init();
    mshc_use_dma((int)SD_DMA_CH);
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    rk_i2s1_init();

    /* microSD: identify, 4-bit, high speed, mount */
    phase(0x10);
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { log_msg("NO MICROSD CARD"); for (;;) k_sleep(1000u * MS); }
    sd_err = sd_identify(&card, MSHC_SDMMC);
    if (!sd_err && card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0)
            sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    {
        struct line l; l_init(&l); l_str(&l, "SD "); l_err(&l, sd_err);
        if (!sd_err) { l_str(&l, " "); l_dec(&l, card.width, 1); l_str(&l, "-BIT "); l_dec(&l, card.clk_hz / 1000000u, 1); l_str(&l, " MHZ"); }
        log_line(&l);
    }
    if (sd_err) { for (;;) k_sleep(1000u * MS); }
    phase(0x11);
    {
        static uint32_t s0[128];
        static struct part_sd0 m;
        if (sd_read(&card, 0, 1, s0) || !part_map_sd0(&m, (const uint8_t *)s0, card.sectors)) {
            log_msg("SD: NO MBR / VOLUME");
            for (;;) k_sleep(1000u * MS);
        }
        mount_err = fs_mount(&vol, dev_read, &card, m.start, m.sectors);
        struct line l; l_init(&l); l_str(&l, "MOUNT "); l_str(&l, mount_err ? "FAILED" : vol.type == FS_EXFAT ? "EXFAT" : "FAT32");
        log_line(&l);
        if (mount_err) { for (;;) k_sleep(1000u * MS); }
    }
    phase(0x12);
    scan();
    {
        struct line l; l_init(&l); l_str(&l, "FOLDER "); l_str(&l, folder); l_str(&l, ": "); l_dec(&l, (uint32_t)ntrk, 1);
        l_str(&l, " WAV"); log_line(&l);
    }

    /* the first playable track sets the starting rate */
    int first = -1;
    for (int i = 0; i < ntrk && first < 0; i++) {
        if (open_track(i) == 0) first = i;
        else { struct line l; l_init(&l); l_str(&l, "SKIP "); l_up(&l, trk[i].name, 22); l_str(&l, ": "); l_str(&l, trk[i].why); log_line(&l); skipped++; }
    }
    if (first >= 0) cur = (unsigned)rate_index(trk[first].fs);
    phase(0x13);
    if (audio_start()) { for (;;) k_sleep(1000u * MS); }
    if (first >= 0) jump(first, 0);
    else log_msg("NO PLAYABLE WAV");

    phase(0x20);
    uint32_t t_int = now_ms();
    for (;;) {
        if (streaming) {
            feed();
            if (rk_i2s1_status() & 2u) { i2s_underruns++; rk_i2s1_clear_underrun(); }
            if (!rk_dma_busy(DMA_CH)) { ring_stops++; streaming = 0; log_msg("DMA RING STOPPED"); }
        }
        if (now_ms() - t_int >= 500u) {
            uint8_t v;
            if (cs43198_read(&dac, CS43198_INT_STATUS2, &v) == 0) { int2_acc |= v; soak_int2 |= v; }
            else dac_errs++;
            t_int = now_ms();
            if (!soak_logged && now_ms() - soak_t0 >= SOAK_MS) {
                soak_logged = 1;
                int clean = underruns + i2s_underruns == soak_under0 && ring_stops == soak_stops0 && !soak_int2;
                struct line l; l_init(&l); l_str(&l, "SOAK 30 MIN AT "); l_dec(&l, rates[cur].fs, 1);
                l_str(&l, clean ? ": CLEAN" : ": NOT CLEAN"); log_line(&l);
            }
        }
        if (cmd_next) { cmd_next = 0; phase(0x30); int t, f0; uint32_t f; (void)f0; if (head(&t, &f) && t >= 0) jump(next_from(t, 1), 0); else if (ntrk) jump(next_from(-1, 1), 0); phase(0x20); }
        if (cmd_prev) {
            cmd_prev = 0; phase(0x31);
            int t; uint32_t f;
            if (head(&t, &f) && t >= 0) jump(f > trk[t].fs * 3u ? t : next_from(t, -1), 0);   /* > 3 s in: restart */
            phase(0x20);
        }
        if (cmd_seek) { int d = cmd_seek; cmd_seek = 0; phase(0x32); do_seek(d); phase(0x20); }
        if (cmd_pause) { cmd_pause = 0; phase(0x33); do_pause(); phase(0x20); }
        if (cmd_repeat) { cmd_repeat = 0; repeat_one = !repeat_one; log_msg(repeat_one ? "REPEAT ONE ON" : "REPEAT ONE OFF"); }
        if (cmd_mute >= 0) {
            muted_dac = cmd_mute; cmd_mute = -1;
            if (!paused) (void)cs43198_mute(&dac, muted_dac);
            log_msg(muted_dac ? "DAC MUTE ON" : "DAC MUTE OFF");
        }
        int32_t w = input_wheel_take();
        if (w) {
            int v = vol_db - (int)w;
            if (v < 20) v = 20;
            if (v > 80) v = 80;
            if (v != vol_db) { vol_db = v; (void)cs43198_set_volume(&dac, vol_code()); }
        }
        k_sleep(2u * MS);
    }
}

/* ---- drawing ---------------------------------------------------------------------------------- */
#define CORNER_R 62
static int isqrt(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }
static int inset(int y)
{
    int d = y < PANEL_H / 2 ? y : PANEL_H - 1 - (y + 7);
    if (d >= CORNER_R) return 1;
    int dy = CORNER_R - d;
    return CORNER_R - isqrt(CORNER_R * CORNER_R - dy * dy) + 1;
}
static int row_y;
static void row(struct line *l, uint16_t fg)
{
    int x = inset(row_y), max = (PANEL_W - 2 * x) / 6;
    l_pad(l);
    if (max < LINE_CH) l->s[max] = 0;
    con_text(x, row_y, l->s, fg, BLACK, 1);
    row_y += 9;
}
static void row_s(const char *s, uint16_t fg) { struct line l; l_init(&l); l_str(&l, s); row(&l, fg); }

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

#define NPAGES 3
static int page;

static void l_fs(struct line *l, uint32_t x100) { l_dec(l, x100 / 100u, 1); l_str(l, "."); l_dec(l, (x100 % 100u) / 10u, 1); }
static void l_ppm(struct line *l, uint32_t x100, uint32_t fs)
{
    uint64_t a = (uint64_t)fs * 100u;
    int neg = x100 < a;
    uint64_t d = (neg ? a - x100 : x100 - a) * 10000u / fs;
    l_str(l, neg ? "-" : "+"); l_dec(l, (uint32_t)d, 1); l_str(l, " PPM");
}
static void l_ms(struct line *l, uint32_t frames, uint32_t fs) { l_dec(l, (uint32_t)((uint64_t)frames * 1000u / fs), 1); l_str(l, "MS"); }

static void draw_page_rows(void)
{
    struct line l;
    row_y = 4;
    l_init(&l); l_str(&l, "M8A WAV PLAYBACK  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/3");
    row(&l, YELLOW);
    const struct rk_i2c_stats *s = rk_i2c_stats(DAC_BUS);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " I2C "); l_dec(&l, s->xfers, 1); l_str(&l, "/");
    l_dec(&l, s->naks, 1); l_str(&l, "N/"); l_dec(&l, s->timeouts, 1); l_str(&l, "T");
    row(&l, s->timeouts ? RED : GREEN);

    if (page == 0) {
        int t = -1; uint32_t f = 0;
        int ok = head(&t, &f) && t >= 0;
        l_init(&l);
        if (ok) { l_dec(&l, (uint32_t)t + 1u, 1); l_str(&l, "/"); l_dec(&l, (uint32_t)ntrk, 1); l_str(&l, " "); l_up(&l, trk[t].name, 40); }
        else l_str(&l, ntrk ? "-" : "NO TRACKS");
        row(&l, CYAN);
        l_init(&l);
        if (ok) {
            const struct track *x = &trk[t];
            l_str(&l, paused ? "PAUSED " : "PLAYING "); l_dec(&l, x->fs, 1); l_str(&l, " HZ "); l_dec(&l, x->bits, 1);
            l_str(&l, " BIT "); l_str(&l, x->ch == 1u ? "MONO " : "STEREO ");
            l_mmss(&l, f / x->fs); l_str(&l, "/"); l_mmss(&l, x->frames / x->fs);
        } else l_str(&l, "STOPPED");
        row(&l, paused ? YELLOW : ok ? GREEN : RED);
        l_init(&l); l_str(&l, "VOLUME -"); l_dec(&l, (uint32_t)vol_db, 1); l_str(&l, " DB");
        l_str(&l, muted_dac ? " MUTED" : ""); l_str(&l, repeat_one ? " REPEAT ONE" : ""); row(&l, WHITE);
        uint32_t fs = rates[cur].fs;
        l_init(&l); l_str(&l, "RING "); l_ms(&l, fill_now_frames, fs); l_str(&l, " MIN "); l_ms(&l, fill_min_frames, fs);
        l_str(&l, " OF "); l_ms(&l, RING_FRAMES, fs); row(&l, WHITE);
        uint32_t du = underruns + i2s_underruns;
        l_init(&l); l_str(&l, "UNDERRUNS "); l_dec(&l, underruns, 1); l_str(&l, "+"); l_dec(&l, i2s_underruns, 1);
        l_str(&l, " STOPS "); l_dec(&l, ring_stops, 1); l_str(&l, " GAPS "); l_dec(&l, gaps, 1);
        row(&l, du || ring_stops ? RED : WHITE);
        l_init(&l); l_str(&l, "READS "); l_dec(&l, reads, 1); l_str(&l, " MAX "); l_dec(&l, read_us_max / 1000u, 1);
        l_str(&l, "."); l_dec(&l, (read_us_max % 1000u) / 100u, 1); l_str(&l, "MS >10MS "); l_dec(&l, read_slow, 1);
        l_str(&l, " ERR "); l_dec(&l, read_errs, 1); row(&l, read_errs ? RED : WHITE);
        l_init(&l); l_str(&l, "READ ");
        l_dec(&l, read_us_sum ? (uint32_t)(read_bytes * 1000000u / 1024u / read_us_sum) : 0u, 1);
        l_str(&l, " KB/S  SKIPPED "); l_dec(&l, skipped, 1); l_str(&l, " RECLOCKS "); l_dec(&l, reclocks, 1);
        row(&l, WHITE);
        l_init(&l); l_str(&l, "MEASURED ");
        if (meas_fs_x100) { l_fs(&l, meas_fs_x100); l_str(&l, " HZ "); l_ppm(&l, meas_fs_x100, fs); }
        else l_str(&l, "(AFTER 20 S)");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "  RANGE ");
        if (meas_min_x100) { l_ppm(&l, meas_min_x100, fs); l_str(&l, " .. "); l_ppm(&l, meas_max_x100, fs); }
        else l_str(&l, "-");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "DAC ASP ERR BITS "); l_hex(&l, int2_acc, 2); l_str(&l, " DAC ERRS "); l_dec(&l, dac_errs, 1);
        row(&l, int2_acc ? YELLOW : WHITE);
        {
            uint32_t el = (now_ms() - soak_t0) / 1000u;
            uint32_t du2 = underruns + i2s_underruns - soak_under0, ds = ring_stops - soak_stops0;
            int bad = du2 || ds || soak_int2;
            l_init(&l); l_str(&l, "SOAK "); l_mmss(&l, el); l_str(&l, " AT "); l_dec(&l, fs, 1); l_str(&l, " ");
            l_str(&l, bad ? "NOT CLEAN" : el >= SOAK_MS / 1000u ? "30 MIN CLEAN" : "CLEAN SO FAR");
            row(&l, bad ? RED : el >= SOAK_MS / 1000u ? GREEN : WHITE);
        }
        row_s("PLAY PAUSE  L/R TRACK  UP/DN SEEK 10S", GREY);
        row_s("A REPEAT ONE  B MUTE  WHEEL VOL  FN PAGE", GREY);
        row_s("HEADPHONES ON THE PLUG, NOT ON THE HEAD", RED);
    } else if (page == 1) {
        stack_rows();
        row_s("LOG:", CYAN);
        uint32_t nlog = log_head < LOG_N ? log_head : LOG_N;
        uint32_t fit = row_y < PANEL_H - 12 ? (uint32_t)(PANEL_H - 12 - row_y) / 9u : 0u;
        if (nlog > fit) nlog = fit;
        for (uint32_t i = log_head - nlog; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    } else {
        l_init(&l); l_str(&l, "FOLDER "); l_str(&l, folder); l_str(&l, " "); l_dec(&l, (uint32_t)ntrk, 1); l_str(&l, " WAV");
        row(&l, CYAN);
        int t = -1; uint32_t f;
        (void)head(&t, &f);
        int start = t > 6 ? t - 6 : 0;
        for (int i = start; i < ntrk && i < start + 16; i++) {
            const struct track *x = &trk[i];
            l_init(&l); l_str(&l, i == t ? ">" : " "); l_dec(&l, (uint32_t)i + 1u, 2); l_str(&l, " ");
            l_up(&l, x->name, 22); while (l.n < 27) l_str(&l, " ");
            if (x->opened && x->bad) l_str(&l, x->why ? x->why : "BAD");
            else if (x->opened) { l_dec(&l, x->fs / 100u, 1); l_str(&l, "/"); l_dec(&l, x->bits, 1); l_str(&l, x->ch == 1u ? " M" : ""); }
            row(&l, x->opened && x->bad ? RED : i == t ? YELLOW : WHITE);
        }
    }
}

/* design_review D5: rows overwrite themselves (padded to full width on black), so the screen is cleared only when
   the page changes; otherwise just the rows below the last one drawn are cleared. Clearing the whole panel before
   every redraw showed as a flicker on the device (M10a R1). */
static void draw_page(void)
{
    static int last_page = -1, last_end = PANEL_H;
    if (page != last_page) {
        panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
        last_page = page;
        last_end = 0;
    }
    draw_page_rows();
    if (row_y < last_end)
        panel_fill(0, row_y, PANEL_W - 1, last_end - 1, BLACK);
    last_end = row_y < PANEL_H ? row_y : PANEL_H;
}

static struct k_task t_audio, t_ui;

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t last = 0;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        int force = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_SELECT) page = (page + 1) % NPAGES;
            if (e.key == KEY_START) cmd_pause = 1;
            if (e.key == KEY_RIGHT) cmd_next = 1;
            if (e.key == KEY_LEFT) cmd_prev = 1;
            if (e.key == KEY_UP) cmd_seek = 1;
            if (e.key == KEY_DOWN) cmd_seek = -1;
            if (e.key == KEY_A) cmd_repeat = 1;
            if (e.key == KEY_B && cmd_mute < 0) cmd_mute = !muted_dac;
        }
        uint32_t t = now_ms();
        if (force || t - last >= 500u) {
            draw_page();
            last = t;
        }
    }
}

/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_audio[1536] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def audio_def = { "audio", audio_entry, 0, s_audio, 1536, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

void rk_irq8_handler(void)
{
    record(0x10);
    REG32(NVIC_ICER(0)) = 1u << 8;
}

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

    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);

    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    /* card detect (GPIO0_11) as a GPIO input, as M6b */
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    /* wheel A, PLAYON, wheel B: GPIO, pulls off (stock) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    /* audio lines GPIO2_1, GPIO2_2, GPIO2_14, GPIO1_4 and GPIO0_12 as GPIO; driven only by the audio task */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        boots = ++persist->boots;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    k_init();
    k_task_create(&t_audio, &audio_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);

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
