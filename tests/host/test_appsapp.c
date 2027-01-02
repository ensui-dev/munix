/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/appsrv/apps with the real browser service, file system, app starter and app loader; the kernel is played here.
   test_appsapp CARD INTERNAL: volumes made by test_appsapp_host.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/appsafe.h"
#include "munix/appsrv_apps.h"
#include "munix/svc_theme.h"
#include "munix/port.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static uint32_t t_now = 1000;
static uint32_t ms(void) { return t_now; }
k_time_t k_now(void) { return (k_time_t)t_now * K_TICKS_PER_MS; }
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t s) { (void)s; }
static int kills, revoked, task_ok = 1;
static uint32_t regs[3];
void port_task_regs(struct k_task *t, const uint32_t *r) { (void)t; memcpy(regs, r, sizeof regs); }
static int written(uintptr_t lo, uintptr_t hi) { (void)lo; (void)hi; return 0; }
struct k_task *k_task_create_user(struct k_task *t, const struct k_task_def *d, const struct k_user_def *u)
{ (void)d; (void)u; t->death = K_DEATH_NONE; return task_ok ? t : 0; }
int k_task_kill(struct k_task *t) { kills++; t->death = K_DEATH_KILLED; return K_OK; }
void k_cap_revoke_all(struct k_task *t) { (void)t; revoked++; }
int k_cap_grant_badge(struct k_task *t, unsigned s, struct k_endpoint *e, uint32_t b) { (void)t; (void)s; (void)e; (void)b; return K_OK; }
void k_ep_init(struct k_endpoint *e) { (void)e; }
int k_recv(struct k_endpoint *e, k_msg_t *q, uint32_t *tok) { (void)e; (void)q; (void)tok; return -1; }
int k_reply(uint32_t tok, const k_msg_t *m) { (void)tok; (void)m; return K_OK; }
struct k_task *k_caller(uint32_t tok) { (void)tok; return 0; }
void k_sleep(uint32_t ticks) { (void)ticks; }
void k_wd_checkin(void) { }
void k_signal(struct k_task *t, uint32_t b) { (void)t; (void)b; }
static uint8_t region[8192] __attribute__((aligned(8)));
int k_user_range(const struct k_task *t, uintptr_t p, uint32_t n)
{ (void)t; uintptr_t a = (uintptr_t)region; return p >= a && n <= sizeof region && p - a <= sizeof region - n; }
/* the home app from the slot: any container does, here a copy of the card's Snake */
static uint32_t home[1024]; static uint32_t home_len;
static uint8_t vmfile[16384]; static uint32_t vm_len;    /* and a container of the VM's size */
int res_find(const struct res_store *s, const char *n, struct res_blob *b, void *sect)
{ (void)s; (void)sect; int v = !strcmp(n, "wasmvm.mapp"); b->lba = v ? 9 : 5; b->size = v ? vm_len : home_len; b->crc = 1; return v && !vm_len; }
int32_t res_load(const struct res_store *s, const struct res_blob *b, void *d, uint32_t max)
{ (void)s; (void)max; memcpy(d, b->lba == 9 ? (void *)vmfile : (void *)home, b->size); return (int32_t)b->size; }
int res_verify(const struct res_blob *b, const void *d) { (void)b; (void)d; return 0; }

static FILE *img[2];
static int fail[2];
static struct brapp bra;
static int swap_in = -1;
static uint32_t slow, reads;                     /* ms each read takes */
static int rd(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    t_now += slow;
    reads++;
    int v = (int)(intptr_t)ctx;
    if (swap_in >= 0 && !swap_in--) bra.vol_gen++;
    return fail[v] || fseek(img[v], (long)lba * 512, SEEK_SET) || fread(buf, 512, n, img[v]) != n ? -1 : 0;
}
static struct fs_vol vol[2];
static struct appsrv srv;
static struct appsapp a;
static uint32_t arena[124032 / 4] __attribute__((aligned(8))), sect[128];
static char said[2000];
static void say(const char *s) { strcat(said, s); }
static int file_seen; static char started_name[20];
static struct app_start st_seen; static uint32_t pool_seen;
static uint32_t started(const struct app_image *im, struct k_task *t) { (void)t; st_seen = *im->start; pool_seen = im->pool_size; file_seen = a.file; memcpy(started_name, im->h.name, 16); return im->h.perms; }
static struct res_store st; static struct k_task base, other;
static const struct apprun_conf conf = { .files = &st, .name = "home", .vm = "wasmvm.mapp", .bare = 1, .arena = arena, .arena_size = sizeof arena, .sect = sect,
    .owner = &base, .owner_bits = 1, .log = say, .started = started };
static struct apprun run = { .conf = &conf };

static k_msg_t m;
static int32_t req(struct k_task *t, uint32_t w0, uint32_t w1, uint32_t w2)
{
    m = (k_msg_t){ { w0 | (APP_CAP_MUSIC + 1u) << 24, w1, w2, 0, 0, 0 } };
    struct appsrv_caller c = { &srv, t, 1 };
    said[0] = 0;
    return appsrv_dispatch(&srv, &c, &m);
}
static int chained;
static int32_t before(void *ctx, const struct appsrv_caller *c, k_msg_t *q) { (void)c; chained += *(int *)ctx; return q->w[0] == THM_LIST ? 77 : SYS_EINVAL; }

int main(int argc, char **argv)
{
    if (argc != 4 || !(img[0] = fopen(argv[1], "rb")) || !(img[1] = fopen(argv[2], "rb"))) return 2;
    FILE *vf = fopen(argv[3], "rb");
    if (!vf || !(vm_len = (uint32_t)fread(vmfile, 1, sizeof vmfile, vf))) return 2;
    fclose(vf);
    for (int v = 0; v < 2; v++) CHECK(fs_mount(&vol[v], rd, (void *)(intptr_t)v, 0, 0xFFFFFFFFu) == 0);
    run.task.flags = other.flags = K_TASK_USER;
    appsrv_init(&srv);
    brapp_init(&bra, &srv, &vol[0], &vol[1]);
    int one = 1;
    brapp_more(&bra, before, &one);
    memset(&a, 0xA5, sizeof a);
    appsapp_init(&a, &bra, &run, MAPP_P_DISPLAY | MAPP_P_INPUT, ms);
    struct app_item *it = (struct app_item *)(void *)region, *last = it + 20;
    uint32_t at = (uint32_t)(uintptr_t)it, la = (uint32_t)(uintptr_t)last;

    /* both volumes in one list; other requests go on to who was there before */
    bra.pic_sect_lba = 77;
    CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && !bra.pic_sect_lba && m.w[1] == 9 && m.w[2] == 0 && m.w[3] == 0);
    CHECK(!strcmp(it[0].name, "Asks") && it[0].why == APP_WHY_ASKS && !strcmp(it[1].name, "Broken") && it[1].why == 0);
    CHECK(!strcmp(it[2].name, "Inside") && it[2].vol == 1 && !strcmp(it[3].name, "Large") && it[3].why == APP_WHY_BIG);
    CHECK(!strcmp(it[4].name, "Snake") && it[4].vol == 0 && !strcmp(it[4].version, "1.2.3"));
    CHECK(req(&run.task, THM_LIST, 0, 0) == 77 && chained == 1 && req(&run.task, 60, 0, 0) == SYS_EINVAL && chained == 2);
    CHECK(req(&run.task, APPS_LIST, at, 2) == APP_OK && m.w[1] == 2 && m.w[2] == 7);
    CHECK(req(&run.task, APPS_LIST, at, 0) == SYS_EINVAL && req(&run.task, APPS_LIST, at, APPS_MAX + 1u) == SYS_EINVAL);
    CHECK(req(&run.task, APPS_LIST, at + 2u, 4) == SYS_EFAULT && req(&run.task, APPS_LIST, at + sizeof region - 44u, 2) == SYS_EFAULT);
    fail[1] = 1; CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && m.w[1] == 8 && m.w[3] == 2); fail[1] = 0;
    /* a card this slow: the list ends after 3 s and says so; one whose app is gone ends at once (M-116) */
    reads = 0; slow = 700; CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && m.w[3] == 3 && reads <= 6); slow = 0;
    { uint8_t s = run.task.state; run.task.state = K_EXITED; reads = 0;
      CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && m.w[1] == 0 && m.w[3] == 3 && reads == 0); run.task.state = s; }
    swap_in = 3; CHECK(req(&run.task, APPS_LIST, at, 10) == SYS_ESTATE);
    bra.vol[1] = 0; CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && m.w[1] == 8 && m.w[3] == 0); bra.vol[1] = &vol[1];

    /* home, a game, home */
    CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK);
    home_len = it[4].size;
    for (uint32_t k = 0, c = it[4].cluster; k * 512u < home_len; k++) { CHECK(rd(0, vol[0].data_lba + (c - 2u), 1, home + k * 128u) == 0); (void)fs_next_cluster(&vol[0], c, &c); }
    CHECK(apprun_start(&run) == 0 && file_seen == 0);
    CHECK(req(&run.task, APPS_LAST, la, 0) == APP_OK && m.w[1] == APPS_END_NONE);
    t_now = 5000;
    CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[2], 1) == APP_OK && a.want);
    CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[4], 1) == SYS_ESTATE);        /* one at a time */
    appsapp_tick(&a, 6999); CHECK(!kills && !appsapp_leave(&a));
    run.task.death = K_DEATH_EXIT;
    CHECK(appsapp_ended(&a, 5100) == APPS_NEXT_FILE && !run.running && run.nends == 0);
    appsapp_tick(&a, 9000); CHECK(!kills);       /* nothing runs: nothing to end */
    CHECK(appsapp_start(&a) == 0 && run.running && file_seen == 1 && !strcmp(started_name, "Inside") && !a.want);
    CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[4], 1) == SYS_ESTATE);        /* not from there */
    appsapp_tick(&a, 90000); CHECK(!kills);
    run.task.death = K_DEATH_EXIT; run.task.exit_code = -7;
    CHECK(appsapp_ended(&a, 9000) == APPS_NEXT_HOME && run.nends == 0);
    CHECK(apprun_start(&run) == 0 && file_seen == 0);
    CHECK(req(&run.task, APPS_LAST, la, 0) == APP_OK && m.w[1] == APPS_END_LEFT && (int32_t)m.w[2] == -7 && !memcmp(last, &it[2], sizeof *last));
    CHECK(req(&run.task, APPS_LAST, la, 0) == APP_OK && m.w[1] == APPS_END_NONE);

    /* a module the VM ended has crashed, and says why; the same number from a module itself is just its number */
    for (int k = 0; k < 2; k++) {
        CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[2], 1) == APP_OK);
        run.task.death = K_DEATH_EXIT; run.task.exit_code = 0;
        CHECK(appsapp_ended(&a, 9100) == APPS_NEXT_FILE && appsapp_start(&a) == 0);
        run.task.death = K_DEATH_EXIT; run.task.exit_code = k ? 121 : (int32_t)(MAPP_VM_FAILED + 121u);
        CHECK(appsapp_ended(&a, 9200) == APPS_NEXT_HOME && apprun_start(&run) == 0);
        CHECK(req(&run.task, APPS_LAST, la, 0) == APP_OK && m.w[1] == (k ? APPS_END_LEFT : APPS_END_CRASHED) && m.w[2] == 121);
    }

    /* the home app doesn't leave: ended after 2 s; the game: closed by the user, then a crash */
    static const uint8_t death[2] = { K_DEATH_KILLED, K_DEATH_FAULT }, says[2] = { APPS_END_CLOSED, APPS_END_CRASHED };
    for (int k = 0; k < 2; k++) {
        kills = 0; t_now = 0xFFFFFF00u;          /* (the clock wraps) */
        CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[4], 1) == APP_OK);
        appsapp_tick(&a, 0xFFFFFF00u + 1999u); CHECK(!kills);
        appsapp_tick(&a, 0xFFFFFF00u + 2000u); CHECK(kills == 1);
        CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE && appsapp_start(&a) == 0);
        if (!k) CHECK(appsapp_leave(&a) == 1 && kills == 2);
        run.task.death = death[k];
        CHECK(appsapp_ended(&a, 0) == APPS_NEXT_HOME && apprun_start(&run) == 0);
        CHECK(req(&run.task, APPS_LAST, la, 0) == APP_OK && m.w[1] == says[k] && m.w[2] == 0);
    }

    /* what can't be opened, and what doesn't start */
    struct app_item x = it[4]; struct app_item *w = it + 30; uint32_t wa = (uint32_t)(uintptr_t)w;
    CHECK(req(&other, APPS_OPEN, (uint32_t)(uintptr_t)&it[4], 1) == SYS_ESTATE);
    CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[0], 1) == SYS_EINVAL);
    CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[3], 1) == SYS_EINVAL);
    CHECK(req(&run.task, APPS_OPEN, at + 1u, 1) == SYS_EFAULT && req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&x, 1) == SYS_EFAULT);
    CHECK(req(&run.task, APPS_LAST, at + sizeof region - 40u, 0) == SYS_EFAULT && req(&run.task, APPS_LAST, la + 2u, 0) == SYS_EFAULT);
    *w = x; w->vol = 2; CHECK(req(&run.task, APPS_OPEN, wa, 1) == SYS_EINVAL);
    *w = x; w->perms |= MAPP_P_SYSTEM; CHECK(req(&run.task, APPS_OPEN, wa, 1) == SYS_EINVAL);
    *w = x; w->gen += 2; CHECK(req(&run.task, APPS_OPEN, wa, 1) == SYS_ESTATE);
    *w = x; w->changes++; CHECK(req(&run.task, APPS_OPEN, wa, 1) == SYS_ESTATE);
    *w = x; w->cluster += 1000; CHECK(req(&run.task, APPS_OPEN, wa, 1) == SYS_EINVAL);      /* a file that no list showed */
    bra.vol[0] = 0; CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[4], 1) == SYS_ESTATE); bra.vol[0] = &vol[0];
    CHECK(!a.want);
    for (int k = 0; k < 3; k++) {                /* damaged inside; the card pulled meanwhile; lies about what it asks for */
        *w = it[k == 0 ? 1 : k == 1 ? 4 : 0]; w->why = 0; w->perms &= 3u; memset(w->name, 'x', sizeof w->name);
        CHECK(req(&run.task, APPS_OPEN, wa, 1) == APP_OK);
        run.task.death = K_DEATH_EXIT;
        CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE);
        if (k == 1) bra.vol[0] = 0;
        a.code = 5;                              /* (the one before) */
        CHECK(appsapp_start(&a) == -1 && !run.running && !a.file && !a.want);
        bra.vol[0] = &vol[0];
        CHECK(apprun_start(&run) == 0 && req(&run.task, APPS_LAST, la, 0) == APP_OK && m.w[1] == APPS_END_NOT_STARTED && m.w[2] == 0 && !last->name[16]);
    }
    /* a module, in the VM */
    CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK);
    CHECK(!(it[4].how & APP_ITEM_VM) && (it[5].how & APP_ITEM_VM) && it[5].why == 0 && !strcmp(it[5].name, "Zed"));
    CHECK((it[6].how & APP_ITEM_VM) && it[6].why == APP_WHY_BIG);
    {   /* as in a player: native code from a file is listed as not possible, and doesn't start though the list lies */
        struct apprun_conf safe = conf; safe.bare = 0; run.conf = &safe;
        CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && it[4].why == APP_WHY_BARE && it[5].why == 0);
        CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[4], 1) == SYS_EINVAL);
        for (int k = 0; k < 2; k++) {            /* called fine; called fine and a module */
            *w = it[4]; w->why = 0; w->how |= k ? APP_ITEM_VM : 0;
            said[0] = 0;
            CHECK(req(&run.task, APPS_OPEN, wa, 1) == APP_OK);
            run.task.death = K_DEATH_EXIT;
            CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE && appsapp_start(&a) == -1 && !run.running && strstr(said, k ? "REFUSED" : "NOT PROTECTED"));
            CHECK(apprun_start(&run) == 0);
        }
        run.conf = &conf;
        CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && it[4].why == 0);
    }
    {   /* checked native code, with the real check: one that stays in its memory runs, one that could leave it doesn't, and home hears why */
        struct apprun_conf safe = conf; safe.bare = 0; safe.written = written; run.conf = &safe;
        k_confine_arena((uintptr_t)arena, sizeof arena);
        CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && m.w[1] == 9);
        for (int k = 7; k < 9; k++) {
            CHECK(it[k].how == (it[k].how | APP_ITEM_CONFINED) && !(it[k].how & APP_ITEM_VM) && it[k].why == 0);
            CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[k], 1) == APP_OK);
            run.task.death = K_DEATH_EXIT; run.task.exit_code = 0; regs[1] = 0;
            CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE && appsapp_start(&a) == (k == 7 ? 0 : -1) && run.running == (k == 7));
            CHECK(regs[1] == (k == 7 ? (uint32_t)(((uintptr_t)arena + 4095u) & ~4095u) | 1u : 0));
            if (k == 7) { run.task.death = K_DEATH_EXIT; CHECK(appsapp_ended(&a, 0) == APPS_NEXT_HOME); }
            CHECK(apprun_start(&run) == 0 && req(&run.task, APPS_LAST, la, 0) == APP_OK);
            CHECK(k == 7 ? m.w[1] == APPS_END_LEFT && m.w[2] == 0 : m.w[1] == APPS_END_NOT_STARTED && m.w[2] == APP_WHY_UNSAFE);
        }
        run.conf = &conf;
        CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && it[7].why == APP_WHY_KIND);
    }
    CHECK(req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[5], 0) == APP_OK);
    run.task.death = K_DEATH_EXIT;
    CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE && appsapp_start(&a) == 0 && !strcmp(started_name, "Zed"));
    {   /* the module lies behind the VM's bss, whole, on a sector's boundary; what the arena has left is the pool */
        uint32_t lo = (uint32_t)(uintptr_t)arena;
        CHECK(!memcmp((void *)st_seen.arg, "\0asm\1\0\0\0", 8) && st_seen.arg_len == 6008 && st_seen.perms == MAPP_P_DISPLAY);
        CHECK(((st_seen.arg - 160u) & 511u) == 0 && st_seen.arg >= lo + 160u + 10000u + 8088u && st_seen.arg + 6008u < st_seen.heap_base);
        CHECK(pool_seen >= 65536u + APPRUN_VM_WORK);
        for (uint32_t k = lo + 160u + 10000u; k < st_seen.arg - 160u; k += 4u) if (*(uint32_t *)(uintptr_t)k) { CHECK(!"bss"); break; }
    }
    CHECK(appsapp_ended(&a, 0) == APPS_NEXT_HOME && apprun_start(&run) == 0);
    /* a list that lies: native code called a module, a module called native */
    for (int k = 0; k < 2; k++) {
        *w = it[4 + k]; w->how ^= APP_ITEM_VM;
        CHECK(req(&run.task, APPS_OPEN, wa, (uint32_t)k) == APP_OK);
        run.task.death = K_DEATH_EXIT;
        CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE && appsapp_start(&a) == -1 && !run.running);
        CHECK(apprun_start(&run) == 0);
    }
    for (int k = 0; k < 3; k++) {                /* a size that no file has: one that wraps when the VM's room is added (M-123), just too big, the largest */
        *w = it[5]; w->size = k == 0 ? 0xFFFFEE00u : k == 1 ? APPRUN_VM_ROOM(conf.arena_size) + 1u : 0xFFFFFFFFu; said[0] = 0;
        CHECK(req(&run.task, APPS_OPEN, wa, 0) == APP_OK);
        run.task.death = K_DEATH_EXIT;
        CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE && appsapp_start(&a) == -1 && !run.running && strstr(said, "TOO BIG"));
        CHECK(apprun_start(&run) == 0);
    }
    {   /* an image without the VM; one whose slot lost it */
        struct apprun_conf no_vm = conf; no_vm.vm = 0; run.conf = &no_vm;
        CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && it[5].why == APP_WHY_KIND); run.conf = &conf;
        CHECK(req(&run.task, APPS_LIST, at, 10) == APP_OK && req(&run.task, APPS_OPEN, (uint32_t)(uintptr_t)&it[5], 0) == APP_OK);
        uint32_t keep = vm_len; vm_len = 0; run.task.death = K_DEATH_EXIT;
        CHECK(appsapp_ended(&a, 0) == APPS_NEXT_FILE && appsapp_start(&a) == -1 && strstr(said, "NO VM"));
        vm_len = keep; CHECK(apprun_start(&run) == 0);
    }
    /* the home app's own ends count as before, and none of the others did */
    CHECK(run.nends == 0);
    run.task.death = K_DEATH_FAULT; CHECK(appsapp_ended(&a, 1000) == APPS_NEXT_AGAIN && apprun_start(&run) == 0);
    run.task.death = K_DEATH_FAULT; CHECK(appsapp_ended(&a, 2000) == APPS_NEXT_AGAIN && apprun_start(&run) == 0);
    run.task.death = K_DEATH_FAULT; CHECK(appsapp_ended(&a, 3000) == APPS_NEXT_STOP);
    if (bad) return 1;
    printf("APPSAPP OK\n");
    return 0;
}
