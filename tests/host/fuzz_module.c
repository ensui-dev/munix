/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * libFuzzer harness for a core-B codec module (built together with its .c by tools/fuzz_modules.sh). Core B has no
 * MPU, so a module that reads or writes outside its buffers on a crafted file could corrupt the executive or the
 * shared rings: every module parses untrusted files and must survive any input.
 *
 * One input = one file in memory behind the executive's service table. Per input: probe, open, decode (request
 * sizes vary with the input), a seek to a frame derived from the input with the input restarted where the module
 * says, decode again, a second open on the same data (open doubles as the reset between streams), close.
 * Checked besides AddressSanitizer / UBSan: open's stream info is sane, decode never returns more frames than asked,
 * output buffers are exactly the requested size (an overrun is a heap overflow), seek's byte position lies inside
 * the stream, and a stream ends within a bounded number of decode calls.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "munix/coreb_module.h"

extern const struct coreb_module coreb_module_entry;

static const uint8_t *f_data;
static uint32_t f_size, f_pos;

static uint32_t h_read(void *dst, uint32_t n)
{
    uint32_t left = f_size - f_pos;
    if (n > left) n = left;
    memcpy(dst, f_data + f_pos, n);
    f_pos += n;
    return n;
}
static uint32_t h_skip(uint32_t n)
{
    uint32_t left = f_size - f_pos;
    if (n > left) n = left;
    f_pos += n;
    return n;
}
static uint32_t h_pos(void) { return f_pos; }
static void h_log(const char *s) { (void)s; }
static uint32_t h_time(void) { return 0; }
static uint32_t h_size(void) { return f_size; }

static int h_hifi(int32_t *s, uint32_t n, const int32_t *q, unsigned o, unsigned sh)
{
    (void)s; (void)n; (void)q; (void)o; (void)sh;
    return -1;                                   /* no accelerator on the host */
}
static uint32_t h_accel(uint32_t what, uint32_t arg) { (void)what; (void)arg; return 0; }   /* mode CPU */
static uint32_t cont;                            /* the second open of an input claims to continue the first */
static uint32_t h_cont(void) { return cont; }
/* 1.5: read_at, as the executive gives it: only during open() and seek(), the sequential stream does not move */
static int at_ok, at_r;
#define AT_CALL(x) (at_ok = 1, at_r = (x), at_ok = 0, at_r)
static uint32_t h_read_at(uint32_t off, void *dst, uint32_t n)
{
    if (!at_ok || off >= f_size) return 0;
    if (n > f_size - off) n = f_size - off;
    memcpy(dst, f_data + off, n);
    return n;
}
static const struct coreb_svc svc = { COREB_MOD_ABI, h_read, h_skip, h_pos, h_log, h_time, h_size, h_hifi, h_accel,
                                      h_cont, h_read_at };

#define FRAMES_MAX 400000u                      /* per pass: about 9 s at 44.1 kHz */
#define CALLS_MAX 20000u

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

/* decode until the end, an error or `limit` frames; returns frames */
static uint32_t pass(const struct coreb_stream_info *info, uint32_t limit, uint32_t seed)
{
    uint32_t frames = 0;
    for (uint32_t calls = 0; frames < limit; calls++) {
        if (calls >= CALLS_MAX)
            __builtin_trap();                    /* returns 1..n frames forever without consuming: a hang */
        seed = mix(seed, calls);
        uint32_t want = (seed & 7u) ? 512u : 1u + (seed >> 8) % 512u;
        if (want > limit - frames) want = limit - frames;
        int32_t *out = malloc((size_t)want * info->channels * sizeof(int32_t));
        int n = coreb_module_entry.decode(out, want);
        free(out);
        if (n <= 0)
            break;
        if ((uint32_t)n > want)
            __builtin_trap();
        frames += (uint32_t)n;
    }
    return frames;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > (1u << 22))
        return 0;
    const struct coreb_module *m = &coreb_module_entry;
    f_data = data;
    f_size = (uint32_t)size;
    f_pos = 0;
    uint32_t seed = 2166136261u;
    for (size_t i = 0; i < size && i < 64u; i++)
        seed = mix(seed, data[i]);
    seed = mix(seed, (uint32_t)size);

    (void)m->probe(data, size < 16u ? (uint32_t)size : 16u);
    struct coreb_stream_info info;
    memset(&info, 0xA5, sizeof info);
    if (AT_CALL(m->open(&svc, &info)) >= 0) {
        if (info.channels < 1u || info.channels > 2u || info.rate == 0u || info.rate > COREB_RATE_MAX)
            __builtin_trap();
        (void)pass(&info, FRAMES_MAX, seed);
        if (m->seek) {
            uint32_t target = (seed >> 3) % 200000u, bp = 0, actual = 0;
            if (AT_CALL(m->seek(target, &bp, &actual)) >= 0) {
                if (bp > f_size)
                    __builtin_trap();
                f_pos = bp;                       /* core A restarts the input at that byte */
                (void)pass(&info, 8192u, seed ^ 0x5bd1e995u);
            }
        }
        m->close();
    }
    /* the same bytes as the next stream: open must reset everything; half the inputs claim it continues the first
       (module ABI 1.3), whatever state the first left */
    f_pos = 0;
    memset(&info, 0x5A, sizeof info);
    cont = seed & 1u;
    if (AT_CALL(m->open(&svc, &info)) >= 0) {
        cont = 0;
        if (info.channels < 1u || info.channels > 2u || info.rate == 0u || info.rate > COREB_RATE_MAX)
            __builtin_trap();
        (void)pass(&info, 4096u, seed ^ 1u);
        m->close();
    }
    cont = 0;
    return 0;
}
