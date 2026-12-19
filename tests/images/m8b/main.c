/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M8b, part 1: the audio engine across both cores (MUNIX specs architecture.md § 3.4, § 7.1-7.2).
 *  - core A starts core B with the executive (protocol 2.0), places the WAV module (.mmod, embedded) in code slot A
 *    and data slot A, and registers it (COREB_R_MODULE);
 *  - core A's stream service reads the files of folder "M8B" on the microSD (or the root) and writes their bytes
 *    into the 64 KiB input ring in HIGHRAM1; each file is one stream (COREB_R_OPEN);
 *  - core B decodes with the module into the 8192-frame PCM ring in HIGHRAM1; DMAC1 plays that ring to I2S1;
 *  - a stream at the rate already playing follows the previous one with no gap; a new rate: core B stops at the
 *    boundary (COREB_E_FORMAT), core A lets the ring play out, re-clocks, and says where the DMA restarted (GO);
 *  - skip = FLUSH + OPEN; seek = FLUSH + OPEN + SEEK (the module turns a frame into a byte position); pause
 *    suspends the DMA channel, so the music resumes on the exact frame.
 * Measured: core B's time in decode() (load %), the slowest decode call, input waits, PCM underruns seen by
 * either side, card reads, the frame rate over 10 s windows, a soak timer.
 * Keys: Play pause, Right / Left track, Up / Down seek +-10 s, A repeat one, B DAC mute, wheel volume, Function page.
 *
 * Listening: headphones on the plug, NOT on the head; the level starts at -40 dB, at most -20 dB.
 * Never touched: GPIO0_14, GPIO1_0 as GPIO, any flash write (read-only storage driver).
 * Depends on M3b's answer that DMAC1 can stream from HIGHRAM1 (risk R2).
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/mailbox.h"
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
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"
#include "munix/coreb_module.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define EV_MB0 2u
#define EV_MB2 4u
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 400000u                  /* as stock on the AP30 (audio.md § Pins): a re-clock polls the DAC */
#define DMA_CH 5u                                /* I2S1 TX, as stock */
#define SD_DMA_CH 1u
static int clk_rc = 99;
static uint32_t sys_hz = 48000000u;
static volatile uint32_t coreb_hz;

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D384231u                /* "M8B1" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M8B_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

_Static_assert(CFG_BUF_M8B_PCM_RING_BASE == COREB_PCM_RING && CFG_BUF_M8B_IN_RING_BASE == COREB_IN_RING &&
               CFG_BUF_M8B_CODE_A_BASE == COREB_CODE_SLOT(0) && CFG_BUF_M8B_DATA_A_BASE == COREB_DATA_SLOT(0),
               "buffers match the core-B memory map");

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

/* ---- core B ---------------------------------------------------------------------------------- */
static struct k_task t_main, t_ui;
static volatile int coreb_ok, coreb_fault;
#define CB (rk_coreb_ctrl())

void rk_irq9_handler(void)
{
    rk_mbox_ack(COREB_DB_CTRL);
    k_signal(&t_main, EV_MB0);
}

void rk_irq11_handler(void)
{
    rk_mbox_ack(COREB_DB_URGENT);
    coreb_fault = 1;
    k_signal(&t_main, EV_MB2);
}

static uint32_t cmd_seq;
static int send(uint32_t type, const uint32_t *w)
{
    struct coreb_rec r = { type, ++cmd_seq, { 0 } };
    for (unsigned i = 0; i < 6u && w; i++)
        r.w[i] = w[i];
    if (coreb_ring_push(&CB->cmd, &r) != 0)
        return -1;
    rk_mbox_ring(COREB_DB_CTRL, COREB_DB_CTRL, cmd_seq);
    return 0;
}

/* engine events arrive between replies: they wait here until the main loop handles them */
#define EVQ 16u
static struct coreb_rec evq[EVQ];
static uint32_t evq_h, evq_t;
static void evq_put(const struct coreb_rec *r)
{
    if (evq_h - evq_t < EVQ) evq[evq_h++ % EVQ] = *r;
}

/* one command and its reply; events that arrive meanwhile are queued */
static int call(uint32_t type, const uint32_t *w, struct coreb_rec *out)
{
    if (!coreb_ok || send(type, w))
        return -1;
    uint32_t seq = cmd_seq;
    k_time_t end = k_now() + 200u * MS;
    for (;;) {
        struct coreb_rec r;
        int n = coreb_ring_pop(&CB->evt, &r);
        if (n < 0)
            return -2;
        if (n == 1) {
            if (r.seq == seq && (r.type == type || r.type == COREB_R_ERROR)) {
                *out = r;
                return r.type == type ? 0 : -3;
            }
            evq_put(&r);
            continue;
        }
        k_time_t now = k_now();
        if (now >= end)
            return -4;
        uint32_t got;
        k_wait(EV_MB0, (uint32_t)(end - now), &got);
    }
}

static int coreb_start(void)
{
    uint32_t t;
    if (rk_coreb_powered() && rk_coreb_power_off(10u * MS, &t) != 0)
        return -1;
    if (rk_coreb_power_on(10u * MS, &t) != 0)
        return -2;
    uint32_t hz = rk_coreb_set_clock(100000000u);
    coreb_hz = hz;
    rk_mbox_init();
    rk_mbox_enable(COREB_DB_CTRL);
    rk_mbox_enable(COREB_DB_URGENT);
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_CTRL))) = 0x80u;
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_URGENT))) = 0x80u;
    REG32(NVIC_ICPR(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(2));
    REG32(NVIC_ISER(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(2));
    if (rk_coreb_load() != 0)
        return -3;
    (void)rk_coreb_ctrl_init(hz);
    rk_coreb_release();
    k_time_t end = k_now() + 500u * MS;
    for (;;) {
        struct coreb_rec r;
        if (coreb_ring_pop(&CB->evt, &r) == 1 && r.type == COREB_R_READY)
            break;
        if (k_now() >= end)
            return -4;
        uint32_t got;
        k_wait(EV_MB0, 10u * MS, &got);
    }
    coreb_ok = CB->state == COREB_ST_READY;
    return coreb_ok ? 0 : -5;
}

extern const uint8_t rk_mod_wav_start[], rk_mod_wav_end[], rk_mod_flac_start[], rk_mod_flac_end[],
    rk_mod_mp3_start[], rk_mod_mp3_end[];

/* the embedded modules; two slots, loaded on demand (architecture.md § 3.5) */
struct catalog { const uint8_t *start, *end; uint32_t fmt[2]; struct rk_coreb_mod placed; };
static struct catalog cat[3] = {
    { rk_mod_wav_start, rk_mod_wav_end, { 0, 0 }, { 0 } },
    { rk_mod_flac_start, rk_mod_flac_end, { 0, 0 }, { 0 } },
    { rk_mod_mp3_start, rk_mod_mp3_end, { 0, 0 }, { 0 } },
};
#define NCAT 3
static int slot_owner[2] = { -1, -1 };          /* catalog index in each slot */
static volatile uint32_t module_loads;
static uint32_t playing_fmt;                    /* format of the stream core B decodes now (from its SEGMENT) */

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int place_in(unsigned slot, int k)
{
    struct coreb_rec r;
    uint32_t w[6] = { slot, 0, 0, 0, 0, 0 };
    if (slot_owner[slot] >= 0) {                /* unload first: the executive refuses a slot in use */
        if (call(COREB_R_MODULE, w, &r) || r.w[1]) return -1;
        slot_owner[slot] = -1;
    }
    int e = rk_coreb_module_place(slot, cat[k].start, (uint32_t)(cat[k].end - cat[k].start), &cat[k].placed);
    if (e) return e;
    w[1] = cat[k].placed.entry;
    w[2] = cat[k].placed.formats[0];
    w[3] = cat[k].placed.formats[1];
    if (call(COREB_R_MODULE, w, &r)) return -10;
    if (r.w[1]) return -20 - (int)r.w[1];
    slot_owner[slot] = k;
    module_loads++;
    struct line l; l_init(&l); l_str(&l, "MODULE "); l_up(&l, cat[k].placed.name, 12); l_str(&l, " IN SLOT ");
    l_str(&l, slot ? "B" : "A"); log_line(&l);
    return 0;
}

/* make sure a module for `fmt` is resident; 0 = yes */
static int ensure_module(uint32_t fmt)
{
    int k = -1;
    for (int i = 0; i < NCAT; i++)
        if (cat[i].fmt[0] == fmt || cat[i].fmt[1] == fmt) k = i;
    if (k < 0) return -1;
    for (unsigned s = 0; s < 2u; s++)
        if (slot_owner[s] == k) return 0;
    /* the victim: an empty slot, else the one the stream being decoded does not use */
    unsigned v = slot_owner[0] < 0 ? 0u : slot_owner[1] < 0 ? 1u : 2u;
    if (v == 2u) {
        int busy = -1;
        for (int i = 0; i < NCAT; i++)
            if (cat[i].fmt[0] == playing_fmt || cat[i].fmt[1] == playing_fmt) busy = i;
        v = slot_owner[0] == busy ? 1u : 0u;
    }
    return place_in(v, k);
}

static int load_module(void)
{
    for (int i = 0; i < NCAT; i++) {            /* formats straight from each container header */
        cat[i].fmt[0] = rd32(cat[i].start + 24);
        cat[i].fmt[1] = rd32(cat[i].start + 28);
    }
    int e = place_in(0, 0);                     /* WAV and FLAC to start with; MP3 when a track needs it */
    return e ? e : place_in(1, 1);
}

/* ---- storage ------------------------------------------------------------------------------------- */
#define STAGE_SECT 64u
static uint8_t *const stage = (uint8_t *)CFG_BUF_M8B_SECTORS_BASE;
_Static_assert(CFG_BUF_M8B_SECTORS_SIZE >= STAGE_SECT * 512u, "sector buffer");
static struct sd_card card;
static struct fs_vol vol;
static volatile uint32_t reads, read_errs, read_us_max;
static volatile uint64_t read_bytes, read_us_sum;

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

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int name_cmp(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) { a++; b++; }
    return up(*a) - up(*b);
}
static uint32_t format_of(const char *n)
{
    int k = 0;
    while (n[k]) k++;
    if (k > 4 && n[k - 4] == '.' && up(n[k - 3]) == 'W' && up(n[k - 2]) == 'A' && up(n[k - 1]) == 'V')
        return FMT_WAV;
    if (k > 5 && n[k - 5] == '.' && up(n[k - 4]) == 'F' && up(n[k - 3]) == 'L' && up(n[k - 2]) == 'A' &&
        up(n[k - 1]) == 'C')
        return FMT_FLAC;
    if (k > 4 && n[k - 4] == '.' && up(n[k - 3]) == 'M' && up(n[k - 2]) == 'P' && n[k - 1] == '3')
        return FMT_MP3;
    return 0;
}

#define MAXTRK 64
#define NAMEC 40
struct track {
    char name[NAMEC];
    uint32_t cluster, size, fmt;
    uint8_t contiguous, bad, ch, bits;
    const char *why;
    uint32_t rate, frames;
};
static struct track trk[MAXTRK];
static volatile int ntrk;
static char folder[16] = "-";
static struct fs_dir dir;
static struct fs_entry ent;

static void scan(void)
{
    struct fs_entry root = { .cluster = 0 }, sub;
    int have_sub = 0;
    if (fs_opendir(&vol, &dir, &root) == 0)
        while (fs_readdir(&dir, &ent) > 0)
            if ((ent.attr & FS_ATTR_DIR) && name_cmp(ent.name, "M8B") == 0) { sub = ent; have_sub = 1; break; }
    const char *f = have_sub ? "/M8B" : "/ (ROOT)";
    int i = 0;
    for (; f[i] && i < 15; i++) folder[i] = f[i];
    folder[i] = 0;
    if (fs_opendir(&vol, &dir, have_sub ? &sub : &root))
        return;
    int n = 0;
    while (n < MAXTRK && fs_readdir(&dir, &ent) > 0) {
        if ((ent.attr & FS_ATTR_DIR) || !format_of(ent.name) || !ent.size || ent.size > 0xFFFFFFF0u)
            continue;
        int k = n;
        while (k > 0 && name_cmp(trk[k - 1].name, ent.name) > 0) { trk[k] = trk[k - 1]; k--; }
        struct track *t = &trk[k];
        int j = 0;
        for (; ent.name[j] && j < NAMEC - 1; j++) t->name[j] = ent.name[j];
        t->name[j] = 0;
        t->cluster = ent.cluster;
        t->size = (uint32_t)ent.size;
        t->contiguous = ent.contiguous;
        t->fmt = format_of(ent.name);
        t->bad = 0;
        t->why = 0;
        t->rate = t->frames = 0;
        n++;
    }
    ntrk = n;
}

/* ---- the stream service (core A side of the input ring) -------------------------------------------------- */
#define MAXRUNS 256
static struct fs_extent runs[MAXRUNS];
static uint32_t nruns;
struct feed { int active, t; uint32_t id, fpos, fend; };
static struct feed fd;
static uint32_t next_id;
static int id_track[16];                         /* stream id % 16 -> track */
static uint32_t opens_ahead;                     /* streams opened that core B has not started or ended yet */
static uint32_t started_id;                      /* newest stream id core B has started or ended */
static uint32_t in_wr;                           /* our copy of CB->in_wr */
static volatile int repeat_one, paused, muted_dac, vol_db = 40;

static int file_lba(uint32_t off, uint32_t *lba, uint32_t *left)
{
    uint32_t s = off / 512u;
    for (uint32_t i = 0; i < nruns; i++) {
        if (s < runs[i].sectors) { *lba = runs[i].lba + s; *left = runs[i].sectors - s; return 1; }
        s -= runs[i].sectors;
    }
    return 0;
}

static void mark_bad(int t, const char *why)
{
    trk[t].bad = 1;
    trk[t].why = why;
    struct line l; l_init(&l); l_str(&l, "SKIP "); l_up(&l, trk[t].name, 24); l_str(&l, ": "); l_str(&l, why); log_line(&l);
}

static int next_from(int t, int dir_)
{
    for (int k = 1; k <= ntrk; k++) {
        int j = ((t + dir_ * k) % ntrk + ntrk) % ntrk;
        if (!trk[j].bad) return j;
    }
    return -1;
}

/* open track t as a new stream starting at file offset fpos: its bytes follow in the input ring */
static int open_feed(int t)
{
    if (ensure_module(trk[t].fmt)) { mark_bad(t, "NO DECODER"); return -1; }
    struct fs_entry e = { .cluster = trk[t].cluster, .size = trk[t].size, .contiguous = trk[t].contiguous };
    uint32_t total = 0;
    int r = fs_extents(&vol, &e, runs, MAXRUNS, &nruns, &total);
    if (r) { mark_bad(t, r == FS_ENOSPC ? "TOO FRAGMENTED" : "CLUSTER CHAIN"); return -1; }
    uint32_t id = ++next_id;
    id_track[id % 16u] = t;
    uint32_t w[6] = { id, trk[t].fmt, in_wr, trk[t].size, 0, 0 };
    if (send(COREB_R_OPEN, w)) return -1;
    fd = (struct feed){ 1, t, id, 0, trk[t].size };
    opens_ahead++;
    struct line l; l_init(&l); l_str(&l, "OPEN "); l_dec(&l, id, 1); l_str(&l, " "); l_up(&l, trk[t].name, 30); log_line(&l);
    return 0;
}

static void ring_data(void) { rk_mbox_ring(COREB_DB_DATA, COREB_DB_DATA, in_wr); }

/* one read of the file being fed into the input ring; 1 = did something */
static int feed_step(void)
{
    if (!fd.active)
        return 0;
    if (fd.fpos >= fd.fend) {
        /* all of it is queued: the next file follows right behind it (gapless) once core B has started this one,
           so at most one stream waits ahead of the one playing */
        if (opens_ahead)
            return 0;
        fd.active = 0;
        int nt = repeat_one && !trk[fd.t].bad ? fd.t : next_from(fd.t, 1);
        if (nt >= 0) (void)open_feed(nt);
        return 1;
    }
    uint32_t rd = CB->in_rd;
    uint32_t used = in_wr - rd;
    if (used > COREB_IN_SIZE) used = COREB_IN_SIZE;                 /* core B's index is never trusted */
    uint32_t space = COREB_IN_SIZE - used;
    if (space < 4096u)
        return 0;
    uint32_t lba, left;
    if (!file_lba(fd.fpos, &lba, &left)) { mark_bad(fd.t, "SHORT FILE"); fd.active = 0; return 1; }
    uint32_t o = fd.fpos % 512u;
    uint32_t want = fd.fend - fd.fpos;
    if (want > space) want = space;
    if (want > 16384u) want = 16384u;                                /* keep the loop short at 192 kHz */
    uint32_t ns = (o + want + 511u) / 512u;
    if (ns > STAGE_SECT) ns = STAGE_SECT;
    if (ns > left) ns = left;
    k_time_t t0 = port_now();
    int e = sd_read(&card, lba, ns, stage);
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    reads++;
    read_us_sum += us;
    read_bytes += ns * 512u;
    if (us > read_us_max) read_us_max = us;
    if (e) { read_errs++; mark_bad(fd.t, "READ ERROR"); fd.active = 0; return 1; }
    uint32_t n = ns * 512u - o;
    if (n > want) n = want;
    uint8_t *ring = (uint8_t *)COREB_IN_RING;
    for (uint32_t i = 0; i < n; i++)
        ring[(in_wr + i) & (COREB_IN_SIZE - 1u)] = stage[o + i];
    cpu_dsb();
    in_wr += n;
    CB->in_wr = in_wr;
    fd.fpos += n;
    ring_data();
    return 1;
}

/* ---- output: DAC, I2S1, DMA ring over the PCM ring ---------------------------------------------- */
struct rate { uint32_t fs; uint8_t sprate; };
static const struct rate rates[] = {
    { 44100u, 1 }, { 48000u, 2 }, { 88200u, 3 }, { 96000u, 4 }, { 176400u, 5 }, { 192000u, 6 },
};
#define NRATES (sizeof rates / sizeof rates[0])
static int rate_index(uint32_t fs) { for (unsigned i = 0; i < NRATES; i++) if (rates[i].fs == fs) return (int)i; return -1; }

#define RING_BLOCKS 16u
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));
static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static volatile int out_on, dac_up;
static volatile unsigned cur = 0;
static volatile uint32_t rc_off_us, rc_pdn_us, rc_start_us, rc_on_us, rc_total_us, rc_max_us;
static volatile uint32_t mclk_hz, reclocks, underruns, i2s_underruns, ring_stops, int2_acc, soak_int2;

static uint32_t played, pos_last;                /* PCM frames the DMA has taken (free-running) */
static k_time_t meas_t0, meas_last;
static uint32_t meas_f0;
static int meas_windows;
static volatile uint32_t meas_fs_x100, meas_min_x100, meas_max_x100, gaps;

static void meas_restart(void)
{
    meas_windows = 0;
    meas_t0 = meas_last = port_now();
    meas_f0 = played;
    meas_fs_x100 = meas_min_x100 = meas_max_x100 = 0;
}

static void play_poll(void)
{
    uint32_t a = rk_dma_src_now(DMA_CH) - COREB_PCM_RING;
    k_time_t now = port_now();
    if (a >= COREB_PCM_FRAMES * 8u)
        return;
    uint32_t pos = a / 8u;
    if (now - meas_last > 30u * MS && !paused)
        gaps++;                                  /* the ring (43 ms at 192 kHz) may have wrapped unseen */
    meas_last = now;
    played += (pos + COREB_PCM_FRAMES - pos_last) % COREB_PCM_FRAMES;
    pos_last = pos;
    CB->pcm_rd = played;
    if (now - meas_t0 >= 10000u * MS && !paused) {
        uint64_t fr = played - meas_f0;
        if (meas_windows++) {
            meas_fs_x100 = (uint32_t)(fr * 100u * (1000u * MS) / (now - meas_t0));
            if (!meas_min_x100 || meas_fs_x100 < meas_min_x100) meas_min_x100 = meas_fs_x100;
            if (meas_fs_x100 > meas_max_x100) meas_max_x100 = meas_fs_x100;
        }
        meas_t0 = now;
        meas_f0 = played;
    }
}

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

/* I2S + DMA at rates[cur] over a silent PCM ring; the DMA starts at ring index 0 */
static uint32_t fifo_wait_ms = 20u;             /* DMA on, FIFO filled, then the clocks: 20 ms at first start */

static int stream_start(void)
{
    uint32_t lu = 0;
    uint32_t mclk = rk_clk_audio_set(rates[cur].fs, &lu);
    mclk_hz = mclk;
    if (!mclk) return -1;
    struct rk_i2s_fmt f = { 32u, mclk / (64u * rates[cur].fs), 64u };
    if (rk_i2s1_config(&f)) return -2;
    volatile uint32_t *pcm = (volatile uint32_t *)COREB_PCM_RING;
    for (uint32_t i = 0; i < COREB_PCM_FRAMES * 2u; i++) pcm[i] = 0;
    cpu_dsb();
    static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 };
    rk_i2s1_dma(1, 16u);
    if (rk_dma_m2p_ring(DMA_CH, &p, (const void *)COREB_PCM_RING, COREB_PCM_FRAMES * 2u, lli, RING_BLOCKS)) return -3;
    k_sleep(fifo_wait_ms * MS);                  /* a 32-entry FIFO fills in microseconds; 1 ms at a re-clock */
    rk_i2s1_clear_underrun();
    rk_i2s1_start();
    /* frame counting continues: the restart point is the next multiple of the ring, so index 0 = played % N */
    played = (played + COREB_PCM_FRAMES - 1u) & ~(COREB_PCM_FRAMES - 1u);
    pos_last = 0;
    CB->pcm_rd = played;
    meas_restart();
    out_on = 1;
    return 0;
}

static void stream_stop(void)
{
    out_on = 0;
    rk_i2s1_stop();
    rk_i2s1_dma(0, 0);
    rk_dma_abort(DMA_CH);
}

static int dac_start(void)
{
    audio_lines_stock_on();
    int id_rc = 99;
    for (int i = 0; i < 5 && id_rc != 1; i++) {
        id_rc = cs43198_identify(&dac, &id);
        if (id_rc != 1) k_sleep(20u * MS);
    }
    if (id_rc != 1) { log_msg("NO CS43198"); return -1; }
    struct cs43198_play pc = { rates[cur].sprate, 0x02u, 1u, 0x02u, vol_code(), 0x20u };
    if (cs43198_play_setup(&dac, &pc, dac_sleep, &tr) < 0) { log_msg("DAC SETUP FAILED"); return -2; }
    (void)cs43198_mute(&dac, 1);
    dac_up = 1;
    return 0;
}

/* (re)start the output at rate index ri and tell core B where the DMA starts */
static volatile uint32_t soak_t0, soak_under0, soak_res0;
static int output_at(unsigned ri)
{
    struct line l;
    if (!dac_up) {
        cur = ri;
        if (dac_start()) return -1;
        if (stream_start()) { log_msg("STREAM START FAILED"); return -2; }
        (void)cs43198_output_on(&dac, dac_sleep, &tr);
        k_sleep(500u * MS);
        unmute_lines();
    } else {
        /* re-clock (audio.md § Gapless 6; DAC sequence DS 5.5.1 / 5.6.1). The old rate's ring has played out, so
           the DAC gets silence: mute at once (no ramp to wait for), output off with PDN_DONE, ASP off, new rate,
           PLL, I2S, ASP and output on with the 12 ms pop-free wait, then soft ramping again. Phases timed. */
        k_time_t t0 = port_now();
        (void)cs43198_ramp(&dac, 0);
        (void)cs43198_mute(&dac, 1);
        int off = cs43198_output_off(&dac, dac_sleep, &tr);
        stream_stop();
        k_time_t t1 = port_now();
        cur = ri;
        (void)cs43198_set_rate(&dac, rates[ri].sprate);
        fifo_wait_ms = 1u;
        int st = stream_start();
        k_time_t t2 = port_now();
        if (st) { log_msg("STREAM START FAILED"); return -2; }
        (void)cs43198_output_on(&dac, dac_sleep, &tr);
        (void)cs43198_ramp(&dac, 1);
        k_time_t t3 = port_now();
        rc_off_us = (uint32_t)((t1 - t0) / K_TICKS_PER_US);
        rc_pdn_us = off ? 0xFFFFFFFFu : tr.pdn_done_us;
        rc_start_us = (uint32_t)((t2 - t1) / K_TICKS_PER_US);
        rc_on_us = (uint32_t)((t3 - t2) / K_TICKS_PER_US);
        rc_total_us = (uint32_t)((t3 - t0) / K_TICKS_PER_US);
        if (rc_total_us > rc_max_us) rc_max_us = rc_total_us;
        reclocks++;
        l_init(&l); l_str(&l, "RECLOCK "); l_dec(&l, rc_total_us / 1000u, 1); l_str(&l, " MS: OFF ");
        l_dec(&l, rc_off_us / 1000u, 1); l_str(&l, " (PDN ");
        if (off) l_str(&l, "LATE"); else { l_dec(&l, tr.pdn_polls, 1); l_str(&l, " POLLS"); }
        l_str(&l, ")"); l_str(&l, " START "); l_dec(&l, rc_start_us / 1000u, 1); l_str(&l, " ON ");
        l_dec(&l, rc_on_us / 1000u, 1); log_line(&l);
    }
    meas_last = port_now();                      /* the start-up waits are not a stall of the loop */
    play_poll();
    uint32_t w[6] = { played, 0, 0, 0, 0, 0 };
    if (send(COREB_R_GO, w)) return -3;
    soak_t0 = now_ms();
    soak_under0 = underruns + i2s_underruns;
    soak_res0 = CB->pcm_resyncs;
    soak_int2 = 0;
    l_init(&l); l_str(&l, "OUTPUT "); l_dec(&l, rates[ri].fs, 1); l_str(&l, " HZ MCLK "); l_dec(&l, mclk_hz / 1000u, 1);
    l_str(&l, "K"); log_line(&l);
    return 0;
}

/* ---- playback state: segments (what plays where), pending rate change ---------------------------------------- */
#define NSEG 4
struct seg { uint32_t at, id, frame0; int t; };
static struct seg seg[NSEG];
static int nseg;
static int unmute_at_seg;                        /* unmute when the next segment's first frame plays */
static int unmute_armed;
static uint32_t unmute_frame;
static uint32_t pending_seek_id, pending_seek_frame;
static int fmt_wait;                             /* core B waits for GO at fmt_rate once the ring has played out */
static uint32_t fmt_rate, last_end_pcm;
static uint32_t last_seg_id, last_end_id;        /* an underrun counts only while a started stream has not ended */
static int in_underrun;

static void push_seg(uint32_t at, uint32_t sid, uint32_t frame0)
{
    if (nseg == NSEG) { for (int i = 1; i < NSEG; i++) seg[i - 1] = seg[i]; nseg--; }
    seg[nseg++] = (struct seg){ at, sid, frame0, id_track[sid % 16u] };
}

static int head(int *t, uint32_t *frame, uint32_t *sid)
{
    for (int i = nseg - 1; i >= 0; i--)
        if ((int32_t)(played - seg[i].at) >= 0) {
            *t = seg[i].t;
            *frame = seg[i].frame0 + (played - seg[i].at);
            if (trk[*t].frames && *frame > trk[*t].frames) *frame = trk[*t].frames;
            if (sid) *sid = seg[i].id;
            return 1;
        }
    return 0;
}

static const char *dec_err(int e)
{
    return e == COREB_DEC_EFORMAT ? "FORMAT NOT SUPPORTED" : e == COREB_DEC_ECORRUPT ? "CORRUPT" :
           e == COREB_DEC_ESHORT ? "TRUNCATED" : "DECODE ERROR";
}

static void handle_event(const struct coreb_rec *r)
{
    int t = id_track[r->w[0] % 16u];
    switch (r->type) {
    case COREB_E_FORMAT: {
        trk[t].rate = r->w[1];
        trk[t].ch = (uint8_t)r->w[2];
        trk[t].bits = (uint8_t)r->w[3];
        int ri = rate_index(r->w[1]);
        if (ri < 0) {
            /* not a rate the output can run at: core B ends just that stream; the queued audio plays on */
            mark_bad(t, "RATE");
            (void)send(COREB_R_SKIP, 0);
            if (fd.active && fd.id == r->w[0]) fd.fpos = fd.fend;
            return;
        }
        if (!out_on) { (void)output_at((unsigned)ri); unmute_at_seg = 1; return; }
        fmt_wait = 1;                            /* the old rate plays out first (main loop) */
        fmt_rate = (uint32_t)ri;
        return;
    }
    case COREB_E_SEGMENT:
        if ((int32_t)(r->w[0] - started_id) > 0) { started_id = r->w[0]; if (opens_ahead) opens_ahead--; }
        last_seg_id = r->w[0];
        playing_fmt = trk[t].fmt;
        trk[t].frames = r->w[3];
        trk[t].rate = COREB_SEG_RATE(r->w[5]);
        trk[t].ch = (uint8_t)COREB_SEG_CH(r->w[5]);
        trk[t].bits = (uint8_t)COREB_SEG_BITS(r->w[5]);
        push_seg(r->w[1], r->w[0], r->w[2]);
        if (pending_seek_id == r->w[0] && pending_seek_frame && r->w[2] == 0) {
            uint32_t w[6] = { pending_seek_frame, 0, 0, 0, 0, 0 };
            struct coreb_rec x;
            pending_seek_frame = 0;
            if (out_on) play_poll();
            if (call(COREB_R_SEEK, w, &x) == 0 && !x.w[3]) {
                fd = (struct feed){ 1, t, r->w[0], x.w[0], trk[t].size };
                in_wr = x.w[2];                  /* = core B's input position after the flush */
                CB->in_wr = in_wr;
            }
            return;                              /* the SEGMENT after the seek unmutes */
        }
        if (unmute_at_seg) { unmute_at_seg = 0; unmute_armed = 1; unmute_frame = r->w[1]; }
        {
            struct line l; l_init(&l); l_str(&l, "PLAY "); l_up(&l, trk[t].name, 26); l_str(&l, " @"); l_dec(&l, r->w[2], 1);
            log_line(&l);
        }
        return;
    case COREB_E_END: {
        int st = (int)r->w[1];
        last_end_pcm = r->w[2];
        last_end_id = r->w[0];
        if ((int32_t)(r->w[0] - started_id) > 0) { started_id = r->w[0]; if (opens_ahead) opens_ahead--; }
        if (st < 0) {
            if (!trk[t].bad) mark_bad(t, dec_err(st));
            if (fd.active && fd.id == r->w[0]) fd.fpos = fd.fend;  /* stop feeding it; feed_step opens the next */
        }
        return;
    }
    default:
        return;
    }
}

/* move playback to track t at frame `frame`: mute, drop everything queued, open it (and seek) */
static void jump(int t, uint32_t frame)
{
    if (t < 0) return;
    (void)cs43198_mute(&dac, 1);
    k_sleep(30u * MS);
    struct coreb_rec x;
    unmute_armed = 0;
    if (out_on) play_poll();                     /* core B places its silent lead from a fresh position */
    if (call(COREB_R_FLUSH, 0, &x)) { log_msg("FLUSH FAILED"); return; }
    in_wr = x.w[0];
    CB->in_wr = in_wr;
    fd.active = 0;
    opens_ahead = 0;
    started_id = next_id;
    nseg = 0;
    fmt_wait = 0;
    evq_t = evq_h;                               /* events of the dropped streams no longer matter */
    if (open_feed(t)) { int nt = next_from(t, 1); if (nt >= 0) (void)open_feed(nt); }
    pending_seek_id = next_id;
    pending_seek_frame = frame;
    unmute_at_seg = 1;
}

/* ---- the main task ----------------------------------------------------------------------------------- */
static volatile int cmd_next, cmd_prev, cmd_seek, cmd_pause, cmd_mute = -1, cmd_repeat;

/* Pause keeps the DMA and I2S running (no underrun, so no question of frame alignment, audio.md A16): the DAC mutes,
   core B drops the stream and plays silence. Resume opens the track again and seeks to the exact frame that was at
   the play head. */
static int pause_t;
static uint32_t pause_f;
static void do_pause(void)
{
    if (!out_on) return;
    if (!paused) {
        int t; uint32_t f;
        play_poll();                             /* the frame playing right now, not 2 ms ago */
        if (!head(&t, &f, 0)) return;
        pause_t = t;
        pause_f = f;
        (void)cs43198_mute(&dac, 1);
        k_sleep(30u * MS);
        play_poll();
        struct coreb_rec x;
        if (call(COREB_R_FLUSH, 0, &x)) { log_msg("FLUSH FAILED"); return; }
        in_wr = x.w[0];
        CB->in_wr = in_wr;
        fd.active = 0;
        opens_ahead = 0;
        started_id = next_id;
        evq_t = evq_h;
        unmute_armed = 0;
        paused = 1;
        struct line l; l_init(&l); l_str(&l, "PAUSE AT "); l_dec(&l, pause_f, 1); log_line(&l);
    } else {
        paused = 0;
        nseg = 0;
        jump(pause_t, pause_f);
        log_msg("RESUME");
    }
}

static void main_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    rk_dmac1_init();
    mshc_use_dma((int)SD_DMA_CH);
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    rk_i2s1_init();

    phase(0x10);
    int e = coreb_start();
    if (!e) e = load_module();
    {
        struct line l; l_init(&l); l_str(&l, e ? "CORE B / MODULE FAILED " : "MODULES ");
        if (e) l_dec(&l, (uint32_t)-e, 1);
        else for (int i = 0; i < NCAT; i++) {
            l_str(&l, i ? ", " : ""); l_up(&l, (const char *)cat[i].start + 12, 4); l_str(&l, " ");
            l_dec(&l, rd32(cat[i].start + 32) / 1024u, 1); l_str(&l, "K");
        }
        log_line(&l);
    }
    if (e) for (;;) k_sleep(1000u * MS);

    phase(0x11);
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { log_msg("NO MICROSD CARD"); for (;;) k_sleep(1000u * MS); }
    int sd_err = sd_identify(&card, MSHC_SDMMC);
    if (!sd_err && card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0)
            sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    if (sd_err) { log_msg("SD IDENTIFY FAILED"); for (;;) k_sleep(1000u * MS); }
    {
        static uint32_t s0[128];
        static struct part_sd0 m;
        if (sd_read(&card, 0, 1, s0) || !part_map_sd0(&m, (const uint8_t *)s0, card.sectors) ||
            fs_mount(&vol, dev_read, &card, m.start, m.sectors)) {
            log_msg("SD: NO VOLUME");
            for (;;) k_sleep(1000u * MS);
        }
    }
    scan();
    {
        struct line l; l_init(&l); l_str(&l, "FOLDER "); l_str(&l, folder); l_str(&l, ": "); l_dec(&l, (uint32_t)ntrk, 1);
        l_str(&l, " FILES"); log_line(&l);
    }
    if (ntrk) (void)open_feed(0);

    phase(0x20);
    uint32_t t_int = now_ms();
    for (;;) {
        /* events from core B */
        struct coreb_rec r;
        while (evq_t != evq_h) { r = evq[evq_t++ % EVQ]; handle_event(&r); }
        while (coreb_ring_pop(&CB->evt, &r) == 1) handle_event(&r);
        if (coreb_fault) {
            coreb_fault = 0;
            struct line l; l_init(&l); l_str(&l, "CORE B FAULT PC "); l_hex(&l, CB->fault_pc, 8); l_str(&l, " CFSR ");
            l_hex(&l, CB->fault_cfsr, 8); log_line(&l);
            coreb_ok = 0;
        }
        if (out_on) {
            play_poll();
            ring_data();
            if (rk_i2s1_status() & 2u) { if (!paused) i2s_underruns++; rk_i2s1_clear_underrun(); }
            int under = !paused && !fmt_wait && last_seg_id != last_end_id && (int32_t)(played - CB->pcm_wr) > 0;
            if (under && !in_underrun) {
                underruns++;
                struct line l; l_init(&l); l_str(&l, "UNDERRUN AT "); l_dec(&l, played, 1); l_str(&l, " WR ");
                l_dec(&l, CB->pcm_wr, 1); l_str(&l, " ID "); l_dec(&l, last_seg_id, 1); log_line(&l);
            }
            in_underrun = under;
            if (!rk_dma_busy(DMA_CH)) { ring_stops++; out_on = 0; log_msg("DMA RING STOPPED"); }
        }
        /* unmute once the play position reaches new audio: the stale frames and the silent lead pass muted */
        if (unmute_armed && out_on && !paused && (int32_t)(played - unmute_frame) >= 0) {
            unmute_armed = 0;
            (void)cs43198_mute(&dac, muted_dac);
        }
        /* a new rate: once the old one has played out, re-clock and let core B go on */
        if (fmt_wait && (!out_on || (int32_t)(played - last_end_pcm) >= 0)) {
            fmt_wait = 0;
            phase(0x30);
            (void)output_at(fmt_rate);
            unmute_at_seg = 1;
            phase(0x20);
        }
        for (int k = 0; k < 4 && feed_step(); k++) { }
        if (now_ms() - t_int >= 500u && dac_up) {
            uint8_t v;
            if (cs43198_read(&dac, CS43198_INT_STATUS2, &v) == 0) { int2_acc |= v; soak_int2 |= v; }
            t_int = now_ms();
        }
        int t; uint32_t f;
        if (cmd_next) { cmd_next = 0; if (head(&t, &f, 0)) jump(next_from(t, 1), 0); }
        if (cmd_prev) { cmd_prev = 0; if (head(&t, &f, 0)) jump(f > trk[t].rate * 3u ? t : next_from(t, -1), 0); }
        if (cmd_seek) {
            int d = cmd_seek; cmd_seek = 0;
            if (head(&t, &f, 0) && trk[t].rate) {
                uint32_t step = trk[t].rate * 10u;
                if (d > 0) { if (trk[t].frames && f + step >= trk[t].frames) jump(next_from(t, 1), 0); else jump(t, f + step); }
                else jump(t, f > step ? f - step : 0);
            }
        }
        if (cmd_pause) { cmd_pause = 0; do_pause(); }
        if (cmd_repeat) { cmd_repeat = 0; repeat_one = !repeat_one; log_msg(repeat_one ? "REPEAT ONE ON" : "REPEAT ONE OFF"); }
        if (cmd_mute >= 0) {
            muted_dac = cmd_mute; cmd_mute = -1;
            if (!paused) (void)cs43198_mute(&dac, muted_dac);
            log_msg(muted_dac ? "DAC MUTE ON" : "DAC MUTE OFF");
        }
        int32_t w = input_wheel_take();
        if (w && dac_up) {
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

#define NPAGES 3
static int page;
static uint32_t ui_t_last, ui_dec_last, ui_load_pct;

static void l_fs(struct line *l, uint32_t x100) { l_dec(l, x100 / 100u, 1); l_str(l, "."); l_dec(l, (x100 % 100u) / 10u, 1); }
static void l_ppm(struct line *l, uint32_t x100, uint32_t fs)
{
    uint64_t a = (uint64_t)fs * 100u;
    int neg = x100 < a;
    uint64_t d = (neg ? a - x100 : x100 - a) * 10000u / fs;
    l_str(l, neg ? "-" : "+"); l_dec(l, (uint32_t)d, 1); l_str(l, " PPM");
}
static void l_ms(struct line *l, uint32_t frames, uint32_t fs) { l_dec(l, fs ? (uint32_t)((uint64_t)frames * 1000u / fs) : 0u, 1); l_str(l, "MS"); }

static void draw_page(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "M8B ENGINE: CORE A + CORE B  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/3");
    row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " "); l_dec(&l, sys_hz / 1000000u, 1); l_str(&l, "/");
    l_dec(&l, coreb_hz / 1000000u, 1); l_str(&l, " MHZ"); l_str(&l, coreb_ok ? " CORE B OK" : " CORE B DOWN");
    row(&l, coreb_ok ? GREEN : RED);

    if (page == 0) {
        int t = -1; uint32_t f = 0;
        int ok = head(&t, &f, 0) && t >= 0;
        l_init(&l);
        if (ok) { l_dec(&l, (uint32_t)t + 1u, 1); l_str(&l, "/"); l_dec(&l, (uint32_t)ntrk, 1); l_str(&l, " "); l_up(&l, trk[t].name, 40); }
        else l_str(&l, ntrk ? "-" : "NO FILES");
        row(&l, CYAN);
        l_init(&l);
        if (ok && trk[t].rate) {
            l_str(&l, paused ? "PAUSED " : "PLAYING "); l_dec(&l, trk[t].rate, 1); l_str(&l, " HZ "); l_dec(&l, trk[t].bits, 1);
            l_str(&l, " BIT "); l_str(&l, trk[t].ch == 1u ? "MONO " : "STEREO ");
            l_mmss(&l, f / trk[t].rate); l_str(&l, "/"); l_mmss(&l, trk[t].frames / trk[t].rate);
        } else l_str(&l, "STOPPED");
        row(&l, paused ? YELLOW : ok ? GREEN : RED);
        l_init(&l); l_str(&l, "VOLUME -"); l_dec(&l, (uint32_t)vol_db, 1); l_str(&l, " DB");
        l_str(&l, muted_dac ? " MUTED" : ""); l_str(&l, repeat_one ? " REPEAT ONE" : ""); row(&l, WHITE);
        uint32_t fs = rates[cur].fs;
        uint32_t fill = coreb_ok ? CB->pcm_wr - played : 0u;
        if (fill > COREB_PCM_FRAMES) fill = 0;
        uint32_t infill = coreb_ok ? in_wr - CB->in_rd : 0u;
        l_init(&l); l_str(&l, "PCM "); l_ms(&l, fill, fs); l_str(&l, " OF "); l_ms(&l, COREB_PCM_FRAMES, fs);
        l_str(&l, "  INPUT "); l_dec(&l, infill > COREB_IN_SIZE ? 0u : infill / 1024u, 1); l_str(&l, " KB"); row(&l, WHITE);
        uint32_t now = now_ms(), dsum = coreb_ok ? CB->dec_us_sum : 0u;
        if (now - ui_t_last >= 1000u) {
            ui_load_pct = (dsum - ui_dec_last) / ((now - ui_t_last) * 10u);
            ui_dec_last = dsum; ui_t_last = now;
        }
        l_init(&l); l_str(&l, "CORE B DECODE "); l_dec(&l, ui_load_pct, 1); l_str(&l, "% MAX ");
        l_dec(&l, coreb_ok ? CB->dec_us_max : 0u, 1); l_str(&l, "US WAITS "); l_dec(&l, coreb_ok ? CB->in_waits : 0u, 1);
        row(&l, WHITE);
        uint32_t res = coreb_ok ? CB->pcm_resyncs : 0u;
        l_init(&l); l_str(&l, "UNDERRUNS A "); l_dec(&l, underruns, 1); l_str(&l, "+"); l_dec(&l, i2s_underruns, 1);
        l_str(&l, " B "); l_dec(&l, res, 1); l_str(&l, " STOPS "); l_dec(&l, ring_stops, 1); l_str(&l, " GAPS "); l_dec(&l, gaps, 1);
        row(&l, underruns || res || ring_stops ? RED : WHITE);
        l_init(&l); l_str(&l, "READS "); l_dec(&l, reads, 1); l_str(&l, " MAX "); l_dec(&l, read_us_max / 1000u, 1); l_str(&l, "MS ");
        l_dec(&l, read_us_sum ? (uint32_t)(read_bytes * 1000000u / 1024u / read_us_sum) : 0u, 1); l_str(&l, " KB/S ERR ");
        l_dec(&l, read_errs, 1); row(&l, read_errs ? RED : WHITE);
        l_init(&l); l_str(&l, "MEASURED ");
        if (meas_fs_x100) { l_fs(&l, meas_fs_x100); l_str(&l, " HZ "); l_ppm(&l, meas_fs_x100, fs); }
        else l_str(&l, "(AFTER 20 S)");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "  RANGE ");
        if (meas_min_x100) { l_ppm(&l, meas_min_x100, fs); l_str(&l, " .. "); l_ppm(&l, meas_max_x100, fs); }
        else l_str(&l, "-");
        l_str(&l, "  RECLOCKS "); l_dec(&l, reclocks, 1); row(&l, WHITE);
        l_init(&l); l_str(&l, "RECLOCK LAST "); l_dec(&l, rc_total_us / 1000u, 1); l_str(&l, " MAX ");
        l_dec(&l, rc_max_us / 1000u, 1); l_str(&l, " MS OFF "); l_dec(&l, rc_off_us / 1000u, 1); l_str(&l, " MS");
        row(&l, WHITE);
        {
            uint32_t el = (now_ms() - soak_t0) / 1000u;
            int bad = underruns + i2s_underruns != soak_under0 || res != soak_res0 || soak_int2;
            l_init(&l); l_str(&l, "SOAK "); l_mmss(&l, el); l_str(&l, " ASP "); l_hex(&l, int2_acc, 2); l_str(&l, " ");
            l_str(&l, bad ? "NOT CLEAN" : el >= 1800u ? "30 MIN CLEAN" : "CLEAN SO FAR");
            row(&l, bad ? RED : el >= 1800u ? GREEN : WHITE);
        }
        row_s("PLAY PAUSE  L/R TRACK  UP/DN SEEK 10S", GREY);
        row_s("A REPEAT ONE  B MUTE  WHEEL VOL  FN PAGE", GREY);
        row_s("HEADPHONES ON THE PLUG, NOT ON THE HEAD", RED);
    } else if (page == 1) {
        row_s("LOG:", CYAN);
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    } else {
        l_init(&l); l_str(&l, "FOLDER "); l_str(&l, folder); l_str(&l, " "); l_dec(&l, (uint32_t)ntrk, 1); l_str(&l, " FILES");
        row(&l, CYAN);
        int t = -1; uint32_t f;
        (void)head(&t, &f, 0);
        int start = t > 6 ? t - 6 : 0;
        for (int i = start; i < ntrk && i < start + 16; i++) {
            const struct track *x = &trk[i];
            l_init(&l); l_str(&l, i == t ? ">" : " "); l_dec(&l, (uint32_t)i + 1u, 2); l_str(&l, " ");
            l_up(&l, x->name, 22); while (l.n < 27) l_str(&l, " ");
            if (x->bad) l_str(&l, x->why ? x->why : "BAD");
            else if (x->rate) { l_dec(&l, x->rate / 100u, 1); l_str(&l, "/"); l_dec(&l, x->bits, 1); l_str(&l, x->ch == 1u ? " M" : ""); }
            row(&l, x->bad ? RED : i == t ? YELLOW : WHITE);
        }
    }
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    if (sys_hz > 100000000u)
        rk_vop_timing(4, 16, 4);                /* the 200 MHz bus timing (M4D / M4N) */
    else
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
static uint32_t s_main[1536] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def main_def = { "main", main_entry, 0, s_main, 1536, 12 };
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
    /* card detect (GPIO0_11) as a GPIO input */
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    /* wheel A, PLAYON, wheel B: GPIO, pulls off (stock) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    /* audio lines GPIO2_1, GPIO2_2, GPIO2_14, GPIO1_4 and GPIO0_12 as GPIO; driven only by the main task */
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
    /* 200 MHz system clock (the M4D / M4N setting: VCO 400 MHz, / 1 / 2, core / 1, APB / 8, SRAM response cycles
       on), so core B can run at PLL / 2 = 100 MHz, the fastest with single-cycle HIGHRAM (dualcore.md). Done before
       any task starts: nothing else uses a PLL-derived clock yet. On a failed lock the system stays on the crystal. */
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    clk_rc = rk_clk_set(&c200, 0);
    sys_hz = rk_clk_sys_hz();
    k_init();
    k_task_create(&t_main, &main_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(sys_hz, 24, &tm, &t_ui, BIT_INPUT);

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
