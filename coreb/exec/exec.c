/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B executive (specs architecture.md § 3.3-3.5, § 7.1-7.2).
 *
 * Runs on core B from HIGHRAM0, thread mode on the main stack, no kernel.
 * Start-up: zero bss, probe the core, check the ABI word core A wrote, start
 * the SysTick heartbeat (1 ms), enable the A->B doorbells (mailbox ch0 =
 * commands, IRQ 9; ch1 = input added / PCM played, IRQ 10), post READY. Then it
 * serves the command ring and runs the audio engine until core A stops it.
 *
 * Audio engine: core A loads codec modules into the slots (COREB_R_MODULE),
 * queues streams (COREB_R_OPEN) whose bytes it writes into the input ring, and
 * plays the PCM ring with DMAC1. The executive opens each stream with the
 * module for its format, decodes it in chunks, runs the DSP stages core A has
 * placed (COREB_R_DSP; none = the samples pass untouched) and packs them into
 * the PCM ring (24 of 32 bits,
 * MSB-aligned, stereo), and reports each stream's start (COREB_E_SEGMENT) and
 * end (COREB_E_END). A stream at the rate already playing follows the previous
 * one directly (gapless); a new rate stops the writer (COREB_E_FORMAT) until
 * core A has re-clocked the output (COREB_R_GO). FLUSH and SEEK abort a decode
 * or open call that waits for input, and run once it has returned.
 *
 * Any fault or unexpected exception writes the fault record, rings the urgent
 * doorbell (B->A ch2) and spins: recovery is core A's job (reset core B).
 *
 * Writes nothing outside HIGHRAM and the mailbox, except the test words core A
 * names for COREB_R_TEST_STORE (range-checked). Test commands (M3, M3b):
 * COREB_R_ECHO, _FAULT_TEST, _TEST_STORE, _NVIC, _LOAD.
 */
#include <stdint.h>
#include "config.h"
#include "armv7m.h"
#include "rknanod/grf.h"
#include "rknanod/mailbox.h"
#include "munix/coreb_proto.h"
#include "munix/coreb_module.h"

#define CTRL ((struct coreb_ctrl *)COREB_CTRL_ADDR)
#define IRQ_DOORBELL MBOX_IRQ(COREB_DB_CTRL)
#define IRQ_DATA MBOX_IRQ(COREB_DB_DATA)
#define PCM ((volatile uint32_t *)COREB_PCM_RING)
#define IN ((const volatile uint8_t *)COREB_IN_RING)
#define SCRATCH ((int32_t *)COREB_SCRATCH)      /* COREB_PCM_CHUNK stereo frames */

/* the data paths (input copy, PCM packing) are compiled for speed; the rest of the executive for size */
#if defined(__GNUC__) && !defined(__clang__)
#define HOT __attribute__((optimize("O2")))
#else
#define HOT
#endif

extern uint32_t __bss_start[], __bss_end[];

void exec_reset(void);
void exec_main(void);
void exec_fault(void);
void exec_systick(void);
void exec_doorbell(void);
void exec_data(void);

/* Core B's reset table (read at address 0 = HIGHRAM0). The reset entry uses
 * the low alias, as the stock core-B modules do; exec_reset then jumps to the
 * linked (0x0100xxxx) address, so all code runs there. */
#define V(f) ((uint32_t)(uintptr_t)&(f))
__attribute__((section(".vectors"), used))
const uint32_t exec_vectors[16 + 41] = {
    [0] = COREB_STACK_TOP,
    [1] = V(exec_reset) - COREB_EXEC_ADDR,
    [2 ... 14] = V(exec_fault),
    [15] = V(exec_systick),
    [16 ... 16 + IRQ_DOORBELL - 1] = V(exec_fault),
    [16 + IRQ_DOORBELL] = V(exec_doorbell),
    [16 + IRQ_DATA] = V(exec_data),
    [16 + IRQ_DATA + 1 ... 16 + 40] = V(exec_fault),
};

static uint32_t evt_seq;
#if CFG_COREB_EXEC_TEST_CMDS
static volatile uint32_t *load_p, *load_end, *load_start;   /* active memory load, 0 = none */
#endif

static void ring_core_a(unsigned ch)
{
    cpu_dsb();                                  /* ring and record stores first */
    MBOX_REG(MBOX_B2A_CMD(ch)) = ch;
    MBOX_REG(MBOX_B2A_DAT(ch)) = ++evt_seq;
}

static void post(uint32_t type, uint32_t seq, const uint32_t *w)
{
    struct coreb_rec r = { type, seq, { 0 } };
    for (unsigned i = 0; i < 6u; i++)
        r.w[i] = w ? w[i] : 0u;
    if (coreb_ring_push(&CTRL->evt, &r) != 0)
        CTRL->evt_dropped++;
    ring_core_a(COREB_DB_CTRL);
}

static void post6(uint32_t type, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f)
{
    uint32_t w[6] = { a, b, c, d, e, f };
    post(type, 0, w);
}

static void __attribute__((noreturn)) fatal(uint32_t why)
{
    CTRL->fault_valid = why;
    CTRL->state = COREB_ST_FAULT;
    ring_core_a(COREB_DB_URGENT);
    for (;;)
        __asm volatile("wfi");
}

/* ---- time ---------------------------------------------------------------------------------- */
static uint32_t systick_reload;
static uint32_t time_us(void)
{
    uint32_t ms, cvr;
    do {
        ms = CTRL->heartbeat;
        cvr = REG32(SYST_CVR);
    } while (ms != CTRL->heartbeat);
    if (!systick_reload)
        return ms * 1000u;
    /* reload <= 100 MHz / 1000, so the product stays below 2^32 */
    return ms * 1000u + (systick_reload - 1u - cvr) * 1000u / systick_reload;
}

/* ---- audio engine state ------------------------------------------------------------------- */
struct stream { uint32_t id, fmt, start, length, fpos0; };
struct slot { const struct coreb_module *m; uint32_t fmt[2]; };
static struct slot slots[COREB_SLOTS];

/* DSP stages (module ABI 1.4), run in stage order; `on` = configured and not an identity */
struct stage { const struct coreb_dsp *d; uint8_t on; };
static struct stage stages[COREB_DSP_STAGES];
static uint32_t dsp_on;                         /* bit per running stage: 0 = the samples go straight to the ring */

static void dsp_reset(void)
{
    for (unsigned i = 0; i < COREB_DSP_STAGES; i++)
        if (stages[i].d)
            stages[i].d->reset();
}

#define QN 4u
static struct stream q[QN];
static uint32_t qh, qt;                         /* queued streams: q[qt % QN] .. q[(qh - 1) % QN] */
static struct stream cur;
static int cur_valid;
static const struct coreb_module *cm;          /* module of the current stream */
static struct coreb_stream_info info;
static uint32_t out_rate;                       /* rate the output runs at, 0 = not started */
static enum { E_IDLE, E_WAIT_GO, E_RUN } est;
static uint32_t end_abs;                        /* input position where the current stream ends */
static uint32_t pos_ring, pos_file;             /* input position pos_ring holds stream byte pos_file */
static uint32_t seg_frame;                      /* stream frame of the next decoded frame */

static int in_read;                             /* inside svc_read / svc_skip */
static volatile int abort_req;                  /* a FLUSH / SEEK waits: return from module calls at once */
static struct coreb_rec deferred;
static int have_deferred;

static void process_cmds(void);
static void pcm_scrub(void);

/* sleep until a doorbell or an interrupt; the caller re-checks its condition. word: what core A changes when the wait is
   over, seen: its value from before the caller looked; 0 = only a command or the time ends it. Looked at again with
   interrupts held: a doorbell that came after the caller's look has been answered by then and wakes nobody */
static void doze(const volatile uint32_t *word, uint32_t seen)
{
    pcm_scrub();                                /* every wait keeps the played frames silent (M-014) */
    __asm volatile("cpsid i" ::: "memory");
    if (CTRL->cmd.head == CTRL->cmd.tail && (!word || *word == seen))
        __asm volatile("dsb\n\twfi" ::: "memory");              /* what was stored is out before the core sleeps */
    __asm volatile("cpsie i" ::: "memory");
}

/* ---- PCM ring ------------------------------------------------------------------------------- */
/* n frames of silence from position from: at most two straight runs (the wrap) */
static void pcm_zero(uint32_t from, uint32_t n)
{
    while (n) {
        uint32_t k = from & (COREB_PCM_FRAMES - 1u);
        uint32_t run = COREB_PCM_FRAMES - k < n ? COREB_PCM_FRAMES - k : n;
        volatile uint32_t *d = PCM + 2u * k, *e = d + 2u * run;
        while (d != e) {
            d[0] = 0;
            d[1] = 0;
            d += 2;
        }
        from += run;
        n -= run;
    }
}

/* M-014: when core B falls behind (a long open, read_at's waits), the DMA runs past pcm_wr over the ring and
   played what was there, audio one ring (8192 frames) old. Core B is the ring's only writer, so it zeroes each stretch
   as soon as core A reports it played: a slot holds silence until it is written for the coming lap, and running
   past pcm_wr plays silence. The scrub always catches up to the very pcm_rd that pcm_space() hands out room from, so
   it only ever zeroes slots of positions nobody has been given yet. */
static volatile uint32_t scrub_at;              /* frames before this position are zero (once played) */

/* the scrub itself; the SysTick handler runs it too (every 16 ms), so a module that computes for long without
   reaching the executive's waits still leaves silence behind the DMA; in thread mode it runs with interrupts off
   (pcm_scrub), so the two never move scrub_at at once. Safe against a pcm_put() in progress: it zeroes only slots of
   positions at or past scrub_at + N, and room was handed out only below that. */
static void pcm_scrub_now(void)
{
    uint32_t rd = CTRL->pcm_rd, d = rd - scrub_at;
    if (!d)
        return;
    if (d >= COREB_PCM_FRAMES) {                /* rd jumped (or went back), or a whole ring went by unscrubbed */
        uint32_t fill = CTRL->pcm_wr - rd;      /* keep only what is queued to play */
        if (fill > COREB_PCM_FRAMES)
            fill = 0;
        pcm_zero(rd + fill, COREB_PCM_FRAMES - fill);
    } else {
        pcm_zero(scrub_at, d);
    }
    scrub_at = rd;
}

static void pcm_scrub(void)
{
    __asm volatile("cpsid i" ::: "memory");
    pcm_scrub_now();
    __asm volatile("cpsie i" ::: "memory");
}

/* how far ahead of the DMA new data starts: 31 ms, so the first block of a stream (decoded whole before any of it
   is written) is ready before the DMA gets there. The player unmutes inside this silence (M-109): it counts on this
   length and on the first 64 frames after a flush being the only old ones */
static uint32_t pcm_lead(uint32_t rate)
{
    uint32_t l = rate / 32u;
    return l < COREB_PCM_LEAD ? COREB_PCM_LEAD : l > COREB_PCM_LEAD_MAX ? COREB_PCM_LEAD_MAX : l;
}

/* drop the queued PCM: new data starts a lead after the DMA, with silence in front of it (the first 64 frames
   after the read position keep old data; core A mutes the DAC around a flush). A seek takes the longest lead: the
   input ring starts empty and a module may decode a few frames before the target (the MP3 bit reservoir), so the
   first output comes later than at a stream start. */
static void pcm_flush_lead(uint32_t lead)
{
    uint32_t rd = CTRL->pcm_rd;
    pcm_zero(rd + 64u, lead - 64u);
    cpu_dsb();
    CTRL->pcm_wr = rd + lead;
    cpu_dsb();
}

static void pcm_flush(void)
{
    pcm_flush_lead(pcm_lead(out_rate));
}

static void post_segment(void);
static uint8_t fresh;                           /* nothing written yet since a start behind silence, or a seek */

/* frames that fit before the writer would reach the DMA; resyncs after an underrun */
static uint32_t pcm_space(void)
{
    pcm_scrub();                                /* (M-014) before any room behind the DMA is handed out */
    uint32_t wr = CTRL->pcm_wr, rd = scrub_at;
    if ((int32_t)(wr - rd) < 0) {
        pcm_flush();
        if (est == E_RUN) {                     /* decoding fell behind; idle or draining, it is just silence */
            if (!fresh) CTRL->pcm_resyncs++;    /* (before the first frames only the silence of the lead has run out) */
            /* core A maps stream frames to ring positions by the last segment: the next frame (seg_frame) now
               lands at the new pcm_wr, so it starts a new one (M-018: else the play head runs ahead by the jump) */
            post_segment();
        }
        wr = CTRL->pcm_wr;
    }
    uint32_t fill = wr - rd;
    return fill >= COREB_PCM_FRAMES ? 0u : COREB_PCM_FRAMES - 1u - fill;
}

/* n frames into the ring at pcm_wr: 24 of 32 bits, stereo words; at most two contiguous runs (the wrap) */
static HOT void pcm_put(const int32_t *s, uint32_t n, unsigned ch)
{
    /* a decode() slow enough for the DMA to pass pcm_wr meanwhile: resync before writing (pcm_space moves pcm_wr a
       lead ahead of the DMA), so the chunk plays a lead late, not one ring late behind the scrub (M-014) */
    if ((int32_t)(CTRL->pcm_wr - CTRL->pcm_rd) < 0)
        (void)pcm_space();
    uint32_t wr = CTRL->pcm_wr;
    while (n) {
        uint32_t k = wr & (COREB_PCM_FRAMES - 1u);
        uint32_t run = COREB_PCM_FRAMES - k < n ? COREB_PCM_FRAMES - k : n;
        /* plain stores: the DSB below orders them before the index (only core A's DMA reads them) */
        uint32_t *d = (uint32_t *)(uintptr_t)(COREB_PCM_RING + 8u * k);
        if (ch == 2u) {
            uint32_t i = 0;
            for (; i + 2u <= run; i += 2u) {
                d[0] = (uint32_t)s[0] & 0xFFFFFF00u;
                d[1] = (uint32_t)s[1] & 0xFFFFFF00u;
                d[2] = (uint32_t)s[2] & 0xFFFFFF00u;
                d[3] = (uint32_t)s[3] & 0xFFFFFF00u;
                d += 4;
                s += 4;
            }
            for (; i < run; i++) {
                d[0] = (uint32_t)s[0] & 0xFFFFFF00u;
                d[1] = (uint32_t)s[1] & 0xFFFFFF00u;
                d += 2;
                s += 2;
            }
        } else {
            for (uint32_t i = 0; i < run; i++) {
                uint32_t v = (uint32_t)s[i] & 0xFFFFFF00u;
                d[0] = v;
                d[1] = v;
                d += 2;
            }
            s += run;
        }
        wr += run;
        n -= run;
    }
    cpu_dsb();                                  /* samples before the index */
    CTRL->pcm_wr = wr;
    cpu_dsb();
}

/* ---- services to modules ---------------------------------------------------------------------- */
static uint32_t in_avail(void)
{
    /* counted from in_rd, which never passes the stream's end (in_take): a stream may be up to 4 GiB long */
    uint32_t rd = CTRL->in_rd, a = CTRL->in_wr - rd, left = end_abs - rd;
    if (a > COREB_IN_SIZE)
        return 0;                               /* core A's index is never trusted */
    return a < left ? a : left;
}

/* byte copy at memory speed: whole words through unaligned loads (Cortex-M3 allows them on normal memory) */
static HOT void copy_bytes(uint8_t *d, const volatile uint8_t *s, uint32_t n)
{
    while (n && ((uintptr_t)d & 3u)) {
        *d++ = *s++;
        n--;
    }
    uint32_t *dw = (uint32_t *)d;
    const uint8_t *sp = (const uint8_t *)(uintptr_t)s;
    for (; n >= 16u; n -= 16u, sp += 16, dw += 4) {
        uint32_t a, b, c, e;
        __builtin_memcpy(&a, sp, 4);
        __builtin_memcpy(&b, sp + 4, 4);
        __builtin_memcpy(&c, sp + 8, 4);
        __builtin_memcpy(&e, sp + 12, 4);
        dw[0] = a;
        dw[1] = b;
        dw[2] = c;
        dw[3] = e;
    }
    for (; n >= 4u; n -= 4u, sp += 4, dw++)
        __builtin_memcpy(dw, sp, 4);
    d = (uint8_t *)dw;
    while (n--)
        *d++ = *sp++;
}

static uint32_t wait_us;                        /* of the decode() running: how long it waited for input */

static uint32_t in_take(uint8_t *dst, uint32_t n)
{
    int waited = 0;
    uint32_t got = 0;
    in_read = 1;
    while (got < n && !abort_req) {
        uint32_t wr = CTRL->in_wr;              /* before the look (doze) */
        uint32_t a = in_avail();
        if (a) {
            uint32_t k = n - got < a ? n - got : a;
            uint32_t rd = CTRL->in_rd;
            if (dst) {
                uint32_t at = rd & (COREB_IN_SIZE - 1u);
                uint32_t first = COREB_IN_SIZE - at < k ? COREB_IN_SIZE - at : k;
                copy_bytes(dst + got, IN + at, first);
                if (first < k)
                    copy_bytes(dst + got + first, IN, k - first);
            }
            cpu_dsb();                          /* bytes read before the index frees them */
            CTRL->in_rd = rd + k;
            got += k;
            continue;
        }
        if (CTRL->in_rd == end_abs)
            break;                              /* end of the stream */
        if (!waited) {
            CTRL->in_waits++;
            waited = 1;
        }
        uint32_t t0 = time_us();
        process_cmds();
        if (!abort_req)
            doze(&CTRL->in_wr, wr);
        wait_us += time_us() - t0;
    }
    in_read = 0;
    return got;
}

static uint32_t svc_read(void *dst, uint32_t n) { return in_take((uint8_t *)dst, n); }
static uint32_t svc_skip(uint32_t n) { return in_take(0, n); }
static uint32_t svc_pos(void) { return pos_file + (CTRL->in_rd - pos_ring); }
static void svc_log(const char *s) { (void)s; }    /* the log ring comes later */
static uint32_t svc_size(void) { return cur.fpos0 + cur.length; }

/* 1.2: the HIFIACC filter (hifi.c) and the accelerator experiment counters (design_review A3) */
uint32_t exec_time_us(void) { return time_us(); }
int exec_hifi_lpc(int32_t *s, uint32_t n, const int32_t *qlp, unsigned order, unsigned shift);
int exec_hifi_broken(void);
static uint32_t data_slot(void);
static int own(uint32_t at, uint32_t n);
static int svc_hifi_lpc(int32_t *s, uint32_t n, const int32_t *qlp, unsigned order, unsigned shift)
{
    if (CTRL->accel_mode == COREB_ACC_CPU)
        return HIFI_REFUSED;
    if (n > 65535u || !own((uint32_t)(uintptr_t)s, 4u * n))      /* the DMA writes the samples */
        return HIFI_REFUSED;
    uint32_t t0 = time_us();
    int r = exec_hifi_lpc(s, n, qlp, order, shift);
    if (r == 0) {
        CTRL->hifi_calls++;
        CTRL->hifi_us_sum += time_us() - t0;
    } else if (r == HIFI_LOST) {
        CTRL->hifi_fails++;
    }
    return r;
}
static uint32_t svc_accel(uint32_t what, uint32_t arg)
{
    switch (what) {
    case COREB_ACC_MODE: return exec_hifi_broken() ? COREB_ACC_CPU : CTRL->accel_mode;
    case COREB_ACC_VERIFIED: CTRL->acc_verified += arg; return 0;
    case COREB_ACC_MISMATCH: CTRL->acc_mismatch += arg; return 0;
    case COREB_ACC_CPU_US: CTRL->acc_cpu_us += arg; return 0;
    default: return 0;
    }
}
/* gapless continuation (module ABI 1.3): set when a stream's decode() ended it, cleared by anything that puts a gap
 * or a cut between two streams (flush, seek, an error, silence written while idle, a different module) */
static int chain_ok;
static const struct coreb_module *chain_cm;
static uint32_t cont_now;
static uint32_t svc_continues(void) { return cont_now; }

/* read_at (module ABI 1.5, protocol 3.1): the module's data slot bounds dst; only inside open() / seek() */
static int at_ok;                               /* inside cm->open() or cm->seek() */
static uint32_t at_lo, at_hi;                   /* that module's data slot */
/* n bytes at `at`, whole words, lie in the running module's own memory: in its data slot, or in its code slot, where the
   FLAC module keeps its second channel behind the code. (How long the code is, is known to core A alone) */
static int own(uint32_t at, uint32_t n)
{
    for (unsigned i = 0; !(at & 3u) && i < COREB_SLOTS; i++)
        if (cm && slots[i].m == cm)
            return (n <= COREB_DATA_SIZE && at - COREB_DATA_SLOT(i) <= COREB_DATA_SIZE - n) ||
                   (n <= COREB_CODE_SIZE(i) && at - COREB_CODE_SLOT(i) <= COREB_CODE_SIZE(i) - n);
    return 0;
}
/* the running module's data slot, 0: none runs */
static uint32_t data_slot(void)
{
    for (unsigned i = 0; i < COREB_SLOTS; i++)
        if (cm && slots[i].m == cm)
            return COREB_DATA_SLOT(i);
    return 0;
}
static void at_begin(void)
{
    at_lo = data_slot();
    at_hi = at_lo ? at_lo + COREB_DATA_SIZE : 0;
    at_ok = at_hi != 0;
}
static uint32_t svc_read_at(uint32_t off, void *dst, uint32_t n)
{
    uint32_t d = (uint32_t)(uintptr_t)dst;
    if (!at_ok || !CTRL->rd_ok || abort_req || !n || n > COREB_DATA_SIZE || d < at_lo || d > at_hi - n)
        return 0;
    CTRL->rd_id = cur.id;
    CTRL->rd_off = off;
    CTRL->rd_dst = d;
    CTRL->rd_n = n;
    COREB_DMB();
    uint32_t req = CTRL->rd_req + 1u;
    CTRL->rd_req = req;
    ring_core_a(COREB_DB_DATA);
    while (CTRL->rd_done != req) {              /* core A always answers (a flush answers 0 first) */
        process_cmds();
        uint32_t done = CTRL->rd_done;
        if (done != req)
            doze(&CTRL->rd_done, done);
    }
    COREB_DMB();                                /* the bytes before rd_got */
    uint32_t got = CTRL->rd_got;
    return got < n ? got : n;
}

static const struct coreb_svc svc = { COREB_MOD_ABI, svc_read, svc_skip, svc_pos, svc_log, time_us, svc_size,
                                      svc_hifi_lpc, svc_accel, svc_continues, svc_read_at };

/* ---- streams -------------------------------------------------------------------------------- */
static const struct coreb_module *module_for(uint32_t fmt)
{
    for (unsigned i = 0; i < COREB_SLOTS; i++)
        if (slots[i].m && (slots[i].fmt[0] == fmt || slots[i].fmt[1] == fmt))
            return slots[i].m;
    return 0;
}

static void end_stream(int status)
{
    chain_ok = 0;                               /* decode_step sets it again for a natural end */
    post6(COREB_E_END, cur.id, (uint32_t)status, CTRL->pcm_wr, CTRL->in_rd, 0, 0);
    if (cm && cm->close)
        cm->close();
    cur_valid = 0;
    cm = 0;
    est = E_IDLE;
}

static void post_segment(void)
{
    post6(COREB_E_SEGMENT, cur.id, CTRL->pcm_wr, seg_frame, info.frames_lo, info.frames_hi,
          COREB_SEG_FORMAT(info.rate, info.channels, info.bits));
}

/* take the next queued stream: wait for its first byte, open it with its module */
static void start_stream(void)
{
    cur = q[qt % QN];
    qt++;
    cur_valid = 1;
    cm = 0;
    /* its bytes start at cur.start: wait until core A has written that far, then skip what is left before it */
    for (uint32_t wr; (int32_t)((wr = CTRL->in_wr) - cur.start) < 0 && !abort_req;) {
        process_cmds();
        if (!abort_req)
            doze(&CTRL->in_wr, wr);
    }
    if (abort_req)
        return;
    if ((int32_t)(cur.start - CTRL->in_rd) < 0) {
        end_stream(COREB_DEC_ECORRUPT);         /* overlaps the previous stream: core A's bookkeeping is off */
        return;
    }
    CTRL->in_rd = cur.start;
    end_abs = cur.start + cur.length;
    pos_ring = cur.start;
    pos_file = cur.fpos0;
    seg_frame = 0;
    cm = module_for(cur.fmt);
    if (!cm) {
        end_stream(COREB_DEC_EFORMAT);
        return;
    }
    for (unsigned i = 0; i < sizeof info / 4u; i++)
        ((uint32_t *)&info)[i] = 0;
    cont_now = chain_ok && chain_cm == cm ? 1u : 0u;
    chain_ok = 0;
    at_begin();
    int r = cm->open(&svc, &info);
    at_ok = 0;
    cont_now = 0;
    if (abort_req)
        return;
    if (r < 0) {
        end_stream(r);
        return;
    }
    if (!info.rate || info.channels < 1u || info.channels > 2u) {
        end_stream(COREB_DEC_EFORMAT);
        return;
    }
    if (info.rate != out_rate) {
        est = E_WAIT_GO;                        /* idle_step keeps silence behind the old rate's last frame */
        post6(COREB_E_FORMAT, cur.id, info.rate, info.channels, info.bits, 0, 0);
        return;
    }
    est = E_RUN;
    post_segment();                             /* same rate: right behind the previous stream */
}

static void decode_step(void)
{
    uint32_t space = pcm_space();
    if (space < COREB_PCM_CHUNK) {
        doze(0, 0);
        return;
    }
    wait_us = 0;
    uint32_t t0 = time_us();
    int n = cm->decode(SCRATCH, COREB_PCM_CHUNK);
    uint32_t dt = time_us() - t0;
    if (abort_req)
        return;                                 /* a FLUSH / SEEK waits; what was decoded is dropped */
    if (dt > CTRL->dec_us_max)
        CTRL->dec_us_max = dt;
    CTRL->dec_us_sum += dt;
    if (n > 0) {
        if ((uint32_t)n > COREB_PCM_CHUNK)
            n = COREB_PCM_CHUNK;                /* a module never returns more; if it does, keep the ring sane */
        if (dsp_on) {
            uint32_t t1 = time_us();
            for (unsigned i = 0; i < COREB_DSP_STAGES; i++)
                if (stages[i].on)
                    stages[i].d->run(SCRATCH, (uint32_t)n, info.channels);
            CTRL->dsp_us_sum += time_us() - t1;
        }
        if (fresh) {
            /* the first audio after a start or seek: the lead's silence went by while it was read and decoded, and a
               seek may leave only the end of a block, shorter than the next one takes (a FLAC at 192 kHz: 11 ms and
               12 ms): the lead again from here (M-046) */
            fresh = 0;
            pcm_scrub();                        /* first: the scrub is as late as decode() was long, and the lead would
                                                   reach into slots it has yet to zero (M-199) */
            uint32_t have = CTRL->pcm_wr - CTRL->pcm_rd, want = pcm_lead(out_rate);
            /* a slow block (8192 frames of loud 24-bit FLAC: 40 ms and more): what this one took without its waits for
               input, and a quarter */
            uint32_t us = dt - wait_us, slow = (us > 100000u ? 100000u : us) * (out_rate / 100u) / 8000u;
            if (slow > want) want = slow > COREB_PCM_LEAD_MAX ? COREB_PCM_LEAD_MAX : slow;
            if (have < want) {
                pcm_zero(CTRL->pcm_wr, want - have);
                cpu_dsb();
                CTRL->pcm_wr += want - have;
                cpu_dsb();
                post_segment();
            }
        }
        pcm_put(SCRATCH, (uint32_t)n, info.channels);
        CTRL->dec_frames += (uint32_t)n;
        seg_frame += (uint32_t)n;
        return;
    }
    const struct coreb_module *m = cm;
    end_stream(n);
    if (n == COREB_DEC_END) {                   /* decoded to its end: the next queued stream may continue it */
        chain_ok = 1;
        chain_cm = m;
    }
}

/* idle, or waiting for core A to re-clock, with the output running: keep a little silence ahead of the DMA (in the
   free part of the ring only), never the whole ring, so the next stream starts soon after it is queued and the DMA
   never plays stale frames past the last one */
static void idle_step(void)
{
    if (out_rate && (est == E_IDLE || est == E_WAIT_GO)) {
        uint32_t space = pcm_space();
        uint32_t fill = COREB_PCM_FRAMES - 1u - space;
        if (fill < 2u * COREB_PCM_LEAD) {
            uint32_t n = 2u * COREB_PCM_LEAD - fill;
            chain_ok = 0;                       /* silence between two streams: no longer a gapless join */
            pcm_zero(CTRL->pcm_wr, n);
            cpu_dsb();
            CTRL->pcm_wr += n;
            cpu_dsb();
        }
    }
    doze(0, 0);
}

static void do_flush(uint32_t seq)
{
    chain_ok = 0;                               /* also when idle after a natural end: what follows is a cut */
    qt = qh;
    if (cur_valid)
        end_stream(0);                          /* reported as ended; core A ignores it after its FLUSH */
    CTRL->in_rd = CTRL->in_wr;
    est = E_IDLE;
    if (out_rate)
        pcm_flush();
    dsp_reset();                                /* the dropped audio's tail must not ring into the next */
    uint32_t w[6] = { CTRL->in_rd, CTRL->pcm_wr, 0, 0, 0, 0 };
    post(COREB_R_FLUSH, seq, w);
}

static void do_seek(uint32_t seq, uint32_t frame)
{
    uint32_t w[6] = { 0, 0, 0, 0, 0, 0 };
    if (!cur_valid || !cm || !cm->seek || est != E_RUN) {
        w[3] = (uint32_t)COREB_DEC_EFORMAT;
        post(COREB_R_SEEK, seq, w);
        return;
    }
    uint32_t bp = 0, actual = 0;
    at_begin();
    int r = cm->seek(frame, &bp, &actual);
    at_ok = 0;
    CTRL->in_rd = CTRL->in_wr;
    if (r < 0) {
        w[3] = (uint32_t)r;
        post(COREB_R_SEEK, seq, w);
        end_stream(r);
        return;
    }
    if (bp > svc_size()) bp = svc_size();        /* a damaged file can lead a module past the end */
    pos_ring = CTRL->in_rd;
    pos_file = bp;
    end_abs = pos_ring + (cur.fpos0 + cur.length - bp);
    seg_frame = actual;
    if (out_rate)
        pcm_flush_lead(COREB_PCM_LEAD_MAX);
    fresh = 1;
    dsp_reset();
    w[0] = bp;
    w[1] = actual;
    w[2] = CTRL->in_rd;
    post(COREB_R_SEEK, seq, w);
    post_segment();
}

/* ---- commands ------------------------------------------------------------------------------- */
#if CFG_COREB_EXEC_TIME_ROWS
#define TB(n) uint32_t n(uint32_t a, uint32_t iters, uint32_t timer, uint32_t b)
TB(tb_nop); TB(tb_smull); TB(tb_smlal); TB(tb_addw_lsl); TB(tb_addw); TB(tb_wb_ldr); TB(tb_ldr_wb); TB(tb_wb_nop);
TB(tb_adds_dep); TB(tb_adds_ind);
#endif
#if CFG_COREB_EXEC_TEST_CMDS
uint32_t tl_ldr(uint32_t addr, uint32_t iters, uint32_t timer);
uint32_t tl_str(uint32_t addr, uint32_t iters, uint32_t timer);
uint32_t tl_nop(uint32_t addr, uint32_t iters, uint32_t timer);

static int test_addr_ok(uint32_t a)
{
    if (a & 3u)
        return 0;
    if (a >= 0x03000000u && a < 0x030A0000u)                    /* SYSRAM0/1, PMU-SRAM */
        return 1;
    return a >= COREB_CTRL_ADDR && a < COREB_CTRL_ADDR + 0x1000u; /* control block */
}
#endif

static void handle_module(const struct coreb_rec *r)
{
    uint32_t w[6] = { 0 };
    uint32_t s = r->w[0], a = r->w[1];
    w[0] = s;
    if (s >= COREB_SLOTS) {
        w[1] = 1;
    } else if (cm && cm == slots[s].m) {
        w[1] = 2;                               /* in use: flush first */
    } else if (!a) {
        slots[s].m = 0;
    } else if ((a & 3u) || a < COREB_CODE_SLOT(s) ||
               a + sizeof(struct coreb_module) > COREB_CODE_SLOT(s) + COREB_CODE_SIZE(s)) {
        w[1] = 3;
    } else {
        const struct coreb_module *m = (const struct coreb_module *)(uintptr_t)a;
        if (m->magic != COREB_MOD_MAGIC || (m->abi >> 16) != (COREB_MOD_ABI >> 16) || !m->open || !m->decode) {
            w[1] = 4;
        } else {
            slots[s].m = m;
            slots[s].fmt[0] = r->w[2];
            slots[s].fmt[1] = r->w[3];
            w[2] = r->w[2];
            w[3] = r->w[3];
        }
    }
    post(COREB_R_MODULE, r->seq, w);
}

static void handle_dsp(const struct coreb_rec *r)
{
    uint32_t w[6] = { 0 };
    uint32_t k = r->w[1];
    if (k >= COREB_DSP_STAGES) {
        w[0] = COREB_DSP_EARG;
    } else if (r->w[0] == COREB_DSP_SET) {
        uint32_t a = r->w[2];
        const struct coreb_dsp *d = (const struct coreb_dsp *)(uintptr_t)a;
        if (!a) {
            stages[k].d = 0;
            stages[k].on = 0;
        } else if ((a & 3u) || a < COREB_DSP_CODE || a + sizeof *d > COREB_DSP_CODE + COREB_DSP_CODE_SIZE) {
            w[0] = COREB_DSP_EADDR;
        } else if (d->magic != COREB_DSP_MAGIC || (d->abi >> 16) != (COREB_MOD_ABI >> 16) || !d->configure ||
                   !d->run || !d->reset) {
            w[0] = COREB_DSP_EMAGIC;
        } else {
            stages[k].d = d;
            stages[k].on = 0;                   /* runs once configured */
            d->reset();
            w[1] = d->id;
        }
    } else if (r->w[0] == COREB_DSP_CONFIG) {
        if (!stages[k].d) {
            w[0] = COREB_DSP_EEMPTY;
        } else if (r->w[2] > COREB_DSP_PARAM_MAX || r->w[4] < 1u || r->w[4] > 2u) {
            w[0] = COREB_DSP_EARG;
        } else {
            int c = stages[k].d->configure((const void *)(uintptr_t)COREB_DSP_PARAM, r->w[2], r->w[3], r->w[4]);
            if (c == 0)
                stages[k].on = 1;
            else if (c == COREB_DSP_IDENTITY)
                stages[k].on = 0;
            w[1] = (uint32_t)c;
        }
    } else {
        w[0] = COREB_DSP_EARG;
    }
    dsp_on = 0;
    for (unsigned i = 0; i < COREB_DSP_STAGES; i++)
        if (stages[i].on)
            dsp_on |= 1u << i;
    post(COREB_R_DSP, r->seq, w);
}

static void handle(const struct coreb_rec *r)
{
    uint32_t w[6] = { 0 };
    switch (r->type) {
    case COREB_R_ECHO:
        for (unsigned i = 0; i < 6u; i++)
            w[i] = r->w[i] + 1u;
        post(COREB_R_ECHO, r->seq, w);
        return;
#if CFG_COREB_EXEC_TEST_CMDS
    case COREB_R_FAULT_TEST:
        __asm volatile("udf #0x4d");            /* UsageFault (undefined instruction) */
        return;
    case COREB_R_TEST_STORE:
        if (r->w[0] < COREB_TEST_WORDS && test_addr_ok(CTRL->test_addr[r->w[0]])) {
            REG32(CTRL->test_addr[r->w[0]]) = r->w[1];
            cpu_dsb();
            w[0] = r->w[0];
            post(COREB_R_TEST_STORE, r->seq, w);
            return;
        }
        break;
    case COREB_R_NVIC:
        switch (r->w[0]) {
        case COREB_NVIC_CLEAR:
            w[0] = REG32(NVIC_ISPR(0));
            w[1] = REG32(NVIC_ISPR(1));
            REG32(NVIC_ICPR(0)) = 0xFFFFFFFFu;
            REG32(NVIC_ICPR(1)) = 0xFFFFFFFFu;
            cpu_dsb();
            post(COREB_R_NVIC, r->seq, w);
            return;
        case COREB_NVIC_READ:
            w[0] = REG32(NVIC_ISPR(0));
            w[1] = REG32(NVIC_ISPR(1));
            w[2] = REG32(NVIC_ISER(0));
            w[3] = REG32(NVIC_ISER(1));
            w[4] = MBOX_REG(MBOX_A2B_STATUS);
            post(COREB_R_NVIC, r->seq, w);
            return;
        case COREB_NVIC_A2B_INTEN: {
            /* spare channels for the routing probe; the command and data doorbells stay on */
            uint32_t keep = (1u << COREB_DB_CTRL) | (1u << COREB_DB_DATA);
            MBOX_REG(MBOX_A2B_STATUS) = 0xFu & ~keep;
            MBOX_REG(MBOX_A2B_INTEN) = (r->w[1] & 0xFu) | keep;
            cpu_dsb();
            w[0] = MBOX_REG(MBOX_A2B_INTEN);
            post(COREB_R_NVIC, r->seq, w);
            return;
        }
        case COREB_NVIC_B2A_RING:
            if (r->w[1] < 4u && r->w[1] != COREB_DB_CTRL && r->w[1] != COREB_DB_URGENT) {
                cpu_dsb();
                MBOX_REG(MBOX_B2A_CMD(r->w[1])) = r->w[1];
                MBOX_REG(MBOX_B2A_DAT(r->w[1])) = ++evt_seq;
                w[0] = r->w[1];
                post(COREB_R_NVIC, r->seq, w);
                return;
            }
            break;
        default:
            break;
        }
        break;
    case COREB_R_LOAD: {
        uint32_t a = r->w[0], n = r->w[1];
        if (!n) {
            load_p = load_end = load_start = 0;
            post(COREB_R_LOAD, r->seq, w);
            return;
        }
        if (!(a & 3u) && !(n & 3u) && a >= COREB_LOAD_MIN && n <= COREB_LOAD_END - a) {
            load_start = load_p = (volatile uint32_t *)(uintptr_t)a;
            load_end = (volatile uint32_t *)(uintptr_t)(a + n);
            w[0] = a;
            w[1] = n;
            post(COREB_R_LOAD, r->seq, w);
            return;
        }
        break;
    }
    case COREB_R_TIME: {
        uint32_t k = r->w[0], a = r->w[1], n = r->w[2];
#if CFG_COREB_EXEC_TIME_ROWS
        if (k >= COREB_TIME_SMULL && k < COREB_TIME_KINDS) {
            static uint32_t (*const rows[])(uint32_t, uint32_t, uint32_t, uint32_t) = {
                tb_smull, tb_smlal, tb_addw_lsl, tb_addw, tb_wb_ldr, tb_ldr_wb, tb_wb_nop, tb_adds_dep, tb_adds_ind };
            uint32_t b = r->w[3];
            int walk = k >= COREB_TIME_WB_LDR && k <= COREB_TIME_ADDS_DEP;   /* a walks 4 x n bytes */
            int ok = n >= 8u && n <= 65536u && !(n & 7u) &&
                     (!walk || (test_addr_ok(a) && test_addr_ok(a + 4u * n + 4u))) &&
                     (k != COREB_TIME_ADDS_IND || test_addr_ok(a)) &&
                     ((k != COREB_TIME_WB_LDR && k != COREB_TIME_LDR_WB) || test_addr_ok(b));
            if (!ok)
                break;
            w[0] = rows[k - COREB_TIME_SMULL](a, n / 8u, COREB_TIME_TIMER, b);
            w[1] = tb_nop(a, n / 8u, COREB_TIME_TIMER, b);
            w[2] = CTRL->core_b_hz;
            post(COREB_R_TIME, r->seq, w);
            return;
        }
#endif
        int ok = (test_addr_ok(a) || a == COREB_TIME_UART_SCR || (a == COREB_TIME_TIMER && k == COREB_TIME_LDR)) &&
                 k <= COREB_TIME_STR && n >= 8u && n <= 65536u && !(n & 7u);
        if (!ok)
            break;
        w[0] = (k == COREB_TIME_LDR ? tl_ldr : tl_str)(a, n / 8u, COREB_TIME_TIMER);
        w[1] = tl_nop(a, n / 8u, COREB_TIME_TIMER);
        w[2] = CTRL->core_b_hz;
        post(COREB_R_TIME, r->seq, w);
        return;
    }
#endif
    case COREB_R_MODULE:
        handle_module(r);
        return;
    case COREB_R_OPEN:
        if (qh - qt >= QN)
            break;                              /* queue full: COREB_R_ERROR */
        q[qh % QN] = (struct stream){ r->w[0], r->w[1], r->w[2], r->w[3], r->w[4] };
        qh++;
        return;                                 /* no reply: the stream's events follow */
    case COREB_R_DSP:
        handle_dsp(r);
        return;
    case COREB_R_UNQUEUE:                       /* (start_stream() takes a stream out before it waits for its bytes) */
        w[0] = qh != qt && q[(qh - 1u) % QN].id == r->w[0];
        qh -= w[0];
        post(COREB_R_UNQUEUE, r->seq, w);
        return;
    case COREB_R_SKIP:
        if (est == E_WAIT_GO && cur_valid) {
            end_stream(COREB_DEC_EFORMAT);      /* no reply: the END event is the answer */
            return;
        }
        break;
    case COREB_R_GO:
        if (est == E_WAIT_GO && cur_valid) {
            uint32_t base = r->w[0];
            __asm volatile("cpsid i" ::: "memory");
            CTRL->pcm_rd = base;                /* the DMA restarted at frame base (ring index base % N) */
            scrub_at = base;                    /* (core A zeroed the ring) */
            __asm volatile("cpsie i" ::: "memory");
            CTRL->pcm_wr = base + pcm_lead(info.rate);   /* core A zeroed the ring before it started the DMA */
            out_rate = info.rate;
            est = E_RUN;
            fresh = 1;
            post_segment();
            return;
        }
        break;
    default:
        break;
    }
    w[0] = r->type;
    post(COREB_R_ERROR, r->seq, w);
}

/* FLUSH and SEEK throw away what the current module call works on: they run once it has returned */
static void process_cmds(void)
{
    struct coreb_rec r;
    int n = 0;
    while (!have_deferred && (n = coreb_ring_pop(&CTRL->cmd, &r)) == 1) {
        if (r.type == COREB_R_FLUSH || r.type == COREB_R_SEEK) {
            deferred = r;
            have_deferred = 1;
            abort_req = 1;
            break;
        }
        handle(&r);
    }
    if (n < 0)
        fatal(2);                               /* core A's index is corrupt */
}

static void run_deferred(void)
{
    have_deferred = 0;
    abort_req = 0;
    if (deferred.type == COREB_R_FLUSH)
        do_flush(deferred.seq);
    else
        do_seek(deferred.seq, deferred.w[0]);
}

/* ---- start-up and main loop ----------------------------------------------------------------- */
__attribute__((naked, used)) void exec_reset(void)
{
    __asm volatile("ldr r0, =exec_main\n\tbx r0\n\t.ltorg\n");
}

void __attribute__((noreturn, used)) exec_main(void)
{
    struct coreb_ctrl *c = CTRL;
    c->t_reset = REG32(COREB_TIME_TIMER);       /* first: the start-up split (T10) */
    for (uint32_t *p = __bss_start; p < __bss_end; p++)
        *p = 0;
    REG32(SCB_VTOR) = COREB_EXEC_ADDR;
    REG32(SCB_SHCSR) = SHCSR_MEMFAULTENA | SHCSR_BUSFAULTENA | SHCSR_USGFAULTENA;
    cpu_dsb();
    cpu_isb();

    c->probe_cpuid = REG32(SCB_CPUID);
    c->probe_mpu_type = REG32(MPU_TYPE);
    c->probe_ictr = REG32(SCS_ICTR);
    c->probe_cpu_id = GRF_REG(GRF_CPU_ID);

    if (c->magic != COREB_MAGIC || (c->abi >> 16) != (COREB_ABI >> 16)) {
        c->state = COREB_ST_BAD_ABI;
        ring_core_a(COREB_DB_URGENT);
        for (;;)
            __asm volatile("wfi");
    }

    /* heartbeat: 1 ms SysTick from the processor clock core A reported */
    uint32_t reload = c->core_b_hz / 1000u;
    if (reload >= 2u && reload <= 0x01000000u) {
        systick_reload = reload;
        REG32(SYST_RVR) = reload - 1u;
        REG32(SYST_CVR) = 0;
        REG32(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE;
    }

    /* doorbells from core A: core B owns A2B_INTEN (core A owns B2A_INTEN) */
    uint32_t bells = (1u << COREB_DB_CTRL) | (1u << COREB_DB_DATA);
    MBOX_REG(MBOX_A2B_STATUS) = bells;
    MBOX_REG(MBOX_A2B_INTEN) |= bells;
    REG32(NVIC_ICPR(0)) = (1u << IRQ_DOORBELL) | (1u << IRQ_DATA);
    REG32(NVIC_ISER(0)) = (1u << IRQ_DOORBELL) | (1u << IRQ_DATA);

    c->t_ready = REG32(COREB_TIME_TIMER);
    scrub_at = c->pcm_rd;                       /* (M-014) nothing played yet to clear */
    c->state = COREB_ST_READY;
    uint32_t w[6] = { COREB_ABI, c->probe_cpuid, c->probe_mpu_type, c->probe_ictr,
                      c->probe_cpu_id, COREB_MOD_ABI };
    post(COREB_R_READY, 0, w);

    for (;;) {
        process_cmds();
        if (have_deferred) {
            run_deferred();
            continue;
        }
#if CFG_COREB_EXEC_TEST_CMDS
        if (load_p) {                           /* memory load (M3b): 1 KiB, then look at the ring again */
            volatile uint32_t *p = load_p, *e = p + 256;
            if (e > load_end)
                e = load_end;
            for (; p < e; p++)
                *p = *p + 1u;
            if (p >= load_end) {
                p = load_start;
                c->load_passes++;
            }
            load_p = p;
            continue;
        }
#endif
        if (est == E_RUN) {
            decode_step();
            continue;
        }
        if (est == E_IDLE && qh != qt) {
            start_stream();
            continue;
        }
        idle_step();
    }
}

void __attribute__((used)) exec_systick(void)
{
    uint32_t ms = ++CTRL->heartbeat;
    if ((ms & 15u) == 0)
        pcm_scrub_now();                        /* M-014: also while a module computes for long (above) */
}

void __attribute__((used)) exec_doorbell(void)
{
    /* level IRQ: clear the status bit; the main loop re-reads the ring */
    MBOX_REG(MBOX_A2B_STATUS) = 1u << COREB_DB_CTRL;
    cpu_dsb();
}

void __attribute__((used)) exec_data(void)
{
    MBOX_REG(MBOX_A2B_STATUS) = 1u << COREB_DB_DATA;
    cpu_dsb();
}

/* Faults and unexpected exceptions. The executive runs on MSP only. */
__attribute__((naked)) void exec_fault(void)
{
    __asm volatile("mrs r0, msp\n\tb exec_fault_c\n");
}

void __attribute__((noreturn, used)) exec_fault_c(const uint32_t *frame)
{
    struct coreb_ctrl *c = CTRL;
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    uintptr_t f = (uintptr_t)frame;
    int frame_ok = f >= COREB_STACK_TOP - 0x1000u && f + 32u <= COREB_STACK_TOP && !(f & 3u);
    c->fault_ipsr = ipsr & 0x1FFu;
    c->fault_pc = frame_ok ? frame[6] : 0u;
    c->fault_lr = frame_ok ? frame[5] : 0u;
    c->fault_cfsr = REG32(SCB_CFSR);
    c->fault_hfsr = REG32(SCB_HFSR);
    c->fault_valid = 1;
    c->state = COREB_ST_FAULT;
    ring_core_a(COREB_DB_URGENT);
    for (uint32_t i = 0; i < COREB_PCM_FRAMES * 2u; i++)        /* the DMA goes on round the ring: silence, not its last lap again */
        PCM[i] = 0;
    for (;;) {
    }
}
