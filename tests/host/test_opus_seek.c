/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for the Opus module's length and seeking (coreb/modules/opus/opus.c, RFC 7845 § 4.4-4.6), driven by
 * tools/tests/test_opus_host.py. It plays the executive with a file behind the service table, like test_module.c,
 * and also counts every read_at call and checks the executive's rules for it (only during open() and seek(), n at
 * most COREB_DATA_SIZE; that dst lies in the module's data is checked by the executive on the device, and by
 * AddressSanitizer here).
 *
 *   test_opus_seek [-f] [-n N] FILE OUT [T1 ...]   open; then for each target Ti: seek to frame Ti and decode
 *                                              to the end (or N frames) into OUT.i (int32 little-endian, interleaved)
 *   -f: every read_at fails (returns 0), as when core A cannot answer
 *
 * stdout: "open RATE CHANNELS FRAMES READS", then per seek "seek BYTE_POS ACTUAL READS FRAMES_OUT".
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/coreb_module.h"
#include "munix/coreb_proto.h"

extern const struct coreb_module coreb_module_entry;

static FILE *in;
static uint32_t in_pos, in_size;
static int at_ok, fail_at;
static unsigned at_calls;

static uint32_t h_read(void *dst, uint32_t n)
{
    size_t got = fread(dst, 1, n, in);
    in_pos += (uint32_t)got;
    return (uint32_t)got;
}
static uint32_t h_skip(uint32_t n)
{
    uint32_t left = in_size - in_pos;
    if (n > left) n = left;
    fseek(in, (long)n, SEEK_CUR);
    in_pos += n;
    return n;
}
static uint32_t h_pos(void) { return in_pos; }
static void h_log(const char *s) { fprintf(stderr, "module: %s\n", s); }
static uint32_t h_time(void) { return 0; }
static uint32_t h_size(void) { return in_size; }
static int h_hifi(int32_t *s, uint32_t n, const int32_t *q, unsigned o, unsigned sh)
{
    (void)s; (void)n; (void)q; (void)o; (void)sh;
    return -1;
}
static uint32_t h_accel(uint32_t what, uint32_t arg) { (void)what; (void)arg; return 0; }
static uint32_t h_cont(void) { return 0; }

static uint32_t h_read_at(uint32_t off, void *dst, uint32_t n)
{
    at_calls++;
    if (!at_ok || !n || n > COREB_DATA_SIZE) {
        fprintf(stderr, "module: read_at breaks the rules (inside %d, n %u)\n", at_ok, n);
        exit(9);
    }
    if (fail_at || off >= in_size) return 0;
    if (n > in_size - off) n = in_size - off;
    long here = ftell(in);
    fseek(in, (long)off, SEEK_SET);
    size_t got = fread(dst, 1, n, in);
    fseek(in, here, SEEK_SET);
    return (uint32_t)got;
}

static const struct coreb_svc svc = { COREB_MOD_ABI, h_read, h_skip, h_pos, h_log, h_time, h_size, h_hifi, h_accel,
                                      h_cont, h_read_at };

int main(int argc, char **argv)
{
    int a = 1;
    uint32_t limit = 0xFFFFFFFFu;
    for (;;) {
        if (a < argc && !strcmp(argv[a], "-f")) { fail_at = 1; a++; }
        else if (a + 1 < argc && !strcmp(argv[a], "-n")) { limit = (uint32_t)strtoul(argv[a + 1], 0, 0); a += 2; }
        else break;
    }
    if (argc - a < 2) {
        fprintf(stderr, "usage: %s [-f] [-n N] FILE OUT [T1 ...]\n", argv[0]);
        return 2;
    }
    const struct coreb_module *m = &coreb_module_entry;
    in = fopen(argv[a], "rb");
    if (!in) return 2;
    fseek(in, 0, SEEK_END);
    in_size = (uint32_t)ftell(in);
    fseek(in, 0, SEEK_SET);
    struct coreb_stream_info info;
    memset(&info, 0, sizeof info);
    at_calls = 0;
    at_ok = 1;
    int r = m->open(&svc, &info);
    at_ok = 0;
    if (r) {
        printf("open %d\n", r);
        return 6;
    }
    printf("open %u %u %u %u\n", info.rate, info.channels, info.frames_lo, at_calls);
    static int32_t buf[4096 * 2];
    for (int i = a + 2; i < argc; i++) {
        uint32_t bp = 0, actual = 0;
        at_calls = 0;
        at_ok = 1;
        r = m->seek((uint32_t)strtoul(argv[i], 0, 0), &bp, &actual);
        at_ok = 0;
        if (r < 0) {
            printf("seek %d\n", r);
            return 7;
        }
        if (bp > in_size) return 7;
        fseek(in, (long)bp, SEEK_SET);           /* core A restarts the input at that byte */
        in_pos = bp;
        char name[4096];
        snprintf(name, sizeof name, "%s.%d", argv[a + 1], i - a - 2);
        FILE *out = fopen(name, "wb");
        if (!out) return 2;
        uint32_t frames = 0;
        while (frames < limit) {
            uint32_t want = limit - frames < 4096u ? limit - frames : 4096u;
            int n = m->decode(buf, want);
            if (n <= 0) {
                if (n < 0) fprintf(stderr, "decode %d\n", n);
                break;
            }
            fwrite(buf, 4, (size_t)n * info.channels, out);
            frames += (uint32_t)n;
        }
        fclose(out);
        printf("seek %u %u %u %u\n", bp, actual, at_calls, frames);
    }
    m->close();
    fclose(in);
    return 0;
}
