/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host test of the theme files' service (services/appsrv/theme/theme_app.c) through the browser's service, over two
 * FAT32 volumes: the list (sorted, the internal volume's names first, no damaged or foreign files), reads by name at
 * any offset against the files themselves, a browser session and its picture buffer left usable, a card pulled before
 * and during a request, read errors, bad pointers.
 *
 *   test_themeapp CARD.img INTERNAL.img EXPECTED      EXPECTED: per theme "name volume length app_len path" lines
 *
 * Driven by tools/tests/test_themeapp_host.py.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/appsrv_theme.h"
#include "munix/svc_browser.h"

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static appsrv_fn served;
static void *served_ctx;
void appsrv_add(struct appsrv *s, unsigned cap, appsrv_fn fn, void *ctx) { (void)s; if (cap == APP_CAP_MUSIC) { served = fn; served_ctx = ctx; } }
static uint8_t region[16384] __attribute__((aligned(8)));
int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n)
{
    uintptr_t a = (uintptr_t)region;
    (void)c;
    return p >= a && n <= sizeof region && p - a <= sizeof region - n;
}
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t old) { (void)old; }

struct img { uint8_t *b; uint32_t len, reads, fail_at; };   /* fail_at: this read and later ones fail (0: none) */
static struct brapp bra;
static uint32_t pull_at;                         /* the card is pulled during this card read (0: never) */
static struct img img[2];
static int rd(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    struct img *m = ctx;
    m->reads++;
    if (pull_at && m == &img[0] && m->reads == pull_at) brapp_volume(&bra, 0, 0);
    if (m->fail_at && m->reads >= m->fail_at) return -1;
    if (((uint64_t)lba + n) * 512u > m->len) return -1;
    memcpy(buf, m->b + (size_t)lba * 512u, n * 512u);
    return 0;
}
static struct img load(const char *path)
{
    struct img m = { 0 };
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    m.len = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    m.b = malloc(m.len + 1u);
    if (!m.b || fread(m.b, 1, m.len, f) != m.len) { perror(path); exit(2); }
    fclose(f);
    return m;
}

static struct k_task app_task = { .flags = K_TASK_USER }, sys_task;
static struct k_task *task = &app_task;
static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d, k_msg_t *m)
{
    struct appsrv_caller who = { 0, task, 0 };
    *m = (k_msg_t){ { op, a, b, c, d, 0 } };
    int32_t r = served(served_ctx, &who, m);
    CHECK(!brapp_busy(&bra));
    return r;
}
#define AT(o) ((uint32_t)(uintptr_t)(region + (o)))
static int32_t list(uint32_t i, k_msg_t *m) { memset(region, 0xEE, 64); return call(THM_LIST, i, AT(0), sizeof(struct thm_item), 0, m); }
static uint32_t count(void)
{
    k_msg_t m;
    uint32_t n = 0;
    while (list(n, &m) == APP_OK && m.w[1]) n++;
    return n;
}
static int32_t get(const char *name, uint32_t off, uint32_t n, k_msg_t *m)
{
    memset(region + 1024, 0, THM_NAME);
    strncpy((char *)region + 1024, name, THM_NAME - 1u);
    memset(region + 2048, 0xEE, 9000);
    return call(THM_READ, AT(1024), off, AT(2048), n, m);
}

/* the product's sectors for the copy: the flash, its errors and a power cut (nothing written from then on) */
static uint8_t flash[THMAPP_KEEP_SECTORS + 2][512];
static uint32_t fl_reads, fl_writes, rd_fail, wr_fail, cut_at;
static int fl_rd(void *ctx, uint32_t lba, uint32_t n, void *b)
{
    (void)ctx;
    CHECK(n == 1 && lba >= 100 && lba < 100 + THMAPP_KEEP_SECTORS);
    if (++fl_reads == rd_fail) return -1;
    memcpy(b, flash[1 + lba - 100], 512);
    return 0;
}
static int fl_wr(void *ctx, uint32_t lba, uint32_t n, const void *b)
{
    (void)ctx;
    CHECK(n == 1 && lba >= 100 && lba < 100 + THMAPP_KEEP_SECTORS);
    if (++fl_writes == wr_fail) return -1;
    if (cut_at && fl_writes >= cut_at) return 0;
    memcpy(flash[1 + lba - 100], b, 512);
    return 0;
}
static char chosen_name[THM_NAME];
static void chosen(char name[THM_NAME]) { memcpy(name, chosen_name, THM_NAME); }
static void choose(const char *s) { memset(chosen_name, 0, THM_NAME); strncpy(chosen_name, s, THM_NAME - 1u); }
static int32_t kept(k_msg_t *m) { task = &sys_task; int32_t r = call(THMAPP_KEEP, 0, 0, 0, 0, m); task = &app_task; return r; }

static void test_keep(struct thmapp *thm, const char *amber, const char *beta, const char *alpha)
{
    static uint32_t buf[128], whole[UI_THM_MAX / 4u];
    static struct thmapp_keep k = { .io = { 0, fl_rd, fl_wr }, .lba = 100, .chosen = chosen, .buf = buf };
    struct ui_thm t;
    k_msg_t m;
    struct img a = load(amber), b = load(beta);
#define LOADS(name) (choose(name), thmapp_keep_load(&k.io, 100, chosen_name, 1, whole, &t) == 0)
    uint32_t sa = (a.len + 511u) / 512u, sb = (b.len + 511u) / 512u;
    memset(flash, 0xFF, sizeof flash);
    unsigned dirt = 0;                                               /* the disk behind Amber's end: an older file's */
    for (uint32_t at = 0; a.len % 512u && at + 512u <= img[1].len; at += 512u)
        if (!memcmp(img[1].b + at, a.b + (sa - 1u) * 512u, a.len % 512u)) { memset(img[1].b + at + a.len % 512u, 0x5A, 512u - a.len % 512u); dirt++; }
    CHECK(dirt);
    CHECK(kept(&m) == SYS_EINVAL);                                   /* a product without a copy */
    thmapp_keep_in(thm, &k);
    CHECK(call(THMAPP_KEEP, 0, 0, 0, 0, &m) == SYS_EINVAL && !fl_writes);        /* an app may not ask */
    CHECK(!LOADS("Amber") && !LOADS(""));                            /* erased flash */
    CHECK(kept(&m) == APP_OK && !fl_writes);                         /* none chosen */
    choose("nosuch");
    CHECK(kept(&m) == APP_OK && !fl_writes && get("Amber", 0, 64, &m) == APP_OK && !fl_writes);  /* not the chosen one */
    choose("Amber");
    CHECK(kept(&m) == APP_OK && fl_writes == sa && k.writes == sa && !k.errors);
    CHECK(LOADS("Amber") && !memcmp(whole, a.b, a.len) && t.f->len == a.len);
    CHECK(!LOADS("Beta") && !LOADS("amber"));                        /* its name must be the setting's */
    choose("Amber");
    CHECK(thmapp_keep_load(&k.io, 100, chosen_name, 0, whole, &t) != 0);         /* the other frame-buffer order */
    for (uint32_t i = a.len % 512u; i && i < 512u; i++) CHECK(!flash[sa][i]);    /* nothing of the disk behind it */
    CHECK(kept(&m) == APP_OK && fl_writes == sa);                    /* right already: not written again */
    flash[2][7] ^= 1;                                                /* a sector gone bad: the app's first read mends it */
    CHECK(!LOADS("Amber"));
    CHECK(get("Amber", 64, 64, &m) == APP_OK && fl_writes == sa);
    CHECK(get("Amber", 0, 8192, &m) == APP_OK && m.w[1] == a.len && !memcmp(region + 2048, a.b, a.len) && fl_writes == sa + 1u);
    CHECK(LOADS("Amber"));
    /* the card out: the chosen theme is read from the copy, no other one, and it is not listed */
    choose("Beta"); (void)kept(&m);
    struct fs_vol *sd = bra.vol[0];
    uint32_t all = count();
    brapp_volume(&bra, 0, 0);
    CHECK(count() < all);
    for (uint32_t off = 0; off <= b.len + 3u; off += 97) {
        uint32_t part = off < b.len ? (b.len - off < 700u ? b.len - off : 700u) : 0u;
        CHECK(get("Beta", off, 700, &m) == APP_OK && m.w[1] == part && !memcmp(region + 2048, b.b + (part ? off : 0), part));
        CHECK(region[2048 + part] == 0xEE);
    }
    CHECK(get("Beta", 0, 8192, &m) == APP_OK && m.w[1] == b.len && !memcmp(region + 2048, b.b, b.len));
    CHECK(get(alpha, 0, 64, &m) == SYS_ESTATE && get("nosuch", 0, 64, &m) == SYS_ESTATE);
    for (uint32_t bad = 1; bad <= 2; bad++) { rd_fail = fl_reads + bad; CHECK(get("Beta", 0, 64, &m) == SYS_ESTATE); }
    choose(alpha);                                                   /* chosen, but the copy is Beta's */
    CHECK(get(alpha, 0, 64, &m) == SYS_ESTATE && get("Beta", 0, 64, &m) == SYS_ESTATE);
    choose("Beta");
    uint32_t keep_len = ((struct ui_thm_file *)(void *)flash[1])->len;
    ((struct ui_thm_file *)(void *)flash[1])->len = 0xFFFFFFF0u;     /* a copy that lies about its length */
    CHECK(get("Beta", 0, 8192, &m) == SYS_ESTATE);
    ((struct ui_thm_file *)(void *)flash[1])->len = keep_len;
    brapp_volume(&bra, 0, sd);
    CHECK(count() == all);
    choose("Amber"); (void)kept(&m);

    choose(alpha);
    CHECK(kept(&m) == APP_OK && LOADS(alpha));
    /* a power cut before each write, over a theme that differs in every sector: never a mix that loads */
#define OTHER() do { for (uint32_t i = 0; i < sb * 512u; i++) flash[1 + i / 512u][i % 512u] = i < b.len ? (uint8_t)~b.b[i] : 1u; } while (0)
    for (uint32_t c = 1; c <= sb; c++) {
        OTHER();
        cut_at = fl_writes + c;
        choose("Beta"); (void)kept(&m);
        cut_at = 0;
        CHECK(fl_writes >= c && !LOADS("Beta"));
        CHECK(kept(&m) == APP_OK && LOADS("Beta") && !memcmp(whole, b.b, b.len));
    }
    choose("Amber"); (void)kept(&m);                                 /* the cut before the first: the old one stays */
    cut_at = fl_writes + 1u;
    choose("Beta"); (void)kept(&m);
    cut_at = 0;
    CHECK(!LOADS("Beta") && LOADS("Amber"));
    /* a write or a read of the flash that fails, a card pulled at each of its reads: no whole wrong copy */
    OTHER();
    uint32_t e = k.errors;
    wr_fail = fl_writes + 2u;
    choose("Beta");
    CHECK(kept(&m) == APP_OK && k.errors == e + 1u && !LOADS("Beta"));
    choose("Beta"); rd_fail = fl_reads + 1u;
    CHECK(kept(&m) == APP_OK && LOADS("Beta"));                      /* (an unreadable sector is written) */
    rd_fail = fl_reads + 2u;
    CHECK(!LOADS("Beta") && LOADS("Beta"));
    for (uint32_t r = 1; r < 30; r++) {
        OTHER();
        brapp_volume(&bra, 0, bra.vol[0]);
        pull_at = img[0].reads + r;
        struct fs_vol *card = bra.vol[0];
        choose("Beta"); (void)kept(&m);
        pull_at = 0;
        if (LOADS("Beta")) CHECK(!memcmp(whole, b.b, b.len));
        brapp_volume(&bra, 0, card);
    }
    for (unsigned i = 0; i < 512; i++) CHECK(flash[0][i] == 0xFF && flash[THMAPP_KEEP_SECTORS + 1][i] == 0xFF);
    /* a header that lies about its length is refused before anything is read past the buffer */
    choose("Beta"); (void)kept(&m);
    ((struct ui_thm_file *)(void *)flash[1])->len = 0xFFFFFFF0u;
    CHECK(!LOADS("Beta"));
    thmapp_keep_in(thm, 0);
    free(a.b);
    free(b.b);
}

int main(int argc, char **argv)
{
    static struct fs_vol card, internal;
    static struct thmapp thm;
    static struct thmapp_ref ref[THM_MAX];
    if (argc != 4) return 2;
    img[0] = load(argv[1]);
    img[1] = load(argv[2]);
    CHECK(fs_mount(&card, rd, &img[0], 0, img[0].len / 512u) == 0);
    CHECK(fs_mount(&internal, rd, &img[1], 0, img[1].len / 512u) == 0);
    struct appsrv srv;
    k_msg_t m;
    brapp_init(&bra, &srv, &card, &internal);
    CHECK(call(THM_LIST, 0, AT(0), 28, 0, &m) == SYS_EINVAL);        /* an image without theme files */
    memset(ref, 0xA5, sizeof ref);                                   /* NOLOAD memory */
    thmapp_init(&thm, &bra, ref, THM_MAX, 1);
    struct thm_item *it = (struct thm_item *)(void *)region;

    /* the list and every file, against what the test wrote */
    FILE *f = fopen(argv[3], "r");
    char name[32], path[512], amber[512] = "", beta[512] = "";
    unsigned vol, len, app, n = 0, on_card = 0;
    while (f && fscanf(f, "%31s %u %u %u %511s", name, &vol, &len, &app, path) == 5) {
        CHECK(list(n, &m) == APP_OK && m.w[1] == 1 && m.w[2] == 0);
        CHECK(!strcmp(it->name, name) && it->volume == vol && it->len == len && it->app_len == app);
        struct img want = load(path);
        CHECK(want.len == len);
        if (!strcmp(name, "Amber")) strcpy(amber, path);
        if (!strcmp(name, "Beta")) strcpy(beta, path);
        CHECK(get(name, 0, 8192, &m) == APP_OK && m.w[1] == len && !memcmp(region + 2048, want.b, len));
        CHECK(region[2048 + len] == 0xEE);
        for (uint32_t off = 0; off <= len + 3u; off += 97) {         /* any offset and length, and past the end */
            uint32_t k = off < len ? (len - off < 700u ? len - off : 700u) : 0u;
            CHECK(get(name, off, 700, &m) == APP_OK && m.w[1] == k && !memcmp(region + 2048, want.b + (k ? off : 0), k));
            CHECK(region[2048 + k] == 0xEE);
        }
        free(want.b);
        on_card += !vol;
        n++;
    }
    if (f) fclose(f);
    CHECK(n >= 4 && on_card >= 2);
    CHECK(list(n, &m) == APP_OK && m.w[1] == 0 && region[0] == 0xEE);
    CHECK(list(0xFFFFFFFFu, &m) == APP_OK && m.w[1] == 0);
    uint32_t r0 = img[0].reads + img[1].reads;
    CHECK(count() == n && img[0].reads + img[1].reads == r0);        /* from RAM: no read */

    /* names are exact; bad requests */
    CHECK(get("nosuch", 0, 16, &m) == SYS_ESTATE && get("", 0, 16, &m) == SYS_ESTATE && get("AMBER", 0, 16, &m) == SYS_ESTATE);
    CHECK(get("Amber", 0, 8193, &m) == SYS_EINVAL && get("Amber", 0, 0, &m) == APP_OK && m.w[1] == 0);
    CHECK(get("Amber", 0xFFFFFFF0u, 64, &m) == APP_OK && m.w[1] == 0);
    CHECK(call(THM_LIST, 0, AT(2), 28, 0, &m) == SYS_EFAULT && call(THM_LIST, 0, AT(0), 27, 0, &m) == SYS_EINVAL);
    CHECK(call(THM_LIST, 0, AT(sizeof region - 24), 28, 0, &m) == SYS_EFAULT && call(THM_READ, 4, 0, AT(0), 4, &m) == SYS_EFAULT);
    CHECK(call(THM_READ, AT(1024), 0, AT(sizeof region - 4), 8, &m) == SYS_EFAULT && call(40, 0, 0, 0, 0, &m) == SYS_EINVAL);

    /* a browser session goes on around it */
    CHECK(call(BRS_ROOT, 0, 0, 0, 0, &m) == APP_OK && m.w[1] == 2);
    thm.listed = 0;                                                  /* the walk again: it borrows the buffers */
    CHECK(count() == n);
    CHECK(call(BRS_READ, 0, 4, AT(0), 4 * sizeof(struct brs_item), &m) == APP_OK && m.w[1] == 2 &&
          !strcmp(((struct brs_item *)(void *)region)[0].name, "MUNIX"));
    CHECK(call(BRS_ENTER, 0, 0, 0, 0, &m) == APP_OK && m.w[1] == 1);

    /* a card pulled, and back: the counter moves, the internal ones stay, then all of them */
    brapp_volume(&bra, 0, 0);
    CHECK(count() == n - on_card && list(0, &m) == APP_OK && m.w[2] == 1);
    CHECK(get("Beta", 0, 16, &m) == SYS_ESTATE && get("Amber", 0, 16, &m) == APP_OK && m.w[2] == 1);
    brapp_volume(&bra, 0, &card);
    CHECK(count() == n && list(0, &m) == APP_OK && m.w[2] == 2);

    /* pulled during each read of a walk and of a file: never a stale answer afterwards */
    for (uint32_t k = 1; k < 40; k++) {
        brapp_volume(&bra, 0, &card);
        card.fat_cached = 0xFFFFFFFFu;
        pull_at = img[0].reads + k;
        (void)count();
        int32_t r = get("Beta", 0, 8192, &m);
        int pulled = !bra.vol[0];
        pull_at = 0;
        CHECK(!pulled || r == SYS_ESTATE);
        CHECK(!pulled || count() == n - on_card);
    }
    /* read errors from each read on: fewer themes or a refused read, and all of them after the next change */
    for (uint32_t k = 1; k < 40; k++) {
        for (int v = 0; v < 2; v++) {
            brapp_volume(&bra, 0, &card);
            card.fat_cached = internal.fat_cached = 0xFFFFFFFFu;
            img[v].fail_at = img[v].reads + k;
            CHECK(count() <= n);
            (void)get(v ? "Amber" : "Beta", 0, 8192, &m);
            img[v].fail_at = 0;
        }
    }
    card.fat_cached = internal.fat_cached = 0xFFFFFFFFu;
    brapp_volume(&bra, 0, &card);
    CHECK(count() == n);

    test_keep(&thm, amber, beta, "alpha");

    /* a small table: full, never past its end */
    brapp_volume(&bra, 0, &card);
    memset(ref, 0xA5, sizeof ref);
    thmapp_init(&thm, &bra, ref, 2, 1);
    CHECK(count() == 2 && ref[2].cluster == 0xA5A5A5A5u);
    free(img[0].b);
    free(img[1].b);
    fprintf(stderr, "%s %d checks, %d failures, %u themes\n", failures ? "FAILED" : "ok", checks, failures, n);
    return failures != 0;
}
