/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * FLAC decoder module for core B (decision D-014: our own decoder, written for the RKNanoD).
 *
 * Written from the FLAC format specification, IETF RFC 9639 (stream layout, metadata blocks, frame header, subframe
 * types, residual coding, inter-channel decorrelation, CRCs). No code from any other decoder.
 *
 * Supported: 1-2 channels, 4-24 bits per sample, block sizes up to MAX_BLOCK (8192: every block size the reference
 * encoder uses by default, the streamable subset at <= 48 kHz, and what ffmpeg writes up to 96 kHz; its 16384 at
 * 176.4 and 192 kHz would need 128 KiB and are refused), fixed and variable block size streams, all
 * subframe types, both residual coding methods, escaped partitions, wasted bits, all stereo modes. A SEEKTABLE is
 * used when present; otherwise seeking estimates the byte position from the stream size. Frames are found by their
 * sync code and checked with the header CRC-8; a frame whose CRC-16 fails plays as silence.
 *
 * Speed (Cortex-M3, no FPU, no cache; HIGHRAM is single-cycle): the input is a byte buffer read through unaligned
 * big-endian 32-bit loads at a bit position (Thumb-2 LDR + REV), Rice codes with CLZ, samples decoded in place
 * (residual first, then the predictor), 32-bit LPC accumulation whenever the precision allows it (64-bit SMLAL
 * otherwise), the hot loops compiled with -O2 (the rest of the image is -Os).
 *
 * Output: int32 per sample, MSB-aligned, `channels` per frame, interleaved.
 */
#include <stdint.h>
#include "munix/coreb_module.h"
#include "munix/coreb_proto.h"

#if defined(__GNUC__) && !defined(__clang__)
#define HOT __attribute__((optimize("O2")))
#else
#define HOT
#endif

#ifndef MAX_BLOCK                                /* (smaller for a test that runs it on core A: tests/images/t46) */
#define MAX_BLOCK 8192u
#endif
#define MAX_CH 2u
#define INBUF 4096u
#define MAX_SEEK 96u
#define MAX_ORDER 32u

static const struct coreb_svc *svc;

/* ---- stream parameters (STREAMINFO) ---------------------------------------------------------------- */
static uint32_t si_rate, si_total_lo, si_total_hi;
static uint16_t si_min_block, si_max_block;
static uint8_t si_ch, si_bps;
static uint32_t first_frame;                    /* stream byte offset of the first frame */
static uint32_t nseek;
static uint32_t seek_sample[MAX_SEEK], seek_off[MAX_SEEK];

/* ---- input: byte buffer with a bit position ------------------------------------------------------- */
#define IB_PAD 32u                              /* zeroed bytes after the data: see need() */
static uint8_t ib[INBUF + IB_PAD];
static uint32_t ib_len;                         /* valid bytes */
static uint32_t bp;                             /* bit position in ib */
static uint32_t ib_abs;                         /* stream byte offset of ib[0] */
static int ib_end;                              /* the stream has no more bytes */
static uint16_t crc16;                          /* frame CRC-16 over ib[crc_from .. ) not yet added */
static uint32_t crc_from;
static int crc_on;

/* CRC-16, polynomial 0x8005, initial 0, MSB-first (RFC 9639 frame footer), four bytes at a time: crc16_t[k] holds what a
   byte becomes with k more bytes behind it. The tables are built at open */
static uint16_t crc16_t[4][256];

static void crc16_init(void)
{
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t c = i << 8;
        for (unsigned t = 0; t < 4u; t++) {
            for (int k = 0; k < 8; k++)
                c = c & 0x8000u ? (c << 1) ^ 0x8005u : c << 1;
            c &= 0xFFFFu;
            crc16_t[t][i] = (uint16_t)c;
        }
    }
}
static HOT void crc16_add(const uint8_t *p, uint32_t n)
{
    uint32_t c = crc16;
    const uint8_t *end = p + n;
    for (; end - p >= 4; p += 4) {
        uint32_t w;
        __builtin_memcpy(&w, p, 4);             /* the first byte lowest */
        w ^= __builtin_bswap16((uint16_t)c);
        c = (uint32_t)crc16_t[3][w & 0xFFu] ^ crc16_t[2][w >> 8 & 0xFFu] ^ crc16_t[1][w >> 16 & 0xFFu] ^ crc16_t[0][w >> 24];
    }
    for (; p != end; p++)
        c = (c << 8 ^ crc16_t[0][(c >> 8 ^ *p) & 0xFFu]) & 0xFFFFu;
    crc16 = (uint16_t)c;
}

/* CRC-8, polynomial 0x07, initial 0 (frame header) */
static uint8_t crc8(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = c & 0x80u ? (c << 1) ^ 0x07u : c << 1;
        c &= 0xFFu;
    }
    return (uint8_t)c;
}

/* keep the unread bytes, append what the stream has; 0 = nothing more came */
static uint32_t refill(void)
{
    uint32_t k = bp >> 3;
    if (k > ib_len) {                           /* read past the end of the stream: nothing to keep */
        k = ib_len;
        bp = ib_len * 8u;
    }
    if (crc_on && k > crc_from)
        crc16_add(ib + crc_from, k - crc_from);
    crc_from = 0;
    uint32_t rest = ib_len - k;
    for (uint32_t i = 0; i < rest; i++)
        ib[i] = ib[k + i];
    ib_abs += k;
    ib_len = rest;
    bp &= 7u;
    uint32_t got = 0;
    if (!ib_end) {
        got = svc->read(ib + ib_len, INBUF - ib_len);
        if (got < INBUF - ib_len)
            ib_end = 1;
        ib_len += got;
    }
    for (uint32_t i = 0; i < IB_PAD; i++)
        ib[ib_len + i] = 0;
    return got;
}

/* at least n whole bytes ahead of the bit position (n <= INBUF / 2). At the end of the stream a request of up to
   16 bytes (the decoder's largest) may reach into the zero padding, from a position up to 4 bytes past the data: a
   valid last frame never needs those bytes, and a cut one fails its CRC. The furthest read, a 4-byte peek at the
   last of those bytes, ends 23 bytes past the data, inside IB_PAD. Larger requests (metadata) are strict. */
static inline int need(uint32_t n)
{
    uint32_t at = bp >> 3;
    if (at <= ib_len && ib_len - at >= n)
        return 1;
    if (!ib_end) {
        refill();
        at = bp >> 3;
        if (at <= ib_len && ib_len - at >= n)
            return 1;
    }
    return ib_end && n <= 16u && at <= ib_len + 4u;
}

/* skip n input bytes (metadata, tags); stops at the real end of the data: need() also accepts the zero padding
   past the end, where a byte count of what is left would be 0 and the loop would never advance */
static int skip_bytes(uint32_t n)
{
    while (n) {
        if (!need(1))
            return COREB_DEC_ESHORT;
        uint32_t at = bp >> 3;
        if (at >= ib_len)
            return COREB_DEC_ESHORT;
        uint32_t k = ib_len - at < n ? ib_len - at : n;
        bp += k * 8u;
        n -= k;
    }
    return 0;
}

static inline uint32_t peek32(void)
{
    const uint8_t *p = ib + (bp >> 3);
    uint32_t v;
    __builtin_memcpy(&v, p, 4);                 /* unaligned LDR on Cortex-M3 */
    return __builtin_bswap32(v) << (bp & 7u);  /* 25..32 valid bits, MSB first */
}

/* n <= 24 bits; the caller has checked need() */
static inline uint32_t get(unsigned n)
{
    if (!n)
        return 0;
    uint32_t v = peek32() >> (32u - n);
    bp += n;
    return v;
}

static uint32_t get_long(unsigned n)            /* n <= 32 */
{
    if (n <= 24u)
        return get(n);
    uint32_t hi = get(n - 16u);
    return hi << 16 | get(16);
}

static inline int32_t sext(uint32_t v, unsigned n)
{
    return n ? (int32_t)(v << (32u - n)) >> (32u - n) : 0;
}

static void align_byte(void) { bp = (bp + 7u) & ~7u; }

/* ---- frame state ----------------------------------------------------------------------------------- */
/* decoded samples of the current block, a buffer for each channel. Both do not fit the 48 KiB data slot: the second
   lies in this module's own code slot, behind its code (module.ld checks that it fits) */
static int32_t smp0[MAX_BLOCK];
#if defined(__arm__) && !defined(MODULE_ALONE)      /* (MODULE_ALONE: tools/tests/test_flac_arm.py) */
extern int32_t __code_end[];
__asm__(".globl __code_extra\n.set __code_extra, 32768\n");
_Static_assert(MAX_BLOCK * 4u == 32768u, "__code_extra is the second channel's buffer");
#define smp1 __code_end
#else
static int32_t smp1[MAX_BLOCK];
#endif
#define VERIFY_MAX 1024u                        /* HIFIACC verify mode: subframes up to this many samples */
static int32_t vbuf[VERIFY_MAX];
static uint32_t blk_len, blk_pos;               /* frames in the block, next one to hand out */
static uint32_t blk_first;                      /* stream frame number of the block's first frame */
static uint32_t discard;                        /* frames still to drop after a seek */
static uint32_t seek_target;
static int seek_sync;                           /* after a seek: the next frame sets `discard` */
static uint32_t errors;                         /* frames lost to CRC or format errors (counted, not reported yet) */

enum { CH_INDEP = 0, CH_LEFT_SIDE = 8, CH_SIDE_RIGHT = 9, CH_MID_SIDE = 10 };

/* residual of one subframe into s[order .. n-1] */
static HOT int residual(int32_t *s, uint32_t n, uint32_t order)
{
    if (!need(1))
        return -1;
    unsigned method = get(2);
    if (method > 1u)
        return -1;
    unsigned pbits = method ? 5u : 4u, esc = method ? 31u : 15u;
    unsigned porder = get(4);
    uint32_t parts = 1u << porder;
    if ((n >> porder) << porder != n || (n >> porder) < order)
        return -1;
    uint32_t i = order;
    for (uint32_t p = 0; p < parts; p++) {
        uint32_t end = (p + 1u) * (n >> porder);
        if (!need(8))
            return -1;
        unsigned k = get(pbits);
        if (k == esc) {
            unsigned raw = get(5);
            for (; i < end; i++) {
                if (!need(8))
                    return -1;
                s[i] = sext(get_long(raw), raw);
            }
            continue;
        }
        /* the hot loop keeps the bit position and the safe limit in registers; the globals are written back only
           around a refill or the slow path */
        uint32_t lbp = bp;
        uint32_t safe = ib_len >= 12u ? (ib_len - 12u) * 8u : 0u;   /* any position below: 12 bytes are there */
        for (; i < end; i++) {
            if (lbp > safe) {
                bp = lbp;
                if (!need(12))
                    return -1;
                lbp = bp;
                safe = ib_len >= 12u ? (ib_len - 12u) * 8u : 0u;
                if (lbp > safe)
                    safe = lbp;                     /* end of stream: need() vouched for the padding */
            }
            uint32_t v;
            __builtin_memcpy(&v, ib + (lbp >> 3), 4);
            uint32_t w = __builtin_bswap32(v) << (lbp & 7u);
            uint32_t q, valid = 32u - (lbp & 7u);   /* the low (bp & 7) bits of w were shifted in, not read */
            if (w && (q = (uint32_t)__builtin_clz(w)) + 1u + k <= valid) {
                /* the common case: stop bit and remainder in the same load */
                uint32_t r = k ? (w << q << 1) >> (32u - k) : 0u;
                lbp += q + 1u + k;
                uint32_t u = (q << k) | r;
                s[i] = (int32_t)(u >> 1) ^ -(int32_t)(u & 1u);
                continue;
            }
            bp = lbp;
            if (w && (q = (uint32_t)__builtin_clz(w)) < valid) {
                bp += q + 1u;
            } else {                                /* a long unary run: count it a byte at a time */
                q = 0;
                for (;;) {
                    if (!need(8))
                        return -1;
                    w = peek32();
                    if (w >> 24) {
                        unsigned z = (unsigned)__builtin_clz(w);
                        q += z;
                        bp += z + 1u;
                        break;
                    }
                    q += 8u;
                    bp += 8u;
                    if (q >> (32u - k > 31u ? 31u : 32u - k))
                        return -1;              /* (q << k) would not fit 32 bits: not a valid residual */
                }
                if (!need(8))
                    return -1;
            }
            uint32_t u = (q << k) | (k <= 24u ? get(k) : get_long(k));
            s[i] = (int32_t)(u >> 1) ^ -(int32_t)(u & 1u);
            lbp = bp;
            safe = ib_len >= 12u ? (ib_len - 12u) * 8u : 0u;
            if (lbp > safe && ib_end)
                safe = lbp;
        }
        bp = lbp;
    }
    return 0;
}

/* Sample arithmetic wraps modulo 2^32 (unsigned in C): a valid stream never overflows, and a corrupt one must not
   be undefined behaviour; on Cortex-M3 the code is the same. */
#define U(x) ((uint32_t)(x))
#define W(x) ((int32_t)(x))

static HOT void fixed_predict(int32_t *s, uint32_t n, unsigned order)
{
    switch (order) {
    case 1:
        for (uint32_t i = 1; i < n; i++) s[i] = W(U(s[i]) + U(s[i - 1]));
        break;
    case 2:
        for (uint32_t i = 2; i < n; i++) s[i] = W(U(s[i]) + 2u * U(s[i - 1]) - U(s[i - 2]));
        break;
    case 3:
        for (uint32_t i = 3; i < n; i++) s[i] = W(U(s[i]) + 3u * (U(s[i - 1]) - U(s[i - 2])) + U(s[i - 3]));
        break;
    case 4:
        for (uint32_t i = 4; i < n; i++)
            s[i] = W(U(s[i]) + 4u * (U(s[i - 1]) + U(s[i - 3])) - 6u * U(s[i - 2]) - U(s[i - 4]));
        break;
    default:
        break;
    }
}

/* s[i] += (sum c[j] * s[i - 1 - j]) >> shift, with 64-bit sums, or 32-bit ones where they cannot overflow (the low 32
   bits are all that counts). The plain form: what the kernels below are tested against, and what the host runs */
static void lpc_plain(int32_t *s, uint32_t from, uint32_t n, const int32_t *c, unsigned order, unsigned shift, int wide)
{
    for (uint32_t i = from; i < n; i++) {
        int64_t acc = 0;
        for (unsigned j = 0; j < order; j++) acc += (int64_t)c[j] * s[i - 1u - j];
        s[i] = W(U(s[i]) + U(wide ? (int32_t)(acc >> shift) : W(acc) >> shift));
    }
}

#ifdef __arm__
/* The kernels: a sum is made four products at a time, history and coefficients fetched by load-multiple (five cycles for
   four words, where single loads take eight). r0 runs from the oldest sample of the history up to s[i] itself, r1 along the
   coefficients, oldest first. Eight such steps stand in a row, enough for order 32; a lower order enters further down, so
   nothing is counted. Orders that are no multiple of four get zeros in front.
     p = s + i, end = s + n, c = the coefficients, len = their bytes, shift, skip = the steps left out */
#define LPC_KERNEL(name, steps, finish) \
void name(int32_t *p, int32_t *end, const int32_t *c, uint32_t len, uint32_t shift, uint32_t skip); \
__asm__(".text\n .balign 4\n .thumb_func\n .type " #name ", %function\n" #name ":\n" \
        "push {r4-r11, lr}\n ldr r12, [sp, #36]\n ldr r4, [sp, #40]\n" \
        "adr r5, 2f\n movs r6, #22\n mla r5, r4, r6, r5\n orr r5, r5, #1\n"      /* a step is 22 bytes */ \
        "push {r1, r5}\n mov lr, r3\n mov r1, r2\n sub r0, r0, lr\n" \
        "1: ldr r5, [sp, #4]\n movs r2, #0\n movs r3, #0\n bx r5\n" \
        ".balign 4\n 2:\n" \
        ".rept 8\n ldmia r0!, {r4-r7}\n ldmia.w r1!, {r8-r11}\n" steps ".endr\n" \
        finish \
        "ldr r5, [r0]\n ldr r6, [sp]\n add r5, r5, r2\n str r5, [r0], #4\n" \
        "cmp r0, r6\n sub r1, r1, lr\n sub r0, r0, lr\n bne 1b\n" \
        "add sp, sp, #8\n pop {r4-r11, pc}\n .size " #name ", . - " #name "\n")
LPC_KERNEL(flac_lpc64, "smlal r2, r3, r4, r8\n smlal r2, r3, r5, r9\n smlal r2, r3, r6, r10\n smlal r2, r3, r7, r11\n",
           "rsb r6, r12, #32\n lsr r2, r2, r12\n lsl r3, r3, r6\n orr r2, r2, r3\n");
LPC_KERNEL(flac_lpc32, "mla r2, r4, r8, r2\n mla r2, r5, r9, r2\n mla r2, r6, r10, r2\n mla r2, r7, r11, r2\n",
           "asr r2, r2, r12\n");
#endif

static void lpc_predict(int32_t *s, uint32_t n, const int32_t *c, unsigned order, unsigned shift, int wide)
{
#ifdef __arm__
    const unsigned len = (order + 3u) & ~3u;
    int32_t back[MAX_ORDER];
    for (unsigned j = 0; j < len; j++) back[len - 1u - j] = j < order ? c[j] : 0;
    lpc_plain(s, order, n < len ? n : len, c, order, shift, wide);      /* until the padded history is there */
    if (n > len)
        (wide ? flac_lpc64 : flac_lpc32)(s + len, s + n, back, 4u * len, shift, (MAX_ORDER - len) / 4u);
#else
    lpc_plain(s, order, n, c, order, shift, wide);
#endif
}

static unsigned ceil_log2(uint32_t v)
{
    unsigned r = 0;
    while ((1u << r) < v) r++;
    return r;
}

/* one subframe of `bps` bits into s[0 .. n-1] */
static int subframe(int32_t *s, uint32_t n, unsigned bps)
{
    if (!need(8))
        return -1;
    if (get(1))
        return -1;                              /* zero padding bit */
    unsigned type = get(6);
    unsigned wasted = 0;
    if (get(1)) {                               /* wasted bits: unary count + 1 */
        wasted = 1;
        while (!get(1)) {
            wasted++;
            if (wasted >= bps || !need(4))
                return -1;
        }
    }
    bps -= wasted;
    if (!bps)
        return -1;
    if (type == 0u) {                           /* CONSTANT */
        if (!need(8)) return -1;
        int32_t v = sext(get_long(bps), bps);
        for (uint32_t i = 0; i < n; i++) s[i] = v;
    } else if (type == 1u) {                    /* VERBATIM */
        for (uint32_t i = 0; i < n; i++) {
            if (!need(8)) return -1;
            s[i] = sext(get_long(bps), bps);
        }
    } else if (type >= 8u && type <= 12u) {     /* FIXED, order 0-4 */
        unsigned order = type - 8u;
        if (order > n) return -1;
        for (unsigned i = 0; i < order; i++) {
            if (!need(8)) return -1;
            s[i] = sext(get_long(bps), bps);
        }
        if (residual(s, n, order)) return -1;
        fixed_predict(s, n, order);
    } else if (type >= 32u) {                   /* LPC, order 1-32 */
        unsigned order = type - 31u;
        int32_t c[MAX_ORDER];
        if (order > n) return -1;
        for (unsigned i = 0; i < order; i++) {
            if (!need(8)) return -1;
            s[i] = sext(get_long(bps), bps);
        }
        if (!need(8)) return -1;
        unsigned prec = get(4) + 1u;
        if (prec == 16u) return -1;
        int shift = sext(get(5), 5);
        if (shift < 0) return -1;
        for (unsigned i = 0; i < order; i++) {
            if (!need(8)) return -1;
            c[i] = sext(get(prec), prec);
        }
        if (residual(s, n, order)) return -1;
        /* HIFIACC, when core A chose it: the samples the CPU gives (device, M12a A3), orders 3-32 only (1-2 are wrong on
           it). Refused, nothing ran and the CPU does it; lost (or unknown, before module ABI 1.6), the block is corrupt */
        uint32_t mode = svc->abi >= 0x00010002u && svc->accel ? svc->accel(COREB_ACC_MODE, 0) : COREB_ACC_CPU;
        int hw = mode == COREB_ACC_HIFI && order >= 3u ? svc->hifi_lpc(s, n, c, order, (unsigned)shift) : HIFI_REFUSED;
        if (!hw) {
            /* done */
        } else if (hw != HIFI_REFUSED || (mode == COREB_ACC_HIFI && order >= 3u && svc->abi < 0x00010006u)) {
            return -1;
        } else if (mode == COREB_ACC_VERIFY && order >= 3u && n <= VERIFY_MAX) {
            for (uint32_t i = 0; i < n; i++) vbuf[i] = s[i];
            hw = svc->hifi_lpc(vbuf, n, c, order, (unsigned)shift);
            uint32_t t0 = svc->time_us();
            lpc_predict(s, n, c, order, (unsigned)shift, 1);
            svc->accel(COREB_ACC_CPU_US, svc->time_us() - t0);
            if (!hw) {
                uint32_t bad = 0;
                for (uint32_t i = 0; i < n; i++) bad += vbuf[i] != s[i];
                svc->accel(COREB_ACC_VERIFIED, 1);
                if (bad) svc->accel(COREB_ACC_MISMATCH, 1);
            }
        } else if (bps + prec + ceil_log2(order) <= 32u) {
            lpc_predict(s, n, c, order, (unsigned)shift, 0);
        } else {
            lpc_predict(s, n, c, order, (unsigned)shift, 1);
        }
    } else {
        return -1;                              /* reserved */
    }
    if (wasted)
        for (uint32_t i = 0; i < n; i++) s[i] = (int32_t)((uint32_t)s[i] << wasted);
    return 0;
}

/* find the next frame sync code at a byte boundary; 0 = found, -1 = end of stream */
static int find_sync(void)
{
    align_byte();
    for (;;) {
        if (!need(2))
            return -1;
        const uint8_t *p = ib + (bp >> 3);
        if (p[0] == 0xFFu && (p[1] & 0xFEu) == 0xF8u)
            return 0;
        bp += 8u;
    }
}

/* the UTF-8-like coded frame / sample number; 0xFFFFFFFF = invalid */
static uint32_t coded_number(void)
{
    uint32_t b = get(8), v;
    unsigned more;
    if (!(b & 0x80u)) return b;
    else if ((b & 0xE0u) == 0xC0u) { v = b & 0x1Fu; more = 1; }
    else if ((b & 0xF0u) == 0xE0u) { v = b & 0x0Fu; more = 2; }
    else if ((b & 0xF8u) == 0xF0u) { v = b & 0x07u; more = 3; }
    else if ((b & 0xFCu) == 0xF8u) { v = b & 0x03u; more = 4; }
    else if ((b & 0xFEu) == 0xFCu) { v = b & 0x01u; more = 5; }
    else if (b == 0xFEu) { v = 0; more = 6; }
    else return 0xFFFFFFFFu;
    while (more--) {
        uint32_t c = get(8);
        if ((c & 0xC0u) != 0x80u) return 0xFFFFFFFFu;
        v = v << 6 | (c & 0x3Fu);               /* sample numbers above 2^32 wrap: 27 hours at 44.1 kHz */
    }
    return v;
}

static const uint32_t rate_code[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
static const uint8_t bps_code[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };

/* decode the next frame into smp[]; 1 = a block, 0 = end of stream, < 0 = error (the frame was skipped) */
static int decode_frame(void)
{
    if (find_sync())
        return 0;
    if (!need(16))
        return 0;
    uint32_t start = bp >> 3;
    uint8_t *h = ib + start;
    crc_on = 0;
    get(15);                                    /* sync + reserved bit */
    unsigned variable = get(1);
    unsigned bs_code = get(4), sr_code = get(4), ch_code = get(4), ss_code = get(3);
    if (get(1) || !bs_code || sr_code == 15u || ch_code > 10u || ss_code == 3u) {
        bp = (start + 1u) * 8u;                 /* not a frame header: look further */
        return -1;
    }
    uint32_t num = coded_number();
    uint32_t n;
    if (bs_code == 1u) n = 192;
    else if (bs_code <= 5u) n = 576u << (bs_code - 2u);
    else if (bs_code == 6u) n = get(8) + 1u;
    else if (bs_code == 7u) n = get(16) + 1u;
    else n = 256u << (bs_code - 8u);
    uint32_t rate = sr_code <= 11u ? rate_code[sr_code] : 0;
    if (sr_code == 12u) rate = get(8) * 1000u;
    else if (sr_code == 13u) rate = get(16);
    else if (sr_code == 14u) rate = get(16) * 10u;
    if (!sr_code) rate = si_rate;
    unsigned bps = ss_code ? bps_code[ss_code] : si_bps;
    unsigned nch = ch_code < 8u ? ch_code + 1u : 2u;
    uint32_t hlen = (bp >> 3) - start;
    uint8_t hcrc = (uint8_t)get(8);
    if (num == 0xFFFFFFFFu || crc8(h, hlen) != hcrc || rate != si_rate || bps != si_bps || nch != si_ch) {
        bp = (start + 1u) * 8u;
        return -1;
    }
    if (n > MAX_BLOCK || n > 65535u) {
        errors++;
        bp = (start + 1u) * 8u;
        return -1;
    }
    uint32_t first = variable ? num : num * si_min_block;
    if (seek_sync && first + n <= seek_target) {
        /* still before the seek target: skip the whole frame without decoding it (FLAC frames carry no length,
           so the next one is found by its sync code; its header CRC-8 guards against a false sync) */
        bp = (start + 2u) * 8u;
        return -1;
    }
    /* the frame CRC-16 runs from the sync code */
    crc16 = 0;
    crc_from = start;
    crc_on = 1;
    int bad = 0;
    for (unsigned c = 0; c < nch && !bad; c++) {
        unsigned cbps = bps;
        if ((ch_code == CH_LEFT_SIDE && c == 1u) || (ch_code == CH_SIDE_RIGHT && c == 0u) ||
            (ch_code == CH_MID_SIDE && c == 1u))
            cbps++;                             /* the side channel has one more bit */
        if (subframe(c ? smp1 : smp0, n, cbps))
            bad = 1;
    }
    if (!bad) {
        align_byte();
        if (!need(2))
            bad = 1;
    }
    if (!bad) {
        uint32_t k = bp >> 3;
        if (k > crc_from)
            crc16_add(ib + crc_from, k - crc_from);
        crc_from = k;
        uint32_t want = get(16);
        if (want != crc16)
            bad = 1;
    }
    crc_on = 0;
    if (bad) {
        errors++;                               /* a broken frame plays as silence; decoding goes on at the next */
        for (unsigned c = 0; c < nch; c++)
            for (uint32_t i = 0; i < n; i++)
                (c ? smp1 : smp0)[i] = 0;
        if ((bp >> 3) <= start)
            bp = (start + 1u) * 8u;
    } else if (nch == 2u) {
        int32_t *a = smp0, *b = smp1;
        if (ch_code == CH_LEFT_SIDE) {
            for (uint32_t i = 0; i < n; i++) b[i] = W(U(a[i]) - U(b[i]));
        } else if (ch_code == CH_SIDE_RIGHT) {
            for (uint32_t i = 0; i < n; i++) a[i] = W(U(a[i]) + U(b[i]));
        } else if (ch_code == CH_MID_SIDE) {
            for (uint32_t i = 0; i < n; i++) {
                uint32_t side = U(b[i]);
                uint32_t mid = (U(a[i]) << 1) | (side & 1u);
                a[i] = W(mid + side) >> 1;
                b[i] = W(mid - side) >> 1;
            }
        }
    }
    blk_len = n;
    blk_pos = 0;
    blk_first = first;
    if (seek_sync) {
        seek_sync = 0;
        discard = seek_target > first ? seek_target - first : 0;
    }
    return 1;
}

/* ---- module entry points ------------------------------------------------------------------------- */
static uint32_t be(const uint8_t *p, unsigned n)
{
    uint32_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}

static int flac_probe(const uint8_t *h, uint32_t len)
{
    if (len >= 4u && h[0] == 'f' && h[1] == 'L' && h[2] == 'a' && h[3] == 'C')
        return 100;
    if (len >= 10u && h[0] == 'I' && h[1] == 'D' && h[2] == '3')
        return 10;                              /* an ID3v2 tag may come first */
    return 0;
}

static int flac_open(const struct coreb_svc *s, struct coreb_stream_info *info)
{
    svc = s;
    crc16_init();
    ib_len = 0;
    bp = 0;
    ib_abs = svc->pos();
    ib_end = 0;
    crc_on = 0;
    crc_from = 0;
    blk_len = blk_pos = 0;
    discard = 0;
    seek_sync = 0;
    errors = 0;
    nseek = 0;
    if (!need(4))
        return COREB_DEC_ESHORT;
    /* an ID3v2 tag in front of the stream: 10-byte header, synchsafe size */
    for (;;) {                                  /* (or two of them in a row, M-054) */
        const uint8_t *t = ib + (bp >> 3);
        if (t[0] != 'I' || t[1] != 'D' || t[2] != '3' || !need(10))
            break;
        t = ib + (bp >> 3);                     /* need() may have moved it */
        uint32_t sz = (uint32_t)(t[6] & 0x7Fu) << 21 | (uint32_t)(t[7] & 0x7Fu) << 14 |
                      (uint32_t)(t[8] & 0x7Fu) << 7 | (t[9] & 0x7Fu);
        sz += 10u + ((t[5] & 0x10u) ? 10u : 0u);    /* footer flag */
        if (skip_bytes(sz)) return COREB_DEC_ESHORT;
        if (!need(4)) return COREB_DEC_ESHORT;
    }
    const uint8_t *p = ib + (bp >> 3);
    if (p[0] != 'f' || p[1] != 'L' || p[2] != 'a' || p[3] != 'C')
        return COREB_DEC_EFORMAT;
    bp += 32u;
    int have_info = 0;
    for (;;) {
        if (!need(4) || (bp >> 3) + 4u > ib_len) return COREB_DEC_ESHORT;        /* (whole: no padding behind the end) */
        p = ib + (bp >> 3);
        unsigned last = p[0] >> 7, type = p[0] & 0x7Fu;
        uint32_t len = be(p + 1, 3);
        bp += 32u;
        if (type == 0u) {                       /* STREAMINFO */
            if (len < 34u || !need(34)) return COREB_DEC_ECORRUPT;
            p = ib + (bp >> 3);
            si_min_block = (uint16_t)be(p, 2);
            si_max_block = (uint16_t)be(p + 2, 2);
            si_rate = be(p + 10, 3) >> 4;
            si_ch = (uint8_t)(((p[12] >> 1) & 7u) + 1u);
            si_bps = (uint8_t)((((p[12] & 1u) << 4) | (p[13] >> 4)) + 1u);
            si_total_hi = (p[13] >> 0) & 0x0Fu;   /* the top 4 of 36 bits */
            si_total_lo = be(p + 14, 4);
            have_info = 1;
        } else if (type == 3u && have_info) {   /* SEEKTABLE: 18-byte points */
            uint32_t pts = len / 18u;
            uint32_t base = bp >> 3;
            for (uint32_t i = 0; i < pts; i++) {
                if (!need(18)) return COREB_DEC_ESHORT;
                p = ib + (bp >> 3);
                uint32_t shi = be(p, 4), slo = be(p + 4, 4), ohi = be(p + 8, 4), olo = be(p + 12, 4);
                if (shi == 0xFFFFFFFFu && slo == 0xFFFFFFFFu) {
                    bp += 18u * 8u;
                    continue;                   /* placeholder */
                }
                if (!shi && !ohi && nseek < MAX_SEEK) {
                    seek_sample[nseek] = slo;
                    seek_off[nseek] = olo;
                    nseek++;
                }
                bp += 18u * 8u;
            }
            len -= (bp >> 3) - base;
        }
        /* skip the (rest of the) block: what was not read above */
        if (skip_bytes(len)) return COREB_DEC_ESHORT;
        if (last) break;
    }
    if (!have_info)
        return COREB_DEC_ECORRUPT;
    if (si_ch > MAX_CH || si_bps < 4u || si_bps > 24u || si_max_block > MAX_BLOCK || !si_rate)
        return COREB_DEC_EFORMAT;
    first_frame = ib_abs + (bp >> 3);
    info->rate = si_rate;
    info->channels = si_ch;
    info->bits = si_bps;
    info->frames_lo = si_total_lo;
    info->frames_hi = si_total_hi;
    return 0;
}

static HOT int flac_decode(int32_t *out, uint32_t max)
{
    for (;;) {
        if (blk_pos >= blk_len) {
            int r;
            /* the last sample STREAMINFO promised is out and no frame follows at once: the end, whatever else the file
               holds; a search through 1 MB of it took longer than the PCM ring lasts (M-054) */
            if (blk_len && !si_total_hi && si_total_lo && blk_first + blk_len >= si_total_lo) {
                if (!need(2))
                    return COREB_DEC_END;
                const uint8_t *p = ib + (bp >> 3);
                if (p[0] != 0xFFu || (p[1] & 0xFEu) != 0xF8u)
                    return COREB_DEC_END;
            }
            do {
                r = decode_frame();
            } while (r < 0);                    /* not a frame / a broken one counted in decode_frame */
            if (!r)
                return COREB_DEC_END;
        }
        uint32_t avail = blk_len - blk_pos;
        if (discard) {
            uint32_t d = discard < avail ? discard : avail;
            discard -= d;
            blk_pos += d;
            continue;
        }
        uint32_t n = avail < max ? avail : max;
        unsigned sh = 32u - si_bps;
        const int32_t *a = smp0 + blk_pos;
        if (si_ch == 2u) {
            const int32_t *b = smp1 + blk_pos;
            for (uint32_t i = 0; i < n; i++) {
                out[2u * i] = (int32_t)((uint32_t)a[i] << sh);
                out[2u * i + 1u] = (int32_t)((uint32_t)b[i] << sh);
            }
        } else {
            for (uint32_t i = 0; i < n; i++)
                out[i] = (int32_t)((uint32_t)a[i] << sh);
        }
        blk_pos += n;
        return (int)n;
    }
}

/* a frame header at p (18 bytes readable): 1 and its first sample. The same checks as decode_frame() */
static int header_at(const uint8_t *p, uint32_t *first)
{
    if (p[0] != 0xFFu || (p[1] & 0xFEu) != 0xF8u)
        return 0;
    unsigned bs = p[2] >> 4, sr = p[2] & 15u, ch = p[3] >> 4, ss = (p[3] >> 1) & 7u;
    if ((p[3] & 1u) || !bs || sr == 15u || ch > 10u || ss == 3u || (ch < 8u ? ch + 1u : 2u) != si_ch ||
        (ss && bps_code[ss] != si_bps))
        return 0;
    uint32_t v = p[4], n = 5;
    if (v & 0x80u) {
        unsigned more = 0;
        while (more < 7u && (v & (0x80u >> more))) more++;
        if (more < 2u || (v == 0xFFu)) return 0;
        v &= 0x7Fu >> more;
        while (--more) {
            if ((p[n] & 0xC0u) != 0x80u) return 0;
            v = v << 6 | (p[n++] & 0x3Fu);
        }
    }
    n += bs == 6u ? 1u : bs == 7u ? 2u : 0u;
    uint32_t rate = sr == 12u ? p[n] * 1000u : sr == 13u ? be(p + n, 2) : sr == 14u ? be(p + n, 2) * 10u :
                    sr ? rate_code[sr] : si_rate;
    n += sr == 12u ? 1u : sr > 12u ? 2u : 0u;
    if (rate != si_rate || crc8(p, n) != p[n])
        return 0;
    *first = (p[1] & 1u) ? v : v * si_min_block;
    return 1;
}

/* The first frame header in [off, end) of the frames, at most 64 KB on (a frame of 8192 samples is shorter): 1, its
   offset and first sample; 0 = none, -1 = no answer from core A. The input buffer is free during a seek. */
static int probe(uint32_t off, uint32_t end, uint32_t *at, uint32_t *first)
{
    for (unsigned k = 0; k < 17u && off < end; k++) {
        uint32_t n = svc->read_at(first_frame + off, ib, INBUF);
        if (n < 18u)
            return n ? 0 : -1;
        for (uint32_t i = 0; i + 18u <= n && off + i < end; i++)
            if (header_at(ib + i, first)) { *at = off + i; return 1; }
        off += n - 17u;
    }
    return 0;
}

/* Seek: bracket the target between two known points (SEEKTABLE entries, the first frame, the end of the stream),
   interpolate the byte position, start two maximal frames early. Where core A answers read_at, the frame found there
   is looked at and the bracket narrowed until it lies shortly before the target: the file's size may count more than
   frames (M-056). decode_frame() then skips whole frames up to the
   one that holds the target (header only, no decoding) and drops the samples before it in that frame. */
static int flac_seek(uint32_t frame, uint32_t *byte_pos, uint32_t *actual)
{
    uint32_t total = si_total_hi ? 0xFFFFFFFFu : si_total_lo;
    if (total && frame > total)
        frame = total;
    uint32_t size = svc->size ? svc->size() : 0u;
    uint32_t lo_s = 0, lo_o = 0;                /* sample, offset from the first frame */
    uint32_t span = size > first_frame ? size - first_frame : (size ? 0u : 0xFFFFFFFFu);   /* bytes of frames */
    uint32_t hi_s = total, hi_o = span == 0xFFFFFFFFu ? 0u : span;
    for (uint32_t i = 0; i < nseek; i++) {
        if (seek_off[i] >= span)
            continue;                           /* a seek point outside the stream (damaged or crafted table) */
        if (seek_sample[i] <= frame && seek_sample[i] >= lo_s) { lo_s = seek_sample[i]; lo_o = seek_off[i]; }
        if (seek_sample[i] > frame && seek_sample[i] <= hi_s) { hi_s = seek_sample[i]; hi_o = seek_off[i]; }
    }
    uint32_t off = lo_o;
    for (unsigned tries = 0; frame > lo_s && hi_s > lo_s && hi_o > lo_o; tries++) {
        uint32_t est = lo_o + (uint32_t)((uint64_t)(frame - lo_s) * (hi_o - lo_o) / (hi_s - lo_s));
        /* two maximal blocks early, in bytes at this stretch's average rate, plus a little */
        uint32_t back = (uint32_t)((uint64_t)si_max_block * 2u * (hi_o - lo_o) / (hi_s - lo_s)) + 512u;
        off = est > lo_o + back ? est - back : lo_o;
        uint32_t at, s;
        if (off == lo_o || tries >= 20u || !svc->read_at)
            break;
        if (tries >= 6u)                        /* interpolation is slow where the rate changes much: halve */
            off = lo_o + (hi_o - lo_o) / 2u;
        int r = probe(off, hi_o, &at, &s);
        if (r < 0)
            break;
        if (!r || s >= hi_s) {                  /* no frame from here on: the end of the frames lies before it */
            hi_o = off;
        } else if (s > frame) {
            hi_s = s;
            hi_o = off;
        } else {
            if (s < lo_s) break;                /* not in order: damaged, the estimate stands */
            lo_s = s;
            lo_o = off = at;
            if (frame - s <= 8u * (uint32_t)si_max_block) break;
        }
        off = lo_o;
    }
    uint32_t pos = first_frame + off;
    ib_len = 0;
    bp = 0;
    ib_abs = pos;
    ib_end = 0;
    blk_len = blk_pos = 0;
    discard = 0;
    seek_target = frame;
    seek_sync = 1;
    *byte_pos = pos;
    *actual = frame;
    return 0;
}

static void flac_close(void)
{
    svc = 0;
}

__attribute__((section(".module_entry"), used))
const struct coreb_module coreb_module_entry = {
    COREB_MOD_MAGIC, COREB_MOD_ABI, flac_probe, flac_open, flac_decode, flac_seek, flac_close,
};
