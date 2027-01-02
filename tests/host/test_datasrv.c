/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/appsrv/data: when an app's record is written, held or refused. The card's part (services/appdata, with a test of its own) and
   the kernel are played here. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include "munix/appsrv_data.h"
#include "munix/piece.h"

static int bad, line;
#define CHECK(x) do { if (!(x)) { printf("line %d (from %d): %s\n", __LINE__, line, #x); bad++; } } while (0)

static uint32_t t_now = 1000;
k_time_t k_now(void) { return (k_time_t)t_now * K_TICKS_PER_MS; }
static int give_after = -1;                      /* the memory comes back after so many waits */
static int taken, asked;
void k_sleep(uint32_t ticks) { t_now += ticks / K_TICKS_PER_MS; if (give_after > 0 && !--give_after) taken = 0; }
static uint64_t room[(DATASRV_WORK + 7u) / 8u];
void *lend_take(struct lend *l, volatile uint8_t *stop) { (void)l; (void)stop; if (taken) return 0; taken = 1; return room; }
void lend_back(struct lend *l) { (void)l; CHECK(taken); taken = 0; }
void lend_ask(struct lend *l) { (void)l; asked++; }
static uint8_t region[8192] __attribute__((aligned(8)));
int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n)
{ (void)c; uintptr_t a = (uintptr_t)region; return p >= a && n <= sizeof region && p - a <= sizeof region - n; }

/* the card: one record for each app */
static struct on { struct appdata_who who; uint32_t n; uint8_t b[APPDATA_MAX]; } card[3];
static int saves, loads, fails, saw_yes;
static void (*during)(void);
static int p_load(const struct appdata *a, const struct appdata_who *w, void *to, uint32_t max, uint32_t *n)
{
    (void)a; loads++; *n = 0;
    for (int i = 0; i < 3; i++) if (card[i].n && !strcmp(card[i].who.id, w->id)) {
        if (memcmp(card[i].who.sha, w->sha, sizeof w->sha)) return AD_OTHER;
        if (card[i].n > max) return FSW_EPARAM;
        memcpy(to, card[i].b, *n = card[i].n);
        return AD_OK;
    }
    return AD_NONE;
}
static int p_save(const struct appdata *a, const struct appdata_who *w, const void *from, uint32_t n)
{
    saves++; saw_yes = a->yes;
    if (during) during();
    if (fails) return fails;
    for (int i = 0; i < 3; i++) if (!card[i].n || !strcmp(card[i].who.id, w->id)) {
        card[i].who = *w; card[i].n = n; memcpy(card[i].b, from, n);
        return AD_OK;
    }
    return AD_FULL;
}
static struct piece *pc;                         /* below the program, so that an entry is a distance forwards, as in the real ones */
static int in_store = 1;
const struct piece *piece_load(const struct res_store *s, const char *name, void *where, uint32_t n, uint32_t k)
{ (void)s; (void)where; CHECK(!strcmp(name, DATASRV_PIECE) && n == DATASRV_CODE && k == 2); return in_store ? pc : 0; }

static int pc_on, music;
static int computer(void) { return pc_on; }
static int playing(void) { return music; }
static struct fs_vol vol;
static struct lend mem;
static struct appdata_who who;
static struct datasrv_held held;
static struct datasrv d = { .held = &held, .card = &vol, .work = &mem, .who = &who, .computer = computer, .playing = playing };

static int32_t call(uint32_t op, uint32_t n)
{
    k_msg_t m = { .w = { op, (uint32_t)(uintptr_t)region, n } };
    return datasrv_serve(&d, 0, &m) == APP_OK ? (int32_t)m.w[1] : -1000;
}
static int32_t save(uint8_t with, uint32_t n) { memset(region, with, sizeof region); return call(APP_DATA_SAVE, n); }
static int gives(uint8_t with, uint32_t n)       /* the app loads, and gets n bytes of this */
{
    memset(region, 0xEE, sizeof region);
    if (call(APP_DATA_LOAD, APP_DATA_MAX) != (int32_t)n) return 0;
    for (uint32_t i = 0; i < n; i++) if (region[i] != with) return 0;
    return region[n] == 0xEE;
}
static void app(const char *id, uint8_t sha) { memset(&who, 0, sizeof who); strcpy(who.id, id); memset(who.sha, sha, sizeof who.sha); }
static void afresh(void)
{
    memset(card, 0, sizeof card); memset(&held, 0, sizeof held);
    saves = loads = fails = asked = pc_on = music = taken = 0; during = 0; give_after = -1; in_store = 1; d.yes = 0; d.held = &held;
    vol.clusters = 9; vol.gen = 2; vol.serial = 77;
    app("a", 1);
}
#define CASE() (line = __LINE__, afresh())
static void again(void)                          /* the app saves while its held record is being written */
{
    during = 0; music = 1;
    CHECK(save(9, 10) == APP_DATA_ELATER);
    CHECK(gives(5, 100));
    music = 0;
}

int main(void)
{
    pc = mmap((void *)0x10000, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    uintptr_t f[2] = { (uintptr_t)p_load, (uintptr_t)p_save };
    if (pc == MAP_FAILED || f[0] >> 32 || (uintptr_t)region >> 32) { printf("no low addresses here\n"); return 77; }
    for (int i = 0; i < 2; i++) pc->entry[i] = (uint32_t)(f[i] - (uintptr_t)pc);

    CASE();                                      /* no music: at once */
    CHECK(call(APP_DATA_LOAD, 100) == APP_DATA_ENONE);
    CHECK(save(5, 4096) == 0 && saves == 1 && !held.n && gives(5, 4096));
    CHECK(save(5, 4097) == APP_DATA_ELARGE && saves == 1);

    CASE();                                      /* music: a small one waits, and the app gets it back */
    CHECK(save(1, 50) == 0);
    music = 1;
    CHECK(save(5, 1024) == APP_DATA_HELD && saves == 1 && gives(5, 1024));
    CHECK(save(6, 1025) == APP_DATA_ELATER && gives(5, 1024));             /* too large: the one that waits stays */
    CHECK(save(7, 20) == APP_DATA_HELD && gives(7, 20));
    memset(region, 0, 64);
    CHECK(call(APP_DATA_LOAD, 19) == APP_DATA_ELARGE && !region[0]);
    CHECK(datasrv_waits(&d));
    datasrv_flush(&d);
    CHECK(saves == 1 && held.n);                 /* still music */
    music = 0;
    datasrv_flush(&d);
    CHECK(saves == 2 && !held.n && !datasrv_waits(&d) && card[0].n == 20 && card[0].b[19] == 7 && gives(7, 20));
    datasrv_flush(&d);
    CHECK(saves == 2);

    CASE();                                      /* one at a time; another app, or another file with the id, doesn't see it */
    music = 1;
    CHECK(save(5, 30) == APP_DATA_HELD);
    app("b", 2);
    CHECK(save(6, 30) == APP_DATA_ELATER && call(APP_DATA_LOAD, 100) == APP_DATA_ENONE);
    app("a", 2);
    CHECK(save(6, 30) == APP_DATA_ELATER && call(APP_DATA_LOAD, 100) == APP_DATA_ENONE);
    app("b", 2);
    music = 0;
    CHECK(save(8, 40) == 0 && held.n == 30);     /* b's own goes to the card, a's still waits */
    datasrv_flush(&d);                           /* as a's, though b runs */
    CHECK(!held.n && gives(8, 40));
    app("a", 1);
    CHECK(gives(5, 30));

    CASE();                                      /* a newer one written directly: the old one isn't written over it */
    music = 1;
    CHECK(save(5, 30) == APP_DATA_HELD);
    music = 0;
    CHECK(save(6, 31) == 0 && !held.n);
    datasrv_flush(&d);
    CHECK(saves == 1 && gives(6, 31));

    CASE();                                      /* ... but if that fails, it still waits */
    music = 1;
    CHECK(save(5, 30) == APP_DATA_HELD);
    music = 0; fails = FSW_ENOSPC;
    CHECK(save(6, 31) == APP_DATA_EFULL && held.n == 30);
    datasrv_flush(&d);                           /* and is given up if it can't be written either */
    CHECK(saves == 2 && !held.n);

    CASE();                                      /* another card, no card, a computer: it waits for its own */
    music = 1;
    CHECK(save(5, 30) == APP_DATA_HELD);
    music = 0; vol.serial = 78;
    datasrv_flush(&d);
    CHECK(!saves && !datasrv_waits(&d) && held.n && call(APP_DATA_LOAD, 100) == APP_DATA_ENONE);
    vol.serial = 77; pc_on = 1;
    datasrv_flush(&d);
    CHECK(!saves && !datasrv_waits(&d) && call(APP_DATA_LOAD, 100) == APP_DATA_ECARD && save(6, 3) == APP_DATA_ECARD);
    pc_on = 0;
    vol.clusters = 0;
    datasrv_flush(&d);
    CHECK(!saves && !datasrv_waits(&d) && call(APP_DATA_LOAD, 100) == APP_DATA_ECARD);
    vol.clusters = 9;
    datasrv_flush(&d);
    CHECK(saves == 1 && gives(5, 30));

    CASE();                                      /* the memory is out: the flush doesn't wait, a save does */
    music = 1;
    CHECK(save(5, 30) == APP_DATA_HELD);
    music = 0; taken = 1;
    uint32_t t = t_now;
    datasrv_flush(&d);
    CHECK(held.n && !saves && t_now == t && !held.busy);
    give_after = 3;
    CHECK(save(6, 30) == 0 && asked && !held.n);
    taken = 1; t = t_now;
    CHECK(save(7, 30) == APP_DATA_ELATER && t_now - t >= 2000 && t_now - t < 2100);
    taken = 0;
    CHECK(gives(6, 30));

    CASE();                                      /* the music and the app go on while it is written */
    music = 1;
    CHECK(save(5, 100) == APP_DATA_HELD);
    music = 0; during = again;
    datasrv_flush(&d);
    CHECK(saves == 1 && !held.n && !held.busy && gives(5, 100));

    CASE();                                      /* the user's yes goes with the record */
    music = 1; d.yes = 1;
    CHECK(save(5, 9) == APP_DATA_HELD);
    music = 0; d.yes = 0;
    datasrv_flush(&d);
    CHECK(saves == 1 && saw_yes == 1);

    CASE();                                      /* a firmware that holds none; a store without the piece; no app; not its memory */
    music = 1; d.held = 0;
    CHECK(save(5, 9) == APP_DATA_ELATER && !datasrv_waits(&d));
    datasrv_flush(&d);
    music = 0; in_store = 0;
    CHECK(save(5, 9) == APP_DATA_ECARD && !taken);
    in_store = 1; who.id[0] = 0;
    CHECK(save(5, 9) == -1000);
    app("a", 1);
    k_msg_t m = { .w = { APP_DATA_LOAD, 64, 9 } };
    CHECK(datasrv_serve(&d, 0, &m) == SYS_EFAULT);
    m.w[0] = 9;
    CHECK(datasrv_serve(&d, 0, &m) == SYS_ENOSYS && !saves && !loads);
    if (!bad) printf("ok\n");
    return bad != 0;
}
