/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T14: core A's clock while the music plays (docs/design_review.md C8). The M12a player (services/player, EQ flat)
 * with core A at 200, 100 and 50 MHz in turn, by itself, then saved in the log; by hand with key A after B: only core A's divider and the APB divider
 * change (rk_clk_core_div), the PLL keeps running, so core B stays at 100 MHz and the APB clock at 25 MHz. The SD
 * DMA channel is paused around the switch; the I2S channel keeps running (its clock is the ACODEC PLL). Page 1 shows
 * the clocks, FREE (loop rounds per second of a lowest-priority task: the CPU the player leaves) and the counters
 * the player keeps (underruns, decode share). The stock firmware runs its base at 96 MHz and raises the clock per
 * activity (platform.md § Stock clock policy); MUNIX has run core A at 200 MHz all the time.
 *
 * Listening: headphones on the plug, NOT on the head; the level starts at -40 dB, at most -20 dB.
 * Never touched: GPIO0_14, GPIO1_0 as GPIO, any flash write (read-only storage driver).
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
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/fs.h"
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"
#include "munix/player.h"
#include "munix/eq.h"
#include "munix/testlog.h"

/* track i as the player copies it out (a ring of four: a few in one expression stay valid) */
static const struct player_track *trk_at(int i)
{
    static struct player_track b[4];
    static unsigned k;
    struct player_track *p = &b[k++ & 3u];
    if (player_track(i, p)) *p = (struct player_track){ .name = { 0 } };
    return p;
}


#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define SD_DMA_CH 1u
static int clk_rc = 99;
static uint32_t sys_hz = 48000000u;
static unsigned clk_level;                       /* T14: 0 200, 1 100, 2 50 MHz core A */
static volatile int music;                       /* the UI task has measured without it: the player may start */
static volatile int given_up;                    /* no card, no files: there will be no music */
static volatile uint32_t spins, free_per_s;
static void spin_entry(void *arg) { (void)arg; for (;;) spins++; }

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x54313441u                /* "T14A" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_T14_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

_Static_assert(CFG_BUF_T14_PCM_RING_BASE == COREB_PCM_RING && CFG_BUF_T14_IN_RING_BASE == COREB_IN_RING &&
               CFG_BUF_T14_CODE_A_BASE == COREB_CODE_SLOT(0) && CFG_BUF_T14_DATA_A_BASE == COREB_DATA_SLOT(0),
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
    uint32_t c = port_crit_enter();
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
    port_crit_exit(c);
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }

/* ---- the card, the player ------------------------------------------------------------------------- */
#define STAGE_SECT 64u
static uint8_t *const stage = (uint8_t *)CFG_BUF_T14_SECTORS_BASE;
_Static_assert(CFG_BUF_T14_SECTORS_SIZE >= STAGE_SECT * 512u, "sector buffer");
static struct sd_card card;
static struct k_task t_main, t_player, t_ui;
#define CB (rk_coreb_ctrl())

/* What the page shows of core B's control block. The block is in core B's power domain, and the player task may
   restart core B (power it off) at any time: so it is copied in one go, with interrupts off (no task switch, so no
   restart in between), and only while the player says core B is up. */
struct cb_snap {
    int ok;
    uint32_t pcm_wr, in_rd, dec_us_sum, dsp_us_sum, dec_us_max, in_waits, pcm_resyncs;
    uint32_t hifi_calls, hifi_fails, acc_verified, acc_mismatch, hifi_us_sum, acc_cpu_us;
};
static void cb_snap(struct cb_snap *c)
{
    uint32_t o = port_crit_enter();
    *c = (struct cb_snap){ 0 };
    c->ok = player_st.coreb_ok;
    if (c->ok) {
        const volatile struct coreb_ctrl *b = CB;
        c->pcm_wr = b->pcm_wr; c->in_rd = b->in_rd; c->dec_us_sum = b->dec_us_sum; c->dsp_us_sum = b->dsp_us_sum;
        c->dec_us_max = b->dec_us_max; c->in_waits = b->in_waits; c->pcm_resyncs = b->pcm_resyncs;
        c->hifi_calls = b->hifi_calls; c->hifi_fails = b->hifi_fails; c->acc_verified = b->acc_verified;
        c->acc_mismatch = b->acc_mismatch; c->hifi_us_sum = b->hifi_us_sum; c->acc_cpu_us = b->acc_cpu_us;
    }
    port_crit_exit(o);
}

/* the player is the card's only reader here: no lock needed */
static int card_read(uint32_t lba, uint32_t n, void *dst) { return sd_read(&card, lba, n, dst); }
static int vol_rd(void *ctx, uint32_t lba, uint32_t n, void *dst) { (void)ctx; return sd_read(&card, lba, n, dst); }
static void plog(const char *s) { log_msg(s); }

extern const uint8_t rk_mod_wav_start[], rk_mod_wav_end[], rk_mod_flac_start[], rk_mod_flac_end[],
    rk_mod_mp3_start[], rk_mod_mp3_end[];
static const struct player_mod mods[3] = {
    { rk_mod_wav_start, rk_mod_wav_end, 0 }, { rk_mod_flac_start, rk_mod_flac_end, 0 }, { rk_mod_mp3_start, rk_mod_mp3_end, 0 },
};
static const struct player_dsp *const dsp[1] = { &eq_stage };   /* the EQ (services/eq, coreb/dsp/peq) */
static struct player_cfg pcfg = {
    .read = card_read, .stage = 0, .stage_sect = STAGE_SECT, .folder = "M8B", .mods = mods, .nmods = 3,
    .dsp = dsp, .ndsp = 1,
    .coreb_hz = 100000000u, .vol_level = 41, .log = plog, .phase = phase,
};
static uint32_t s_player[1536] __attribute__((aligned(8)));
static const struct k_task_def player_def = { "player", player_task, &pcfg, s_player, 1536, 12 };

static void main_entry(void *arg)
{
    (void)arg;
    while (!music) k_sleep(20u * MS);
    /* experiment (docs/design_review.md C4): Up held while the image starts runs core B at 200 MHz with one more
       HIGHRAM response cycle, instead of 100 MHz single-cycle; the screen's decode and EQ shares compare the two */
    if (input_key_down() == KEY_UP)
        pcfg.coreb_hz = 200000000u;
    /* experiment C2: Down held while it starts: the audio PLL gets 0.5 ms after a rate change instead of 5 ms
       (the TRM's minimum is 0.2 ms); the re-clock time, the measured rate and clicks at rate changes tell */
    if (input_key_down() == KEY_DOWN)
        rk_clk_audio_lock_wait(500u);
    /* experiment A3: Left held: FLAC's LPC filter on HIFIACC (orders 3-32); Right held: both paths on subframes of
       up to 1024 samples, compared (the HIFI row on page 1 counts them) */
    if (input_key_down() == KEY_LEFT)
        pcfg.accel_mode = COREB_ACC_HIFI;
    if (input_key_down() == KEY_RIGHT)
        pcfg.accel_mode = COREB_ACC_VERIFY;
    rk_dmac1_init();
    mshc_use_dma((int)SD_DMA_CH);
    mshc_sleep_while_waiting(1);               /* design_review S2: sleep, do not spin, during DMA reads */
    phase(0x08);
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { given_up = 1; log_msg("NO MICROSD CARD"); for (;;) k_sleep(1000u * MS); }
    int sd_err = sd_identify(&card, MSHC_SDMMC);
    if (!sd_err && card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0)
            sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    if (sd_err) { given_up = 1; log_msg("SD IDENTIFY FAILED"); for (;;) k_sleep(1000u * MS); }
    static uint32_t s0[128];
    static struct part_sd0 m;
    if (sd_read(&card, 0, 1, s0) || !part_map_sd0(&m, (const uint8_t *)s0, card.sectors)) {
        given_up = 1;
        log_msg("SD: NO VOLUME");
        for (;;) k_sleep(1000u * MS);
    }
    static struct fs_vol vol;                    /* the player's */
    if (fs_mount(&vol, vol_rd, 0, m.start, m.sectors)) { given_up = 1; log_msg("SD: NO FILE SYSTEM"); for (;;) k_sleep(1000u * MS); }
    pcfg.vol[0] = &vol;
    pcfg.stage = stage;
    k_task_create(&t_player, &player_def);      /* the engine (services/player) */
    for (;;) k_sleep(1000u * MS);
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
static uint32_t ui_t_last, ui_dec_last, ui_load_pct, ui_dsp_last, ui_dsp_pct;

/* ---- the EQ presets ------------------------------------------------------------------------------- */
struct preset { const char *name; uint8_t n; int16_t pre; struct eq_band b[PEQ_BANDS]; };
static const struct preset presets[] = {
    { "FLAT (OFF)", 0, 0, { { 0, 0, 0, 0 } } },
    { "441 HZ +6 DB", 1, 0, { { EQ_PEAK, 441, 60, 100 } } },
    { "BASS + TREBLE", 2, -60, { { EQ_LOWSHELF, 120, 60, 70 }, { EQ_HIGHSHELF, 8000, 40, 70 } } },
    { "TEN BANDS", 10, -60, { { EQ_LOWSHELF, 32, 40, 70 }, { EQ_PEAK, 64, 30, 100 }, { EQ_PEAK, 125, 20, 100 },
                             { EQ_PEAK, 250, -20, 100 }, { EQ_PEAK, 500, -30, 100 }, { EQ_PEAK, 1000, 10, 100 },
                             { EQ_PEAK, 2000, 20, 100 }, { EQ_PEAK, 4000, 30, 100 }, { EQ_PEAK, 8000, -20, 100 },
                             { EQ_HIGHSHELF, 16000, 40, 70 } } },
};
#define NPRESETS (sizeof presets / sizeof presets[0])
static volatile unsigned preset;
static __attribute__((unused)) void apply_preset(unsigned k)   /* T14: presets off (EQ flat) */
{
    preset = k % NPRESETS;
    const struct preset *p = &presets[preset];
    eq_set(p->b, p->n, p->pre);
    struct line l; l_init(&l); l_str(&l, "EQ: "); l_str(&l, p->name); log_line(&l);
}

static void l_fs(struct line *l, uint32_t x100) { l_dec(l, x100 / 100u, 1); l_str(l, "."); l_dec(l, (x100 % 100u) / 10u, 1); }
static void l_ppm(struct line *l, uint32_t x100, uint32_t fs)
{
    uint64_t a = (uint64_t)fs * 100u;
    int neg = x100 < a;
    uint64_t d = (neg ? a - x100 : x100 - a) * 10000u / fs;
    l_str(l, neg ? "-" : "+"); l_dec(l, (uint32_t)d, 1); l_str(l, " PPM");
}
static void l_ms(struct line *l, uint32_t frames, uint32_t fs) { l_dec(l, fs ? (uint32_t)((uint64_t)frames * 1000u / fs) : 0u, 1); l_str(l, "MS"); }

static void draw_page_rows(void)
{
    struct line l;
    const struct player_stats *P = &player_st;
    row_y = 4;
    {
        static uint32_t sp0, t0;
        uint32_t tn = (uint32_t)(port_now() / MS);
        if (tn - t0 >= 1000u) { free_per_s = (uint32_t)((uint64_t)(spins - sp0) * 1000u / (tn - t0)); sp0 = spins; t0 = tn; }
    }
    l_init(&l); l_str(&l, "T14 CORE A CLOCK (A)  FREE "); l_dec(&l, free_per_s / 1000u, 1); l_str(&l, "K  ");
    l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/3");
    row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " "); l_dec(&l, sys_hz / 1000000u, 1); l_str(&l, "/");
    l_dec(&l, P->coreb_hz / 1000000u, 1); l_str(&l, " MHZ"); l_str(&l, P->coreb_ok ? " CORE B OK" : " CORE B DOWN");
    row(&l, P->coreb_ok ? GREEN : RED);

    if (page == 0) {
        int t = -1; uint32_t f = 0;
        int ntrk;
        ntrk = player_count();
        int ok = player_head(&t, &f) && t >= 0;
        l_init(&l);
        if (ok) { l_dec(&l, (uint32_t)t + 1u, 1); l_str(&l, "/"); l_dec(&l, (uint32_t)ntrk, 1); l_str(&l, " "); if (trk_at(t)->title[0]) { l_str(&l, trk_at(t)->title); if (trk_at(t)->artist[0]) { l_str(&l, " - "); l_str(&l, trk_at(t)->artist); } }
                  else l_up(&l, trk_at(t)->name, 40); }
        else l_str(&l, ntrk ? "-" : "NO FILES");
        row(&l, CYAN);
        l_init(&l);
        if (ok && trk_at(t)->rate) {
            l_str(&l, P->paused ? "PAUSED " : "PLAYING "); l_dec(&l, trk_at(t)->rate, 1); l_str(&l, " HZ "); l_dec(&l, trk_at(t)->bits, 1);
            l_str(&l, " BIT "); l_str(&l, trk_at(t)->ch == 1u ? "MONO " : "STEREO ");
            l_mmss(&l, f / trk_at(t)->rate); l_str(&l, "/"); l_mmss(&l, trk_at(t)->frames / trk_at(t)->rate);
        } else l_str(&l, P->paused ? "PAUSED" : "STOPPED");
        row(&l, P->paused ? YELLOW : ok ? GREEN : RED);
        l_init(&l); l_str(&l, "VOLUME -"); l_dec(&l, (uint32_t)P->vol_db, 1); l_str(&l, " DB");
        l_str(&l, P->muted ? " MUTED" : ""); l_str(&l, P->repeat == PLAYER_REPEAT_SONG ? " REPEAT ONE" : P->repeat ? " REPEAT OFF" : ""); row(&l, WHITE);
        uint32_t fs = P->out_fs ? P->out_fs : 44100u, played = P->played;
        struct cb_snap c;
        cb_snap(&c);
        uint32_t fill = c.ok ? c.pcm_wr - played : 0u;
        if (fill > COREB_PCM_FRAMES) fill = 0;
        uint32_t infill = c.ok ? P->in_wr - c.in_rd : 0u;
        l_init(&l); l_str(&l, "PCM "); l_ms(&l, fill, fs); l_str(&l, " OF "); l_ms(&l, COREB_PCM_FRAMES, fs);
        l_str(&l, "  INPUT "); l_dec(&l, infill > COREB_IN_SIZE ? 0u : infill / 1024u, 1); l_str(&l, " KB"); row(&l, WHITE);
        uint32_t now = now_ms(), dsum = c.dec_us_sum, esum = c.dsp_us_sum;
        if (now - ui_t_last >= 1000u) {
            ui_load_pct = (dsum - ui_dec_last) / ((now - ui_t_last) * 10u);
            ui_dsp_pct = (esum - ui_dsp_last) / ((now - ui_t_last) * 10u);
            ui_dec_last = dsum; ui_dsp_last = esum; ui_t_last = now;
        }
        l_init(&l); l_str(&l, "EQ "); l_str(&l, presets[preset].name); l_str(&l, " BANDS "); l_dec(&l, eq_st.bands, 1);
        if (eq_st.skipped) { l_str(&l, "-"); l_dec(&l, eq_st.skipped, 1); }
        l_str(&l, " CORE B EQ "); l_dec(&l, ui_dsp_pct, 1); l_str(&l, "%"); row(&l, preset ? YELLOW : WHITE);
        l_init(&l); l_str(&l, "CORE B DECODE "); l_dec(&l, ui_load_pct, 1); l_str(&l, "% MAX ");
        l_dec(&l, c.dec_us_max, 1); l_str(&l, "US WAITS "); l_dec(&l, c.in_waits, 1);
        row(&l, WHITE);
        if (pcfg.accel_mode && c.ok) {      /* experiment A3 */
            l_init(&l); l_str(&l, pcfg.accel_mode == COREB_ACC_HIFI ? "HIFI RUNS " : "VERIFY RUNS ");
            l_dec(&l, c.hifi_calls, 1); l_str(&l, " FAIL "); l_dec(&l, c.hifi_fails, 1);
            if (pcfg.accel_mode == COREB_ACC_VERIFY) {
                l_str(&l, " CHECKED "); l_dec(&l, c.acc_verified, 1); l_str(&l, " BAD "); l_dec(&l, c.acc_mismatch, 1);
            }
            row(&l, c.hifi_fails || c.acc_mismatch ? RED : CYAN);
            if (pcfg.accel_mode == COREB_ACC_VERIFY) {
                l_init(&l); l_str(&l, "TIME HIFI "); l_dec(&l, c.hifi_us_sum / 1000u, 1); l_str(&l, " MS, CPU ");
                l_dec(&l, c.acc_cpu_us / 1000u, 1); l_str(&l, " MS"); row(&l, CYAN);
            }
        }
        uint32_t res = c.pcm_resyncs;
        l_init(&l); l_str(&l, "UNDERRUNS A "); l_dec(&l, P->underruns, 1); l_str(&l, "+"); l_dec(&l, P->i2s_underruns, 1);
        l_str(&l, " B "); l_dec(&l, res, 1); l_str(&l, " STOPS "); l_dec(&l, P->ring_stops, 1); l_str(&l, " GAPS "); l_dec(&l, P->gaps, 1);
    if (P->gaps) {                    /* (the longest late poll / the slowest card read, stream or files) */
        l_str(&l, " ("); l_dec(&l, P->gap_us_max / 1000u, 1); l_str(&l, "/");
        l_dec(&l, (P->read_us_max > P->fs_read_us_max ? P->read_us_max : P->fs_read_us_max) / 1000u, 1);
        l_str(&l, "MS)");
    }
        row(&l, P->underruns || res || P->ring_stops ? RED : WHITE);
        l_init(&l); l_str(&l, "READS "); l_dec(&l, P->reads, 1); l_str(&l, " MAX "); l_dec(&l, P->read_us_max / 1000u, 1); l_str(&l, "MS ");
        l_dec(&l, P->read_us_sum ? (uint32_t)(P->read_bytes * 1000000u / 1024u / P->read_us_sum) : 0u, 1); l_str(&l, " KB/S ERR ");
        l_dec(&l, P->read_errs, 1); row(&l, P->read_errs ? RED : WHITE);
        l_init(&l); l_str(&l, "MEASURED ");
        if (P->meas_fs_x100) { l_fs(&l, P->meas_fs_x100); l_str(&l, " HZ "); l_ppm(&l, P->meas_fs_x100, fs); }
        else l_str(&l, "(AFTER 20 S)");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "  RANGE ");
        if (P->meas_min_x100) { l_ppm(&l, P->meas_min_x100, fs); l_str(&l, " .. "); l_ppm(&l, P->meas_max_x100, fs); }
        else l_str(&l, "-");
        l_str(&l, "  RECLOCKS "); l_dec(&l, P->reclocks, 1); row(&l, WHITE);
        l_init(&l); l_str(&l, "RECLOCK LAST "); l_dec(&l, P->rc_total_us / 1000u, 1); l_str(&l, " MAX ");
        l_dec(&l, P->rc_max_us / 1000u, 1); l_str(&l, " MS OFF "); l_dec(&l, P->rc_off_us / 1000u, 1); l_str(&l, " MS");
        row(&l, WHITE);
        {
            uint32_t el = (now_ms() - P->soak_t0_ms) / 1000u;
            int bad = P->underruns + P->i2s_underruns != P->soak_under0 || res != P->soak_res0 || P->soak_int2;
            l_init(&l); l_str(&l, "SOAK "); l_mmss(&l, el); l_str(&l, " ASP "); l_hex(&l, P->int2_acc, 2); l_str(&l, " ");
            l_str(&l, bad ? "NOT CLEAN" : el >= 1800u ? "30 MIN CLEAN" : "CLEAN SO FAR");
            row(&l, bad ? RED : el >= 1800u ? GREEN : WHITE);
        }
        row_s("PLAY PAUSE  L/R TRACK  UP/DN SEEK 10S", GREY);
        row_s("A EQ PRESET  B MUTE  WHEEL VOL  FN PAGE", GREY);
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
        int ntrk;
        ntrk = player_count();
        l_init(&l); l_str(&l, "FOLDER "); l_str(&l, P->folder); l_str(&l, " "); l_dec(&l, (uint32_t)ntrk, 1); l_str(&l, " FILES");
        row(&l, CYAN);
        int t = -1; uint32_t f;
        (void)player_head(&t, &f);
        int start = t > 6 ? t - 6 : 0;
        for (int i = start; i < ntrk && i < start + 16; i++) {
            const struct player_track *x = trk_at(i);
            l_init(&l); l_str(&l, i == t ? ">" : " "); l_dec(&l, (uint32_t)i + 1u, 2); l_str(&l, " ");
            if (x->title[0]) l_str(&l, x->title); else l_up(&l, x->name, 22);
            if (l.n > 26) { l.n = 26; l.s[26] = 0; }
            while (l.n < 27) l_str(&l, " ");
            if (x->bad) l_str(&l, x->why ? x->why : "BAD");
            else if (x->rate) { l_dec(&l, x->rate / 100u, 1); l_str(&l, "/"); l_dec(&l, x->bits, 1); l_str(&l, x->ch == 1u ? " M" : ""); }
            row(&l, x->bad ? RED : i == t ? YELLOW : WHITE);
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

static void set_level(unsigned k)
{
    static const uint8_t divs[3] = { 1, 2, 4 }, apbs[3] = { 3, 2, 1 };
    clk_level = k;
    rk_dma_pause(SD_DMA_CH, 1);
    (void)rk_clk_core_div(divs[k], apbs[k]);
    rk_dma_pause(SD_DMA_CH, 0);
    sys_hz = rk_clk_sys_hz();
    input_set_core_hz(sys_hz);
}

/* ---- by itself: every clock without music and with it, into the log (docs/testlog.md) ------------------------------------ */
#define SETTLE 3u                                /* seconds before the figures count */
static uint32_t breaks(void) { struct cb_snap c; cb_snap(&c); return player_st.underruns + player_st.i2s_underruns + player_st.ring_stops + c.pcm_resyncs; }
static uint32_t spins_in(uint32_t ms) { uint32_t s = spins; k_time_t t = port_now(); k_sleep(ms * MS); return (uint32_t)((uint64_t)(spins - s) * MS / (uint32_t)(port_now() - t)); }
static int song_is(const char *name)
{
    int t = -1; uint32_t f;
    if (!player_head(&t, &f) || t < 0) return 0;
    const char *n = trk_at(t)->name;
    while (*name && *n == *name) { n++; name++; }
    return !*name;
}
static void by_itself(void)
{
    static const char *const mhz[3] = { "200", "100", "50" };
    static const char *const names[9] = { "FREE 200", "FREE 100", "FREE 50", "DECODE 200", "DECODE 100", "DECODE 50", "PCM MS 200", "PCM MS 100", "PCM MS 50" };
    uint32_t idle[3];
    int ok = 1;
    for (unsigned i = 0; i < 9; i++) tl_metric(i, names[i]);
    tl_busy("  PART 1 OF 2: WITHOUT MUSIC");
    k_sleep(500u * MS);
    for (unsigned k = 0; k < 3; k++) {
        set_level(k);
        idle[k] = spins_in(2000u);
        tl_line("NO MUSIC, "); tl_str(mhz[k]); tl_str(" MHZ: FREE "); tl_dec(idle[k]); tl_str(" ROUNDS/MS"); tl_end();
    }
    set_level(0);
    tl_busy("  PART 2 OF 2: WITH MUSIC, ONE MINUTE");
    music = 1;
    int t = -1; uint32_t f = 0;
    for (unsigned i = 0; i < 100u && !given_up && !(player_head(&t, &f) && t >= 0); i++) k_sleep(100u * MS);
    if (t < 0) { tl_note("NO MUSIC: NO CARD OR NO FILES"); tl_result(0, "NO MUSIC, SO HALF OF IT IS MISSING"); return; }
    for (unsigned i = 0; i < 40u && !song_is("12_V1024"); i++) { player_cmd(PLAYER_NEXT, 0); k_sleep(400u * MS); }
    int right = song_is("12_V1024");
    player_cmd(PLAYER_REPEAT, 1 + PLAYER_REPEAT_SONG);
    (void)player_head(&t, &f);
    tl_line(right ? "SONG 12_V1024, " : "ANOTHER SONG, "); tl_dec(trk_at(t)->rate); tl_str(" HZ "); tl_dec(trk_at(t)->bits); tl_str(" BIT"); tl_end();
    static const uint8_t order[6] = { 0, 1, 2, 0, 2, 0 };    /* every direction of a switch once */
    for (unsigned n = 0; n < 6; n++) {
        unsigned k = order[n];
        uint32_t b0 = breaks();
        tl_line("TO "); tl_str(mhz[k]); tl_str(" MHZ"); tl_end();
        set_level(k);
        k_sleep(SETTLE * 1000u * MS);
        uint32_t b1 = breaks(), sum = 0, secs = n < 3 ? 10u : 3u;
        for (unsigned s = 0; s < secs; s++) {
            struct cb_snap c0, c1;
            cb_snap(&c0);
            k_time_t t0 = port_now();
            uint32_t fr = spins_in(1000u), us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US), fill;
            cb_snap(&c1);
            fill = c1.ok ? c1.pcm_wr - player_st.played : 0u;
            sum += fr;
            tl_sample(k, fr);
            tl_sample(3u + k, (c1.dec_us_sum - c0.dec_us_sum) / (us / 1000u));           /* per mille of core B */
            tl_sample(6u + k, player_st.out_fs && fill <= COREB_PCM_FRAMES ? fill * 1000u / player_st.out_fs : 0u);
        }
        uint32_t b2 = breaks();
        tl_line("   FREE "); tl_dec(sum / secs); tl_str(", OF IDLE "); tl_dec(sum / secs * 100u / (idle[k] ? idle[k] : 1u)); tl_str("%, BREAKS "); tl_dec(b1 - b0); tl_str("+"); tl_dec(b2 - b1); tl_end();
        if (b2 != b0) ok = 0;
    }
    tl_line("CARD READS, SLOWEST "); tl_dec(player_st.read_us_max); tl_str(" US, ERRORS "); tl_dec(player_st.read_errs); tl_end();
    if (player_st.read_errs) ok = 0;
    (void)player_head(&t, &f);
    if (!song_is("12_V1024") && right) tl_note("ANOTHER SONG PLAYED AT THE END");
    player_cmd(PLAYER_PAUSE, 0);
    k_sleep(1000u * MS);
    tl_result(ok, ok ? "NO BREAK IN THE MUSIC AT ANY CLOCK" : "BREAKS OR READ ERRORS, SEE THE PAGES");
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    if (sys_hz > 100000000u)
        rk_vop_timing(1, 1, 1);                 /* 200 MHz: 1/1/1 drew right in M4D (4.65 ms a frame; design_review C1) */
    else
        rk_vop_timing(1, 1, 1);                 /* 48 MHz: 1/1/1 drew right in M4 */
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t last = 0;
    struct input_event e;
    int log = 1, at = 0;
    by_itself();
    (void)tl_save();
    while (input_get(&e)) { }
    (void)input_wheel_take();
    tl_draw(0);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        int force = 0;
        while (log && input_get(&e)) {           /* the log's pages, until B: by hand, as ever */
            if (e.type == INPUT_SHORT_RELEASE && e.key == KEY_A) { tl_clear(); persist->code = 0; cpu_system_reset(); }
            if (e.type != INPUT_PRESS) continue;
            int pages = tl_pages();
            if (e.key == KEY_LEFT || e.key == KEY_RIGHT) { at = (at + (e.key == KEY_RIGHT ? 1 : pages - 1)) % pages; tl_draw(at); }
            if (e.key == KEY_B) { log = 0; force = 1; panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK); player_cmd(PLAYER_PAUSE, 0); }
        }
        if (log) continue;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_SELECT) page = (page + 1) % NPAGES;
            if (e.key == KEY_START) player_cmd(PLAYER_PAUSE, 0);
            if (e.key == KEY_RIGHT) player_cmd(PLAYER_NEXT, 0);
            if (e.key == KEY_LEFT) player_cmd(PLAYER_PREV, 0);
            if (e.key == KEY_UP) player_cmd(PLAYER_SEEK, 1);
            if (e.key == KEY_DOWN) player_cmd(PLAYER_SEEK, -1);
            if (e.key == KEY_A) {                /* C8: 200 -> 100 -> 50 MHz -> 200 */
                set_level((clk_level + 1u) % 3u);
            }
            if (e.key == KEY_B) player_cmd(PLAYER_MUTE, !player_st.muted);
        }
        int32_t w = input_wheel_take();
        if (w) player_cmd(PLAYER_VOLUME, (int)w);
        uint32_t t = now_ms();
        if (force || t - last >= 500u) {
            draw_page();
            last = t;
        }
    }
}
/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_main[512] __attribute__((aligned(8)));
static uint32_t s_ui[1024] __attribute__((aligned(8)));
static const struct k_task_def main_def = { "main", main_entry, 0, s_main, 512, 11 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1024, 10 };
static struct k_task t_spin;
static uint32_t s_spin[128] __attribute__((aligned(8)));
static const struct k_task_def spin_def = { "spin", spin_entry, 0, s_spin, 128, 1 };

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
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF3Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    /* card detect (GPIO0_11) as a GPIO input */
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x03C0u, 0u);
    /* wheel A, PLAYON, wheel B: GPIO, pulls off (stock) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;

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
    (void)tl_open("T14");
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
    k_task_create(&t_spin, &spin_def);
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
