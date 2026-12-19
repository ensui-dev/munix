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
#define COREB_ABI           0x00010001u     /* major.minor = 1.1 (1.1: NVIC probe, memory load) */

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
    COREB_R_ERROR = 0x7F,   /* B->A: unknown or invalid command (w[0] = its type) */
};

#define COREB_TEST_WORDS    3u      /* test_addr[] entries (cross-core exclusives test) */

/* COREB_R_NVIC sub-commands (test images only; core B's NVIC keeps every line but the doorbell disabled) */
enum {
    COREB_NVIC_CLEAR = 0,   /* clear every pending bit; reply w[0..1] = ISPR0..1 just before */
    COREB_NVIC_READ = 1,    /* reply w[0..1] = ISPR0..1, w[2..3] = ISER0..1, w[4] = A2B_STATUS */
    COREB_NVIC_A2B_INTEN = 2, /* w[1] = channel mask (doorbell channel always kept): A2B_INTEN, clear its status */
    COREB_NVIC_B2A_RING = 3,  /* w[1] = channel: write B2A CMD / DAT of that channel (not 0 or 2) */
};

/* memory load window (COREB_R_LOAD): inside HIGHRAM1, past the control block and the stacks */
#define COREB_LOAD_MIN      0x01023000u
#define COREB_LOAD_END      0x01060000u

/* mailbox channels (doorbell only; the receiver re-reads the rings) */
#define COREB_DB_CTRL       0u      /* A->B command ring / B->A event ring */
#define COREB_DB_URGENT     2u      /* B->A fatal fault */

struct coreb_rec {
    uint32_t type, seq, w[6];
};

struct coreb_ring {
    volatile uint32_t head;         /* written by the producer only */
    volatile uint32_t tail;         /* written by the consumer only */
    uint32_t pad[2];
    struct coreb_rec rec[COREB_RING_N];
};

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
    uint32_t reserved[11];
    struct coreb_ring cmd;          /* A -> B */
    struct coreb_ring evt;          /* B -> A */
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
