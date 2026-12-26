/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host test of the font service for apps (services/appsrv/font/font_app.c) over real font files read by the base's
 * reader (services/res/fontfile.c): the image's own file (D-039: complete strikes) and a volume's file (F-006). An
 * app that does not ask sees the volume's file alone, as before; with FNT_ALL one list, the image's strikes first,
 * with their flags, each glyph from its own file; the volume's file going away leaves the image's strikes where they
 * were; with nothing to serve, SYS_ESTATE.
 *
 *   test_fontapp IMAGE.mfnt VOLUME.mfnt      prints "N checks, M failures"
 *
 * Driven by tools/tests/test_fontfile_host.py.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "munix/appsrv_font.h"

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* the parts of the app server and the port the service uses */
static appsrv_fn served;
static void *served_ctx;
void appsrv_add(struct appsrv *s, unsigned cap, appsrv_fn fn, void *ctx)
{
    (void)s;
    if (cap == APP_CAP_FONT) { served = fn; served_ctx = ctx; }
}
int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n) { (void)c; (void)p; (void)n; return 1; }
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t old) { (void)old; }

/* a font file in memory, read a sector at a time */
struct mem { uint8_t *b; uint32_t len; };
static int mem_read(void *ctx, uint32_t n, uint8_t *buf)
{
    struct mem *m = ctx;
    if ((uint64_t)n * 512u >= m->len) return -1;
    uint32_t k = m->len - n * 512u < 512u ? m->len - n * 512u : 512u;
    memset(buf, 0, 512);
    memcpy(buf, m->b + n * 512u, k);
    return 0;
}
static struct mem load(const char *path)
{
    struct mem m = { 0, 0 };
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    m.len = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    m.b = malloc(m.len);
    if (!m.b || fread(m.b, 1, m.len, f) != m.len) { perror(path); exit(2); }
    fclose(f);
    return m;
}

static struct appsrv_caller caller;
static int32_t call(k_msg_t *m) { return served(served_ctx, &caller, m); }
static int32_t info(uint32_t s, k_msg_t *m)
{
    memset(m, 0, sizeof *m);
    m->w[0] = FNT_INFO;
    m->w[1] = s;
    return call(m);
}
/* the app's memory: requests carry 32-bit addresses, as on the device, so below 4 GB here too */
static uint32_t *cps;
static uint8_t *out;
#define OUT_SIZE 1024u

/* one glyph of strike s: its record's flags (FNT_MISSING or 0), -1 for a refusal */
static int glyph(uint32_t s, uint32_t cp)
{
    cps[0] = cp;
    k_msg_t m = { { FNT_GLYPHS, s, (uint32_t)(uintptr_t)cps, 1, (uint32_t)(uintptr_t)out, OUT_SIZE } };
    if (call(&m) != APP_OK || m.w[2] != 1) return -1;
    const struct fnt_glyph *g = (const struct fnt_glyph *)(void *)out;
    return g->cp == cp ? g->flags : -1;
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: test_fontapp IMAGE.mfnt VOLUME.mfnt\n"); return 2; }
    uint8_t *low = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (low == MAP_FAILED || (uintptr_t)low + 4096u > 0xFFFFFFFFu) {
        printf("SKIP: no memory below 4 GB\n");
        return 0;
    }
    cps = (uint32_t *)(void *)low;
    out = low + 64;
    struct mem mi = load(argv[1]), mv = load(argv[2]);
    static struct fontfile fi, fv;
    static struct ff_sector ci[2], cv[2];
    CHECK(ff_open(&fi, mem_read, &mi, (mi.len + 511u) / 512u, ci, 2) == 0 && fi.nstrikes >= 1);
    CHECK(ff_open(&fv, mem_read, &mv, (mv.len + 511u) / 512u, cv, 2) == 0 && fv.nstrikes >= 1);
    unsigned ni = fi.nstrikes, nv = fv.nstrikes;

    static struct fontapp a;
    fontapp_init(&a, 0);
    k_msg_t m;
    CHECK(info(0, &m) == SYS_ESTATE && m.w[1] == 0);              /* no file at all */
    uint32_t gen0 = m.w[4];

    /* the volume's file alone: as before D-039, index 0 is its first strike, no flags */
    fontapp_set(&a, &fv);
    CHECK(info(0, &m) == APP_OK && m.w[1] == 1 && (m.w[3] >> 24) == 0 && m.w[4] != gen0);
    CHECK(info(nv, &m) == APP_OK && m.w[1] == 0);
    CHECK(glyph(0, 0x3042) == 0);                                  /* the volume's file has it */

    /* the image's file joins. An app that does not ask (no FNT_ALL) sees the volume's file alone, as before: its
       closest-size pick cannot land on a complete strike that lacks the text's characters */
    fontapp_set_image(&a, &fi);
    CHECK(info(0, &m) == APP_OK && m.w[1] == 1 && (m.w[3] >> 24) == 0 && (m.w[2] & 0xFFu) == fv.strike[0].size);
    uint32_t gen1 = m.w[4];
    CHECK(gen1 != gen0);
    CHECK(info(nv, &m) == APP_OK && m.w[1] == 0);
    CHECK(glyph(0, 0x3042) == 0);                                  /* non-Latin text keeps its glyphs */

    /* with FNT_ALL: the whole list, the image's strikes first and complete, the volume's after them */
    for (unsigned s = 0; s < ni; s++) {
        CHECK(info(FNT_ALL | s, &m) == APP_OK && m.w[1] == 1 && ((m.w[3] >> 24) & FNT_COMPLETE));
        CHECK((m.w[2] & 0xFFu) == fi.strike[s].size && ((m.w[2] >> 16) & 0xFFu) == fi.strike[s].style);
    }
    CHECK(info(FNT_ALL | ni, &m) == APP_OK && m.w[1] == 1 && (m.w[3] >> 24) == 0 &&
          (m.w[2] & 0xFFu) == fv.strike[0].size);
    CHECK(info(FNT_ALL | (ni + nv), &m) == APP_OK && m.w[1] == 0);
    CHECK(glyph(FNT_ALL | 0, 'A') == 0);                           /* the image's: the built-in set */
    CHECK(glyph(FNT_ALL | 0, 0x3042) == FNT_MISSING);              /* ... and only that */
    CHECK(glyph(FNT_ALL | ni, 0x3042) == 0 && glyph(FNT_ALL | ni, 'A') == FNT_MISSING);   /* the volume's */
    CHECK(glyph(FNT_ALL | (ni + nv), 'A') == -1);                  /* past the last: refused */

    /* the card goes: the image's strikes stay where they were; without FNT_ALL there is no file again */
    fontapp_set(&a, 0);
    CHECK(info(FNT_ALL | 0, &m) == APP_OK && m.w[1] == 1 && ((m.w[3] >> 24) & FNT_COMPLETE) && m.w[4] != gen1);
    CHECK(info(FNT_ALL | ni, &m) == APP_OK && m.w[1] == 0);
    CHECK(glyph(FNT_ALL | 0, 'A') == 0 && glyph(FNT_ALL | ni, 0x3042) == -1);
    CHECK(info(0, &m) == SYS_ESTATE && glyph(0, 'A') == -1);

    printf("%d checks, %d failures\n", checks, failures);
    free(mi.b);
    free(mv.b);
    return failures ? 1 : 0;
}
