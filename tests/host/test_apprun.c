/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/apprun with a store, a loader and a kernel made here: what is checked how, what the log says, when it stops. */
#include <stdio.h>
#include <string.h>
#include "munix/apprun.h"
#include "munix/appsafe.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static char last[80];
static void log_it(const char *s) { snprintf(last, sizeof last, "%s", s); }
#define SAID(x) CHECK(strstr(last, x))

static struct mapp_header file;                  /* the app in the store: only its header matters here */
static struct app_start start_info, *start_at = &start_info;
static struct res_blob blob = { .size = 4096, .crc = 7, .offset = 0 };
static int conf_n;                               /* confined apps handed to the kernel */
static int find_e, load_e, verify_e, place_e, task_ok = 1;
static int verified, placed, trusted, created, cleared, started, killed, revoked;
static struct k_user_def made;
static uint8_t prio;
static int order;
static const char *want = "ui.mapp";
int res_find(const struct res_store *s, const char *name, struct res_blob *b, void *sect)
{
    (void)s; (void)sect; CHECK(!strcmp(name, want)); *b = blob; return find_e;
}
int32_t res_load(const struct res_store *s, const struct res_blob *b, void *dst, uint32_t max)
{
    (void)s; (void)max; memcpy(dst, &file, sizeof file); return load_e ? load_e : (int32_t)b->size;
}
int res_verify(const struct res_blob *b, const void *p) { (void)b; (void)p; verified++; return verify_e; }
int app_place_ex(void *a, uint32_t size, uint32_t len, uint32_t abi, struct app_image *img, unsigned how)
{
    (void)a; (void)size; (void)len; CHECK(abi == SYS_ABI_VERSION);
    placed++;
    trusted = (how & 255u) == APP_PLACE_TRUSTED;
    CHECK((how & ~255u) == APP_PLACE_GUARD(64));
    if (place_e) return place_e;                 /* (as the real one: *img only when it is laid out) */
    memset(img, 0, sizeof *img);
    img->h = file;
    img->start = start_at;
    return 0;
}
static struct mapp_header mod;                   /* the module a list called one */
static int check_e;
int app_check(const void *f, uint32_t len, uint32_t abi, struct mapp_header *h)
{
    CHECK(len == 700 && abi == SYS_ABI_VERSION); memcpy(h, f, sizeof *h); return check_e;
}
const char *app_load_error(int e) { (void)e; return "HASH"; }
static int busy_ms, waited, checkins;           /* a service works on for so long after the app's end */
static int served(void) { return waited < busy_ms; }
void k_sleep(uint32_t ticks) { CHECK(ticks == K_TICKS_PER_MS); waited++; }
void k_wd_checkin(void) { checkins++; }
k_time_t k_now(void) { static k_time_t t; return t += 1000u * K_TICKS_PER_US; }
struct k_task *k_task_create_user(struct k_task *t, const struct k_task_def *d, const struct k_user_def *u)
{
    CHECK(cleared == created + conf_n + 1);
    created++; made = *u; prio = d->prio; t->death = K_DEATH_NONE; order = 1;
    return task_ok ? t : 0;
}
/* a confined app: what the layout and the kernel say */
static int lay_e, conf_e;
static int hw(uintptr_t lo, uintptr_t hi) { (void)lo; (void)hi; return 0; }
int appsafe(struct appsafe *j)
{
    if (lay_e) return lay_e;
    j->img->start = start_at; j->c = (struct k_confined){ .entry = 17 };
    return 0;
}
int k_task_start_confined(struct k_task *t, const struct k_task_def *d, const struct k_user_def *u, const struct k_confined *c, uint32_t *at)
{
    CHECK(c->entry == 17 && c->written == hw && d->arg == start_at && u->owner_bits == 2); *at = 0; conf_n++;
    if (conf_e != K_ESTATE) CHECK(cleared == created + conf_n);
    t->death = K_DEATH_NONE; order = 1;
    return conf_e;
}
int k_task_kill(struct k_task *t) { killed++; t->death = K_DEATH_KILLED; return K_OK; }
void k_cap_revoke_all(struct k_task *t) { (void)t; revoked++; }
static void clear(void) { cleared++; }
static uint32_t on_started(const struct app_image *img, struct k_task *t) { CHECK(order == 1 && img->h.perms == (mod.type ? mod.perms : file.perms) && t); started++; return 0xAB; }

static uint32_t arena[16384], sect[128];
static int file_e;
static int32_t file_load(void *ctx, void *dst, uint32_t max)
{
    CHECK(ctx && dst == arena && max == sizeof arena); memcpy(dst, &file, sizeof file); return file_e ? file_e : 4096;
}
static int32_t conf_load(void *ctx, void *dst, uint32_t max)
{
    CHECK(ctx && dst == arena && max == sizeof arena); memcpy(dst, &mod, sizeof mod); return 700;
}
static int mod_e;
static int32_t mod_load(void *ctx, void *dst, uint32_t max)
{
    uint8_t *d = dst;
    CHECK(ctx && !((uintptr_t)d & 511u) && d >= (uint8_t *)arena && d + max <= (uint8_t *)start_at && max == 1024);
    memcpy(dst, &mod, sizeof mod); return mod_e ? mod_e : 700;
}
static struct res_store st;
static struct k_task owner;
static struct apprun_conf c = { .files = &st, .name = "ui.mapp", .arena = arena, .arena_size = sizeof arena, .guard = 64,
    .sect = sect, .w = 296, .h = 240, .prio = 5, .owner = &owner, .owner_bits = 2, .log = log_it, .clear = clear, .started = on_started };
static struct apprun r = { .conf = &c };
static int end(uint8_t why, uint32_t t) { r.task.death = why; return apprun_ended(&r, t); }

int main(void)
{
    file.perms = 5;
    memset(file.sha256, 0x11, sizeof file.sha256);
    /* the first start: the whole hash; the task as asked for */
    CHECK(apprun_start(&r) == 0 && r.running && placed == 1 && !trusted && !verified && started == 1);
    CHECK(made.owner == &owner && made.owner_bits == 2 && made.guard == 64 && prio == 5 && r.perms == 5);
    CHECK(start_info.win_w == 296 && start_info.win_h == 240 && start_info.perms == 5);
    SAID("GRANTED 000000AB");
    CHECK(apprun_start(&r) == -1 && created == 1); SAID("RUNS ALREADY");
    /* the same file again: its CRC only */
    CHECK(end(K_DEATH_EXIT, 1000) == APPRUN_AGAIN && !r.running && revoked == 1); SAID("APP END: EXIT");
    CHECK(apprun_start(&r) == 0 && verified == 1 && trusted);
    CHECK(end(K_DEATH_GUARD, 100000) == APPRUN_AGAIN); SAID("GUARD");
    verify_e = -1; CHECK(apprun_start(&r) == -1 && !r.running && created == 2); SAID("CRC MISMATCH"); verify_e = 0;
    /* anything else about it: the whole hash again */
    file.sha256[31]++; verified = 0; CHECK(apprun_start(&r) == 0 && !trusted && !verified); (void)end(K_DEATH_EXIT, 200000);
    blob.crc++; CHECK(apprun_start(&r) == 0 && !trusted && !verified); (void)end(K_DEATH_EXIT, 300000);
    blob.size++; CHECK(apprun_start(&r) == 0 && !trusted); (void)end(K_DEATH_EXIT, 400000);
    blob.lba++; CHECK(apprun_start(&r) == 0 && !trusted); (void)end(K_DEATH_EXIT, 500000);
    /* one that is refused isn't trusted the next time */
    file.sha256[0]++; place_e = -3; CHECK(apprun_start(&r) == -1 && !r.running); SAID("REFUSED: HASH");
    CHECK(apprun_start(&r) == -1 && !trusted); place_e = 0;
    /* what else can be wrong */
    find_e = -1; CHECK(apprun_start(&r) == -1); SAID("NOT IN THE SLOT"); find_e = 0;
    c.files = 0; CHECK(apprun_start(&r) == -1); SAID("NOT IN THE SLOT"); c.files = &st;
    load_e = RES_ESIZE; CHECK(apprun_start(&r) == -1); SAID("TOO BIG");
    load_e = RES_ESIZE - 1; CHECK(apprun_start(&r) == -1); SAID("READ ERROR"); load_e = 0;
    int s = started; task_ok = 0; CHECK(apprun_start(&r) == -1 && !r.running && started == s); SAID("NO TASK"); task_ok = 1;
    /* killed only while it runs */
    CHECK(apprun_kill(&r) == K_OK && !killed);
    CHECK(apprun_start(&r) == 0 && apprun_kill(&r) == K_OK && killed == 1);
    /* the third end within a minute, not the third within longer; the clock may wrap */
    CHECK(end(K_DEATH_KILLED, 600000) == APPRUN_AGAIN);
    CHECK(end(K_DEATH_FAULT, 630000) == APPRUN_AGAIN); SAID("FAULT PC");
    CHECK(end(K_DEATH_EXIT, 660000) == APPRUN_AGAIN);
    CHECK(end(K_DEATH_EXIT, 689999) == APPRUN_STOP); SAID("3 ENDS IN 60 S");
    CHECK(end(K_DEATH_EXIT, 0xFFFFFF00u) == APPRUN_AGAIN && end(K_DEATH_EXIT, 0xFFFFFFF0u) == APPRUN_AGAIN);
    CHECK(end(K_DEATH_EXIT, 1000) == APPRUN_STOP);
    /* two in the first minute after switching on are two, the third is one too many */
    static struct apprun n = { .conf = &c };
    CHECK(apprun_ended(&n, 2000) == APPRUN_AGAIN && apprun_ended(&n, 4000) == APPRUN_AGAIN && apprun_ended(&n, 6000) == APPRUN_STOP);
    /* from a file: hashed every time, and only with what a file may ask for */
    static struct apprun q = { .conf = &c };
    static struct apprun_src src = { file_load, &src, 5, 0, 0 };
    c.files = 0; verified = 0;
    CHECK(apprun_start_from(&q, &src) == -1 && !q.running); SAID("NOT PROTECTED"); c.bare = 1;      /* native code from a file: in tests only */
    CHECK(apprun_start_from(&q, &src) == 0 && q.running && !trusted && q.perms == 5 && start_info.perms == 5); SAID("GRANTED");
    CHECK(apprun_start_from(&q, &src) == -1); SAID("RUNS ALREADY");
    q.task.death = K_DEATH_EXIT; CHECK(apprun_ended(&q, 1000) == APPRUN_AGAIN);
    CHECK(apprun_start_from(&q, &src) == 0 && !trusted && !verified && !q.seen.ok); (void)apprun_ended(&q, 2000);
    int n0 = created; src.allow = 4;
    CHECK(apprun_start_from(&q, &src) == -1 && !q.running && created == n0); SAID("ASKS FOR TOO MUCH"); src.allow = 7;
    file_e = -1; CHECK(apprun_start_from(&q, &src) == -1 && created == n0); SAID("READ ERROR"); file_e = 0;
    place_e = -3; CHECK(apprun_start_from(&q, &src) == -1 && created == n0); SAID("REFUSED: HASH"); place_e = 0;
    CHECK(apprun_start_from(&q, &src) == 0); (void)apprun_ended(&q, 3000);
    /* the store's app isn't trusted because a file with its bytes ran */
    c.files = &st; place_e = -3; CHECK(apprun_start(&q) == -1 && !q.seen.ok); place_e = 0;
    file.perms = 0x25;                           /* the store's may ask for what a file may not */
    CHECK(apprun_start(&q) == 0 && !trusted && q.seen.ok); (void)apprun_ended(&q, 100000);
    CHECK(q.perms == 0x25); file.perms = 5;
    /* a module: the VM comes from the store, the module goes below its start record, and its rights are the module's */
    static struct apprun v = { .conf = &c };
    c.bare = 0;
    static struct apprun_src ms = { mod_load, &ms, 5, 700, 1 };
    start_at = (struct app_start *)((uint8_t *)arena + 6000); want = "wasmvm.mapp";
    mod.type = MAPP_TYPE_WASM; mod.perms = 1; mod.entry = 500; mod.flags = 0; file.perms = 0; n0 = created;
    CHECK(apprun_start_from(&v, &ms) == -1 && created == n0); SAID("NO VM");              /* a product without it */
    c.vm = "wasmvm.mapp";
    find_e = -1; CHECK(apprun_start_from(&v, &ms) == -1 && created == n0); SAID("NO VM"); find_e = 0;
    CHECK(apprun_start_from(&v, &ms) == 0 && v.running && v.perms == 1 && start_at->perms == 1 && start_at->arg_len == 500);
    CHECK(((struct mapp_header *)start_at->arg - 1)->type == MAPP_TYPE_WASM); (void)apprun_ended(&v, 200000);
    n0 = created;
    mod.perms = 0x25; CHECK(apprun_start_from(&v, &ms) == -1 && created == n0); SAID("ASKS FOR TOO MUCH"); mod.perms = 1;
    mod.type = MAPP_TYPE_APP; CHECK(apprun_start_from(&v, &ms) == -1 && created == n0 && !v.running); SAID("REFUSED");   /* native, called a module */
    mod.type = MAPP_TYPE_WASM; check_e = -3; CHECK(apprun_start_from(&v, &ms) == -1 && created == n0); SAID("REFUSED"); check_e = 0;
    mod_e = -1; CHECK(apprun_start_from(&v, &ms) == -1 && created == n0); SAID("REFUSED"); mod_e = 0;
    start_at = &start_info; want = "ui.mapp"; file.perms = 5; mod.type = 0; c.bare = 1;
    /* a confined app: only the kernel starts it, never k_task_create_user, and nothing runs without the look at the hardware */
    static struct apprun f = { .conf = &c };
    const struct apprun_src cs = { .load = conf_load, .ctx = &f, .allow = 3, .vm = APPRUN_CONFINED };
    mod.type = MAPP_TYPE_CONFINED; mod.perms = 1; c.bare = 0;
    n0 = created;
    CHECK(apprun_start_from(&f, &cs) == -1 && !conf_n); SAID("NOT PROTECTED");
    c.written = hw;
    check_e = -3; CHECK(apprun_start_from(&f, &cs) == -1 && !conf_n); SAID("REFUSED"); check_e = 0;
    lay_e = -4; CHECK(apprun_start_from(&f, &cs) == -1 && !conf_n); SAID("REFUSED"); lay_e = 0;
    mod.perms = 5; CHECK(apprun_start_from(&f, &cs) == -1 && !conf_n); SAID("ASKS FOR TOO MUCH"); mod.perms = 1;
    conf_e = K_EFAULT; CHECK(apprun_start_from(&f, &cs) == APPRUN_UNSAFE && conf_n == 1 && !f.running); SAID("NOT SAFE");
    conf_e = K_ESTATE; CHECK(apprun_start_from(&f, &cs) == -1 && !f.running && conf_n == 22); conf_n = 2; cleared = created + 2; SAID("STILL WORKS");
    conf_e = K_EINVAL; CHECK(apprun_start_from(&f, &cs) == -1 && !f.running); SAID("NO TASK");
    conf_e = K_OK; CHECK(apprun_start_from(&f, &cs) == 0 && f.running && conf_n == 4 && created == n0);
    CHECK(start_info.perms == 1); f.running = 0; mod.type = 0; c.bare = 1;
    /* stopped in the middle of a request: nothing starts in its memory until the service is done with it */
    static struct apprun w = { .conf = &c };
    c.served = served;
    CHECK(apprun_start(&w) == 0);
    waited = checkins = 0; busy_ms = 40; w.task.death = K_DEATH_KILLED;
    CHECK(apprun_ended(&w, 1000) == APPRUN_AGAIN && waited == 40 && checkins == 40 && apprun_start(&w) == 0);
    waited = 0; w.task.death = K_DEATH_KILLED; apprun_closed(&w);
    CHECK(waited == 40 && !w.running && apprun_start_from(&w, &src) == 0);
    waited = 0; busy_ms = 1000000; w.task.death = K_DEATH_KILLED;
    CHECK(apprun_ended(&w, 900000) == APPRUN_STOP && waited == (int)APPRUN_SERVED_MS && !w.running); SAID("STILL WORKS");
    n0 = placed;
    CHECK(apprun_start(&w) == -1 && placed == n0); SAID("STILL WORKS");
    CHECK(apprun_start_from(&w, &src) == -1 && placed == n0);
    busy_ms = 0; CHECK(apprun_start(&w) == 0); (void)apprun_ended(&w, 990000);
    if (bad) return 1;
    printf("APPRUN OK\n");
    return 0;
}
