/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for a core-B codec module (built together with its .c): plays the executive's part with a file
 * behind the service table. Driven by tools/tests/test_flac_host.py and test_mp3_host.py.
 *
 *   test_module FILE OUT.raw                  decode the whole stream
 *   test_module FILE OUT.raw SEEK COUNT       open, seek to frame SEEK, decode COUNT frames
 *   test_module --chain OUT.raw FILE...       decode the files one after another into one output, each open after
 *                                             the first told that it continues the previous stream (ABI 1.3)
 *   test_module --cut OUT.raw FILE...         the same, told that it does not
 *
 * OUT.raw: the module's output as int32 little-endian (MSB-aligned samples, interleaved). stdout: one line
 * "rate channels bits frames_lo actual_seek_frame".
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/coreb_module.h"

extern const struct coreb_module coreb_module_entry;

static FILE *in;
static uint32_t in_pos, in_size;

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

/* the accelerator: none (mode CPU), or played by plain C with HIFI=fine | refused | lost N (the Nth call and on: lost,
   then refused, as the executive does) | old N (the same from an executive before 1.6, which said -1 for both) */
static int hifi_mode;                            /* 0 none, 1 fine, 2 refused, 3 lost, 4 old */
static unsigned hifi_at, hifi_calls;
static int h_hifi(int32_t *s, uint32_t n, const int32_t *q, unsigned o, unsigned sh)
{
    hifi_calls++;
    if (hifi_mode < 1 || hifi_mode == 2 || (hifi_mode > 2 && hifi_calls > hifi_at))
        return HIFI_REFUSED;
    if (hifi_mode > 2 && hifi_calls == hifi_at) {
        for (uint32_t i = 0; i < n; i++) s[i] = 0x5A5A5A5A;
        return hifi_mode == 3 ? HIFI_LOST : -1;
    }
    for (uint32_t i = o; i < n; i++) {
        int64_t a = 0;
        for (unsigned k = 0; k < o; k++) a += (int64_t)q[k] * s[i - 1u - k];
        s[i] = (int32_t)((uint32_t)s[i] + (uint32_t)(a >> sh));
    }
    return 0;
}
static uint32_t h_accel(uint32_t what, uint32_t arg)
{
    (void)arg;
    return what == COREB_ACC_MODE && hifi_mode && !(hifi_mode > 2 && hifi_calls >= hifi_at) ? 1u : 0u;   /* COREB_ACC_HIFI */
}
static uint32_t cont;                            /* --chain: the next open continues the previous stream */
static uint32_t h_cont(void) { return cont; }
/* 1.5: read_at, as the executive gives it: only during open() and seek(), the sequential stream does not move */
static int at_ok, at_r;
#define AT_CALL(x) (at_ok = 1, at_r = (x), at_ok = 0, at_r)
static uint32_t h_read_at(uint32_t off, void *dst, uint32_t n)
{
    if (!at_ok) {
        fprintf(stderr, "module: read_at outside open() / seek()\n");
        return 0;
    }
    long here = ftell(in);
    if (off >= in_size) return 0;
    if (n > in_size - off) n = in_size - off;
    fseek(in, (long)off, SEEK_SET);
    size_t got = fread(dst, 1, n, in);
    fseek(in, here, SEEK_SET);
    return (uint32_t)got;
}
static struct coreb_svc svc = { COREB_MOD_ABI, h_read, h_skip, h_pos, h_log, h_time, h_size, h_hifi, h_accel,
                                      h_cont, h_read_at };

/* one whole file into out (the --chain / --cut modes); 0 or the failing step */
static int whole(const struct coreb_module *m, const char *path, FILE *out)
{
    in = fopen(path, "rb");
    if (!in)
        return 4;
    fseek(in, 0, SEEK_END);
    in_size = (uint32_t)ftell(in);
    fseek(in, 0, SEEK_SET);
    in_pos = 0;
    struct coreb_stream_info info = { 0 };
    int r = AT_CALL(m->open(&svc, &info));
    if (r < 0) {
        printf("open %d\n", r);
        fclose(in);
        return 6;
    }
    static int32_t buf[512 * 2];
    for (;;) {
        int n = m->decode(buf, 512u);
        if (n == COREB_DEC_END)
            break;
        if (n < 0 || n > 512) {
            printf("decode %d\n", n);
            fclose(in);
            return 8;
        }
        fwrite(buf, 4, (size_t)n * info.channels, out);       /* the host is little-endian */
    }
    m->close();
    fclose(in);
    printf("%u %u %u %u\n", (unsigned)info.rate, (unsigned)info.channels, (unsigned)info.bits,
           (unsigned)info.frames_lo);
    return 0;
}

int main(int argc, char **argv)
{
    const char *hw = getenv("HIFI");
    if (hw) {
        hifi_mode = *hw == 'f' ? 1 : *hw == 'r' ? 2 : *hw == 'l' ? 3 : 4;
        const char *at = strchr(hw, ' ');
        hifi_at = at ? (unsigned)atoi(at) : 1u;
        if (hifi_mode == 4) svc.abi = 0x00010005u;
    }
    if (argc >= 4 && (!strcmp(argv[1], "--chain") || !strcmp(argv[1], "--cut"))) {
        const struct coreb_module *m = &coreb_module_entry;
        FILE *out = fopen(argv[2], "wb");
        if (!out)
            return 4;
        for (int i = 3; i < argc; i++) {
            cont = i > 3 && !strcmp(argv[1], "--chain");
            int e = whole(m, argv[i], out);
            if (e)
                return e;
        }
        fclose(out);
        return 0;
    }
    if (argc != 3 && argc != 5) {
        fprintf(stderr, "usage: %s FILE OUT [SEEK COUNT]\n", argv[0]);
        return 2;
    }
    const struct coreb_module *m = &coreb_module_entry;
    if (m->magic != COREB_MOD_MAGIC || (m->abi >> 16) != (COREB_MOD_ABI >> 16))
        return 3;
    in = fopen(argv[1], "rb");
    FILE *out = fopen(argv[2], "wb");
    if (!in || !out)
        return 4;
    fseek(in, 0, SEEK_END);
    in_size = (uint32_t)ftell(in);
    fseek(in, 0, SEEK_SET);
    uint8_t head[16] = { 0 };
    size_t hn = fread(head, 1, sizeof head, in);
    fseek(in, 0, SEEK_SET);
    if (m->probe(head, (uint32_t)hn) <= 0) {
        printf("probe 0\n");
        return 5;
    }
    struct coreb_stream_info info = { 0 };
    int r = AT_CALL(m->open(&svc, &info));
    if (r < 0) {
        printf("open %d\n", r);
        return 6;
    }
    uint32_t actual = 0, limit = 0xFFFFFFFFu;
    if (argc == 5) {
        uint32_t bp = 0;
        if (AT_CALL(m->seek((uint32_t)strtoul(argv[3], 0, 0), &bp, &actual)) < 0)
            return 7;
        fseek(in, (long)bp, SEEK_SET);          /* core A restarts the input at that byte */
        in_pos = bp;
        limit = (uint32_t)strtoul(argv[4], 0, 0);
    }
    static int32_t buf[512 * 2];
    uint64_t frames = 0;
    while (frames < limit) {
        uint32_t want = limit - frames < 512u ? (uint32_t)(limit - frames) : 512u;
        int n = m->decode(buf, want);
        if (n == COREB_DEC_END)
            break;
        if (n < 0 || n > (int)want) {
            printf("decode %d\n", n);
            return 8;
        }
        for (int i = 0; i < n * info.channels; i++) {
            uint32_t v = (uint32_t)buf[i];
            uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
            fwrite(b, 1, 4, out);
        }
        frames += (uint32_t)n;
    }
    m->close();
    fclose(out);
    printf("%u %u %u %u %u\n", (unsigned)info.rate, (unsigned)info.channels, (unsigned)info.bits, (unsigned)info.frames_lo,
           (unsigned)actual);
    return 0;
}
