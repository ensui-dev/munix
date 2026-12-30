/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core A <-> core-B executive protocol (specs architecture.md § 3.3):
 * one control block at the start of HIGHRAM1, two single-producer /
 * single-consumer rings of 32-byte records, the mailbox as a doorbell only.
 *
 * Included by both cores and by the host tests. Plain C, no library calls:
 * record copies are explicit word loops, so neither side needs memcpy.
 *
 * Trust rule: core A never trusts what core B writes. Ring indices are
 * validated on every pop; the control block holds no pointers.
 */
#ifndef MUNIX_COREB_PROTO_H
#define MUNIX_COREB_PROTO_H

#include <stdint.h>

#define COREB_CTRL_ADDR     0x01020000u     /* HIGHRAM1 start, 4 KiB */
#define COREB_EXEC_ADDR     0x01000000u     /* HIGHRAM0: executive (core B sees it at 0) */
#define COREB_EXEC_MAX      0x2000u         /* 8 KiB slot (architecture.md § 3.5) */
#define COREB_STACK_TOP     0x01022000u
#define COREB_MAGIC         0x4D434231u     /* "MCB1" */
#define COREB_ABI           0x00030002u     /* major.minor = 3.2 (3.2: UNQUEUE; 3.1: the read_at mailbox; 3.0: DSP stages, COREB_R_EQ retired; 2.3: accelerator mode + counters;
                                               2.2: EQ; 2.1: timed access test; 2.0: audio engine; 1.1: NVIC probe, memory load) */

#define COREB_RING_N        16u             /* records per ring, power of two */

/* executive state (written by core B) */
enum {
    COREB_ST_OFF = 0,
    COREB_ST_READY = 1,
    COREB_ST_BAD_ABI = 2,
    COREB_ST_FAULT = 3,
};

/* record types */
enum {
    COREB_R_READY = 1,      /* B->A: executive up */
    COREB_R_ECHO = 2,       /* A->B: echo request; B->A: reply with every word + 1 */
    COREB_R_FAULT_TEST = 3, /* A->B: execute an undefined instruction (fault test) */
    COREB_R_TEST_STORE = 4, /* A->B: store w[1] to test word w[0] (0..2); reply when done */
    COREB_R_NVIC = 5,       /* A->B: IRQ-routing probe, w[0] = COREB_NVIC_*; reply with the result */
    COREB_R_LOAD = 6,       /* A->B: memory load in HIGHRAM1, w[0] start, w[1] bytes (0 = stop); reply at once */
    /* audio engine (architecture.md § 7.1-7.2) */
    COREB_R_MODULE = 7,     /* A->B: w[0] slot, w[1] address of its struct coreb_module (0 = unload); reply
                               w[0] slot, w[1] 0 / error, w[2..3] formats */
    COREB_R_OPEN = 8,       /* A->B: queue a stream: w[0] id, w[1] format, w[2] input position of its first byte,
                               w[3] length in bytes, w[4] stream byte offset of that first byte */
    COREB_R_GO = 9,         /* A->B: after COREB_E_FORMAT: the output runs at the new rate, the DMA is at PCM frame
                               w[0]; write from w[0] + the lead (rate / 32 frames, 31 ms: covers decoding a first
                               block of up to 4608 frames at 192 kHz) */
    COREB_R_FLUSH = 10,     /* A->B: drop every queued stream, the input and the queued PCM; reply w[0] input
                               position, w[1] PCM write position */
    COREB_R_SEEK = 11,      /* A->B: w[0] frame in the current stream; reply w[0] stream byte offset core A must
                               feed from (at input position w[2]), w[1] the frame decoding resumes at */
    COREB_R_SKIP = 12,      /* A->B: after COREB_E_FORMAT: core A cannot play that rate; end that stream
                               (COREB_E_END with COREB_DEC_EFORMAT), keep the queued PCM, go on with the next */
    COREB_R_TIME = 13,      /* A->B (test images, T10): timed access loop with interrupts masked. w[0] COREB_TIME_*,
                               w[1] address, w[2] accesses (a multiple of 8, 8..65536). Reply w[0] TIMER ch1 ticks
                               (24 MHz) for the loop, w[1] ticks for the same loop with NOPs, w[2] core B's clock (Hz) */
    /* 14 was COREB_R_EQ (2.2-2.3): the EQ is a DSP stage now */
    COREB_R_DSP = 15,       /* A->B (3.0): DSP stages (coreb_module.h struct coreb_dsp), w[0] COREB_DSP_*:
                               SET: w[1] stage 0..COREB_DSP_STAGES-1, w[2] address of its struct coreb_dsp in the DSP
                                 code area (0 = remove); reply w[0] 0 / error, w[1] its id.
                               CONFIG: w[1] stage, w[2] bytes at COREB_DSP_PARAM (<= COREB_DSP_PARAM_MAX), w[3] rate,
                                 w[4] channels; reply w[0] 0 / error, w[1] configure()'s result (0 run,
                                 COREB_DSP_IDENTITY skipped, < 0 refused). The area is free again once the reply is
                                 posted. Taken between two decode calls; FLUSH and SEEK reset every stage */
    COREB_R_UNQUEUE = 16,   /* A->B (3.2): take back the stream queued last, w[0] its id; reply w[0] 1: it is gone, core B
                               has read none of its bytes and core A may put the input position back to its first one;
                               0: it isn't the last one queued or core B has begun with it, nothing has changed */
    COREB_E_FORMAT = 0x20,  /* B->A: w[0] stream id, w[1] rate, w[2] channels, w[3] bits: core B waits for GO */
    COREB_E_SEGMENT = 0x21, /* B->A: w[0] stream id, w[1] PCM frame where its audio starts, w[2] its stream frame
                               there, w[3..4] total frames (lo, hi), w[5] COREB_SEG_FORMAT(rate, channels, bits).
                               Also after a seek, and again for the same stream when an underrun moved pcm_wr on
                               (a resync, pcm_resyncs): the frames from w[1] on start at w[2] */
    COREB_E_END = 0x22,     /* B->A: w[0] stream id, w[1] 0 or a COREB_DEC_* error, w[2] PCM frame after its
                               last frame, w[3] input position */
    COREB_R_ERROR = 0x7F,   /* B->A: unknown or invalid command (w[0] = its type) */
};

#define COREB_DSP_SET       0u
#define COREB_DSP_CONFIG    1u
/* COREB_R_DSP reply w[0] */
#define COREB_DSP_EARG      1u      /* bad stage, sub-command or length */
#define COREB_DSP_EADDR     2u      /* the entry is not inside the DSP code area */
#define COREB_DSP_EMAGIC    3u      /* no struct coreb_dsp there, or another ABI major, or a missing function */
#define COREB_DSP_EEMPTY    4u      /* CONFIG of an empty stage */

/* COREB_R_TIME kinds and the addresses it accepts besides SYSRAM0/1, PMU-SRAM and the control block: the TIMER
   ch1 counter (loads only) and the UART1 scratchpad register (UART_SCR, TRM ch23: "temporary storage space"; core A ungates
   UART1's pclk first) */
#define COREB_TIME_LDR      0u
#define COREB_TIME_STR      1u      /* stores, then a DSB */
/* with the executive's option time_rows (T22 part 8.6): w[1] = a, w[3] = b, against the NOP loop; a and b are the
   operands, or for the load rows a = the start of a walk of 4 x w[2] bytes (and b = a fixed word) */
#define COREB_TIME_SMULL    2u      /* smull r8, r9, a, b */
#define COREB_TIME_SMLAL    3u      /* smlal r8, r9, a, b */
#define COREB_TIME_ADDW_LSL 4u      /* add.w r8, r5, a, lsl #4 */
#define COREB_TIME_ADDW     5u      /* add.w r8, r5, a */
#define COREB_TIME_WB_LDR   6u      /* ldr r5, [a, #4]! ; ldr r3, [b] */
#define COREB_TIME_LDR_WB   7u      /* ldr r3, [b] ; ldr r5, [a, #4]! */
#define COREB_TIME_WB_NOP   8u      /* ldr r5, [a, #4]! ; nop */
#define COREB_TIME_ADDS_DEP 9u      /* adds a, #4 ; ldr r5, [a] (the address just computed) */
#define COREB_TIME_ADDS_IND 10u     /* adds b, #4 ; ldr r5, [a] */
#define COREB_TIME_KINDS    11u
#define COREB_TIME_TIMER    0x400E0028u     /* TIMER ch1 current value, low word */
#define COREB_TIME_UART_SCR 0x400B001Cu

#define COREB_TEST_WORDS    3u      /* test_addr[] entries (cross-core exclusives test) */

/* COREB_R_NVIC sub-commands (test images only; core B's NVIC keeps every line but the doorbell disabled) */
enum {
    COREB_NVIC_CLEAR = 0,   /* clear every pending bit; reply w[0..1] = ISPR0..1 just before */
    COREB_NVIC_READ = 1,    /* reply w[0..1] = ISPR0..1, w[2..3] = ISER0..1, w[4] = A2B_STATUS */
    COREB_NVIC_A2B_INTEN = 2, /* w[1] = channel mask (doorbell channel always kept): A2B_INTEN, clear its status */
    COREB_NVIC_B2A_RING = 3,  /* w[1] = channel: write B2A CMD / DAT of that channel (not 0 or 2) */
};

/* audio memory (architecture.md § 4.2): module slots, input ring, PCM ring */
#define COREB_SLOTS         2u
#define COREB_CODE_SLOT(n)  ((n) ? 0x01013000u : 0x01005000u)
#define COREB_CODE_SIZE(n)  ((n) ? 0xD000u : 0xE000u)       /* 52 / 56 KiB, HIGHRAM0 */
#define COREB_DATA_SLOT(n)  ((n) ? 0x0102F000u : 0x01023000u)
#define COREB_DATA_SIZE     0xC000u                         /* 48 KiB each, HIGHRAM1 */
#define COREB_IN_RING       0x0103B000u
#define COREB_IN_SIZE       0x10000u                        /* 64 KiB, a power of two */
#define COREB_PCM_RING      0x0104B000u
#define COREB_PCM_FRAMES    8192u                           /* stereo 32-bit words: 64 KiB */
#define COREB_PCM_LEAD      1024u                           /* least lead of new data ahead of the DMA (frames) */
#define COREB_PCM_LEAD_MAX  6144u                           /* the lead is rate / 32 (31 ms) within these bounds */
#define COREB_PCM_CHUNK     512u                            /* frames per decode call */
/* DSP stages (3.0; services.md § 10): their code packed into the DSP code area of HIGHRAM0 (between the executive and
   code slot 0), their data and bss packed into the DSP data area of HIGHRAM1 (above the decode scratch block), the
   parameter area for COREB_R_DSP CONFIG at the end of it */
#define COREB_DSP_STAGES    4u
#define COREB_DSP_CODE      0x01002000u
#define COREB_DSP_CODE_SIZE 0x3000u                         /* 12 KiB */
#define COREB_DSP_DATA      0x0105C000u
#define COREB_DSP_DATA_SIZE 0x3C00u                         /* 15 KiB */
#define COREB_DSP_PARAM     0x0105FC00u
#define COREB_DSP_PARAM_MAX 0x400u                          /* 1 KiB, to the end of HIGHRAM1 */
#define COREB_SCRATCH       0x0105B000u                     /* COREB_PCM_CHUNK stereo int32 frames: decode output */

/* memory load window (COREB_R_LOAD): inside HIGHRAM1, past the control block and the stacks */
#define COREB_LOAD_MIN      0x01023000u
#define COREB_LOAD_END      0x01060000u

/* mailbox channels (doorbell only; the receiver re-reads the rings) */
#define COREB_DB_CTRL       0u      /* A->B command ring / B->A event ring */
#define COREB_DB_URGENT     2u      /* B->A fatal fault */
#define COREB_DB_DATA       1u      /* A->B input added / PCM played; B->A spare */

/* COREB_E_SEGMENT w[5]: rate in bits 0-23, channels in 24-25, bits per sample in 26-31 */
#define COREB_SEG_FORMAT(rate, ch, bits) ((uint32_t)(rate) | (uint32_t)(ch) << 24 | (uint32_t)(bits) << 26)
#define COREB_SEG_RATE(w)   ((w) & 0xFFFFFFu)
#define COREB_SEG_CH(w)     (((w) >> 24) & 3u)
#define COREB_SEG_BITS(w)   ((w) >> 26)

struct coreb_rec {
    uint32_t type, seq, w[6];
};

struct coreb_ring {
    volatile uint32_t head;         /* written by the producer only */
    volatile uint32_t tail;         /* written by the consumer only */
    uint32_t pad[2];
    struct coreb_rec rec[COREB_RING_N];
};

/* accelerator modes (ctrl accel_mode, 2.3; docs/design_review.md A3) */
#define COREB_ACC_CPU       0u                  /* the CPU path only */
#define COREB_ACC_HIFI      1u                  /* HIFIACC for FLAC LPC orders 3-32 */
#define COREB_ACC_VERIFY    2u                  /* both for subframes <= 1024 samples, compared; the CPU result kept */

struct coreb_ctrl {
    /* written by core A before the start */
    uint32_t magic, abi;
    uint32_t core_b_hz, timer_hz;
    /* written by core B */
    volatile uint32_t state;
    volatile uint32_t heartbeat;    /* milliseconds since the executive started */
    volatile uint32_t probe_cpuid, probe_mpu_type, probe_ictr, probe_cpu_id;
    volatile uint32_t fault_valid, fault_ipsr, fault_pc, fault_lr, fault_cfsr, fault_hfsr;
    volatile uint32_t evt_dropped;  /* events lost because the event ring was full */
    /* written by core A: words core B may store to on COREB_R_TEST_STORE */
    uint32_t test_addr[COREB_TEST_WORDS];
    volatile uint32_t load_passes;  /* written by core B: completed passes over the load window */
    uint32_t accel_mode;            /* A (2.3): COREB_ACC_CPU / _HIFI / _VERIFY (coreb_module.h), read per call */
    volatile uint32_t hifi_calls;   /* B: HIFIACC filter runs that completed */
    volatile uint32_t hifi_fails;   /* B: runs that timed out or failed (the block then counted as corrupt) */
    volatile uint32_t hifi_us_sum;  /* B: time in them, microseconds (wraps) */
    volatile uint32_t acc_verified; /* B: subframes computed both ways (VERIFY) */
    volatile uint32_t acc_mismatch; /* B: of those, the ones that differ */
    volatile uint32_t acc_cpu_us;   /* B: CPU time of the verified subframes, microseconds (wraps) */
    /* B (start-up split, T10, for ap30emu's model): TIMER ch1's raw low word (a down-counter at 24 MHz) at the
       executive's first instruction and just before READY; core A stamps the release itself (rk_coreb_t_release) */
    volatile uint32_t t_reset, t_ready;
    uint32_t reserved[2];
    struct coreb_ring cmd;          /* A -> B */
    struct coreb_ring evt;          /* B -> A */
    /* audio engine: free-running counters; ring index = counter % ring size */
    volatile uint32_t in_wr;        /* A: input bytes written */
    volatile uint32_t in_rd;        /* B: input bytes consumed */
    volatile uint32_t pcm_wr;       /* B: PCM frames written */
    volatile uint32_t pcm_rd;       /* A: PCM frames the DMA has taken */
    volatile uint32_t pcm_resyncs;  /* B: writes that found pcm_wr behind pcm_rd (underrun) */
    volatile uint32_t in_waits;     /* B: reads that waited for input */
    volatile uint32_t dec_us_max;   /* B: slowest decode() call, microseconds */
    volatile uint32_t dec_frames;   /* B: frames decoded */
    volatile uint32_t dec_us_sum;   /* B: time in decode(), microseconds (wraps) */
    volatile uint32_t dsp_us_sum;   /* B (2.2): time in the DSP stages, microseconds (wraps) */
    /* 3.1: the read_at mailbox (coreb_module.h svc->read_at), apart from the rings: during open() the command ring
       may hold other records (a queued OPEN, a FLUSH), so a reply there could sit behind them. One request at a
       time. B fills rd_id .. rd_n, DMB, rd_req + 1, doorbell COREB_DB_DATA to A; A reads rd_n bytes of stream rd_id
       at stream offset rd_off (= the file offset, as OPEN's w[4]) into rd_dst (core-B memory: the calling module's
       data slot, checked by B), writes rd_got, DMB, rd_done = rd_req, doorbell COREB_DB_DATA to B. Core A always
       answers: a flush, an unload, a card-out or a read error answer rd_got = 0 first. */
    uint32_t rd_ok;                 /* A: nonzero once core A answers requests (until then read_at returns 0) */
    volatile uint32_t rd_req;       /* B */
    uint32_t rd_id, rd_off, rd_dst, rd_n;   /* B */
    volatile uint32_t rd_got;       /* A: bytes written to rd_dst (0 = error, the end, a flush) */
    volatile uint32_t rd_done;      /* A */
};

_Static_assert(sizeof(struct coreb_ctrl) <= 0x1000u, "control block exceeds 4 KiB");
_Static_assert(sizeof(struct coreb_rec) == 32u, "record size");

#if defined(__arm__)
#define COREB_DMB() __asm volatile("dmb" ::: "memory")
#else
#define COREB_DMB() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

static inline void coreb_rec_copy(volatile struct coreb_rec *dst, const volatile struct coreb_rec *src)
{
    volatile uint32_t *d = (volatile uint32_t *)dst;
    const volatile uint32_t *s = (const volatile uint32_t *)src;
    for (unsigned i = 0; i < sizeof(struct coreb_rec) / 4u; i++)
        d[i] = s[i];
}

/* Producer: 0 = pushed, -1 = full (or the consumer's index is corrupt). */
static inline int coreb_ring_push(struct coreb_ring *r, const struct coreb_rec *x)
{
    uint32_t h = r->head, t = r->tail;
    if (h - t >= COREB_RING_N)
        return -1;
    coreb_rec_copy(&r->rec[h & (COREB_RING_N - 1u)], x);
    COREB_DMB();                    /* record visible before the index */
    r->head = h + 1u;
    COREB_DMB();
    return 0;
}

/* Consumer: 1 = popped, 0 = empty, -2 = the producer's index is corrupt. */
static inline int coreb_ring_pop(struct coreb_ring *r, struct coreb_rec *x)
{
    uint32_t h = r->head, t = r->tail;
    if (h == t)
        return 0;
    if (h - t > COREB_RING_N)
        return -2;
    COREB_DMB();                    /* index read before the record */
    coreb_rec_copy(x, &r->rec[t & (COREB_RING_N - 1u)]);
    COREB_DMB();
    r->tail = t + 1u;
    return 1;
}

static inline void coreb_ring_init(struct coreb_ring *r)
{
    r->head = 0;
    r->tail = 0;
}

#endif /* MUNIX_COREB_PROTO_H */
