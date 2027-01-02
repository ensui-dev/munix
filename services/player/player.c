/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Player service: munix/player.h. The M8b engine (core A side), moved out of the M8b test image unchanged in
 * behaviour:
 *  - core B is started with the executive (protocol 2.x); the codec modules are placed into its two slots on demand;
 *  - the stream feed reads the folder's files and writes their bytes into the 64 KiB input ring in HIGHRAM1; each
 *    file is one stream (COREB_R_OPEN);
 *  - core B decodes into the 8192-frame PCM ring; DMAC1 plays that ring to I2S1;
 *  - a stream at the rate already playing follows the previous one with no gap; a new rate: core B stops at the
 *    boundary (COREB_E_FORMAT), the ring plays out, the output re-clocks, core B is told where the DMA restarted;
 *  - skip = FLUSH + OPEN; seek = FLUSH + OPEN + SEEK; pause keeps the DMA running over silence and resumes on the
 *    exact frame.
 * Never touched: GPIO0_14, GPIO1_0 as GPIO, any flash write (reads only through cfg->read).
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/mailbox.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_clk.h"
#include "munix/rk_dmac.h"
#include "munix/rk_i2s.h"
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"
#include "munix/fs.h"
#include "munix/blk.h"
#include "munix/deadspot.h"
#include "munix/pace.h"
#include "munix/pager.h"
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"
#include "munix/coreb_module.h"
#include "ringcopy.h"
#include "chunkwalk.h"
#include "munix/player.h"
#include "munix/player_vol.h"
#include "munix/tags.h"

#define MS K_TICKS_PER_MS
#define EV_MB0 2u
#define EV_MB2 4u
#define EV_CMD 8u                               /* a command or player_open: wakes the loop while nothing plays */
#define EV_RD 16u                                /* a read_at request: wakes the playing loop at once */
#define IDLE_WAIT_MS 50u                        /* nothing plays: wake for core B, a command, or this (the card) */
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 400000u                  /* as stock on the AP30 (audio.md § Pins): a re-clock polls the DAC */
#define DMA_CH 5u                       /* I2S1 TX, as stock */

struct player_stats player_st;
static const struct player_cfg *cfg;
static struct k_task *me;

/* ---- log lines ------------------------------------------------------------------------------------- */
#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
#if CFG_PLAYER_LOG
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_up(struct line *l, const char *s, int max)
{
    for (int i = 0; s[i] && i < max && l->n < LINE_CH; i++)
        l->s[l->n++] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
    l->s[l->n] = 0;
}
static void l_dec(struct line *l, uint32_t v)
{
    char b[10];
    int k = 0;
    do { b[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k && l->n < LINE_CH) l->s[l->n++] = b[--k];
    l->s[l->n] = 0;
}
static void l_hex(struct line *l, uint32_t v)
{
    for (int i = 7; i >= 0 && l->n < LINE_CH; i--) l->s[l->n++] = "0123456789ABCDEF"[(v >> (4 * i)) & 15u];
    l->s[l->n] = 0;
}
static void log_line(struct line *l) { if (cfg->log) cfg->log(l->s); }
static void log_msg(const char *s) { if (cfg->log) cfg->log(s); }
#define fail(what, n) ((void)0)                  /* (the full line says it) */
#define fail_msg(s) log_msg(s)
#else
/* only what went wrong, each a few words and at most one number: the texts and their making take 3 KB */
#define l_init(l) ((void)(l))
#define l_str(l, s) ((void)0)
#define l_up(l, s, max) ((void)0)
#define l_dec(l, v) ((void)(v))
#define l_hex(l, v) ((void)(v))
#define log_line(l) ((void)(l))
#define log_msg(s) ((void)0)
static void fail_msg(const char *s) { if (cfg->log) cfg->log(s); }
static __attribute__((noinline)) void fail(const char *what, uint32_t n)
{
    char b[LINE_CH + 1], d[10];
    int i = 0, k = 0;
    while (*what && i < LINE_CH - 11) b[i++] = *what++;
    b[i++] = ' ';
    do { d[k++] = (char)('0' + n % 10u); n /= 10u; } while (n);
    while (k) b[i++] = d[--k];
    b[i] = 0;
    fail_msg(b);
}
#endif
static void phase(uint32_t p) { if (cfg->phase) cfg->phase(p); }
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }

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
static volatile int coreb_fault;
#define CB (rk_coreb_ctrl())

void rk_irq9_handler(void)
{
    rk_mbox_ack(COREB_DB_CTRL);
    if (me) k_signal(me, EV_MB0);
}

/* B->A COREB_DB_DATA: a read_at request (protocol 3.1); the loops waiting on EV_MB0 answer it */
void rk_irq10_handler(void)
{
    rk_mbox_ack(COREB_DB_DATA);
    if (me) k_signal(me, EV_MB0 | EV_RD);
}

void rk_irq11_handler(void)
{
    rk_mbox_ack(COREB_DB_URGENT);
    coreb_fault = 1;
    if (me) k_signal(me, EV_MB2);
}

static uint32_t cmd_seq;
static int send(uint32_t type, const uint32_t *w)
{
    if (!player_st.coreb_ok) return -1;          /* the control block is in core B's power domain */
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
static int read_at_answer(int refuse);
static int coreb_suspect;                        /* a call went unanswered: the main loop asks core B if it is alive */
static int coreb_dead;                           /* a restart failed: core B stays off until playback is started */
static int coreb_retried;                        /* ... and then it is tried once more */
#define CALL_CAP_MS 3000u                        /* read_at answers stretch a call's wait, never past this */
static int call_to(uint32_t type, const uint32_t *w, struct coreb_rec *out, uint32_t ms)
{
    if (!player_st.coreb_ok || send(type, w))
        return -1;
    uint32_t seq = cmd_seq;
    k_time_t end = k_now() + ms * MS, cap = k_now() + CALL_CAP_MS * MS;
    for (;;) {
        /* a module's open() or seek() may be waiting on a read_at: answer it, or refuse it when this command drops
           the streams or the module (core B then sees 0 bytes and goes on to the command) */
        if (read_at_answer(type == COREB_R_FLUSH || type == COREB_R_MODULE)) {
            end = k_now() + ms * MS;            /* core B is busy on the command's reads: the wait from the last */
            if (end > cap) end = cap;           /* but a module that never stops asking does not hold us */
        }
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
        if (now >= end) {
            if (type != COREB_R_ECHO) coreb_suspect = 1;
            return -4;
        }
        uint32_t got;
        k_wait(EV_MB0, (uint32_t)(end - now), &got);
    }
}
static int call(uint32_t type, const uint32_t *w, struct coreb_rec *out) { return call_to(type, w, out, 200u); }

static int coreb_start(void)
{
    uint32_t t;
    player_st.coreb_ok = 0;                      /* until READY: core B's domain (and the control block in it) may be
                                                    off, so nothing on core A may touch CB-> meanwhile */
    if (rk_coreb_powered() && rk_coreb_power_off(10u * MS, &t) != 0)
        return -1;
    coreb_fault = 0;                             /* core B is held: an alarm from before is over; one during this start
                                                    is acted on only if the start succeeds (coreb_ok) */
    if (rk_coreb_power_on(10u * MS, &t) != 0)
        return -2;
    uint32_t hz = rk_coreb_set_clock(cfg->coreb_hz);
    player_st.coreb_hz = hz;
    rk_mbox_init();
    rk_mbox_enable(COREB_DB_CTRL);
    rk_mbox_enable(COREB_DB_DATA);              /* read_at requests (protocol 3.1) */
    rk_mbox_enable(COREB_DB_URGENT);
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_CTRL))) = 0x80u;
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_DATA))) = 0x80u;
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_URGENT))) = 0x80u;
    REG32(NVIC_ICPR(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(1)) | (1u << MBOX_IRQ(2));
    REG32(NVIC_ISER(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(1)) | (1u << MBOX_IRQ(2));
    if (rk_coreb_load() != 0)
        return -3;
    struct coreb_ctrl *cc = rk_coreb_ctrl_init(hz);
    cc->accel_mode = cfg->accel_mode;
    cc->rd_ok = 1;                              /* this player answers read_at (read_at_answer) */
    if (cfg->accel_mode != COREB_ACC_CPU)
        rk_coreb_hifi(1);                       /* the accelerators only for a mode that uses them */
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
    player_st.coreb_ok = CB->state == COREB_ST_READY;
    return player_st.coreb_ok ? 0 : -5;
}

/* the embedded modules; two slots, loaded on demand (architecture.md § 3.5) */
#define MAXCAT 6
struct catalog {
    const uint8_t *start, *end;                 /* embedded, or start NULL: read on demand (cfg->mod_read) */
    uint32_t size, code;                        /* the container's bytes; its code image's */
    uint32_t fmt[2];
    char name[5];                               /* the first four characters of its name, for the log */
    struct rk_coreb_mod placed;
};
static struct catalog cat[MAXCAT];
static int ncat;
static int slot_owner[2] = { -1, -1 };          /* catalog index in each slot */
static uint32_t playing_fmt;                    /* format of the stream core B decodes now (from its SEGMENT) */
static volatile int dsp_dirty;                  /* a stage's settings changed: send its parameters to core B */
static int dsp_heavy;                           /* core B decodes DSD128, or such a FLAC: no time left (design review A5) */
static uint32_t dsp_permille;                   /* the share of core B the stages may take; 0: their own default */
#define DSP_PERMILLE_OPUS 240u                  /* Opus: 24 % (four EQ bands at 48 kHz, ap30emu: 23.4 %) */
static uint8_t dsp_ok;                          /* bit per placed stage */
static volatile uint8_t dsp_run;                 /* bit per stage core B runs (its last CONFIG: not an identity) */

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* M-017: a module the placer or the executive refuses (a damaged or foreign container: its CRC, size or format; the
   executive's own checks) is left out for good, so one bad module costs only its formats (their tracks then say NO
   DECODER), not the player. Core B not answering is not the module's fault: that stays an error. */
#define MOD_UNREAD (-31)
static int mod_refused(int e)
{
    return e == RK_COREB_EVERIFY || e == RK_COREB_ESIZE || e == RK_COREB_EFORMAT || (e <= -21 && e >= -29);
}

static void refuse(int k, int e)
{
    struct line l; l_init(&l); l_str(&l, "MODULE "); l_up(&l, cat[k].name, 4); l_str(&l, " REFUSED ");
    l_dec(&l, (uint32_t)-e); l_str(&l, ": ITS FORMATS ARE LEFT OUT"); log_line(&l);
    fail("MODULE REFUSED", (uint32_t)k);
    cat[k].fmt[0] = cat[k].fmt[1] = 0;
}

static int place_in(unsigned slot, int k)
{
    struct coreb_rec r;
    uint32_t w[6] = { slot, 0, 0, 0, 0, 0 };
    if (slot_owner[slot] >= 0) {                /* unload first: the executive refuses a slot in use */
        if (call(COREB_R_MODULE, w, &r) || r.w[1]) return -1;
        slot_owner[slot] = -1;
    }
    const uint8_t *blob = cat[k].start;
    uint32_t len = cat[k].size;
    if (!blob) {
        /* from the store: straight into the code slot it goes to, then placed where it lies (the placer checks the
           CRC first, leaves the code where it lies (64 bytes into the slot) and reads the relocations from behind
           it) */
        uint32_t n = (len + 511u) & ~511u;
        if (!cfg->mod_read || n > COREB_CODE_SIZE(slot)) return -30;
        k_time_t t0 = k_now();
        if (cfg->mod_read(cfg->mod_ctx, (unsigned)k, 0, (void *)(uintptr_t)COREB_CODE_SLOT(slot), n)) return MOD_UNREAD;
        player_st.mod_read_us = (uint32_t)((k_now() - t0) / K_TICKS_PER_US);
        blob = (const uint8_t *)(uintptr_t)COREB_CODE_SLOT(slot);
    }
    int e = rk_coreb_module_place(slot, blob, len, &cat[k].placed);
    if (e) {
        if (mod_refused(e)) refuse(k, e);
        return e;
    }
    w[1] = cat[k].placed.entry;
    w[2] = cat[k].placed.formats[0];
    w[3] = cat[k].placed.formats[1];
    if (call(COREB_R_MODULE, w, &r)) return -10;
    if (r.w[1]) {
        e = -20 - (int)r.w[1];
        if (mod_refused(e)) refuse(k, e);
        return e;
    }
    slot_owner[slot] = k;
    player_st.module_loads++;
    struct line l; l_init(&l); l_str(&l, "MODULE "); l_up(&l, cat[k].placed.name, 12); l_str(&l, " IN SLOT ");
    l_str(&l, slot ? "B" : "A"); log_line(&l);
    return 0;
}

/* make sure a module for `fmt` is resident; 0 = yes */
static int ensure_module(uint32_t fmt)
{
    int k = -1;
    for (int i = 0; fmt && i < ncat; i++)        /* (0: a list's empty slot; a module of one format has a 0 too) */
        if (cat[i].fmt[0] == fmt || cat[i].fmt[1] == fmt) k = i;
    if (k < 0) return -1;
    for (unsigned s = 0; s < 2u; s++)
        if (slot_owner[s] == k) return 0;
    /* the victim: an empty slot, else the one the stream being decoded does not use */
    unsigned v = slot_owner[0] < 0 ? 0u : slot_owner[1] < 0 ? 1u : 2u;
    if (v == 2u) {
        int busy = -1;
        for (int i = 0; i < ncat; i++)
            if (cat[i].fmt[0] == playing_fmt || cat[i].fmt[1] == playing_fmt) busy = i;
        v = slot_owner[0] == busy ? 1u : 0u;
    }
    return place_in(v, k);
}

static volatile uint8_t cat_known;              /* cat[] says which formats this image has */
static int load_modules(void)
{
    int e = -1, later = 0;
    ncat = (int)(cfg->nmods < MAXCAT ? cfg->nmods : MAXCAT);
    for (int i = 0; i < ncat; i++) {            /* formats straight from each container header */
        cat[i].start = cfg->mods[i].start;
        cat[i].end = cfg->mods[i].end;
        const uint8_t *h = cat[i].start;
        if (h) {
            cat[i].size = (uint32_t)(cat[i].end - cat[i].start);
        } else {                                /* not embedded: its header from the first sector (start-up: the
                                                   stage buffer is not streaming yet) */
            cat[i].size = cfg->mods[i].size;
            if (!cat[i].size) { cat[i].fmt[0] = cat[i].fmt[1] = 0; continue; }   /* not in this image: left out */
            if (!cfg->mod_read || cat[i].size < 64u || cfg->mod_read(cfg->mod_ctx, (unsigned)i, 0, cfg->stage, 512)) {
                e = -40 - i;                    /* (which formats it has isn't known: as one that is refused) */
                refuse(i, e);
                continue;
            }
            h = cfg->stage;
        }
        cat[i].fmt[0] = rd32(h + 24);
        cat[i].fmt[1] = rd32(h + 28);
        cat[i].code = rd32(h + 32);
        for (unsigned c = 0; c < 4u; c++) cat[i].name[c] = (char)h[12 + c];
        cat[i].name[4] = 0;
    }
    cat_known = 1;
    /* the first two that can be placed to start with; the others when a track needs them. A refused module is left
       out (M-017), one whose code can't be read now is tried again when a track needs it; only core B failing, or no
       module left, stops the player */
    unsigned slot = 0;
    for (int k = 0; k < ncat && slot < 2u; k++) {
        if (!cat[k].fmt[0]) continue;
        e = place_in(slot, k);
        if (!e) slot++;
        else if (e == MOD_UNREAD) later = 1;
        else if (!mod_refused(e)) return e;
    }
    return slot || later ? 0 : e;
}

/* ---- the folder ------------------------------------------------------------------------------------------ */
static struct fs_vol *vol;                       /* the volume playing: cfg->vol[cur_vol] */
static struct fs_dir dir;
static struct fs_entry ent;
static volatile int ntrk;

/* The tracks (UI backlog A-2): a 16-byte entry each for the folder's chunk in use (up to PLAYER_CHUNK, F-005), the
 * names in one pool, and the details (tags, stream facts) of the few tracks in use in NDETAIL slots, read when a track
 * opens or becomes the paused one. The tags are not read for every file at the scan (a 128-file chunk would take
 * about 250 card reads), only for the ones played. The tables are player_cfg's (a product's buffers, e.g. in
 * PMU-SRAM) or, with the option player.own_tables, the player's own: CFG_PLAYER_TRACKS entries (128 by default: one
 * chunk) and CFG_PLAYER_NAMES bytes of names (5120 by default: a chunk's names at the 40-byte cap, so none is left
 * out). Nothing in them is read before the player has written it: the counts that bound every reader (ntrk, pool_n,
 * nruns) start at 0 in the .bss, so a buffer's contents at start do not matter. */
#define NDETAIL 4
struct tk { uint32_t cluster, size, hash; uint16_t name; uint8_t fw, flags; };   /* fw: format index | why << 3 */
_Static_assert(sizeof(struct tk) == PLAYER_TRACK_BYTES, "player_cfg.tracks entries");
enum { TK_CONTIG = 1, TK_BAD = 2 };
#if CFG_PLAYER_OWN_TABLES
_Static_assert(CFG_PLAYER_NAMES <= 65536 && CFG_PLAYER_TRACKS >= 1, "player.names must fit a 16-bit offset");
static struct tk tk_own[CFG_PLAYER_TRACKS];
static char pool_own[CFG_PLAYER_NAMES];
#endif
static struct tk *tk;                           /* player_cfg's tables, else the own (set before the first scan) */
static char *pool;
static unsigned tk_max, pl_page;                /* tk's entries; a chunk's: tk_max, at most PLAYER_CHUNK */
static uint32_t pool_max;
static uint32_t pool_n;
static const uint32_t fmts[8] = { 0, FMT_WAV, FMT_FLAC, FMT_MP3, FMT_DSF, FMT_DFF, FMT_OPUS, 0 };   /* tk.fw & 7 */
static const char *whys[32];                    /* [0] = none; the reasons met so far */
static unsigned nwhy = 1;
struct detail {
    int t1;                                     /* the track + 1, 0 = free (so the slots start in bss) */
    uint32_t used;                              /* for the least recently used */
    uint32_t rate, frames;
    uint8_t ch, bits, tags, pic_kind;
    uint16_t track_no, year;
    uint32_t pic_off, pic_len;
    struct tags_skip skip[TAGS_SKIPS];
    uint8_t nskip, asked;                       /* asked: paused_facts() has looked */
    char title[32], artist[32], album[32];
};
static struct detail det[NDETAIL];
static volatile uint32_t det_seq, det_clock;    /* det_seq odd while the player task writes a slot */

/* Folders larger than a chunk (feature F-005): tk[] holds one chunk of the folder in name order (munix/pager.h),
 * its tracks numbered 0 .. ntrk - 1 as before; the folder's other chunks are reached through the pager (about one
 * directory pass each, its slots in the stage buffer). Next / previous past the chunk's edge moves to the chunk
 * after / before it: at once for a skip; at a track's end the next chunk is loaded while the chunk's last track is
 * still being fed, with that track in it (early_chunk), so the next one follows without a gap. Where that cannot be
 * done (round the folder's end, a stage buffer too small), it is loaded once the track has played out: a short gap. */
static struct pager ppg;
/* A list of songs (player_cfg.list_open) instead of a folder: the same chunks, but its rows come by their position, so
 * no pager and no samples; a file's name says nothing about its place (several may have the same) */
#define LIST_CHUNK 32u                          /* a row costs up to a card read of its own: fewer than a folder's */
#define LIST_BACK 8u                            /* rows before the one asked for: Previous without a read */
static struct player_src src;
static uint8_t listing;
static uint32_t list_total;
static uint32_t total(void) { return listing ? list_total : ppg.total; }
static struct pg_key psamp_def[2];               /* without player_cfg.page_keys: two samples */
static uint16_t pcount_def[3];
static uint16_t pheap[PLAYER_CHUNK];             /* the pager's heap: the player's own (the browser has its own) */
static unsigned page_cnt, wbase;                 /* page_cnt > 1: the folder is larger than a chunk; tk[0]'s position */
static struct chunkwalk cw;                     /* the chunk in tk[], for the move to the next one */
#define EARLY_BACK 16u                          /* the entries of a chunk that the one loaded early begins with */
#define EARLY_SLOTS 64u                         /* the most entries of a chunk loaded early */
#define EARLY_IO 8u                             /* the fewest sectors of the stage buffer left for the feed meanwhile */
static struct pg_key early_key;                  /* the key of the entry before those EARLY_BACK, */
static uint32_t early_pos;                       /* its position, */
static int early_ok;                             /* and whether the chunk in tk[] has one and is not the last */
static int early_on;                             /* a chunk is being loaded early: vol_read keeps the playback going */
static uint8_t *io;                              /* the stage buffer's part for the feed and the tag cache: all of */
static uint32_t io_sect;                         /* it, but its end while a chunk is loaded early */
static volatile int page_move;                   /* a track's end reached the chunk's last: the next, once played */
static int read_fail_t = -1;                     /* a track given up on for read errors: the main loop moves on;
                                                    -1 again whenever playback moves elsewhere (a jump, a pause, a
                                                    stop, a card out, another folder) */
static uint32_t read_fail_ms;                    /* when core B last made progress (input taken or PCM written) */
static uint32_t read_fail_in, read_fail_pcm;     /* core B's input and PCM positions then */
#define NEXT_PAGE (-2)
#define PREV_PAGE (-3)

static const char *tk_name(int t) { return pool + tk[t].name; }
static uint32_t tk_fmt(int t) { return fmts[tk[t].fw & 7u]; }
static int tk_bad(int t) { return (tk[t].flags & TK_BAD) != 0; }
static void det_begin(void) { det_seq++; __asm volatile("" ::: "memory"); }
static void det_end(void) { __asm volatile("" ::: "memory"); det_seq++; }
static struct detail *det_find(int t)
{
    for (int i = 0; i < NDETAIL; i++)
        if (det[i].t1 == t + 1) return &det[i];
    return 0;
}

static unsigned cur_vol;                         /* the mounted volume: 0 the card's, 1 cfg->read2's */

/* sectors of the volume playing (places where the card goes silent answer BLK_ENODATA from the second time on: cfg->dead) */
static int vol_rd(uint32_t lba, uint32_t n, void *dst) { return cur_vol ? cfg->read2(lba, n, dst) : cfg->read(lba, n, dst); }

static int early_service(void);
/* between the reads of a folder's sectors: the playback goes on while a chunk is loaded early. 1: a command came, it
   goes first */
static int vol_turn(void) { return early_on && early_service(); }
/* a file's runs, with the time it took */
static int vol_extents(const struct fs_entry *e, struct fs_extent *x, uint32_t max, uint32_t *n, uint32_t *total)
{
    k_time_t t0 = port_now();
    int r = fs_extents(vol, e, x, max, n, total);
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    if (us > player_st.fs_read_us_max) player_st.fs_read_us_max = us;
    return r;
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
    if (k > 4 && n[k - 4] == '.' && up(n[k - 3]) == 'D' && up(n[k - 2]) == 'S' && up(n[k - 1]) == 'F')
        return FMT_DSF;
    if (k > 4 && n[k - 4] == '.' && up(n[k - 3]) == 'D' && up(n[k - 2]) == 'F' && up(n[k - 1]) == 'F')
        return FMT_DFF;
    if (k > 5 && n[k - 5] == '.' && up(n[k - 4]) == 'O' && up(n[k - 3]) == 'P' && up(n[k - 2]) == 'U' &&
        up(n[k - 1]) == 'S')
        return FMT_OPUS;                         /* Opus in Ogg (RFC 7845); SILK / hybrid streams are refused */
    return 0;
}

/* ---- tags (M12a part 2): read through the file's runs with a cache of TAG_GROUP sectors ------------------------- */
/* A card command costs ~0.7 ms, its size adds little (0.55 us a sector; storage.md, T11), so tags are read in
 * groups of 16 sectors: the header, the text frames and the start of a picture frame come in one command, and
 * what follows a picture (the padding, a FLAC stream behind the ID3 tag) usually in one more (a 64-file folder:
 * 320 single-sector reads before, 128 after; design review D7). */
#define TAG_GROUP 16u
static struct fs_extent truns[64];
static uint32_t ntruns, tcache_grp = 0xFFFFFFFFu, tcache_n, tgroup;
static const struct fs_extent *tx = truns;      /* the runs tag_read goes through (truns; the feed's for read_at) */
static uint32_t ntx;
static uint8_t *tcache;                         /* the start of the staging buffer (not feeding yet) */

static int tag_read(void *ctx, uint32_t off, void *dst, uint32_t n)
{
    (void)ctx;
    uint8_t *d = (uint8_t *)dst;
    uint32_t done = 0;
    if (!ntx) return 0;
    while (done < n) {
        uint32_t sec = (off + done) / 512u, grp = sec - sec % tgroup;
        if (grp != tcache_grp) {
            /* the group's sectors through the runs (a group may span runs; it ends early at the file's end) */
            uint32_t got = 0;
            while (got < tgroup) {
                uint32_t s = grp + got, lba = 0, left = 0;
                for (uint32_t i = 0; i < ntx; i++) {
                    if (s < tx[i].sectors) { lba = tx[i].lba + s; left = tx[i].sectors - s; break; }
                    s -= tx[i].sectors;
                }
                if (!left) break;
                uint32_t m = tgroup - got < left ? tgroup - got : left;
                if (vol_rd(lba, m, tcache + got * 512u)) { tcache_grp = 0xFFFFFFFFu; return -1; }
                player_st.tag_sectors++;        /* card reads */
                got += m;
            }
            if (!got) return (int)done;         /* past the runs */
            tcache_grp = grp;
            tcache_n = got;
        }
        uint32_t o = (off + done) - tcache_grp * 512u;
        if (o >= tcache_n * 512u) return (int)done;
        uint32_t k = tcache_n * 512u - o < n - done ? tcache_n * 512u - o : n - done;
        for (uint32_t i = 0; i < k; i++) d[done + i] = tcache[o + i];
        done += k;
    }
    return (int)done;
}

/* src into a 32-byte field, cut at a UTF-8 character boundary */
static void copy_field(char *dst, const char *src)
{
    uint32_t n = 0;
    while (src[n] && n < 31u) n++;
    if (src[n])                                 /* cut: drop a partial character at the end */
        while (n && ((uint8_t)src[n] & 0xC0u) == 0x80u) n--;
    for (uint32_t i = 0; i < n; i++) dst[i] = src[i];
    dst[n] = 0;
}

/* tag_read() reads track t's file from here on; 0 = it cannot */
static int tag_file(int t)
{
    struct fs_entry e = { .cluster = tk[t].cluster, .size = tk[t].size, .contiguous = tk[t].flags & TK_CONTIG };
    uint32_t total = 0;
    tcache = io;                                /* free between feed steps: each one reads and copies at once */
    tgroup = io_sect < TAG_GROUP ? (io_sect ? io_sect : 1u) : TAG_GROUP;
    tcache_grp = 0xFFFFFFFFu;
    tx = truns;
    if (vol_extents(&e, truns, 64, &ntruns, &total) && !ntruns) return 0;
    ntx = ntruns;
    return 1;
}

/* track t's details, read now if no slot has them (the least recently used slot is taken): the player task only */
static struct detail *dt(int t)
{
    static struct detail none;
    if (t < 0 || t >= ntrk) return &none;       /* an event of a stream from before a rescan */
    struct detail *d = det_find(t);
    if (d) { d->used = ++det_clock; return d; }
    d = &det[0];
    for (int i = 1; i < NDETAIL; i++)
        if (det[i].used < d->used) d = &det[i];
    static struct tags tg;                      /* 3 x 128 bytes: off the task's stack */
    int ok = tag_file(t) && tags_read(tag_read, 0, tk[t].size, &tg);
    det_begin();
    *d = (struct detail){ .t1 = t + 1, .used = ++det_clock, .tags = 1 };
    if (ok) {
        copy_field(d->title, tg.title);
        copy_field(d->artist, tg.artist);
        copy_field(d->album, tg.album);
        d->track_no = tg.track;
        d->year = tg.year;
        d->pic_kind = tg.pic_kind;
        d->pic_off = tg.pic_off;
        d->pic_len = tg.pic_len;
        d->nskip = tg.nskip;
        for (unsigned i = 0; i < tg.nskip; i++) d->skip[i] = tg.skip[i];
        player_st.tag_files++;
    }
    det_end();
    return d;
}
/* the paused track's: also its rate and length, from the file's header, while core B has not told them: the time shown
   before Play, and the length of a seek's step (M-060) */
static int rate_index(uint32_t fs);
static void paused_facts(int t)
{
    struct detail *d = dt(t);                    /* (its tags: what a UI shows while paused) */
    if (d->rate || d->asked) return;
    struct tags_format f = { .rate = 0 };
    if (tag_file(t)) (void)tags_format(tag_read, 0, tk[t].size, &f);
    if (rate_index(f.rate) < 0) f = (struct tags_format){ .rate = 0 };   /* not one the output can run at */
    det_begin();
    d->asked = 1;
    d->rate = f.rate;
    d->frames = f.frames;
    d->ch = f.ch;
    d->bits = f.bits;
    det_end();
}
static uint32_t rate_of(int t) { struct detail *d = det_find(t); return d ? d->rate : 0u; }
static uint32_t frames_of(int t) { struct detail *d = det_find(t); return d ? d->frames : 0u; }

/* the tracks of one folder (dir: its entry, cluster 0 = the root), sorted by name; label = its name for the log */
static int fmt_index(const char *name)
{
    uint32_t f = format_of(name);
    if (!f) return 0;
    int fi = 1;
    while (fmts[fi] != f) fi++;
    return fi;
}
/* the pager's filter: playable files (their format index), not folders, not hidden names */
static int keep_track(const struct fs_entry *e)
{
    if (e->name[0] == '.' || (e->attr & FS_ATTR_DIR) || !e->size || e->size > 0xFFFFFFF0u) return 0;
    return fmt_index(e->name);
}

/* the track numbers change (odd) from a chunk taken into tk[] until everything that names a track by its number names it
   by the new one: at once for a chunk loaded early, at the end of the jump (or of the main loop's round) for the others
   (player_now) */
volatile uint32_t player_tracks_seq;
static void numbers_change(void) { player_tracks_seq |= 1u; __asm volatile("" ::: "memory"); player_st.next_t1 = 0; }
static void numbers_settled(void) { __asm volatile("" ::: "memory"); if (player_tracks_seq & 1u) player_tracks_seq++; }

/* c slots, the chunk from position first on, loaded for position pos, into tk[] and the pool; a slot's pad: the flags and
   the reason (tk.flags, tk.fw >> 3) its track starts with */
static int take_chunk(const struct pg_slot *sl, int c, uint32_t first, uint32_t pos)
{
    numbers_change();
    pool_n = 0;
    chunkwalk_load(&cw, first, (uint32_t)c, pos);
    int n = 0;
    for (int i = 0; i < c && n < (int)tk_max; i++) {
        unsigned j = 0;
        while (sl[i].name[j] && j < PLAYER_NAMEC - 1) j++;
        if (pool_n + j + 1u > pool_max) { player_st.left_out++; continue; }
        tk[n] = (struct tk){ sl[i].cluster, sl[i].size, sl[i].key.hash, (uint16_t)pool_n,
                             (uint8_t)(sl[i].kind | sl[i].pad[1] << 3),
                             (uint8_t)((sl[i].contiguous ? TK_CONTIG : 0) | (sl[i].kind ? 0 : TK_BAD) | sl[i].pad[0]) };
        for (unsigned k = 0; k < j; k++) pool[pool_n++] = sl[i].name[k];
        pool[pool_n++] = 0;
        n++;
        chunkwalk_keep(&cw, (uint32_t)i);
    }
    ntrk = n;
    wbase = first;
    player_st.wbase = wbase;
    early_ok = (uint32_t)c > EARLY_BACK && first + (uint32_t)c < total();
    if (early_ok) {
        if (!listing) early_key = sl[(uint32_t)c - EARLY_BACK - 1u].key;
        early_pos = first + (uint32_t)c - EARLY_BACK - 1u;
    }
    return n;
}

/* the chunk holding position pos (or, with a hash, the one holding the track named by it: pos is ignored) into tk[] and
   the pool (the details, the tag cache and the stage buffer start over): its tracks, its first position in wbase; with
   a hash, 0 and nothing changed when no track has it */
static int read_chunk(uint32_t pos, uint32_t hash)
{
    struct pg_slot *sl = (struct pg_slot *)(void *)cfg->stage;
    unsigned room = cfg->stage_sect * 512u / (unsigned)sizeof(struct pg_slot);
    if (room < pl_page) return -1;               /* (the stage buffer holds a chunk of slots) */
    uint32_t first = 0;
    int c;
    if (listing) {
        first = pos > LIST_BACK ? pos - LIST_BACK : 0u;
        c = cfg->list_rows(first, LIST_CHUNK, sl);
    } else c = hash ? pg_chunk_of(&ppg, hash, sl, &first, &dir, &ent) : pg_chunk(&ppg, pos, sl, &first, &dir, &ent);
    tcache_grp = 0xFFFFFFFFu;                    /* the stage buffer held slots */
    if (c < 0 || (hash && !c)) return c;
    if (hash) pos = first;
    det_begin();
    for (int i = 0; i < NDETAIL; i++) det[i] = (struct detail){ .t1 = 0 };
    det_end();
    for (int i = 0; i < c; i++) sl[i].pad[0] = sl[i].pad[1] = 0;
    return take_chunk(sl, c, first, pos);
}
static int load_chunk(uint32_t pos) { return read_chunk(pos, 0); }

/* the track named by hash h in tk[]: its index, -1 if none */
static int find_hash(uint32_t h)
{
    for (int i = 0; h && i < ntrk; i++)
        if (tk[i].hash == h) return i;
    return -1;
}

/* the folder's list, with the chunk holding the track named by hash h in tk[] (find_hash gives its index), or the first
   chunk when h is 0 or no track has it. The chunk is found by one directory pass, not by loading every chunk before
   it (M-026: 4.5 s for the last of 2,100 tracks, their titles on the screen one after the other) */
static void scan_dir(const struct fs_entry *d, const char *label, uint32_t h)
{
    int i = 0;
    player_st.folder[i++] = '/';
    for (int k = 0; label && label[k] && i < 15; k++) player_st.folder[i++] = (char)up(label[k]);
    player_st.folder[i] = 0;
    ntrk = 0;
    unsigned nl = d->cluster && label ? fs_utf8_fit(label, sizeof player_st.folder_name - 1u) : 0u;
    for (unsigned k = 0; k < nl; k++) player_st.folder_name[k] = label[k];
    player_st.folder_name[nl] = 0;
    player_st.folder_id = pg_folder_id(cur_vol, d->cluster);
    listing = 0;
    page_cnt = 0;
    page_move = 0;
    read_fail_t = -1;
    player_st.left_out = player_st.bad_tracks = 0;
    player_st.wtotal = 0;
    player_st.open_fail = PLAYER_OPEN_OK;
    int own = cfg->page_keys && cfg->page_counts;
    struct pg_key *sm = own ? cfg->page_keys : psamp_def;
    uint16_t *cn = own ? cfg->page_counts : pcount_def;
    unsigned ns = own ? cfg->npage_keys : 2u;
    ppg.turn = vol_turn;
    if (pg_open(&ppg, vol, d, keep_track, pl_page, PLAYER_MAX_TRACKS, sm, cn, ns, pheap, &dir, &ent))
        goto unread;
    page_cnt = ppg.total > pl_page ? 2u : ppg.total ? 1u : 0u;
    player_st.left_out = ppg.left_out;
    player_st.wtotal = ppg.total;
    if (!page_cnt || (page_cnt > 1 && h && read_chunk(0, h) > 0 && find_hash(h) >= 0) || load_chunk(0) >= 0)
        return;                                  /* (a folder without tracks is no failure) */
unread:
    player_st.open_fail = PLAYER_OPEN_FOLDER;
}

/* the list src from row (PLAYER_SRC_FIND: the song it names): that row's index in tk[], -1 = nothing to play */
static int scan_list(uint32_t row)
{
    static const char label[] = "/LIBRARY";
    for (unsigned i = 0; i < sizeof label; i++) player_st.folder[i] = label[i];
    player_st.folder_name[0] = 0;
    player_st.folder_id = 0;
    ntrk = 0;
    listing = 1;
    list_total = 0;
    page_cnt = 0;
    page_move = 0;
    read_fail_t = -1;
    player_st.left_out = player_st.bad_tracks = 0;
    player_st.wtotal = 0;
    player_st.open_fail = PLAYER_OPEN_OK;
    if (cfg->list_open(&src, &row, &list_total)) { list_total = 0; player_st.open_fail = PLAYER_OPEN_FOLDER; return -1; }
    player_st.wtotal = list_total;
    page_cnt = list_total > LIST_CHUNK ? 2u : list_total ? 1u : 0u;
    if (!page_cnt) return -1;
    if (load_chunk(page_cnt > 1 ? row : 0u) <= 0 || row < wbase || row - wbase >= (uint32_t)ntrk) {
        ntrk = 0;
        player_st.open_fail = PLAYER_OPEN_FOLDER;
        return -1;
    }
    return (int)(row - wbase);
}

static void scan(uint32_t h)                    /* (h: as scan_dir) */
{
    if (cfg->folder_dir && cfg->folder_dir->cluster) {
        scan_dir(cfg->folder_dir, cfg->folder ? cfg->folder : "", h);
        return;
    }
    struct fs_entry root = { .cluster = 0 }, sub;
    int have_sub = 0;
    const char *want = cfg->folder ? cfg->folder : "";
    if (want[0] && fs_opendir(vol, &dir, &root) == 0)
        while (fs_readdir(&dir, &ent) > 0)
            if ((ent.attr & FS_ATTR_DIR) && name_cmp(ent.name, want) == 0) { sub = ent; have_sub = 1; break; }
    scan_dir(have_sub ? &sub : &root, have_sub ? want : " (ROOT)", h);
}

/* the facts of the track the card went out on: its time can be shown when the card is back, before the file has opened
   again and told its rate (a second with a large cover or a slow card) */
static struct { uint32_t hash, rate, frames; uint8_t ch, bits; } held;

uint32_t player_name_hash(const char *name)
{
    uint32_t h = 2166136261u;
    for (; *name; name++)
        h = (h ^ (uint32_t)up((unsigned char)*name)) * 16777619u;
    return h ? h : 1u;                          /* 0 means "no resume point" */
}

int player_count(void) { return page_cnt > 1 ? (int)total() : ntrk; }
int player_base(void) { return page_cnt > 1 ? (int)wbase : 0; }

int player_track(int i, struct player_track *o)
{
    if (i < 0 || i >= ntrk) return -1;
    const char *nm = tk_name(i);
    int k = 0;
    for (; nm[k] && k < PLAYER_NAMEC - 1; k++) o->name[k] = nm[k];
    o->name[k] = 0;
    o->cluster = tk[i].cluster;
    o->size = tk[i].size;
    o->hash = tk[i].hash;
    o->fmt = fmts[tk[i].fw & 7u];
    o->contiguous = tk[i].flags & TK_CONTIG;
    o->bad = tk_bad(i);
    o->why = whys[tk[i].fw >> 3];
    for (int tries = 0; tries < 4; tries++) {   /* the slot as one piece: retried if the player task rewrote it */
        uint32_t s0 = det_seq;
        __asm volatile("" ::: "memory");
        if (s0 & 1u) continue;
        struct detail d = { .t1 = 0 };
        for (int j = 0; j < NDETAIL; j++)
            if (det[j].t1 == i + 1) d = det[j];
        __asm volatile("" ::: "memory");
        if (det_seq != s0) continue;
        o->tags = d.tags;
        o->rate = d.rate; o->frames = d.frames; o->ch = d.ch; o->bits = d.bits;
        if (!d.rate && held.hash && held.hash == o->hash) {
            o->rate = held.rate; o->frames = held.frames; o->ch = held.ch; o->bits = held.bits;
        }
        o->track_no = d.track_no; o->year = d.year;
        o->pic_kind = d.pic_kind; o->pic_off = d.pic_off; o->pic_len = d.pic_len;
        for (int j = 0; j < 32; j++) { o->title[j] = d.title[j]; o->artist[j] = d.artist[j]; o->album[j] = d.album[j]; }
        return 0;
    }
    o->tags = 0;                                /* not known now: no details */
    o->rate = o->frames = 0; o->ch = o->bits = 0;
    o->track_no = o->year = 0;
    o->pic_kind = 0; o->pic_off = o->pic_len = 0;
    o->title[0] = o->artist[0] = o->album[0] = 0;
    return 0;
}

/* ---- the stream feed (core A side of the input ring) -------------------------------------------------- */
#define MAXRUNS 256                              /* the own runs (player.own_tables) */
#if CFG_PLAYER_OWN_TABLES
static struct fs_extent runs_own[MAXRUNS];
#endif
static struct fs_extent *runs;                  /* player_cfg's, else the own */
static uint32_t runs_max;
static uint32_t nruns;
struct feed { int active, t; uint32_t id, fpos, fend;
    unsigned nskip;                             /* large parts the decoder only skips, such as covers (open_feed) */
    uint32_t from;                              /* its first byte's place in the input ring */
    uint8_t follows;                            /* opened behind a track that still plays, by itself */
    unsigned nhole;                             /* the same with those of the other formats, which are read */
    struct tags_skip skip[TAGS_SKIPS];
};
static struct feed fd;
static volatile uint32_t hand_bps, hand_from;    /* player_hand: bytes a second that core B takes at most, 0 = not known;
                                                    up to here the input ring holds parts that are only skipped */
static uint32_t next_id;
static int id_track[16];                         /* stream id % 16 -> track */
static uint32_t opens_ahead;                     /* streams opened that core B has not started or ended yet */
static uint32_t started_id;                      /* newest stream id core B has started or ended */
static uint32_t in_wr;                           /* our copy of CB->in_wr */

/* A failed stream read is tried READ_TRIES times in all: one bad block (a dirty card contact, a CRC error) costs
   nothing. A place without data (BLK_ENODATA) is not tried again: each try takes 0.2 s, and at 192 kHz the output has
   0.1 s in hand. If it still fails, that piece of the stream is fed as zeros, so core B is never left waiting for bytes
   that will not come (it would stall and the output ring would repeat its last audio): WAV plays it as silence with
   its frame alignment kept, FLAC drops the frame on its CRC, MP3 finds the next frame. A second lost piece in a row
   ends the track: the main loop moves to the next one, as a skip does. */
#define READ_TRIES 3u
static uint32_t lost_run;                        /* pieces in a row fed as zeros */

static int file_lba(uint32_t off, uint32_t *lba, uint32_t *left)
{
    uint32_t s = off / 512u;
    for (uint32_t i = 0; i < nruns; i++) {
        if (s < runs[i].sectors) { *lba = runs[i].lba + s; *left = runs[i].sectors - s; return 1; }
        s -= runs[i].sectors;
    }
    return 0;
}

static int card_lost;                           /* a read failed with the card gone: the main loop handles it */
static void mark_bad(int t, const char *why)
{
    if (!cur_vol && cfg->card_present && !cfg->card_present()) {
        card_lost = 1;                          /* not the file's fault: the card was pulled */
        fd.active = 0;
        return;
    }
    unsigned w = 1;
    while (w < nwhy && whys[w] != why) w++;
    if (w == nwhy && nwhy < 32u) whys[nwhy++] = why;
    if (w == 32u) w = 0;
    if (!tk_bad(t)) player_st.bad_tracks++;
    tk[t].flags |= TK_BAD;
    tk[t].fw = (uint8_t)((tk[t].fw & 7u) | w << 3);
    struct line l; l_init(&l); l_str(&l, "SKIP "); l_up(&l, tk_name(t), 24); l_str(&l, ": "); l_str(&l, why); log_line(&l);
    fail(why, wbase + (uint32_t)t + 1u);         /* (the song's place in the list; no names) */
}

static int next_from(int t, int dir_)
{
    if (page_cnt > 1) {                          /* a folder of pages: the page's edge leads to the next page */
        for (int j = t + dir_; j >= 0 && j < ntrk; j += dir_)
            if (!tk_bad(j)) return j;
        return dir_ > 0 ? NEXT_PAGE : PREV_PAGE;
    }
    for (int k = 1; k <= ntrk; k++) {
        int j = ((t + dir_ * k) % ntrk + ntrk) % ntrk;
        if (!tk_bad(j)) return j;
    }
    return -1;
}

/* What comes after track t by itself: next_from, but the song again (repeat), and AT_END behind the last one when the list
   isn't to start over; songs behind it that can't be played don't count */
#define AT_END (-4)
static int after(int t)
{
    if (player_st.repeat == PLAYER_REPEAT_SONG && t >= 0 && !tk_bad(t)) return t;
    int n = next_from(t, 1);
    if (player_st.repeat == PLAYER_REPEAT_OFF && (n >= 0 ? n <= t : n == NEXT_PAGE && !chunkwalk_edge(&cw, 1, total()))) return AT_END;
    return n;
}

/* next_from with the page moved now (a skip): the track's index in the new page, -1 if none. The new chunk lies around
   the position asked for and may overlap the old one, so the step goes on from that position (chunkwalk.h) */
static int step_track(int t, int dir_)
{
    int n = next_from(t, dir_);
    for (uint32_t seen = 0; (n == NEXT_PAGE || n == PREV_PAGE) && seen <= total();) {    /* all of it once, no more */
        uint32_t p = chunkwalk_edge(&cw, dir_, total());
        if (load_chunk(p) <= 0) return -1;
        seen += dir_ > 0 ? cw.first + cw.n - p : p + 1u - cw.first;
        n = next_from(chunkwalk_from(&cw, dir_), dir_);
    }
    return n < 0 ? -1 : n;
}

/* the bytes a second of track t at most: its sound without compression (a FLAC file's rare blocks that grow are one part in
   a thousand), or what the file's length without its covers says where that is more (32-bit containers). 0: not known yet */
static uint32_t bps_of(int t)
{
    const struct detail *d = t >= 0 && t < ntrk ? det_find(t) : 0;
    if (!d || !d->rate) return 0;
    uint32_t b = d->rate * (d->ch ? d->ch : 2u) * ((d->bits > 16u ? d->bits + 7u : 16u) / 8u);
    uint32_t s = d->frames / d->rate, z = tk[t].size;
    for (unsigned i = 0; i < d->nskip; i++) z -= d->skip[i].len < z ? d->skip[i].len : 0u;
    uint32_t f = s ? z / s : 0u;
    return f > b && f < 4u * b ? f : b;
}
static uint32_t last_seg_id, last_end_id, last_end_pcm;   /* (described below) */
static int jumping;
static void hand_note(void)                      /* a stream was opened, or more is known about one */
{
    int t = id_track[last_seg_id % 16u];
    uint32_t a = bps_of(fd.t), b = last_seg_id ? bps_of(t) : a;
    hand_bps = a && b ? (a > b ? a : b) : 0u;
}
void player_hand(unsigned vol, struct pace_hand *h)
{
    const struct player_stats *s = &player_st;
    *h = (struct pace_hand){ PACE_FREE, PACE_FREE };
    uint32_t c = port_crit_enter();              /* (core B is not switched off while its block is read) */
    uint32_t bps = hand_bps, fs = s->out_fs, in = 0, pcm = 0;
    int on = !s->paused && !s->card_out && cur_vol == vol, run = on && s->coreb_ok && s->out_on && !jumping;
    if (run) {                                   /* all decoded: the ring still plays, and then another track may be opened */
        if (!fd.active && !opens_ahead && last_seg_id == last_end_id && last_end_pcm - s->played - 1u >= COREB_PCM_FRAMES) on = 0;
    } else if (!jumping && !(s->coreb_ok && (fd.active || opens_ahead))) {
        on = 0;                                  /* (else on its way to the first sound: it reads, and has none in hand) */
    }
    if (on && run) {
        uint32_t rd = CB->in_rd;
        if (hand_from - rd <= COREB_IN_SIZE) rd = hand_from;     /* (ahead of rd; an old one is any distance behind) */
        in = s->in_wr - rd;
        pcm = CB->pcm_wr - s->played;
    }
    port_crit_exit(c);
    if (!on) return;
    *h = (struct pace_hand){ 0, 0 };
    if (!run || !bps || !fs) { h->full_us = PACE_FREE; return; }      /* soon known: wait */
    if (in > COREB_IN_SIZE) in = 0;
    if (pcm > COREB_PCM_FRAMES) pcm = 0;
    /* less what passes before this task and core B have made sound of the next read */
    const uint32_t less = ((CFG_PLAYER_WAIT_MS > 10 ? CFG_PLAYER_WAIT_MS : 10u) + 10u) * 1000u;
    uint32_t us = in * 1000u / (bps / 1000u + 1u) + pcm * 1000u / (fs / 1000u + 1u);
    uint32_t full = COREB_IN_SIZE * 1000u / (bps / 1000u + 1u) + COREB_PCM_FRAMES * 1000u / (fs / 1000u + 1u);
    h->us = us > less ? us - less : 0u;
    h->full_us = full > less ? full - less : 0u;
}

/* open track t as a new stream: its bytes follow in the input ring */
static int open_feed(int t)
{
    if (ensure_module(tk_fmt(t))) { mark_bad(t, "NO DECODER"); return -1; }
    struct fs_entry e = { .cluster = tk[t].cluster, .size = tk[t].size, .contiguous = tk[t].flags & TK_CONTIG };
    uint32_t total = 0;
    int r = vol_extents(&e, runs, runs_max, &nruns, &total);
    if (r) {                                    /* (runs[] no longer fits fd's stream: read_at must not use them) */
        nruns = 0;
        mark_bad(t, r == FS_ENOSPC ? "TOO FRAGMENTED" : "CLUSTER CHAIN");
        return -1;
    }
    uint32_t id = ++next_id;
    id_track[id % 16u] = t;
    uint32_t w[6] = { id, tk_fmt(t), in_wr, tk[t].size, 0, 0 };
    if (send(COREB_R_OPEN, w)) { nruns = 0; return -1; }   /* (runs[] holds t's runs, fd still the old stream) */
    fd = (struct feed){ .active = 1, .t = t, .id = id, .fend = tk[t].size, .from = w[2] };
    lost_run = 0;
    opens_ahead++;
    struct line l; l_init(&l); l_str(&l, "OPEN "); l_dec(&l, id); l_str(&l, " "); l_up(&l, tk_name(t), 30); log_line(&l);
    const struct detail *d = dt(t);             /* its tags, after the open: core B starts on the stream meanwhile */
    /* the FLAC and MP3 modules skip a cover without a look at it, so for them it is not read from the card, only counted
       as fed (feed_step): 1.8 MB took longer to pass than the PCM ring lasts, a gap between two tracks (M-052) */
    for (unsigned i = 0; i < d->nskip; i++) fd.skip[i] = d->skip[i];
    fd.nhole = d->nskip;
    if (tk_fmt(t) == FMT_FLAC || tk_fmt(t) == FMT_MP3) fd.nskip = d->nskip;
    hand_note();
    return 0;
}

/* open track nt, or the first after it that opens: one that cannot is marked bad on the way (M-017: its format left
   out; a file too fragmented or with a broken chain), so playback goes on past it instead of stopping there. A
   refusal by core B is not the track's fault: that ends the search. now: a skip, whose page moves happen at once
   (step_track), OPEN_ON: playback goes on by itself, so the end of the list counts; 0: the end of a track, whose move to
   the next page waits until it has played out (page_move), and so does the end of the list.
   At most every track of the folder once (a track marked bad is not offered again): the folder's count, not the
   chunk's, so a run of bad tracks longer than a chunk is passed too. */
#define OPEN_ON 2
#define MOVE_END 2                               /* page_move: nothing comes, the list is over */
static int open_from(int nt, int now)
{
    int limit = page_cnt > 1 ? (int)total() : ntrk;
    for (int k = 0; nt >= 0 && k <= limit; k++) {
        if (!open_feed(nt)) return 0;
        if (!tk_bad(nt)) return -1;
        if (now != 1 && after(nt) == AT_END) { page_move = MOVE_END; return -1; }
        if (now) {
            nt = step_track(nt, 1);
        } else {
            nt = after(nt);
            if (nt == NEXT_PAGE) { page_move = 1; return -1; }
        }
    }
    return -1;
}

static void ring_data(void) { rk_mbox_ring(COREB_DB_DATA, COREB_DB_DATA, in_wr); }

/* ---- read_at (module ABI 1.5, protocol 3.1) ------------------------------------------------------------------------
 * During a module's open() or seek(), core B may ask for bytes of a stream at a file offset (a header at the end of
 * the file, a seek table, the pages around a seek target). Core A reads them through the tag reader's runs and its
 * group cache in the staging buffer (free between feed steps), straight into the core-B data slot named. Core A
 * always answers; 0 bytes for a refusal (a flush or an unload under way), a stream no longer known, a bad address,
 * an offset past the end, the card out or a read error. 1 = a request was answered. */
static int read_at_answer(int refuse)
{
    if (!player_st.coreb_ok) return 0;
    struct coreb_ctrl *cc = CB;
    uint32_t req = cc->rd_req;
    if (req == cc->rd_done)
        return 0;
    cpu_dmb();                                  /* the request's fields after its number */
    uint32_t id = cc->rd_id, off = cc->rd_off, dst = cc->rd_dst, n = cc->rd_n, got = 0;
    int t = id && (int32_t)(next_id - id) >= 0 && next_id - id < 16u ? id_track[id % 16u] : -1;
    int dst_ok = n && n <= COREB_DATA_SIZE &&
                 ((dst >= COREB_DATA_SLOT(0) && dst - COREB_DATA_SLOT(0) <= COREB_DATA_SIZE - n) ||
                  (dst >= COREB_DATA_SLOT(1) && dst - COREB_DATA_SLOT(1) <= COREB_DATA_SIZE - n));
    if (!refuse && dst_ok && t >= 0 && t < ntrk && !player_st.card_out && off < tk[t].size) {
        tcache = io;
        tgroup = io_sect < TAG_GROUP ? (io_sect ? io_sect : 1u) : TAG_GROUP;
        tcache_grp = 0xFFFFFFFFu;
        if (n > tk[t].size - off) n = tk[t].size - off;
        int have = 0;
        if (id == fd.id && nruns) {             /* the stream being fed: its runs are at hand, all of them */
            tx = runs;
            ntx = nruns;
            have = 1;
        } else {                                /* another one (core B is behind the feed): up to 64 runs */
            struct fs_entry e = { .cluster = tk[t].cluster, .size = tk[t].size,
                                  .contiguous = tk[t].flags & TK_CONTIG };
            uint32_t total = 0;
            tx = truns;
            have = !(vol_extents(&e, truns, 64, &ntruns, &total) && !ntruns);
            ntx = ntruns;
        }
        if (have) {
            int r = tag_read(0, off, (void *)(uintptr_t)dst, n);
            got = r > 0 ? (uint32_t)r : 0u;
        }
        tx = truns;
        ntx = 0;
        tcache_grp = 0xFFFFFFFFu;               /* the staging buffer is the feed's again */
    }
    cc->rd_got = got;
    cpu_dmb();                                  /* the bytes and rd_got before rd_done */
    cc->rd_done = req;
    ring_data();
    return 1;
}

/* the skipped part the feed is in or comes to next, 0 = none */
static const struct tags_skip *feed_skip(void)
{
    for (unsigned i = 0; i < fd.nskip; i++)
        if (fd.fpos < fd.skip[i].off + fd.skip[i].len) return &fd.skip[i];
    return 0;
}

static void early_chunk(void);
/* one read of the file being fed into the input ring; 1 = did something */
static void underrun_look(void);
static int feed_step(void)
{
    if (!fd.active)
        return 0;
    if (fd.fpos >= fd.fend) {
        /* all of it is queued: the next file follows right behind it (gapless) once core B has started this one,
           so at most one stream waits ahead of the one playing */
        if (opens_ahead)
            return 0;
        early_chunk();                           /* (a track fed whole before the main loop came to it) */
        fd.active = 0;
        int nt = after(fd.t);
        if (nt == NEXT_PAGE) page_move = 1;      /* once this track has played out (the main loop) */
        else if (nt == AT_END) page_move = MOVE_END;
        else if (nt >= 0 && !open_from(nt, 0)) fd.follows = 1;
        return 1;
    }
    uint32_t rd = CB->in_rd;
    uint32_t used = in_wr - rd;
    if (used > COREB_IN_SIZE) used = COREB_IN_SIZE;                 /* core B's index is never trusted */
    uint32_t space = COREB_IN_SIZE - used;
#if CFG_PLAYER_FEED_LOW
    static int filling;                          /* down to the mark, then to the top: the card rests in between */
    if (space < 4096u) filling = 0;
    else if (used <= CFG_PLAYER_FEED_LOW * 1024u) filling = 1;
    if (!filling) return 0;
#endif
    if (space < 4096u)
        return 0;
    const struct tags_skip *sk = feed_skip();
    if (sk && fd.fpos >= sk->off) {
        uint32_t k = sk->off + sk->len - fd.fpos;
        if (k > space) k = space;
        /* zeros, not what the ring held: the MP3 module looks for iTunes' gapless values while it skips a tag, and those
           of the track before could still lie there. One ring's length of them serves the whole cover */
        if (fd.fpos - sk->off < COREB_IN_SIZE)
            ringcopy_zero((uint8_t *)COREB_IN_RING, COREB_IN_SIZE, in_wr, k);
        cpu_dsb();
        in_wr += k;
        hand_from = in_wr;                       /* (first: player_hand may come in between) */
        CB->in_wr = in_wr;
        player_st.in_wr = in_wr;
        fd.fpos += k;
        ring_data();
        return 1;
    }
    uint32_t lba = 0, left = 0;
    if (!file_lba(fd.fpos, &lba, &left)) { mark_bad(fd.t, "SHORT FILE"); fd.active = 0; return 1; }
    uint32_t o = fd.fpos % 512u;
    uint32_t want = fd.fend - fd.fpos;
    if (sk && want > sk->off - fd.fpos) want = sk->off - fd.fpos;    /* up to the skipped part, no byte of it */
    if (want > space) want = space;
    if (want > 16384u) want = 16384u;                                /* keep the loop short at 192 kHz */
    uint32_t ns = (o + want + 511u) / 512u;
    if (ns > io_sect) ns = io_sect;
    if (ns > left) ns = left;
    uint32_t place = 0;                          /* in a place not read again: the pieces end where it begins and ends */
    if (!cur_vol && cfg->dead) ns = dead_piece(cfg->dead, lba, ns, &place);
    k_time_t t0 = port_now();
    int e = vol_rd(lba, ns, io);
    for (unsigned k = 1; e && e != BLK_ENODATA && k < READ_TRIES; k++) {
        player_st.read_errs++;                   /* every failed attempt counts */
        if (!cur_vol && cfg->card_present && !cfg->card_present()) break;   /* gone: no use trying again */
        e = vol_rd(lba, ns, io);
    }
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    if (us > 20000u) underrun_look();            /* (core B may have caught up by the main loop's next look) */
    player_st.reads++;
    player_st.read_us_sum += us;
    player_st.read_bytes += ns * 512u;
    if (us > player_st.read_us_max) player_st.read_us_max = us;
    uint32_t n = ns * 512u - o;
    if (n > want) n = want;
    if (e) {
        player_st.read_errs++;
        if (!cur_vol && cfg->card_present && !cfg->card_present()) {
            mark_bad(fd.t, "READ ERROR");        /* the card was pulled: card_lost, handled by the main loop */
            return 1;
        }
        /* (a known place no longer than one read counts once, however many pieces it takes) */
        if (!place || !lost_run || place > 40u) lost_run++;
        if (lost_run >= 2u) {
            mark_bad(fd.t, "READ ERROR");
            fd.active = 0;
            read_fail_t = fd.t;
            read_fail_ms = now_ms();
            read_fail_in = CB->in_rd;
            read_fail_pcm = CB->pcm_wr;
            return 1;
        }
        uint8_t *z = io + o;
        for (uint32_t i = 0; i < n; i++) z[i] = 0;
        struct line l; l_init(&l); l_str(&l, "READ LOST AT "); l_dec(&l, fd.fpos); l_str(&l, " BYTES "); l_dec(&l, n);
        log_line(&l);
        fail("READ LOST", wbase + (uint32_t)fd.t + 1u);
    } else {
        lost_run = 0;
    }
    ringcopy_in((uint8_t *)COREB_IN_RING, COREB_IN_SIZE, in_wr, io + o, n);   /* words (ringcopy.h) */
    cpu_dsb();
    in_wr += n;
    for (unsigned i = 0; i < fd.nhole; i++)      /* (a cover that is read: core B passes it in no time) */
        if (fd.fpos < fd.skip[i].off + fd.skip[i].len && fd.fpos + n > fd.skip[i].off) hand_from = in_wr;
    CB->in_wr = in_wr;
    player_st.in_wr = in_wr;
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
int player_cant(unsigned kind, uint32_t rate, unsigned ch)
{
    uint32_t f = kind < sizeof fmts / sizeof *fmts ? fmts[kind] : 0u;
    int have = !cat_known;
    for (int i = 0; i < ncat; i++) have |= cat[i].fmt[0] == f || cat[i].fmt[1] == f;
    if (!f || !have) return PLAYER_CANT_FORMAT;
    return (rate && rate_index(rate) < 0) || ch > 2u ? PLAYER_CANT_SOUND : 0;
}

#define RING_BLOCKS 16u
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));
static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static int dac_up;
static unsigned cur = 0;

static uint32_t pos_last;                        /* DMA ring position at the last poll */
static k_time_t meas_t0, meas_last;
static uint32_t meas_f0;
static int meas_windows;

static void meas_restart(void)
{
    meas_windows = 0;
    meas_t0 = meas_last = port_now();
    meas_f0 = player_st.played;
    player_st.meas_fs_x100 = player_st.meas_min_x100 = player_st.meas_max_x100 = 0;
}

/* The play position: frames played so far (player_st.played), from the output DMA's source address, and core B's
 * view of it (CB->pcm_rd: the slots behind it are played and may be written again). Called from the DMA's block
 * interrupt once per ring block (RING_BLOCKS a lap: every 11.6 ms at 44.1 kHz, 2.7 ms at 192 kHz), so core B's view
 * is fresh whatever the player task does, and from the task with interrupts off (play_poll), so the two never
 * interleave on pos_last. The address is read once and used for both; it is the next fetch address, so every frame
 * below it has been read into the DMA's FIFO: publishing it exactly is safe for core B. The ring's end reads as its
 * start; a late or merged interrupt only makes one larger step (a hold-off of a whole ring would alias, as before). */
static void pos_update(void)
{
    uint32_t a = rk_dma_src_now(DMA_CH) - COREB_PCM_RING;
    if (a > COREB_PCM_FRAMES * 8u)
        return;
    uint32_t pos = (a / 8u) % COREB_PCM_FRAMES;
    uint32_t played = player_st.played + (pos + COREB_PCM_FRAMES - pos_last) % COREB_PCM_FRAMES;
    player_st.played = played;
    pos_last = pos;
    if (player_st.coreb_ok) CB->pcm_rd = played;
}

/* IRQ 6 (rk_dma_on_block): set only while the ring runs, from the end of stream_start() to the start of
   stream_stop(), so it never runs across a core-B restart (which stops the ring first) */
static void on_block(unsigned ch)
{
    (void)ch;
    pos_update();
}

static void play_poll(void)
{
    k_time_t now = port_now();
    if (now - meas_last > (20u + CFG_PLAYER_WAIT_MS) * MS && !player_st.paused) {
        player_st.gaps++;                        /* a pass of the loop this late (the position no longer depends on it) */
        uint32_t us = (uint32_t)((now - meas_last) / K_TICKS_PER_US);
        if (us > player_st.gap_us_max) player_st.gap_us_max = us;
    }
    meas_last = now;
    uint32_t k = port_crit_enter();
    pos_update();
    port_crit_exit(k);
    uint32_t played = player_st.played;
    if (now - meas_t0 >= 10000u * MS && !player_st.paused) {
        uint64_t fr = played - meas_f0;
        if (meas_windows++) {
            uint32_t x = (uint32_t)(fr * 100u * (1000u * MS) / (now - meas_t0));
            player_st.meas_fs_x100 = x;
            if (!player_st.meas_min_x100 || x < player_st.meas_min_x100) player_st.meas_min_x100 = x;
            if (x > player_st.meas_max_x100) player_st.meas_max_x100 = x;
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

static volatile int cmd_out;                     /* PLAYER_OUTPUT: 1 + its argument */
static uint8_t out_bt;                           /* the sound goes to Bluetooth: player_st.output, which tells it last. Its
                                                    module listens to the DAC's analog output, behind the amplifier's line and
                                                    before the one that mutes the headphones (docs/t36.md) */

static void unmute_lines(void)
{
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);
    k_sleep(10u * MS);
    if (!out_bt) gpio_write(BOARD_PIN_DAC_MUTE, 0);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 0);
}

static volatile uint8_t cmd_off;                 /* PLAYER_OFF: 1 + its order */

/* the DAC's volume register: half dB of attenuation, 0xFF at level 0 (silent, apart from the mute state) */
static uint8_t vol_code(void) { return (uint8_t)pl_vol_hdb(player_st.vol_level); }
static void vol_set(unsigned level)
{
    player_st.vol_level = (uint8_t)level;
    uint32_t h = pl_vol_hdb(level);
    player_st.vol_db = (int)((h + 1u) / 2u);
}

/* I2S + DMA at rates[cur] over a silent PCM ring; the DMA starts at ring index 0 */
static uint32_t fifo_wait_ms = 20u;             /* DMA on, FIFO filled, then the clocks: 20 ms at first start */

static int stream_start(void)
{
    uint32_t lu = 0;
    uint32_t mclk = rk_clk_audio_set(rates[cur].fs, &lu);
    player_st.mclk_hz = mclk;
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
    player_st.played = (player_st.played + COREB_PCM_FRAMES - 1u) & ~(COREB_PCM_FRAMES - 1u);
    pos_last = 0;
    if (player_st.coreb_ok) CB->pcm_rd = player_st.played;
    meas_restart();
    player_st.out_fs = rates[cur].fs;
    player_st.out_on = 1;
    rk_dma_on_block(DMA_CH, on_block);           /* from here the DMA publishes the position */
    return 0;
}

static void stream_stop(void)
{
    rk_dma_on_block(DMA_CH, 0);                  /* first: no position update while the ring stops */
    player_st.out_on = 0;
    rk_i2s1_stop();
    rk_i2s1_dma(0, 0);
    rk_dma_abort(DMA_CH);
}

/* muted for a flush: the DAC ramps down 1 dB a millisecond, and what is left when core B drops the stream is cut off
   there. So the wait takes it 90 dB down, less what the volume already does. Not again while it is still muted from the
   last one (a resume, a second skip before the first is heard) */
static uint8_t dac_quiet;
static void dac_fade(void)
{
    if (dac_quiet) return;
    (void)cs43198_mute(&dac, 1);
    if (!player_st.out_on) return;
    uint32_t db = vol_code() / 2u;
    k_sleep((db < 60u ? 90u - db : 30u) * MS);
    dac_quiet = 1;
}
static void dac_mute(int on)
{
    if (!on) dac_quiet = 0;
    (void)cs43198_mute(&dac, on);
}

/* The DAC's output stage ends its ramp on the serial clocks, and they may stop only once it says so (DS 4.1.7, 4.5.1).
   down: it did. Otherwise its supply goes first, and the next start sets it up anew */
static uint8_t dac_down;                         /* its output and serial port are off, dac_up still set */
static void dac_cut(int down)
{
    if (down) stream_stop();
    else {
        gpio_write(BOARD_PIN_AMP_ENABLE, 0);     /* (first: the line known to silence the output) */
        k_sleep(5u * MS);
        gpio_write(BOARD_PIN_DAC_MUTE, 1);
    }
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    gpio_write(BOARD_PIN_DAC_POWER, 0);
    if (!down) {
        stream_stop();
        log_msg("DAC NOT DOWN: SUPPLY OFF");
        k_sleep(20u * MS);                       /* (long enough for a reset: to be seen on the device) */
    }
    fifo_wait_ms = 20u;
    dac_up = dac_down = 0;
}

static int dac_start(void)
{
    audio_lines_stock_on();
    int id_rc = 99;
    for (int i = 0; i < 5 && id_rc != 1; i++) {
        id_rc = cs43198_identify(&dac, &id);
        if (id_rc != 1) k_sleep(20u * MS);
    }
    if (id_rc != 1) { fail_msg("NO CS43198"); return -1; }
    struct cs43198_play pc = { rates[cur].sprate, 0x02u, 1u, 0x02u, vol_code(), 0x20u };
    if (cs43198_play_setup(&dac, &pc, dac_sleep, &tr) < 0) { fail_msg("DAC SETUP FAILED"); return -2; }
    (void)cs43198_mute(&dac, 1);
    dac_up = 1;
    return 0;
}

static void dsp_send(uint32_t fs);

/* (re)start the output at rate index ri and tell core B where the DMA starts */
static int output_at(unsigned ri)
{
    struct line l;
    struct player_stats *s = &player_st;
    k_time_t t0 = port_now();
    if (dac_up && !dac_down) {
        /* re-clock (audio.md § Gapless 6; DAC sequence DS 5.5.1 / 5.6.1). The old rate's ring has played out, so
           the DAC gets silence: mute at once (no ramp to wait for), output off with PDN_DONE, ASP off, new rate,
           PLL, I2S, ASP and output on with the 12 ms pop-free wait, then soft ramping again. Phases timed. */
        (void)cs43198_ramp(&dac, 0);
        (void)cs43198_mute(&dac, 1);
        if (cs43198_output_off(&dac, dac_sleep, &tr)) {
            s->rc_pdn_us = 0xFFFFFFFFu;
            dac_cut(0);
        }
    }
    if (!dac_up) {
        cur = ri;
        if (dac_start()) return -1;
        if (stream_start()) { fail_msg("STREAM START FAILED"); return -2; }
        (void)cs43198_output_on(&dac, dac_sleep, &tr);
        for (int i = 0; i < 50 && !cmd_off; i++) k_sleep(10u * MS);
        if (cmd_off) return -4;                  /* still muted: off_now() next */
        unmute_lines();
    } else {
        stream_stop();
        k_time_t t1 = port_now();
        cur = ri;
        (void)cs43198_set_rate(&dac, rates[ri].sprate);
        fifo_wait_ms = 1u;
        int st = stream_start();
        k_time_t t2 = port_now();
        if (st) { fail_msg("STREAM START FAILED"); return -2; }
        (void)cs43198_output_on(&dac, dac_sleep, &tr);
        dac_down = 0;
        (void)cs43198_ramp(&dac, 1);
        k_time_t t3 = port_now();
        s->rc_off_us = (uint32_t)((t1 - t0) / K_TICKS_PER_US);
        s->rc_pdn_us = tr.pdn_done_us;
        s->rc_start_us = (uint32_t)((t2 - t1) / K_TICKS_PER_US);
        s->rc_on_us = (uint32_t)((t3 - t2) / K_TICKS_PER_US);
        s->rc_total_us = (uint32_t)((t3 - t0) / K_TICKS_PER_US);
        if (s->rc_total_us > s->rc_max_us) s->rc_max_us = s->rc_total_us;
        s->reclocks++;
        l_init(&l); l_str(&l, "RECLOCK "); l_dec(&l, s->rc_total_us / 1000u); l_str(&l, " MS: OFF ");
        l_dec(&l, s->rc_off_us / 1000u); l_str(&l, " (PDN ");
        l_dec(&l, tr.pdn_polls); l_str(&l, " POLLS");
        l_str(&l, ")"); l_str(&l, " START "); l_dec(&l, s->rc_start_us / 1000u); l_str(&l, " ON ");
        l_dec(&l, s->rc_on_us / 1000u); log_line(&l);
    }
    meas_last = port_now();                      /* the start-up waits are not a stall of the loop */
    dsp_send(rates[ri].fs);                      /* the DSP stages for this rate, before core B goes on */
    play_poll();
    uint32_t w[6] = { s->played, 0, 0, 0, 0, 0 };
    if (send(COREB_R_GO, w)) return -3;
    s->soak_t0_ms = now_ms();
    s->soak_under0 = s->underruns + s->i2s_underruns;
    s->soak_res0 = CB->pcm_resyncs;
    s->soak_int2 = 0;
    l_init(&l); l_str(&l, "OUTPUT "); l_dec(&l, rates[ri].fs); l_str(&l, " HZ MCLK "); l_dec(&l, s->mclk_hz / 1000u);
    l_str(&l, "K"); log_line(&l);
    return 0;
}

/* ---- playback state: segments (what plays where), pending rate change ---------------------------------------- */
#define NSEG 4
struct seg { uint32_t at, id, frame0; int t; };
static struct seg seg[NSEG];
static volatile int nseg;
static int unmute_at_seg;                        /* unmute when the next segment's first frame plays */
static int unmute_armed;
static uint32_t unmute_frame;
static uint32_t pending_seek_id, pending_seek_frame;

/* the output has just started, its ring silent up to the first sound: unmuted at once (M-109). With a seek to come, the
   segment after it does that: what core B writes before is not to be heard */
static void unmute_new(void)
{
    if (pending_seek_frame || player_st.paused) return;       /* (unmute_at_seg is set) */
    unmute_at_seg = 0;
    unmute_armed = 0;
    dac_mute(player_st.muted);
}
/* the amplifier's line was switched off by somebody else (player_cfg.hushed): on again behind the DAC's own mute, which goes
   only if the music was to be heard. The value is taken after the fade and before the line, so a warning in between counts
   as a new one */
static uint32_t hushed_seen;
static void amp_again(void)
{
    int heard = player_st.out_on && !player_st.paused && !dac_quiet && !unmute_at_seg && !unmute_armed;
    if (dac_up) dac_fade();
    hushed_seen = *cfg->hushed;
    if (!dac_up) return;                         /* (the next start switches the line on) */
    gpio_write(BOARD_PIN_AMP_ENABLE, 1);
    k_sleep(10u * MS);
    if (heard) dac_mute(player_st.muted);
}
static int fmt_wait;                             /* core B waits for GO at fmt_rate once the ring has played out */
static uint32_t fmt_rate;
static uint32_t last_seg_id, last_end_id;        /* an underrun counts only while a started stream has not ended */
static uint32_t last_seg_at;                     /* and has written audio since its segment began here (M-041) */
static uint32_t play_logged;                     /* the stream whose PLAY line was logged */
static int in_underrun;
static uint8_t fast_flac;                        /* the song needs HIFIACC for the EQ to have room */
/* has the output passed what core B wrote? Until its first audio is written, a stream that opens slowly has only silence
   to play: no underrun */
static void underrun_look(void)
{
    struct player_stats *s = &player_st;
    uint32_t wr = CB->pcm_wr;
    int under = s->coreb_ok && s->out_on && !s->paused && !fmt_wait && last_seg_id != last_end_id &&
                (int32_t)(wr - last_seg_at) > 0 && (int32_t)(s->played - wr) > 0;
    if (under && !in_underrun) {
        s->underruns++;
        struct line l; l_init(&l); l_str(&l, "UNDERRUN AT "); l_dec(&l, s->played); l_str(&l, " WR ");
        l_dec(&l, wr); l_str(&l, " ID "); l_dec(&l, last_seg_id); log_line(&l);
    }
    in_underrun = under;
}

static void push_seg(uint32_t at, uint32_t sid, uint32_t frame0)
{
    if (nseg == NSEG) { for (int i = 1; i < NSEG; i++) seg[i - 1] = seg[i]; nseg--; }
    seg[nseg] = (struct seg){ at, sid, frame0, id_track[sid % 16u] };
    nseg++;
}

static int pause_t;                              /* the paused position: resume starts here */
static uint32_t pause_f;

static int turn;                                 /* the stream heard ends with another song behind it than it should: how to */
static uint32_t turn_id, turn_at;                /* know its end: TURN_SOON the end of stream turn_id is still to come, */
#define TURN_SOON 1                              /* TURN_AT it is at output frame turn_at (repeat_set) */
#define TURN_AT 2
static int jump_t = -1;                          /* playback moves, or moved last, to track jump_t at jump_f (jump) */
static uint32_t jump_f;

int player_head(int *t, uint32_t *frame)
{
    if (jumping) {                               /* where it goes, from the first (not nothing, nor the old place) */
        *t = jump_t;
        *frame = jump_f;
        return 1;
    }
    if (player_st.paused && pause_t >= 0 && pause_t < ntrk) {   /* paused: where resume will start (the output
                                                                   keeps running, so played would drift) */
        *t = pause_t;
        *frame = pause_f;
        return 1;
    }
    uint32_t played = player_st.played;
    /* never past what core B has written: when it runs dry (a card read that waits for a card just pulled out) the
       output goes on over silence, and that is not part of the track: a resume from there would skip it */
    if (player_st.coreb_ok) {
        uint32_t wr = CB->pcm_wr;
        if ((int32_t)(played - wr) > 0) played = wr;
    }
    for (int i = nseg - 1; i >= 0; i--)
        if ((int32_t)(played - seg[i].at) >= 0) {
            *t = seg[i].t;
            *frame = seg[i].frame0 + (played - seg[i].at);
            uint32_t fr = frames_of(*t);
            if (fr && *frame > fr) *frame = fr;
            return 1;
        }
    /* nothing of it played yet (the first output-on waits 500 ms; a skip, seek or resume waits for its first
       segment): the track about to play, so a UI shows it at once, at the place it will start from: a pending seek's
       or resume's target, else the latest segment's first frame. A second skip, Previous or seek in that window then
       starts from there, not from 0. */
    if (nseg > 0) {
        const struct seg *g = &seg[nseg - 1];
        *t = g->t;
        *frame = pending_seek_frame && pending_seek_id == g->id ? pending_seek_frame : g->frame0;
        return 1;
    }
    if (fd.active && fd.t >= 0 && fd.t < ntrk) {
        *t = fd.t;
        *frame = pending_seek_frame && pending_seek_id == fd.id ? pending_seek_frame : 0u;
        return 1;
    }
    /* the card went while that track was being opened or its first bytes read: the place is still where playback was
       going (card_out keeps it for the card's return) */
    if (card_lost && jump_t >= 0 && jump_t < ntrk) {
        *t = jump_t;
        *frame = jump_f;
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
        struct detail *d = dt(t);
        det_begin();
        d->rate = r->w[1];
        d->ch = (uint8_t)r->w[2];
        d->bits = (uint8_t)r->w[3];
        det_end();
        hand_note();
        int ri = rate_index(r->w[1]);
        if (ri < 0) {
            /* not a rate the output can run at: core B ends just that stream; the queued audio plays on */
            mark_bad(t, "RATE");
            (void)send(COREB_R_SKIP, 0);
            if (fd.active && fd.id == r->w[0]) fd.fpos = fd.fend;
            return;
        }
        if (!player_st.out_on) { unmute_at_seg = 1; if (output_at((unsigned)ri) == 0) unmute_new(); return; }
        fmt_wait = 1;                            /* the old rate plays out first (main loop) */
        fmt_rate = (uint32_t)ri;
        return;
    }
    case COREB_E_SEGMENT:
        if ((int32_t)(r->w[0] - started_id) > 0) { started_id = r->w[0]; if (opens_ahead) opens_ahead--; }
        last_seg_id = r->w[0];
        last_seg_at = r->w[1];
        playing_fmt = tk_fmt(t);
        {   /* DSD128 in stereo takes most of core B (83 % at 100 MHz in ap30emu): the stages are told, the EQ stays off. It is
               known by its 16 file bytes per output frame; DSD64, or one channel, has 8, takes 58 % and leaves the EQ its
               usual share (two bands at 88.2 kHz). Too much as well:
               FLAC with 24 bits above 96 kHz on the CPU (65-84 % at 192 kHz). With HIFIACC it takes 37-46 % there, the EQ's
               one band 32-35 % (ap30emu), until the block fails (the main loop looks).
               Opus leaves less than the PCM formats (ap30emu at 100 MHz: 34 % at 88 kbit/s, 44 % at 257, 48 % at 513,
               62 % for the costliest file seen, a VBR of steady tones; M-019): the stages may take DSP_PERMILLE_OPUS,
               which keeps that file near 85 % with the EQ's four bands */
            fast_flac = playing_fmt == FMT_FLAC && COREB_SEG_RATE(r->w[5]) > 96000u && COREB_SEG_BITS(r->w[5]) > 16u &&
                        COREB_SEG_CH(r->w[5]) > 1u;
            int dsd = playing_fmt == FMT_DSF || playing_fmt == FMT_DFF;
            int heavy = (dsd && (!r->w[3] || tk[t].size / r->w[3] > 11u)) ||
                        (fast_flac && (cfg->accel_mode != COREB_ACC_HIFI || CB->hifi_fails));
            uint32_t pm = playing_fmt == FMT_OPUS ? DSP_PERMILLE_OPUS : 0u;
            if (heavy != dsp_heavy || pm != dsp_permille) { dsp_heavy = heavy; dsp_permille = pm; dsp_dirty = 1; }
        }
        {
            struct detail *d = dt(t);
            det_begin();
            d->frames = r->w[3];
            d->rate = COREB_SEG_RATE(r->w[5]);
            d->ch = (uint8_t)COREB_SEG_CH(r->w[5]);
            d->bits = (uint8_t)COREB_SEG_BITS(r->w[5]);
            det_end();
            hand_note();
        }
        int seeks = pending_seek_id == r->w[0] && pending_seek_frame && r->w[2] == 0;
        /* a stream to seek in: its segment starts at the target from the first, so player_head never says frame 0 while
           the seek is under way, nor until the segment after it plays. Nothing of this one is ever heard, so it lies
           out of the output's reach: counted from r->w[1], the time ran ahead by as long as the open took (M-047) */
        push_seg(seeks ? r->w[1] + 0x40000000u : r->w[1], r->w[0], seeks ? pending_seek_frame : r->w[2]);
        if (seeks) {
            uint32_t target = pending_seek_frame, w[6] = { target, 0, 0, 0, 0, 0 };
            struct coreb_rec x;
            pending_seek_frame = 0;
            if (player_st.out_on) play_poll();
            int ok = call(COREB_R_SEEK, w, &x) == 0 && !x.w[3];
            if (!ok && nseg > 0 && seg[nseg - 1].id == r->w[0]) {   /* it plays from its start */
                seg[nseg - 1].frame0 = 0;
                seg[nseg - 1].at = r->w[1];
            }
            if (ok) {
                /* a segment queued before the reply is from before the seek: core B posts the start again when the open
                   took longer than its lead (a slow card, a large cover). Taken after the seek's own segment it set
                   the position back to 0 for good (M-035) */
                for (uint32_t q = evq_t; q != evq_h; q++)
                    if (evq[q % EVQ].type == COREB_E_SEGMENT && evq[q % EVQ].w[0] == r->w[0]) evq[q % EVQ].type = 0;
                fd = (struct feed){ .active = 1, .t = t, .id = r->w[0], .fpos = x.w[0], .fend = tk[t].size };
                const struct detail *d = det_find(t);        /* (one at the file's end is still to come: DSF) */
                for (unsigned i = 0; d && i < d->nskip; i++) fd.skip[i] = d->skip[i];
                fd.nhole = d ? d->nskip : 0u;
                in_wr = x.w[2];                  /* = core B's input position after the flush */
                CB->in_wr = in_wr;
            }
            return;                              /* the SEGMENT after the seek unmutes */
        }
        /* in the silence core B lays ahead of the first sound (its pcm_lead(): a 32nd of a second, 1024 frames at least;
           only the first 64 after a flush can hold old sound), not at the sound itself: this task may be up to 10 ms late,
           or wait for a slow card read, and the song's first notes went missing (M-109) */
        if (unmute_at_seg) {
            uint32_t lead = player_st.out_fs / 32u;
            unmute_at_seg = 0;
            unmute_armed = 1;
            unmute_frame = r->w[1] - ((lead < COREB_PCM_LEAD ? COREB_PCM_LEAD : lead) - 256u);
        }
        if (r->w[0] != play_logged) {            /* once a stream: core B posts a segment again after a resync (M-018) */
            play_logged = r->w[0];
            struct line l; l_init(&l); l_str(&l, "PLAY "); l_up(&l, tk_name(t), 26); l_str(&l, " @"); l_dec(&l, r->w[2]);
            log_line(&l);
        }
        return;
    case COREB_E_END: {
        int st = (int)r->w[1];
        last_end_pcm = r->w[2];
        last_end_id = r->w[0];
        if ((int32_t)(r->w[0] - started_id) > 0) { started_id = r->w[0]; if (opens_ahead) opens_ahead--; }
        if (st < 0) {
            if (!tk_bad(t)) mark_bad(t, dec_err(st));
        }
        /* stop feeding it, feed_step opens the next: also at a natural end, whose file may go on for longer than the
           input ring holds (a cover behind the audio); core B takes none of that, so playback stood still (M-053) */
        if (fd.active && fd.id == r->w[0]) fd.fpos = fd.fend;
        return;
    }
    default:
        return;
    }
}

/* move playback to track t at frame `frame`: mute, drop everything queued, open it (and seek) */
#define BUSY_MS 600u                             /* a card's longest pause while it writes, and some more */
static void dsp_place(void);
static void list_over(void);
static int by_itself;                            /* the jump is no skip of the user's: the end of the list counts */
static void jump(int t, uint32_t frame)
{
    if (t < 0) return;
    jump_t = t;
    jump_f = frame;
    jumping = 1;
    if (!player_st.coreb_ok && coreb_dead && !coreb_retried) {   /* the user starts playback: one more try */
        coreb_retried = 1;
        if (coreb_start() == 0) {
            coreb_dead = 0;
            coreb_retried = 0;
            dsp_place();
            log_msg("CORE B BACK");
        } else {
            fail_msg("CORE B FAILED");
        }
    }
    dac_fade();
    /* a piece of work on the volume may be under way, begun while nothing played: between its commands the first reads
       would get in, and the next one could then last longer than what they brought. Before the flush, as the silence
       core B places there has to last for the opening only */
    for (uint32_t t0 = now_ms(); cfg->busy && !cmd_off && now_ms() - t0 < BUSY_MS && cfg->busy(cur_vol); ) k_sleep(2u * MS);
    struct coreb_rec x;
    unmute_armed = 0;
    if (player_st.out_on) play_poll();          /* core B places its silent lead from a fresh position */
    if (call(COREB_R_FLUSH, 0, &x)) { fail_msg("FLUSH FAILED"); jumping = 0; return; }
    in_wr = x.w[0];
    CB->in_wr = in_wr;
    fd.active = 0;
    opens_ahead = 0;
    turn = 0;
    page_move = 0;                               /* (a move to the next chunk pending is void: playback moves here) */
    read_fail_t = -1;                            /* (so is a skip pending for read errors) */
    started_id = next_id;
    nseg = 0;
    fmt_wait = 0;
    evq_t = evq_h;                               /* events of the dropped streams no longer matter */
    last_seg_id = last_end_id;                   /* nothing has started until the new stream's segment (M-041) */
    if (open_from(t, by_itself ? OPEN_ON : 1) == 0) jump_t = fd.t;    /* (the tracks before it could not be opened) */
    pending_seek_id = next_id;
    pending_seek_frame = frame;
    unmute_at_seg = 1;
    jumping = 0;
    if (page_move == MOVE_END) list_over();      /* (what was left of the list can't be opened) */
    numbers_settled();
}

/* ---- DSP stages (module ABI 1.4; services.md § 10) ---------------------------------------------------- */
void player_dsp_changed(void) { dsp_dirty = 1; }

int player_dsp_info(unsigned i, uint32_t *id, uint32_t *size, uint32_t *flags)
{
    if (!cfg || !cfg->dsp || i >= cfg->ndsp || i >= COREB_DSP_STAGES) return -1;
    const struct player_dsp *d = cfg->dsp[i];
    *id = d->id;
    *size = d->set ? d->set_max : 0u;
    *flags = (dsp_run >> i) & 1u;               /* 1 = PL_DSP_ON (munix/svc_player.h; checked in the player server) */
    return 0;
}

int player_dsp_set(uint32_t id, const void *p, uint32_t len)
{
    unsigned n = cfg && cfg->dsp ? (cfg->ndsp < COREB_DSP_STAGES ? cfg->ndsp : COREB_DSP_STAGES) : 0u;
    for (unsigned i = 0; i < n; i++) {
        const struct player_dsp *d = cfg->dsp[i];
        if (d->id != id) continue;
        if (!d->set || !(dsp_ok & (1u << i))) return -1;
        return len > d->set_max || d->set(p, len) ? -2 : 0;
    }
    return -1;
}

/* place every stage, packed into the DSP areas in order, and register it with the executive. Only right after core B's
 * start: no codec lies in the slots yet, so one that isn't embedded is read into the first. One that can't be had is
 * left out: the music plays without it */
static void dsp_place(void)
{
    uint32_t co = 0, dof = 0;
    unsigned n = cfg->dsp ? (cfg->ndsp < COREB_DSP_STAGES ? cfg->ndsp : COREB_DSP_STAGES) : 0u;
    for (unsigned i = 0; i < n; i++) {
        const struct player_dsp *d = cfg->dsp[i];
        struct rk_coreb_mod m;
        struct coreb_rec r;
        const uint8_t *blob = d->start;
        int n = blob ? (int)(d->end - blob) : -1;
        if (!blob && cfg->res_read && slot_owner[0] < 0) {
            blob = (const uint8_t *)(uintptr_t)COREB_CODE_SLOT(0);
            n = cfg->res_read(cfg->mod_ctx, d->res, (void *)(uintptr_t)COREB_CODE_SLOT(0), COREB_CODE_SIZE(0));
        }
        int e = n < 0 ? MOD_UNREAD : rk_coreb_dsp_place(co, dof, blob, (uint32_t)n, &m);
        if (!e) {
            uint32_t w[6] = { COREB_DSP_SET, i, m.entry, 0, 0, 0 };
            if (call(COREB_R_DSP, w, &r) || r.w[0]) e = -10 - (int)r.w[0];
        }
        struct line l; l_init(&l); l_str(&l, "DSP "); l_dec(&l, i);
        if (e) { l_str(&l, " FAILED "); l_dec(&l, (uint32_t)-e); player_st.dsp_errors++; log_line(&l); fail("DSP FAILED", (uint32_t)-e); continue; }
        l_str(&l, " "); l_up(&l, m.name, 12); l_str(&l, " CODE "); l_dec(&l, m.code_size); l_str(&l, " DATA ");
        l_dec(&l, m.data_size); log_line(&l);
        co += (m.code_size + 7u) & ~7u;
        dof += (m.data_size + 7u) & ~7u;
        dsp_ok |= (uint8_t)(1u << i);
        player_st.dsp_stages++;
    }
}

/* every stage's parameters for output rate fs: each core-A half writes its block straight into the executive's
 * parameter area, which is free again once the reply has come */
static void dsp_send(uint32_t fs)
{
    dsp_dirty = 0;
    struct player_dsp_env env = { fs, player_st.coreb_hz, dsp_heavy, dsp_permille };
    uint32_t cut = 0;                            /* settings the stages left out for want of time */
    for (unsigned i = 0; i < COREB_DSP_STAGES; i++) {
        if (!(dsp_ok & (1u << i)) || !cfg->dsp[i]->params) continue;
        int len = cfg->dsp[i]->params(&env, (void *)(uintptr_t)COREB_DSP_PARAM, COREB_DSP_PARAM_MAX);
        if (cfg->dsp[i]->cut) cut += cfg->dsp[i]->cut();
        if (len < 0) continue;
        struct coreb_rec r;
        uint32_t w[6] = { COREB_DSP_CONFIG, i, (uint32_t)len, fs, 2, 0 };
        if (call(COREB_R_DSP, w, &r) || r.w[0] || (int32_t)r.w[1] < 0) player_st.dsp_errors++;
        else if (r.w[1] == 0) dsp_run |= (uint8_t)(1u << i);
        else dsp_run &= (uint8_t)~(1u << i);
        player_st.dsp_sends++;
    }
    /* why less runs than was chosen, for the apps (pl_status.dsp_off): a stage isn't there, no time at all for this
       format, or some left out for time */
    player_st.dsp_off = (uint8_t)(cfg->dsp && dsp_ok != (1u << cfg->ndsp) - 1u ? PLAYER_DSPOFF_MISSING :
                                  !cut ? PLAYER_DSPOFF_NONE : dsp_heavy ? PLAYER_DSPOFF_FORMAT : PLAYER_DSPOFF_BUDGET);
}

/* ---- commands ----------------------------------------------------------------------------------- */
static volatile int8_t moves;                    /* songs forward (< 0: back) that wait: player_hold */
static volatile uint8_t hold;
static volatile int cmd_next, cmd_prev, cmd_seek, cmd_pause, cmd_mute = -1, cmd_repeat, cmd_limit;
static uint32_t seek_ms;                         /* when cmd_seek's first press came */
#define SEEK_KEEP_MS 2000u                       /* it waits this long for a track just opened (its rate) */
static struct vol_turn cmd_vol;
static volatile int cmd_open;
static struct fs_entry open_dir;
static struct player_src open_src, adopt_src;
static volatile uint8_t adopt;                   /* adopt_src waits */
static volatile uint8_t chosen;
static uint32_t pause_ms;                        /* when cmd_pause came */
static volatile uint32_t open_hash;
static volatile unsigned open_vol;
static uint32_t open_frame;                      /* player_open_at's: where in the track, */
static uint8_t open_how;                         /* and OPEN_* */
#define OPEN_AT 1u                               /* as at start-up: a missing track leaves it paused */
#define OPEN_PAUSED 2u
#define OPEN_LIST 8u                             /* open_src */
#define OPEN_CFG 4u                              /* the configured folder, not open_dir */

void player_open(const struct fs_entry *d, uint32_t name_hash) { player_open_on(cur_vol, d, name_hash); }

static void open_post(unsigned vol, const struct fs_entry *d, uint32_t name_hash, uint32_t frame, unsigned how)
{
    uint32_t k = port_crit_enter();
    open_vol = vol && cfg->read2 ? 1u : 0u;
    if (d) {
        open_dir.cluster = d->cluster;
        open_dir.size = d->size;
        open_dir.contiguous = d->contiguous;
        open_dir.attr = FS_ATTR_DIR;
        int i = 0;
        for (int m = (int)fs_utf8_fit(d->name, sizeof player_st.folder_name - 1u); i < m; i++)
            open_dir.name[i] = d->name[i];
        open_dir.name[i] = 0;
    }
    open_hash = name_hash;
    open_frame = frame;
    open_how = (uint8_t)(how | (d ? 0u : OPEN_CFG));
    if (!(how & OPEN_AT)) chosen = 1;
    moves = 0;
    cmd_next = cmd_prev = cmd_seek = cmd_pause = 0;      /* (those were for the song before; what comes from now on is
                                                            for the one asked for) */
    cmd_open = 1;
    port_crit_exit(k);
    if (me) k_signal(me, EV_CMD);
}

void player_open_on(unsigned vol, const struct fs_entry *d, uint32_t name_hash) { open_post(vol, d, name_hash, 0, 0); }

void player_open_list(unsigned vol, const struct player_src *s)
{
    if (!cfg || !cfg->list_open) return;
    uint32_t k = port_crit_enter();              /* (the two together) */
    open_src = *s;
    open_post(vol, 0, 0, 0, OPEN_LIST);
    port_crit_exit(k);
}
void player_adopt_list(const struct player_src *s)
{
    if (!cfg || !cfg->list_open || adopt) return;
    adopt_src = *s;
    __asm volatile("" ::: "memory");
    adopt = 1;
    if (me) k_signal(me, EV_CMD);
}
int player_adopting(void) { return adopt; }
int player_chosen(void) { return chosen; }
void player_hold(int on)
{
    if (hold == !!on) return;
    hold = !!on;
    if (me && !on) k_signal(me, EV_CMD);
}
/* the presses that waited, one after another as if they came now */
static void held_back(void)
{
    uint32_t k = port_crit_enter();
    if (!hold && moves && !cmd_next && !cmd_prev) {
        if (moves > 0) { moves--; cmd_next = 1; } else { moves++; cmd_prev = 1; }
        if (moves) k_signal(me, EV_CMD);
    }
    port_crit_exit(k);
}
int player_turn(void) { return vol_turn(); }
int player_listing(void) { return listing; }
void player_song_folder(int place, uint32_t folder_id)
{
    if (listing && place >= 0) player_st.folder_id = folder_id;
}

void player_open_at(unsigned vol, const struct fs_entry *d, uint32_t name_hash, uint32_t frame, int paused)
{
    open_post(vol, d, name_hash, frame, OPEN_AT | (paused ? OPEN_PAUSED : 0u));
}

void player_cmd(enum player_cmd c, int arg)
{
    uint32_t k = port_crit_enter();
    switch (c) {
    case PLAYER_NEXT: if (!hold) cmd_next = 1; else if (moves < 99) moves++; break;
    case PLAYER_PREV: if (!hold) cmd_prev = 1; else if (moves > -99) moves--; break;
    case PLAYER_SEEK:                            /* presses add up: each one is 10 s */
        if (!cmd_seek) seek_ms = now_ms();
        if (arg > 0 ? cmd_seek < 60 : cmd_seek > -60) cmd_seek += arg > 0 ? 1 : -1;
        break;
    case PLAYER_PAUSE: if (!cmd_pause) pause_ms = now_ms(); cmd_pause = 1; break;
    case PLAYER_REPEAT:                          /* 0: the next one, from what was asked for last */
        if (!arg) {
            int v = cmd_repeat ? cmd_repeat - 1 : player_st.repeat;
            arg = 1 + (v == PLAYER_REPEAT_OFF ? PLAYER_REPEAT_LIST : v == PLAYER_REPEAT_LIST ? PLAYER_REPEAT_SONG : PLAYER_REPEAT_OFF);
        }
        if (arg > 0 && arg <= 1 + PLAYER_REPEAT_OFF) cmd_repeat = arg;
        break;
    case PLAYER_MUTE: cmd_mute = arg ? 1 : 0; break;
    case PLAYER_OFF: cmd_off = (uint8_t)(arg == PLAYER_OFF_AMP_FIRST ? 2 : 1); break;
    case PLAYER_OUTPUT:                          /* what was asked for before it: no play after it, no volume of the old one */
        cmd_out = arg < 0 ? 0 : arg + 1;
        cmd_pause = cmd_limit = cmd_vol.steps = cmd_vol.extra = 0;
        if (cmd_open) open_how |= OPEN_PAUSED;
        break;
    case PLAYER_VOLUME: vol_turned(&cmd_vol, arg, now_ms()); break;
    case PLAYER_VOL_LIMIT: cmd_limit = arg < 1 ? 1 : arg > (int)PL_VOL_MAX ? (int)PL_VOL_MAX : arg; break;
    }
    port_crit_exit(k);
    if (me) k_signal(me, EV_CMD);
}

/* Pause keeps the DMA and I2S running (no underrun, so no question of frame alignment, audio.md A16): the DAC mutes,
   core B drops the stream and plays silence. Resume opens the track again and seeks to the exact frame that was at
   the play head. */
static void do_pause(void)
{
    if (!player_st.out_on) {                     /* nothing has played yet (start_idle, a paused resume): Play starts
                                                    at the paused place; before, it did nothing until player_open */
        if (player_st.paused && pause_t >= 0 && pause_t < ntrk) {
            player_st.paused = 0;
            jump(pause_t, pause_f);
            log_msg("PLAY");
        }
        return;
    }
    if (!player_st.paused) {
        int t; uint32_t f;
        play_poll();                             /* the frame playing right now, not 2 ms ago */
        if (!player_head(&t, &f)) return;
        pause_t = t;
        pause_f = f;
        dac_fade();
        play_poll();
        struct coreb_rec x;
        if (call(COREB_R_FLUSH, 0, &x)) { fail_msg("FLUSH FAILED"); return; }
        in_wr = x.w[0];
        CB->in_wr = in_wr;
        fd.active = 0;
        opens_ahead = 0;
        started_id = next_id;
        evq_t = evq_h;
        unmute_armed = 0;
        fmt_wait = 0;                            /* core B was made to forget the new rate: the output keeps its own (M-110) */
        turn = page_move = 0;
        read_fail_t = -1;                        /* resume reopens the track at the play head */
        player_st.paused = 1;
        struct line l; l_init(&l); l_str(&l, "PAUSE AT "); l_dec(&l, pause_f); log_line(&l);
    } else {
        player_st.paused = 0;
        nseg = 0;
        jump(pause_t, pause_f);
        log_msg("RESUME");
    }
}

/* the DAC's output stage down, then its serial port (DS 5.5.1): 1 = it is. Not cs43198_output_off(), which waits up to 300 ms */
static int off_dac(void)
{
    uint8_t v;
    if (cs43198_read(&dac, CS43198_INT_STATUS1, &v) || cs43198_read(&dac, CS43198_INT_MASK1, &v) ||
        cs43198_write(&dac, CS43198_INT_MASK1, (uint8_t)(v & ~CS43198_INT_PDN_DONE)) ||
        cs43198_read(&dac, CS43198_PDN, &v) || cs43198_write(&dac, CS43198_PDN, (uint8_t)(v | CS43198_PDN_HP)))
        return 0;                                /* it doesn't answer: the lines alone */
    uint8_t pdn = (uint8_t)(v | CS43198_PDN_HP | CS43198_PDN_ASP), done = 0;
    for (int i = 0; i < 400 && !(done & CS43198_INT_PDN_DONE); i++) {
        k_sleep(1u * MS);                        /* seen: at once after a long mute, 50 ms after a short one, 272 ms at 176.4 kHz (T22) */
        if (cs43198_read(&dac, CS43198_INT_STATUS1, &done)) return 0;
    }
    if (!(done & CS43198_INT_PDN_DONE)) return 0;
    return !cs43198_write(&dac, CS43198_PDN, pdn);
}

/* PLAYER_OFF. A supply that goes while the amplifier is on may be heard as a click: so first silence, then every stage
   off while it is silent. The I2S clocks run until the DAC is down. Lines never driven (nothing has played since the
   start) are inputs, and the amplifier is off already */
static void off_now(void)
{
    k_time_t t0 = port_now();
    int amp_first = cmd_off == 2, t;
    uint32_t f;
    unmute_armed = 0;
    if (!player_st.paused && player_st.out_on && player_head(&t, &f)) { pause_t = t; pause_f = f; }
    player_st.paused = 1;
    if (dac_up) {
        (void)cs43198_ramp(&dac, 1);
        if (!cs43198_mute(&dac, 1)) k_sleep(130u * MS);      /* 1 dB a millisecond, 127 dB */
        if (amp_first) { gpio_write(BOARD_PIN_AMP_ENABLE, 0); k_sleep(5u * MS); }
        gpio_write(BOARD_PIN_DAC_MUTE, 1);
        k_sleep(2u * MS);
        int down = dac_down || off_dac();
        if (!amp_first) { gpio_write(BOARD_PIN_AMP_ENABLE, 0); k_sleep(5u * MS); }
        dac_cut(down);
    }
    player_st.off_ms = (uint16_t)((port_now() - t0) / K_TICKS_PER_MS);
    __asm volatile("" ::: "memory");
    player_st.off = 1;
    for (;;) { uint32_t got; (void)k_wait(EV_CMD, 1000u * MS, &got); }
}

/* the seek presses since the last look, + forward, - back */
static int take_seek(void)
{
    uint32_t k = port_crit_enter();
    int d = cmd_seek;
    cmd_seek = 0;
    port_crit_exit(k);
    return d;
}

/* Next / Previous / Seek while paused move the paused position: resume starts there (with the screen off,
   pause then skip must not lose the skip) */
static int paused_move(void)
{
    if (!player_st.paused || pause_t < 0 || pause_t >= ntrk)
        return 0;
    if (cmd_next) { cmd_next = 0; pause_t = step_track(pause_t, 1); pause_f = 0; }
    if (cmd_prev) { cmd_prev = 0; if (pause_f <= rate_of(pause_t) * 3u) pause_t = step_track(pause_t, -1); pause_f = 0; }
    if (cmd_seek) {
        int d = take_seek();
        uint32_t step = rate_of(pause_t) * 10u * (uint32_t)(d < 0 ? -d : d), fr = frames_of(pause_t);
        if (d > 0) {
            if (fr && pause_f + step >= fr) { pause_t = step_track(pause_t, 1); pause_f = 0; }
            else pause_f += step;
        } else if (d < 0) pause_f = pause_f > step ? pause_f - step : 0;
    }
    struct line l; l_init(&l); l_str(&l, "PAUSED AT "); l_dec(&l, (uint32_t)pause_t + 1u); l_str(&l, " @");
    l_dec(&l, pause_f); log_line(&l);
    return 1;
}

/* the playback stopped where it is: muted, core B's streams flushed, the feed dropped (as for a card swap) */
static void stop_streams(void)
{
    struct player_stats *s = &player_st;
    if (s->out_on && !s->paused) {
        play_poll();
        dac_fade();
    }
    struct coreb_rec x;
    if (call(COREB_R_FLUSH, 0, &x) == 0) {
        in_wr = x.w[0];
        CB->in_wr = in_wr;
    }
    fd.active = 0;
    opens_ahead = 0;
    started_id = next_id;
    evq_t = evq_h;
    unmute_armed = 0;
    fmt_wait = 0;                                /* (M-110) */
    turn = 0;
    read_fail_t = -1;
}

static int vol_take(void)                        /* the volume cur_vol says, mounted by its owner; 0 = it can be used */
{
    vol = cfg->vol[cur_vol];
    for (int i = 0; vol && fs_state(vol) == FS_BUSY && i < 100; i++) k_sleep(5u * MS);
    return !vol || fs_state(vol) != FS_READY;
}

/* player_open, _on, _at: another folder, from the track with that name hash (else its first) */
static void open_folder(void)
{
    struct player_stats *s = &player_st;
    uint32_t k = port_crit_enter();
    struct fs_entry d = open_dir;
    uint32_t h = open_hash;
    unsigned v = open_vol, how = open_how;
    struct player_src from = open_src;
    uint32_t f = open_frame;
    cmd_open = 0;
    port_crit_exit(k);
    if (cfg->dead) dead_forget(cfg->dead);       /* (asked for by the user: every place gets its chance again) */
    stop_streams();
    ntrk = 0;
    tcache_grp = 0xFFFFFFFFu;
    if (v != cur_vol) {                          /* the other volume (back to the old one if it fails) */
        unsigned was = cur_vol;
        cur_vol = v;
        if (vol_take()) {
            log_msg("OPEN: NO VOLUME");
            cur_vol = was;
            (void)vol_take();
            s->open_fail = PLAYER_OPEN_VOLUME;
            return;
        }
        s->vol = (int)v;
        if (v) { s->card_out = 0; card_lost = 0; }   /* the card's state is not this volume's */
    }
    k_time_t ts0 = k_now();
    int t = -1;
    if (how & OPEN_LIST) { src = from; t = scan_list(PLAYER_SRC_FIND); }
    else if (how & OPEN_CFG) scan(h);
    else scan_dir(&d, d.name, h);
    s->scan_ms = (uint32_t)((k_now() - ts0) / K_TICKS_PER_MS);
    if (!(how & OPEN_LIST)) t = find_hash(h);
    if (how & OPEN_LIST) { }
    else if (t < 0) {
        t = ntrk ? 0 : -1;
        f = 0;
        if (how & OPEN_AT) how |= OPEN_PAUSED;
    } else if (how & OPEN_AT) {
        s->resumed = 1;
    }
    struct line l; l_init(&l); l_str(&l, "OPEN "); l_str(&l, s->folder); l_str(&l, ": ");
    l_dec(&l, (uint32_t)ntrk); l_str(&l, " FILES");
    if (t >= 0) { l_str(&l, ", FROM "); l_up(&l, tk_name(t), 16); }
    log_line(&l);
    if (t < 0) return;
    pause_t = t;
    pause_f = f;
    nseg = 0;
    s->paused = how & OPEN_PAUSED ? 1 : 0;       /* (Play goes on from pause_t: do_pause) */
    if (!s->paused) jump(t, f);
}

/* the wheel, also with nothing playing, the card out or the player unable to start (M-034): the DAC takes the new volume
   now if it runs, else with its set-up at the first output start (dac_start) */
static void volume_cmd(void)
{
    if (cmd_out || (!cmd_vol.steps && !cmd_limit)) return;     /* (a change of output first: they are for the new one) */
    uint32_t k = port_crit_enter();
    struct vol_turn w = cmd_vol;
    int limit = cmd_limit;
    cmd_vol.steps = cmd_vol.extra = 0;
    cmd_limit = 0;
    port_crit_exit(k);
    if (limit) {
        player_st.vol_limit = (uint8_t)limit;             /* (a lower one takes a louder volume down with it) */
        dac.loudest = (uint8_t)pl_vol_hdb((unsigned)limit);
    }
    uint8_t refused = player_st.vol_refused;
    unsigned v = vol_apply(&w, player_st.vol_level, player_st.vol_limit, &refused);
    player_st.vol_refused = refused;
    if (v != player_st.vol_level) {
        vol_set(v);
        if (dac_up) (void)cs43198_set_volume(&dac, vol_code());   /* (the DAC ramps to it: no click) */
    }
}

/* before each card read of a chunk loaded early: what the main loop does for the stream being fed (its bytes, its
   read_at requests, the play position, the volume). 1: a command that moves playback is waiting, so the load stops */
static int early_service(void)
{
    if (cmd_open || cmd_next || cmd_prev || cmd_seek || cmd_pause || cmd_off || cmd_out || card_lost) return 1;
    play_poll();
    ring_data();
    for (int k = 0; k < 4; k++) {
        read_at_answer(0);
        if (!fd.active || fd.fpos >= fd.fend || !feed_step()) break;
    }
    volume_cmd();
    return 0;
}

/* c slots into tk[] while tracks of the old chunk play, wait or are paused: those keep their streams, details and place on
   the screen under their new numbers. 0 = one of them is not among the slots: nothing changed. in_order: both chunks
   have the same order (a list taken up in place of a folder has not) */
static int renumber(struct pg_slot *sl, int c, uint32_t first, uint32_t pos, int in_order)
{
    /* where each track went: moved[old] = its new number + 1 (chunkwalk.h) */
    uint8_t moved[PLAYER_CHUNK];
    int kept = 0, o = 0;
    uint32_t room = 0;
    for (int i = 0; i < ntrk; i++) moved[i] = 0;
    for (int i = 0; i < c; i++) {
        unsigned j = 0;
        while (sl[i].name[j] && j < PLAYER_NAMEC - 1) j++;
        sl[i].pad[0] = sl[i].pad[1] = 0;
        int k = in_order ? o : 0;
        while (k < ntrk && !(tk[k].cluster == sl[i].cluster && tk[k].hash == sl[i].key.hash)) k++;
        int fits = room + j + 1u <= pool_max && kept < (int)tk_max;   /* (as take_chunk) */
        if (k < ntrk) {
            o = k + 1;
            sl[i].pad[0] = tk[k].flags & TK_BAD;
            sl[i].pad[1] = tk[k].fw >> 3;
            if (fits) moved[k] = (uint8_t)(kept + 1);
        }
        if (fits) { room += j + 1u; kept++; }
    }
    int ht; uint32_t hf;
    if (read_fail_t >= 0 || card_lost || !player_st.coreb_ok) return 0;   /* (the main loop's: they name a track) */
    if ((fd.active && (fd.t >= ntrk || !moved[fd.t])) || (player_head(&ht, &hf) && (ht < 0 || ht >= ntrk || !moved[ht]))) return 0;
    if (player_st.paused && (pause_t < 0 || pause_t >= ntrk || !moved[pause_t])) return 0;
#define MOVED(t) ((t) >= 0 && (t) < was ? (int)moved[t] - 1 : -1)
    int was = ntrk;
    (void)take_chunk(sl, c, first, pos);
    fd.t = MOVED(fd.t);
    pause_t = MOVED(pause_t);
    for (int i = 0; i < 16; i++) id_track[i] = MOVED(id_track[i]);
    for (int i = 0; i < nseg; i++) seg[i].t = MOVED(seg[i].t);
    det_begin();
    for (int i = 0; i < NDETAIL; i++) det[i].t1 = MOVED(det[i].t1 - 1) + 1;
    det_end();
    numbers_settled();
#undef MOVED
    return 1;
}

/* The next chunk, loaded while the last track of the one in tk[] still plays (its stream is fd, core B has started it),
 * so the track after it is opened right behind it as everywhere else in the folder: gapless across the chunks of a large
 * folder. The chunk begins EARLY_BACK entries before the end of the old one: the tracks still in flight are in it and
 * keep their streams, details and place on the screen under their new numbers (nothing changes when one is not: then the
 * chunk is loaded after the track, as before). One directory pass, its slots in the first part of the stage buffer,
 * the feed in the rest (vol_read, early_service). The file system's buffer is the pass's own meanwhile: the feed
 * reads through its runs only. Tried once a stream, again if a command stopped it. */
static uint32_t early_id;                        /* the stream it was last tried for */
static void early_chunk(void)
{
    if (!early_ok || page_cnt < 2 || early_id == fd.id || fd.t < 0 || !player_st.out_on ||
        player_st.paused || player_st.card_out || opens_ahead || fmt_wait || unmute_at_seg || unmute_armed ||
        pending_seek_frame || read_fail_t >= 0 || after(fd.t) != NEXT_PAGE)
        return;
    unsigned n = pl_page < EARLY_SLOTS ? pl_page : EARLY_SLOTS;
    uint32_t used = (n * (unsigned)sizeof(struct pg_slot) + 511u) / 512u;
    early_id = fd.id;
    if (n <= EARLY_BACK || used + EARLY_IO > cfg->stage_sect) return;
    struct pg_slot *sl = (struct pg_slot *)(void *)cfg->stage;
    uint32_t first = 0;
    uint16_t per = ppg.per_page;
    io = cfg->stage + used * 512u;
    io_sect = cfg->stage_sect - used;
    ppg.per_page = (uint16_t)n;
    early_on = 1;
    int c;
    if (listing) {
        first = early_pos + 1u;
        c = cfg->list_rows(first, n < LIST_CHUNK ? n : LIST_CHUNK, sl);
    } else c = pg_chunk_near(&ppg, &early_key, early_pos, 1, sl, &first, &dir, &ent);
    early_on = 0;
    ppg.per_page = per;
    io = cfg->stage;
    io_sect = cfg->stage_sect;
    tcache_grp = 0xFFFFFFFFu;
    if (c <= 0) {
        if (cmd_open || cmd_next || cmd_prev || cmd_seek || cmd_pause) early_id = fd.id - 1u;
        return;
    }
    if (!renumber(sl, c, first, first + (uint32_t)c - 1u, 1)) return;
    struct line l; l_init(&l); l_str(&l, "NEXT PART FROM "); l_dec(&l, first + 1u); l_str(&l, ", ");
    l_dec(&l, (uint32_t)c); l_str(&l, " FILES"); log_line(&l);
}

/* the folder's song goes on as a list's (after a restart: the library is ready later than the music). Only when the list
   has this very song; tried until nothing is in the way */
static int take_list(void)                       /* 1: later again */
{
    int t; uint32_t f, row = PLAYER_SRC_FIND, n = 0;
    if (listing || !ntrk) return 0;
    if (opens_ahead || fmt_wait || unmute_at_seg || unmute_armed || pending_seek_frame || read_fail_t >= 0 || page_move ||
        cmd_open || cmd_next || cmd_prev || cmd_seek || cmd_pause) return 1;
    if (player_st.paused) t = pause_t;
    else if (!player_st.out_on || !fd.active || !player_head(&t, &f)) return 1;
    if (t < 0 || t >= ntrk) return 0;
    uint32_t used = (LIST_CHUNK * (unsigned)sizeof(struct pg_slot) + 511u) / 512u;
    struct player_src s = adopt_src;
    if (used + EARLY_IO > cfg->stage_sect) return 0;
    struct pg_slot *sl = (struct pg_slot *)(void *)cfg->stage;
    uint32_t first = 0;
    io = cfg->stage + used * 512u;
    io_sect = cfg->stage_sect - used;
    early_on = !player_st.paused;                /* (finding the song in a long list takes a while too) */
    int c = cfg->list_open(&s, &row, &n) ? -1 : 0;
    if (!c && n) {
        first = n > LIST_CHUNK && row > LIST_BACK ? row - LIST_BACK : 0u;
        c = cfg->list_rows(first, LIST_CHUNK, sl);
    }
    early_on = 0;
    io = cfg->stage;
    io_sect = cfg->stage_sect;
    tcache_grp = 0xFFFFFFFFu;
    if (c < 0 && (cmd_open || cmd_next || cmd_prev || cmd_seek || cmd_pause)) return 1;
    if (c <= 0 || row - first >= (uint32_t)c || sl[row - first].cluster != tk[t].cluster ||
        sl[row - first].key.hash != tk[t].hash) return 0;
    uint32_t was = list_total;
    listing = 1;
    list_total = n;
    if (!renumber(sl, c, first, row, 0)) { listing = 0; list_total = was; return 1; }
    src = s;
    page_cnt = n > LIST_CHUNK ? 2u : 1u;
    player_st.wtotal = n;
    log_msg("THE LIST GOES ON");
    return 0;
}

/* the song after the one heard (player_st.next_t1), once its tags are known: read ahead of its turn, with core B's input
   well filled or while paused, so the change of track needs no card read for them. 0 while that isn't so, and past the
   part of a large folder that is loaded */
static void look_next(void)
{
    int t = -1, n = -1;
    uint32_t f;
    if (!player_st.card_out && !card_lost && player_st.coreb_ok && player_head(&t, &f) && t >= 0 && t < ntrk) {
        n = after(t);
        if (n >= 0 && !det_find(n)) {
            int free = player_st.paused || (player_st.out_on && fd.active && in_wr - CB->in_rd >= COREB_IN_SIZE * 3u / 4u);
            if (free && !jumping && read_fail_t < 0 && !page_move && !fmt_wait && !unmute_armed && !unmute_at_seg &&
                !(cmd_open || cmd_next || cmd_prev || cmd_seek || cmd_pause || cmd_off || cmd_out)) (void)dt(n);
            else n = -1;
        }
    }
    player_st.next_t1 = n < 0 ? 0 : n + 1;
}

static void repeat_set(int v);
static void commands(void)
{
    int t; uint32_t f;
    if (cmd_open && !cmd_out) {                  /* (sent after a change of output: that comes first) */
        adopt = 0;
        open_folder();
    }
    if (adopt && !take_list()) adopt = 0;
    held_back();
    if (cmd_next || cmd_prev || cmd_seek)
        (void)paused_move();                     /* while paused: consumes them */
    if (cmd_next) { cmd_next = 0; if (player_head(&t, &f)) jump(step_track(t, 1), 0); }
    if (cmd_prev) { cmd_prev = 0; if (player_head(&t, &f)) jump(f > rate_of(t) * 3u ? t : step_track(t, -1), 0); }
    if (cmd_seek) {
        /* right after a skip the new track's rate is not known yet: the press waits for it instead of being lost */
        if (player_head(&t, &f) && rate_of(t)) {
            int d = take_seek();
            uint32_t step = rate_of(t) * 10u * (uint32_t)(d < 0 ? -d : d), fr = frames_of(t);
            if (d > 0) { if (fr && f + step >= fr) jump(step_track(t, 1), 0); else jump(t, f + step); }
            else if (d < 0) jump(t, f > step ? f - step : 0);
        } else if (now_ms() - seek_ms >= SEEK_KEEP_MS) {
            (void)take_seek();
        }
    }
    /* pressed before the first sound of a song just opened: it waits for that, as a seek does */
    if (cmd_pause && !cmd_out && (player_st.out_on || player_st.paused || !fd.active || now_ms() - pause_ms >= SEEK_KEEP_MS)) {
        cmd_pause = 0;
        do_pause();
    }
    if (cmd_repeat) {
        uint32_t k = port_crit_enter();
        int v = cmd_repeat - 1;
        cmd_repeat = 0;
        port_crit_exit(k);
        repeat_set(v);
    }
    if (cmd_mute >= 0) {
        player_st.muted = cmd_mute; cmd_mute = -1;
        if (!player_st.paused) dac_mute(player_st.muted);
        log_msg(player_st.muted ? "DAC MUTE ON" : "DAC MUTE OFF");
    }
}

/* ---- card swaps ----------------------------------------------------------------------------------- */
#define CARD_OUT_MS 50u                         /* absent this long (or a failed read with it absent): out */
#define CARD_IN_MS 500u                         /* present this long after an insertion: settled, attach it */
static uint32_t card_since, resume_hash_c, resume_row_c, resume_frame_c;
static int card_was_playing, card_level = 1;

/* the card went: hold playback where it is (as a pause) and remember the place by the file's name */
static void card_out(void)
{
    struct player_stats *s = &player_st;
    int t = -1;
    uint32_t f = 0;
    card_was_playing = s->out_on && !s->paused;
    if (card_was_playing) {
        play_poll();
        if (player_head(&t, &f)) {
            dac_fade();
        }
    } else if (s->paused) {
        t = pause_t;
        f = pause_f;
    } else if (!player_head(&t, &f)) {           /* (the first track, not heard yet) */
        t = -1;
    } else {                                     /* on its way to playing: it goes on when the card is back */
        card_was_playing = card_lost || fd.active || opens_ahead;
    }
    struct coreb_rec x;
    if (call(COREB_R_FLUSH, 0, &x) == 0) {
        in_wr = x.w[0];
        CB->in_wr = in_wr;
    }
    fd.active = 0;
    opens_ahead = 0;
    started_id = next_id;
    evq_t = evq_h;
    unmute_armed = 0;
    fmt_wait = 0;                                /* (M-110) */
    turn = 0;
    read_fail_t = -1;
    s->paused = 1;
    resume_hash_c = t >= 0 && t < ntrk ? tk[t].hash : 0u;
    resume_row_c = t >= 0 ? wbase + (uint32_t)t : 0u;
    resume_frame_c = f;
    const struct detail *d = t >= 0 ? det_find(t) : 0;
    if (d && d->rate) {
        held.hash = 0;                           /* (a reader never takes one track's hash with another's facts) */
        __asm volatile("" ::: "memory");
        held.rate = d->rate; held.frames = d->frames; held.ch = d->ch; held.bits = d->bits;
        __asm volatile("" ::: "memory");
        held.hash = resume_hash_c;
    }
    pause_t = t;
    pause_f = f;
    s->open_fail = PLAYER_OPEN_OK;               /* (the card's coming back lists the folder anew) */
    s->card_out = 1;
    s->card_swaps++;                             /* after card_out: who sees the count knows the card was away */
    card_lost = 0;
    struct line l; l_init(&l); l_str(&l, "CARD OUT AT ");
    if (t >= 0) { l_up(&l, tk_name(t), 20); l_str(&l, " @"); l_dec(&l, f); } else l_str(&l, "-");
    log_line(&l);
}

/* a card is in and settled: attach, mount, rescan, and pick up the same file where it was */
static void card_in(void)
{
    struct player_stats *s = &player_st;
    if (!cfg->card_attach || cfg->card_attach() || vol_take()) {
        log_msg("CARD IN: NO VOLUME");
        card_since = now_ms();                   /* try again in CARD_IN_MS */
        return;
    }
    k_time_t ts0 = k_now();
    numbers_change();                            /* the status page keeps the track's name until it is found again */
    ntrk = 0;
    tcache_grp = 0xFFFFFFFFu;
    int t = -1;
    if (listing) {                               /* (the library opens its lists again a moment after the card) */
        for (int i = 0; i < 40 && (t = scan_list(resume_row_c)) < 0 && player_st.open_fail; i++) k_sleep(50u * MS);
        if (t >= 0 && tk[t].hash != resume_hash_c) resume_frame_c = 0;       /* another song in that row */
    } else scan(resume_hash_c);
    player_st.scan_ms = (uint32_t)((k_now() - ts0) / K_TICKS_PER_MS);
    for (int i = 0; i < ntrk; i++) tk[i].flags &= (uint8_t)~TK_BAD;   /* (the scan cleared bad_tracks) */
    s->card_out = 0;
    moves = 0;
    cmd_next = cmd_prev = cmd_seek = cmd_pause = 0;   /* presses while it was out are void */
    if (!listing) t = find_hash(resume_hash_c);
    uint32_t f = resume_frame_c;
    if (t < 0) { t = ntrk ? 0 : -1; f = 0; }
    else s->card_resumes++;
    struct line l; l_init(&l); l_str(&l, "CARD IN: "); l_dec(&l, (uint32_t)ntrk); l_str(&l, " FILES, ");
    l_str(&l, t < 0 ? "NOTHING TO PLAY" : f || resume_hash_c ? "RESUME " : "FROM ");
    if (t >= 0) { l_up(&l, tk_name(t), 18); l_str(&l, " @"); l_dec(&l, f); }
    log_line(&l);
    if (t < 0) return;
    pause_t = t;
    pause_f = f;
    if (card_was_playing) {
        s->paused = 0;
        nseg = 0;
        jump(t, f);
    }
}

static void card_poll(void)
{
    if (!cfg->card_present)
        return;
    int c = cfg->card_present(), p = c ? 1 : 0;
    uint32_t now = now_ms();
    if (p != card_level) { card_level = p; card_since = now; }
    if (cur_vol) return;                         /* playing from the other volume: the card's swaps are the base's */
    if (!player_st.card_out) {
        if (card_lost || (!p && now - card_since >= CARD_OUT_MS))
            card_out();
    } else if (p && (c == 2 || now - card_since >= CARD_IN_MS)) {
        card_in();
    }
}

/* ---- the task ------------------------------------------------------------------------------------- */
/* PLAYER_OUTPUT: paused, the DAC muted, the headphones' line muted; only then the new output's volume, at once instead of
   in a ramp, and for the cable the line back. So the headphones never get the other output's level */
static void output_cmd(void)
{
    struct player_stats *s = &player_st;
    unsigned level, limit;
    uint32_t k = port_crit_enter();
    int arg = cmd_out - 1, t, o;
    uint32_t f;
    cmd_out = 0;
    port_crit_exit(k);
    o = vol_output(arg, &level, &limit);
    if (o < 0) return;
    if (!s->paused && player_head(&t, &f)) {     /* (also a song on its way to its first sound) */
        pause_t = t;
        pause_f = f;
        stop_streams();
        page_move = 0;
        s->paused = 1;
    }
    card_was_playing = 0;                        /* (a card that comes back doesn't start the music by itself) */
    if (dac_up) gpio_write(BOARD_PIN_DAC_MUTE, 1);
    out_bt = (uint8_t)o;
    s->vol_limit = (uint8_t)limit;
    dac.loudest = (uint8_t)pl_vol_hdb(limit);
    vol_set(level);
    if (dac_up) {
        int e = cs43198_ramp(&dac, 0);
        e |= cs43198_set_volume(&dac, vol_code());
        k_sleep(2u * MS);
        (void)cs43198_ramp(&dac, 1);
        if (e) dac_cut(0);                       /* what it holds isn't known: off, the next Play sets it up anew */
        else if (!o) gpio_write(BOARD_PIN_DAC_MUTE, 0);
    }
    __asm volatile("" ::: "memory");
    s->output = (uint8_t)o;
}

static void off_now(void) __attribute__((noreturn));
static void idle_forever(void)                   /* (the volume still follows the wheel) */
{
    for (;;) {
        uint32_t got;
        if (cmd_off) off_now();
        if (cmd_out) output_cmd();
        (void)k_wait(EV_CMD, 1000u * MS, &got);
        volume_cmd();
    }
}

/* ---- core B gone wrong (a module that hangs, a fault, no answer): restart it, skip the track ------------------------
 * Core B is power-cycled through coreb_start(), as at boot: its CRU reset stops it whatever it does. The PCM ring is
 * in core B's power domain, so the output DMA and I2S stop first (the DAC muted); the next stream starts them again
 * through output_at(), as after a stopped ring. Nothing on core B survives: the module slots, the DSP stages and the
 * stream bookkeeping start over. The track that was playing is marked and skipped; a second restart within 10 s stops
 * playback instead of moving on, so a module that fails on every file cannot loop the player. */
/* playback goes on behind track t, now: with what comes after it by itself. Nothing does: the list is over */
static int go_on(int t)                          /* 0: nothing can be played */
{
    int nt = after(t);
    if (nt == AT_END) { list_over(); return 1; }
    if (nt == NEXT_PAGE) nt = step_track(t, 1);
    if (nt < 0) { log_msg("NO PLAYABLE TRACK LEFT"); return 0; }
    by_itself = 1;
    jump(nt, 0);
    by_itself = 0;
    return 1;
}

/* the last song has been heard and the list isn't to start over: it stands at its first song, paused */
static void list_over(void)
{
    stop_streams();
    int nt = step_track(ntrk - 1, 1);            /* (round the end) */
    page_move = 0;
    nseg = 0;
    pause_t = nt < 0 ? 0 : nt;
    pause_f = 0;
    player_st.paused = 1;
    log_msg("END OF THE LIST");
}

/* Another choice of what follows a song, in its last seconds: the song behind it may be queued already, or even partly
   decoded (M-107). Queued: core B gives it back, and the right one takes its place, gapless. Begun: the song heard plays to
   its end, then playback goes on with the right one (turn_look) */
static void feed_again(uint32_t sid)             /* as if stream sid had just been fed whole: what follows is chosen anew */
{
    int t = id_track[sid % 16u];
    if (t < 0 || t >= ntrk) return;
    fd = (struct feed){ .active = 1, .t = t, .id = sid, .fpos = tk[t].size, .fend = tk[t].size };
    nruns = 0;                                   /* (they are the other file's: read_at_answer looks for sid's own) */
    page_move = 0;
    hand_note();
}
static void repeat_set(int v)
{
    struct player_stats *s = &player_st;
    if (v == s->repeat) return;
    s->repeat = v;
    log_msg(v == PLAYER_REPEAT_SONG ? "REPEAT: SONG" : v == PLAYER_REPEAT_OFF ? "REPEAT: OFF" : "REPEAT: LIST");
    turn = 0;
    if (!s->coreb_ok || !s->out_on || s->paused || s->card_out || card_lost || read_fail_t >= 0) return;
    /* the parts already decoded, from the one heard on: is each the right one behind the one before? */
    play_poll();
    int h = nseg - 1;
    while (h > 0 && (int32_t)(s->played - seg[h].at) < 0) h--;
    for (int i = h + 1; h >= 0 && i < nseg; i++) {
        if (seg[i].id != seg[i - 1].id && after(seg[i - 1].t) != seg[i].t) {
            turn = TURN_AT;
            turn_id = seg[i - 1].id;
            turn_at = seg[i].at;
            return;
        }
    }
    if (page_move && !fd.active) { feed_again(next_id); return; }
    if (!fd.active || !fd.follows || !opens_ahead) return;
    uint32_t before = fd.id - 1u, w[6] = { fd.id, 0, 0, 0, 0, 0 };
    if (after(id_track[before % 16u]) == fd.t) return;
    struct coreb_rec x;
    int e = call_to(COREB_R_UNQUEUE, w, &x, 1000u);      /* (read between a decoder's blocks) */
    if (!e && x.w[0] == 1u) {
        uint32_t c = port_crit_enter();          /* (player_hand: never a hand_from ahead of in_wr) */
        in_wr = fd.from;
        if ((int32_t)(hand_from - in_wr) > 0) hand_from = in_wr;
        CB->in_wr = in_wr;
        s->in_wr = in_wr;
        port_crit_exit(c);
        opens_ahead--;
        next_id--;                               /* core B never said a word about it */
        lost_run = 0;
        feed_again(before);
        log_msg("QUEUED SONG TAKEN BACK");
    } else if (!e || e == -3) {                  /* begun with, or an executive that doesn't know the request */
        turn = TURN_SOON;
        turn_id = before;
    } else {                                     /* no answer: it may be gone or not */
        int t; uint32_t f;
        if (player_head(&t, &f)) jump(t, f);
    }
}
/* a turn that is due: the song heard has played out, and nothing of the wrong one is to be heard */
#define TURN_MS 20u                              /* (more than the main loop's wait) */
static void turn_look(void)
{
    struct player_stats *s = &player_st;
    if (turn == TURN_SOON && (int32_t)(last_end_id - turn_id) >= 0) { turn = TURN_AT; turn_at = last_end_pcm; }
    if (turn != TURN_AT || !s->out_fs) return;
    int32_t left = (int32_t)(turn_at - s->played);
    if (left > (int32_t)(s->out_fs / 1000u * TURN_MS)) return;
    if (left > 0) k_sleep((uint32_t)left * 1000u / s->out_fs * MS);
    int t = id_track[turn_id % 16u];
    struct coreb_rec x;
    if (call(COREB_R_FLUSH, 0, &x) == 0) {       /* silence behind it, before the DAC is muted slowly */
        in_wr = x.w[0];
        CB->in_wr = in_wr;
    }
    turn = 0;
    if (t >= 0 && t < ntrk) (void)go_on(t);
}

static uint32_t restart_ms;
static int restarted;                            /* restart_ms is valid */
static void coreb_restart(const char *why)
{
    struct player_stats *s = &player_st;
    int t = -1;
    uint32_t f = 0;
    if (s->out_on && !s->paused) { play_poll(); if (!player_head(&t, &f)) t = -1; }
    if (t < 0 && fd.active) t = fd.t;
    dac_fade();
    if (s->out_on) {                             /* the ring goes with core B's power domain; the DAC first, on its clocks */
        dac_down = !cs43198_output_off(&dac, dac_sleep, &tr);
        if (dac_down) stream_stop(); else dac_cut(0);
    }
    struct line l; l_init(&l); l_str(&l, "CORE B RESTART: "); l_str(&l, why); log_line(&l);
    fail(why, s->coreb_restarts + 1u);           /* (core B is started anew) */
    s->coreb_restarts++;
    slot_owner[0] = slot_owner[1] = -1;
    dsp_ok = 0;
    dsp_run = 0;
    dsp_dirty = 1;
    fd.active = 0;
    opens_ahead = 0;
    started_id = next_id;
    evq_t = evq_h;
    unmute_armed = 0;
    fmt_wait = 0;
    nseg = 0;
    turn = page_move = 0;
    read_fail_t = -1;
    pending_seek_frame = 0;
    coreb_suspect = 0;
    in_wr = hand_from = 0;
    int again = restarted && now_ms() - restart_ms < 10000u;
    restart_ms = now_ms();
    restarted = 1;
    if (t >= 0 && t < ntrk) mark_bad(t, "CAN'T PLAY THIS FILE");
    /* not alive until coreb_start() says so (it sets coreb_ok only at its end): every call, the probe and the stall
       detector then leave core B alone, so a failed restart cannot start another */
    s->coreb_ok = 0;
    if (coreb_start()) {
        coreb_dead = 1;
        log_msg("CORE B FAILED: PLAYBACK STOPPED (one more try when playback is started)");
        fail("CORE B FAILED", s->coreb_restarts);
        s->paused = 1;
        pause_t = t >= 0 && t < ntrk ? t : 0;
        pause_f = 0;
        return;
    }
    dsp_place();
    if (again || t < 0 || t >= ntrk) {
        log_msg(again ? "PLAYBACK STOPPED: CORE B FAILED TWICE" : "PLAYBACK STOPPED");
        s->paused = 1;
        pause_t = t >= 0 && t < ntrk ? t : 0;
        pause_f = 0;
        return;
    }
    if (!go_on(t)) s->paused = 1;
}

void player_task(void *arg)
{
    cfg = (const struct player_cfg *)arg;
    me = k_self();
    unsigned lim = cfg->vol_limit < 1 || cfg->vol_limit > (int)PL_VOL_MAX ? PL_VOL_LIMIT_DEF : (unsigned)cfg->vol_limit;
    player_st.vol_limit = (uint8_t)lim;
    dac.loudest = (uint8_t)pl_vol_hdb(lim);      /* the DAC driver lets nothing louder through, whoever asks */
    vol_set(cfg->vol_level < 0 ? 0u : (unsigned)cfg->vol_level > lim ? lim : (unsigned)cfg->vol_level);
    player_st.repeat = cfg->repeat <= PLAYER_REPEAT_OFF ? cfg->repeat : PLAYER_REPEAT_LIST;
    player_st.folder[0] = '-';
    /* the audio lines are GPIOs since the board's start; only this task drives them from here on */
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    rk_i2s1_init();

    phase(0x10);
    int e = coreb_start();
    if (!e) dsp_place();                         /* before the first codecs: it needs an empty slot */
    if (!e) e = load_modules();
    {
        struct line l; l_init(&l); l_str(&l, e ? "CORE B / MODULE FAILED " : "MODULES ");
        if (e) l_dec(&l, (uint32_t)-e);
        else for (int i = 0; i < ncat; i++) {
            l_str(&l, i ? ", " : ""); l_up(&l, cat[i].name, 4); l_str(&l, " ");
            l_dec(&l, cat[i].code / 1024u); l_str(&l, "K");
        }
        log_line(&l);
        if (e) fail("CORE B / MODULE FAILED", (uint32_t)-e);
    }
    if (e) { player_st.state = -1; idle_forever(); }
    if (cfg->tracks && cfg->ntracks && cfg->names && cfg->names_size && cfg->runs && cfg->nruns_max) {
        tk = (struct tk *)cfg->tracks; tk_max = cfg->ntracks;
        pool = cfg->names; pool_max = cfg->names_size > 65536u ? 65536u : cfg->names_size;
        runs = cfg->runs; runs_max = cfg->nruns_max;
    } else {
#if CFG_PLAYER_OWN_TABLES
        tk = tk_own; tk_max = CFG_PLAYER_TRACKS;
        pool = pool_own; pool_max = CFG_PLAYER_NAMES;
        runs = runs_own; runs_max = MAXRUNS;
#else
        fail_msg("PLAYER: NO TRACK TABLES");     /* (an image without the own tables gives none in player_cfg) */
        player_st.state = -3;
        idle_forever();
#endif
    }
    io = cfg->stage;
    io_sect = cfg->stage_sect;
    pl_page = tk_max < PLAYER_CHUNK ? tk_max : PLAYER_CHUNK;

    phase(0x11);
    cur_vol = cfg->start_vol && cfg->read2 ? 1u : 0u;
    player_st.vol = (int)cur_vol;
    if (vol_take()) {
        log_msg("PLAYER: NO VOLUME");
        player_st.state = -2;
        idle_forever();
    }
    k_time_t ts0 = k_now();
    scan(cfg->resume_hash);
    player_st.scan_ms = (uint32_t)((k_now() - ts0) / K_TICKS_PER_MS);
    {
        struct line l; l_init(&l); l_str(&l, "FOLDER "); l_str(&l, player_st.folder); l_str(&l, ": "); l_dec(&l, (uint32_t)ntrk);
        l_str(&l, " FILES"); log_line(&l);
        l_init(&l); l_str(&l, "TAGS "); l_dec(&l, player_st.tag_files); l_str(&l, " OF "); l_dec(&l, (uint32_t)ntrk);
        l_str(&l, ", "); l_dec(&l, player_st.tag_sectors); l_str(&l, " READS, SCAN "); l_dec(&l, player_st.scan_ms);
        l_str(&l, " MS"); log_line(&l);
    }
    int first = 0, resume = 0;
    if (cfg->resume_hash) { int i = find_hash(cfg->resume_hash); if (i >= 0) { first = i; resume = 1; } }
    jump_t = first;
    jump_f = resume ? cfg->resume_frame : 0u;
    if (cfg->start_idle && !resume) {
        player_st.paused = 1;                    /* nothing plays until player_open (or Play) */
        pause_t = 0;
        pause_f = 0;
    } else if (resume && cfg->resume_paused) {
        /* it was paused: the same place, paused; Play starts there (do_pause) */
        player_st.paused = 1;
        pause_t = first;
        pause_f = cfg->resume_frame;
        player_st.resumed = 1;
        struct line l; l_init(&l); l_str(&l, "RESUME PAUSED "); l_up(&l, tk_name(first), 24); l_str(&l, " @");
        l_dec(&l, cfg->resume_frame); log_line(&l);
    } else if (ntrk && open_from(first, 1) == 0 && fd.t == first && resume && cfg->resume_frame) {
        /* the resume point: the SEGMENT of the stream just opened seeks to the frame (as after a skip); only if the
           track itself opened, not one after it */
        pending_seek_id = next_id;
        pending_seek_frame = cfg->resume_frame;
        player_st.resumed = 1;
        struct line l; l_init(&l); l_str(&l, "RESUME "); l_up(&l, tk_name(first), 24); l_str(&l, " @");
        l_dec(&l, cfg->resume_frame); log_line(&l);
    }
    numbers_settled();
    player_st.state = 1;

    phase(0x20);
#if CFG_PLAYER_DAC_ERRORS
    uint32_t t_int = now_ms();
#endif
    struct player_stats *s = &player_st;
    for (;;) {
        if (cmd_off) off_now();
        if (cmd_out) output_cmd();
        if (cfg->hushed && *cfg->hushed != hushed_seen) amp_again();
        /* events from core B */
        struct coreb_rec r;
        /* in the order core B posted them: an event may make a call, which queues the events it finds before its reply;
           those are older than what is in the ring then, so the queue goes first each time (M-035) */
        for (;;) {
            if (evq_t != evq_h) r = evq[evq_t++ % EVQ];
            else if (!s->coreb_ok || coreb_ring_pop(&CB->evt, &r) != 1) break;
            handle_event(&r);
        }
        if (coreb_fault) {
            coreb_fault = 0;
            if (s->coreb_ok) {                   /* (its domain is up: the fault details can be read) */
                struct line l; l_init(&l); l_str(&l, "CORE B FAULT PC "); l_hex(&l, CB->fault_pc); l_str(&l, " CFSR ");
                l_hex(&l, CB->fault_cfsr); log_line(&l);
                fail("CORE B FAULT PC", CB->fault_pc);
                fail("CFSR", CB->fault_cfsr);
                coreb_restart("FAULT");
            } else {
                log_msg("CORE B FAULT WHILE IT IS DOWN: DROPPED");
            }
        }
        if (s->out_on) {
            play_poll();
            ring_data();
            if (rk_i2s1_status() & 2u) { if (!s->paused) s->i2s_underruns++; rk_i2s1_clear_underrun(); }
            underrun_look();
            if (!rk_dma_busy(DMA_CH)) { s->ring_stops++; s->out_on = 0; fail_msg("DMA RING STOPPED"); }
        }
        /* unmute once the play position reaches new audio: the stale frames and the silent lead pass muted */
        if (unmute_armed && s->out_on && !s->paused && (int32_t)(s->played - unmute_frame) >= 0) {
            unmute_armed = 0;
            dac_mute(s->muted);
        }
        if (turn && s->out_on && !s->paused && !s->card_out) turn_look();
        /* a new rate: once the old one has played out, re-clock and let core B go on */
        if (fmt_wait && (!s->out_on || (int32_t)(s->played - last_end_pcm) >= 0)) {
            fmt_wait = 0;
            phase(0x30);
            unmute_at_seg = 1;
            if (output_at(fmt_rate) == 0) unmute_new();
            phase(0x20);
        }
        card_poll();
        read_at_answer(0);
        /* core B alive? A call it did not answer: ask it once more, with a second to spare */
        if (coreb_suspect && s->coreb_ok) {
            struct coreb_rec x;
            uint32_t w[6] = { 1, 2, 3, 4, 5, 6 };
            coreb_suspect = 0;
            if (call_to(COREB_R_ECHO, w, &x, 1000u)) coreb_restart("NO ANSWER");
        }
        /* core B stuck: it has input but takes none and writes no audio for 2 s while the output runs (not while
           paused, held for a card or waiting to re-clock: then it is right to wait) */
        {
            static uint32_t st_in, st_pcm, st_ms;
            static int st_valid;
            /* CB-> only when core B is up: the control block is in its power domain */
            int owes = s->coreb_ok && s->out_on && !s->paused && !s->card_out && !fmt_wait && CB->in_rd != in_wr;
            if (!owes) {
                st_valid = 0;
            } else {
                uint32_t in = CB->in_rd, pc = CB->pcm_wr;
                if (!st_valid || in != st_in || pc != st_pcm) {
                    st_in = in;
                    st_pcm = pc;
                    st_ms = now_ms();
                    st_valid = 1;
                } else if (now_ms() - st_ms >= 2000u) {
                    st_valid = 0;
                    coreb_restart("STALLED");
                }
            }
        }
        /* a track given up on for read errors: once core B has taken all the input it was given and that audio has
           played out (however long that is: the track before may still be playing), on to the next track as a skip;
           none left: stop. If core B stops making progress for 2 s (no input taken, no PCM written), it waits for
           bytes that will not come: move on then. */
        if (read_fail_t >= 0 && !s->coreb_ok) read_fail_t = -1;
        if (read_fail_t >= 0 && (CB->in_rd != read_fail_in || CB->pcm_wr != read_fail_pcm)) {
            read_fail_in = CB->in_rd;
            read_fail_pcm = CB->pcm_wr;
            read_fail_ms = now_ms();
        }
        if (read_fail_t >= 0 && !s->card_out && !s->paused &&
            ((CB->in_rd == in_wr && (!s->out_on || (int32_t)(s->played - CB->pcm_wr) >= 0)) ||
             now_ms() - read_fail_ms >= 2000u)) {
            int t = read_fail_t;
            read_fail_t = -1;
            if (!go_on(t)) stop_streams();
        }
        /* the page's last track has played out and the next page was not loaded early: now, from its first track */
        if (page_move && !fd.active && !fmt_wait && !s->paused && !s->card_out && last_end_id == next_id &&
            (!s->out_on || (int32_t)(s->played - last_end_pcm) >= 0)) {
            int over = page_move == MOVE_END;
            page_move = 0;
            if (over) list_over();
            else (void)go_on(ntrk - 1);
        }
        if (s->coreb_ok && fd.active && in_wr - CB->in_rd >= COREB_IN_SIZE * 3u / 4u)
            early_chunk();                       /* with the input ring well filled */
        for (int k = 0; s->coreb_ok && !s->card_out && k < 4 && feed_step(); k++)
            read_at_answer(0);                   /* core B may be waiting on one: not behind four card reads */
#if CFG_PLAYER_DAC_ERRORS
        if (now_ms() - t_int >= 500u && dac_up) {
            uint8_t v;
            if (cs43198_read(&dac, CS43198_INT_STATUS2, &v) == 0) { s->int2_acc |= v; s->soak_int2 |= v; }
            t_int = now_ms();
        }
#endif
        volume_cmd();
        if (!s->card_out)
            commands();
        if (!s->card_out && s->paused && pause_t >= 0 && pause_t < ntrk)
            paused_facts(pause_t);
        if (fast_flac && !dsp_heavy && CB->hifi_fails) { dsp_heavy = 1; dsp_dirty = 1; }   /* in mid-song: the CPU from here */
        if (dsp_dirty && s->out_on)
            dsp_send(s->out_fs);
        look_next();
        numbers_settled();
        s->loops++;
        /* with the output off and no stream open there is nothing to feed or play: sleep until core B rings, a
           command comes, or the card needs a look (design review P5); otherwise the 2 ms poll the ring needs */
        if (!s->out_on && !fd.active && !fmt_wait && evq_t == evq_h) {
            uint32_t got;
            (void)k_wait(EV_MB0 | EV_CMD, IDLE_WAIT_MS * MS, &got);
        } else {
            /* playing: the DMA's block interrupt keeps the position fresh (pos_update), so the loop only feeds
               core B's input ring and watches: every 10 ms (it was 2: ap30emu, core A busy 13-26 % lower at 44.1 to
               192 kHz and DSD64, the audio sample-identical, the 192 kHz input ring's low point 4-9 KB lower: 46-48 KB
               of 64 left), woken at
               once by a read_at request (core B waits for each answer), a command or core B's events */
            uint32_t got;
            /* (inside a cover core B only skips, 64 KB in half a millisecond: 10 ms a turn was most of M-052's gap) */
            const struct tags_skip *sk = fd.active && !s->card_out ? feed_skip() : 0;
            int in_hole = sk && fd.fpos >= sk->off;
#if CFG_PLAYER_WAIT_MS > 10
            uint32_t ms = in_hole ? 1u : 10u;
            /* core B writes on when the loop rings it: after a quarter of what the PCM ring holds at the latest. The short
               wait where something is due at a frame, and where core B is served anyway */
            if (!in_hole && s->out_on && s->out_fs && !fmt_wait && !unmute_armed && !unmute_at_seg && !page_move && read_fail_t < 0) {
                uint32_t most = COREB_PCM_FRAMES / 4u * 1000u / s->out_fs;
                ms = most < 10u ? 10u : most < CFG_PLAYER_WAIT_MS ? most : CFG_PLAYER_WAIT_MS;
            }
            (void)k_wait(EV_RD | EV_CMD | EV_MB0, ms * MS, &got);
#else
            (void)k_wait(EV_RD | EV_CMD | EV_MB0, (in_hole ? 1u : 10u) * MS, &got);
#endif
        }
    }
}
