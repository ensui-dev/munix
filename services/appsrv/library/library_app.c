/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The music library for apps. See munix/appsrv_library.h. */
#include <stdint.h>
#include "munix/appsrv_library.h"
#include "munix/libwalk.h"
#include "munix/port.h"
#include "munix/pager.h"

#ifndef LIBAPP_SONGS                              /* (a test makes files too small for its few songs) */
#define LIBAPP_SONGS(n) LF_SONGS(n)
#define LIBAPP_SIZE(s)  lf_size(s)
#endif
#define SOON_MS   10u                            /* until a write's turn may have come */
#define SOON_SAY  100u                           /* so often: then the wait is shown */
#define IDLE_MS   250u

#define WORK_SECTORS 10u
struct work {
    struct fsw w;
    struct ix x;
    struct ix_io io;
    struct lb b;
    struct lb_walk walk;
    uint32_t buf[WORK_SECTORS * 128u];
    struct lw lw;                                /* (from here on the builder's too, once the songs are read) */
    uint32_t tag[];                              /* the rest: for tags */
};
#define TAG_SECTORS ((LIBAPP_WORK - sizeof(struct work)) / 512u)
#define LATE_SECTORS ((LIBAPP_WORK - __builtin_offsetof(struct work, buf)) / 512u)
_Static_assert(sizeof(struct work) + 3u * 512u <= LIBAPP_WORK, "the builder and some sectors for tags fit");

#define BARRIER() __asm volatile("" ::: "memory")       /* one core: the order of the writes is enough */

static struct libapp *me;                        /* (the walk's turn has no argument) */
static struct lb *running;                       /* at work: its progress is shown, and it is told to stop */

static int take(struct libapp *la)
{
    uint32_t k = port_crit_enter();
    int got = !la->taken;
    la->taken = 1;
    port_crit_exit(k);
    return got;
}
static void lock(struct libapp *la) { while (!take(la)) la->ops->nap(1); }
static void unlock(struct libapp *la) { la->taken = 0; }
/* for the player, whose song goes on meanwhile: turn while it waits for the lock, which a long request may hold, and between
   its reads. 0: it has the lock, and gives it back with unlock_turn(); else turn said stop */
static int lock_turn(struct libapp *la, int (*turn)(void))
{
    while (!take(la)) {
        if (turn()) return 1;
        la->ops->nap(1);
    }
    la->q.turn = turn;
    return 0;
}
static void unlock_turn(struct libapp *la) { la->q.turn = 0; unlock(la); }

/* ---- the status page */
static void page(struct libapp *la, const struct lib_vol *n)     /* the card's part */
{
    struct lib_vol *v = &la->st.vol[0];
    uint32_t k = port_crit_enter();
    int moved = v->c_lists != n->c_lists || v->state != n->state || v->problem != n->problem || v->busy != n->busy || v->on_card != n->on_card;
    la->st.seq++;
    BARRIER();
    *v = *n;
    la->st.c_state += (uint16_t)moved;
    BARRIER();
    la->st.seq++;
    port_crit_exit(k);
    if (moved) la->ops->changed();
}
static void say(struct libapp *la, unsigned state, unsigned problem, unsigned busy)
{
    struct lib_vol n = la->st.vol[0];
    n.state = (uint8_t)state;
    n.problem = (uint8_t)problem;
    n.on_card = problem >= LIB_P_READ || (state == LIB_ST_NONE && la->why) ||
                (problem && problem != LIB_P_HOME && la->at_card && !la->stuck);     /* (stuck: the home's, with the card's old lists) */
    n.busy = (uint8_t)busy;
    n.need_mb = problem == LIB_P_ROOM || problem == LIB_P_PIECES ? (uint16_t)(la->need / 2048u) : 0;
    if (!busy) n.read = n.to_read = 0;
    page(la, &n);
}
static void busy(struct libapp *la, unsigned b)  /* (a problem from before stays that storage's) */
{
    struct lib_vol n = la->st.vol[0];
    if (n.busy == b) return;
    n.busy = (uint8_t)b;
    if (!b) n.read = n.to_read = 0;
    page(la, &n);
}

/* a step to the favourites' list as it is now. Under the lock. 0, or a LIBAPP_BUSY or LQ_EIO of theirs */
static int favs(struct libapp *la)
{
    uint32_t n = 0;
    if (!la->favs) return 0;
    int none = la->view->x.cur < 0;
    int e = la->favs->look(la->favs->ctx, none ? 0 : &la->q, la->st.vol[0].c_lists | (uint32_t)none << 16, &n);
    if (e != 1) return e;
    uint32_t k = port_crit_enter();
    la->st.seq++;
    BARRIER();
    la->st.favs = (uint16_t)n;
    if (!++la->st.c_favs) la->st.c_favs = 1;     /* (0: not served) */
    la->st.c_state++;
    BARRIER();
    la->st.seq++;
    port_crit_exit(k);
    la->ops->changed();
    return 0;
}
/* to its end. The lock is free between the steps: nothing read under it before is good any more. LQ_EIO also for turn's stop */
static int favs_ready(struct libapp *la, int (*turn)(void))
{
    int e;
    while ((e = favs(la)) == LIBAPP_BUSY) {
        unlock(la);
        la->ops->nap(1);
        lock(la);
        if (turn && turn()) return LQ_EIO;
    }
    return e;
}
static void favs_now(struct libapp *la)          /* the library's task, now and then */
{
    if (!la->favs) return;
    lock(la);
    (void)favs_ready(la, 0);
    unlock(la);
}

/* x as what the lists come from; NULL: no lists. The state follows */
static void publish(struct libapp *la, const struct ix *x, unsigned busy_now)
{
    struct lib_vol n = { .c_lists = (uint16_t)(la->st.vol[0].c_lists + 1u), .state = LIB_ST_FIRST, .busy = (uint8_t)busy_now };
    if (!x && la->view->x.cur < 0) return;
    lock(la);
    if (x) {
        const struct li_meta *m = (const struct li_meta *)(const void *)x->meta;
        la->view->x = *x;
        la->view->x.io = &la->f.io;              /* (x's own lies in the borrowed RAM) */
        n.state = m->songs ? LIB_ST_READY : LIB_ST_EMPTY;
        n.songs = m->songs;
        n.artists = (uint16_t)m->shown;
        n.albums = (uint16_t)m->albums;
        n.genres = (uint16_t)m->genres;
        n.playlists = la->q.lists ? (uint16_t)m->lists : 0u;
        n.left_out = m->left_out;
        n.bad_folders = (uint16_t)(m->bad_folders > 0xFFFFu ? 0xFFFFu : m->bad_folders);
        if (m->left_out) n.problem = LIB_P_LEFT_OUT, n.on_card = la->at_card;
    } else la->view->x.cur = -1;
    for (unsigned i = 0; i < LQ_BUFS; i++) la->q.have[i] = 0;
    page(la, &n);                                /* (inside the lock: a request sees the counter and the lists together) */
    unlock(la);
}

/* the index is kept on the card, or at home, from now on */
static void settle(struct libapp *la, unsigned card)
{
    publish(la, 0, LIB_B_WORKING);
    lock(la);                                    /* (a request may be reading through f) */
    la->f.v = card ? la->card : la->home;
    la->f.write = card ? la->card_write : la->home_write;
    la->f.lba = la->f.f.sectors = 0;
    la->at_card = (uint8_t)card;
    la->home_gen = la->f.v ? la->f.v->gen : 0;
    la->found = 0;
    unlock(la);
}

/* ---- working */
static int over(struct libapp *la)
{
    return la->stop || la->ops->computer() || la->card->gen != la->gen || fs_state(la->card) != FS_READY ||
           la->f.v->gen != la->home_gen || fs_state(la->f.v) != FS_READY;
}

/* over(), and the builder knows: it keeps what is done then */
static int ending(struct libapp *la)
{
    int e = over(la);
    if (e && running) running->stop = 1;
    return e;
}
static void count(struct libapp *la)             /* (moves without an event) */
{
    if (!running) return;
    la->st.vol[0].read = running->read;
    la->st.vol[0].to_read = running->to_read;
}
static int turn(void)                            /* before each read of the walk */
{
    count(me);
    return ending(me);
}
/* between two entries of a folder: the one place in a build with room on the stack for more than a read */
static int (*next_of)(void *ctx, struct lb_ent *e);
static int next(void *ctx, struct lb_ent *e)
{
    if (me->ops->also) me->ops->also();
    favs_now(me);
    return next_of(ctx, e);
}
/* waits until writing disturbs nobody. 1: stop. 0 without `create`: the write follows at once, then ops->wrote() */
static int gate(struct libapp *la, int create)
{
    unsigned was = la->st.vol[0].busy, soon = 0;
    for (;;) {
        if (ending(la)) return 1;
        int may = create ? la->ops->may_create() : la->ops->may_write();
        if (may == LIBAPP_GO) break;
        if (may != LIBAPP_SOON || ++soon > SOON_SAY) busy(la, LIB_B_PAUSE);      /* (a short wait: not shown) */
        la->ops->nap(may == LIBAPP_SOON ? SOON_MS : 50u);
    }
    busy(la, was == LIB_B_PAUSE ? LIB_B_WORKING : was);
    return 0;
}
static int g_rd(void *c, uint32_t s, uint32_t n, void *d)
{
    struct libapp *la = (struct libapp *)c;
    (void)ending(la);                            /* (this read is the last) */
    count(la);                                   /* (the last song: the lists are sorted without the card) */
    return la->f.io.rd(&la->f, s, n, d);
}
static int g_wr(void *c, uint32_t s, uint32_t n, const void *d)
{
    struct libapp *la = (struct libapp *)c;
    if (gate(la, 0)) return -1;
    int e = la->f.io.wr(&la->f, s, n, d);
    la->ops->wrote();                            /* (done or not) */
    return e;
}

static unsigned problem_of(int e)
{
    switch (e) {
    case FSW_ENOSPC: return LIB_P_ROOM;
    case FSW_EPIECES: return LIB_P_PIECES;
    case FSW_EDIRFULL: return LIB_P_FOLDER;
    case FSW_EROFS: return LIB_P_READONLY;
    case FSW_EDIRTY: return LIB_P_EJECT;         /* (a computer can repair it, and what follows) */
    case FS_EFORMAT: case FS_ERANGE: return LIB_P_DAMAGED;
    default: return LIB_P_WRITE;
    }
}
/* the index can't be written here: the other place, if that wasn't tried */
static int elsewhere(struct libapp *la, unsigned problem)
{
    if (la->at_card && !la->stuck && la->home_write) {
        la->card_no = 1;
        la->card_had = la->view->x.cur >= 0;
    } else if (!la->at_card && la->card_had) la->stuck = (uint8_t)problem;
    else return 0;
    settle(la, !la->at_card);
    return 1;
}
/* the card's top folder can't be read: then no place for the index helps, and nothing else said of it would be true */
static int card_gone(struct libapp *la, struct work *k)
{
    return fs_opendir(la->card, &k->lw.dir, 0) || fs_readdir(&k->lw.dir, &k->lw.ent) < 0;
}
/* nothing more can be done for this volume: the old lists stay if there are any */
static void fail(struct libapp *la, struct work *k, unsigned problem)
{
    for (unsigned i = 0; i < 6u; i++) {          /* (a card just pulled out: the volume is taken away up to 0.1 s later) */
        if (over(la)) return;
        la->ops->nap(50);
    }
    int gone = (problem == LIB_P_WRITE || problem == LIB_P_READ) && card_gone(la, k);
    if (over(la) || (problem != LIB_P_LEFT_OUT && !gone && elsewhere(la, problem))) return;
    if (gone) problem = LIB_P_READ;
    la->done = 1;
    la->again = 0;
    unsigned s = la->st.vol[0].state;
    say(la, s == LIB_ST_READY || s == LIB_ST_EMPTY ? s : LIB_ST_FAILED, problem, LIB_B_NO);
}

static void walk_ready(struct libapp *la, struct work *k)
{
    k->lw.v = la->card;
    k->lw.buf = k->tag;
    k->lw.nbuf = TAG_SECTORS;
    k->lw.turn = turn;
    k->lw.lists = la->q.lists != 0;
    k->lw.gen = la->gen;
}
static int lists(struct lb *b)                   /* (the sort had the walk's memory) */
{
    struct work *k = (struct work *)(void *)((uint8_t *)b - offsetof(struct work, b));
    walk_ready(me, k);
    k->walk.next = next_of;                      /* (reading playlists is deep enough by itself) */
    int e = me->q.lists->build(b);
    k->walk.next = next;
    return e;
}

/* the index where it is kept now: 1 = good, of this card */
static int open_index(struct libapp *la, struct work *k)
{
    la->f.serial = la->card->serial;
    la->f.vsectors = la->card->sectors;
    k->x.cur = -1;
    if (!la->f.v || fs_state(la->f.v) != FS_READY || lf_open(&la->f, &k->lw.dir, &k->lw.ent) ||
        lq_open(&k->x, &la->f.io, la->f.copy, k->buf)) return 0;
    const struct li_meta *m = (const struct li_meta *)(const void *)k->x.meta;
    return k->x.cur >= 0 && m->serial == la->f.serial && m->sectors == la->f.vsectors;
}
/* f's volume, or l's, can be written to as far as its folders go. The check lies in the tags' memory, its code may
   in the builder's: builder() is needed again after this */
static int checked(struct libapp *la, struct work *k, struct lf *l)
{
    _Static_assert(sizeof(struct fsw_check) <= 3u * 512u && sizeof k->b >= FSW_CHECKER_ROOM, "both fit there");
    _Static_assert(__builtin_offsetof(struct work, b) % 8u == 0, "a piece needs that");
    struct fsw_checker c = { 0, 0, 0 };
    __builtin_memset(&k->w, 0, sizeof k->w);
    fsw_sound_put(&k->w, la->sound);
    l->w = &k->w;
    la->ops->checker(&c, &k->b, sizeof k->b);
    int e = lf_check(l, &c, (struct fsw_check *)(void *)k->tag, &k->lw.dir, &k->lw.ent, k->buf, 9, turn);
    if (!e) la->sound = fsw_sound_get(&k->w);
    return e;
}
/* the card's own was found at this mount and nothing had to be changed: one at home isn't needed any more */
static void tidy(struct libapp *la, struct work *k)
{
    struct lf l = { .v = la->home, .serial = la->f.serial, .vsectors = la->f.vsectors, .write = la->home_write };
    if (!l.v || !l.write || fs_state(l.v) != FS_READY || lf_open(&l, &k->lw.dir, &k->lw.ent) || gate(la, 1)) return;
    if (checked(la, k, &l)) return;
    k->w.turn_ctx = &k->w;
    k->w.turn = la->ops->each;
    (void)lf_remove(&l, &k->lw.dir, &k->lw.ent, k->buf, 8);      /* (not now: at the next start) */
}

static void builder(struct libapp *la, struct work *k)
{
    struct lb *b = &k->b;
    __builtin_memset(b, 0, sizeof *b);
    b->x = &k->x;
    b->walk = &k->walk;
    b->buf = k->buf;
    b->nbuf = WORK_SECTORS;
    b->nbuf_late = LATE_SECTORS;
    b->lists = la->q.lists ? lists : 0;
    b->serial = la->f.serial;
    b->sectors = la->f.vsectors;
}

/* with the RAM: to the end, or until it is wanted back */
static void run(struct libapp *la, struct work *k)
{
    int e, fresh, all;
    if (la->again && !la->at_card && la->card_write && !la->card_no) settle(la, 1);
    if (!la->found) {
        int good = open_index(la, k);
        if (!good && la->at_card && la->home_write && !la->card_no && !la->again && !over(la)) {
            settle(la, 0);
            if (!(good = open_index(la, k))) settle(la, 1);
        }
        if (over(la)) return;
        la->found = 1;
        if (good) publish(la, &k->x, LIB_B_WORKING);
        else say(la, LIB_ST_FIRST, LIB_P_NONE, LIB_B_WORKING);
    } else if (la->st.vol[0].state == LIB_ST_USB || la->st.vol[0].state == LIB_ST_FAILED)
        say(la, LIB_ST_FIRST, LIB_P_NONE, LIB_B_WORKING);    /* (failed: asked for anew) */
    else busy(la, LIB_B_WORKING);

    if (la->stuck) { fail(la, k, la->stuck); return; }
    k->io = (struct ix_io){ g_rd, g_wr, la };
    struct lb *b = &k->b;
    all = la->again;
    int have = la->view->x.cur >= 0, tight = 0;
    uint32_t want = 0;                           /* a larger file */
    for (unsigned tries = 0; tries < 4u; tries++) {
        walk_ready(la, k);
        lw_init(&k->lw, &k->walk);
        next_of = k->walk.next;
        k->walk.next = next;
        builder(la, k);
        if (have && !all && !tries) {
            if (lq_open(&k->x, &k->io, la->f.copy, k->buf)) { if (!over(la)) fail(la, k, LIB_P_WRITE); return; }
            running = b;
            e = lb_same(b);
            running = 0;
            if (over(la)) return;
            if (e == LB_SAME) {
                la->done = 1;
                busy(la, LIB_B_NO);
                if (la->at_card) tidy(la, k);
                return;
            }
        }
        /* a file that is there is made ready without writing (lf_make); a new one not while anything plays */
        if ((!la->f.lba || want) && gate(la, 1)) return;
        la->need = want ? want : LF_MIN;
        e = checked(la, k, &la->f);
        builder(la, k);
        k->w.turn_ctx = &k->w;
        k->w.turn = la->ops->each;
        int unread = e == FS_EIO && la->at_card;     /* (the check only reads) */
        if (!e) e = lf_make(&la->f, &k->lw.dir, &k->lw.ent, k->buf, 8, want, &fresh);
        k->w.turn = 0;                           /* (from here on each write has passed the gate) */
        if (!e && la->f.bare) while ((e = lf_clear(&la->f, &k->io, k->buf, 8)) > 0) { }
        if (want && la->f.sectors < want) tight = 1;
        want = 0;
        if (over(la)) return;
        if (e) { fail(la, k, unread ? LIB_P_READ : problem_of(e)); return; }
        if (lq_open(&k->x, &k->io, la->f.copy, k->buf)) { if (!over(la)) fail(la, k, LIB_P_WRITE); return; }
        b->scratch = 2u * la->f.copy;
        b->scratch_n = la->f.sectors - 1u - b->scratch;
        b->most = tight ? 0 : LIBAPP_SONGS(la->f.sectors);
        running = b;
        e = lb_build(b, all);
        running = 0;
        if (e == LB_OK && !tight && tries < 3u && !over(la) && ((const struct li_meta *)(const void *)k->x.meta)->left_out) {
            uint32_t more = la->f.sectors / 4096u * 6144u;   /* names take more room than lf_size counts on: half as much again */
            if (more > LF_MAX) more = LF_MAX;
            if (more > la->f.sectors && (more > la->f.asked || all)) e = LB_ESMALL, want = more;
        }
        if (e == LB_OK && la->card->gen == la->gen) {
            la->done = 1;
            if (all) la->again = 0;
            publish(la, &k->x, LIB_B_NO);
            return;
        }
        if (over(la)) return;                    /* (what is done is kept: munix/libbuild.h) */
        if (e == LB_ESMALL) {                    /* a larger one, unless there was no room for it before (asked for anew: again) */
            if (!want) want = LIBAPP_SIZE(b->total);
            if (want <= la->f.sectors || (want <= la->f.asked && !all)) { want = 0; tight = 1; continue; }
            publish(la, 0, LIB_B_WORKING);       /* (the old lists go with the file) */
            la->f.lba = 0;
            have = 0;
            continue;
        }
        if (e == LB_EMOVED) continue;            /* files came or went meanwhile */
        fail(la, k, e == LB_EROOM ? LIB_P_LEFT_OUT : LIB_P_WRITE);
        return;
    }
    fail(la, k, LIB_P_WRITE);
}

#define WHY_MS 2000u
static uint32_t work(struct libapp *la)
{
    struct fs_vol *v = la->card;
    int there = fs_state(v) == FS_READY;
    if (!there || v->gen != la->gen || (la->f.v && la->f.v->gen != la->home_gen)) {    /* gone, or another one */
        la->done = la->again = la->card_no = la->card_had = la->stuck = 0;
        publish(la, 0, LIB_B_NO);
        la->gen = v->gen;
        settle(la, la->card_write != 0);
        unsigned s = there ? LIB_ST_OPENING : LIB_ST_NONE, p = there || !la->ops->trouble ? 0 : (unsigned)la->ops->trouble();
        if (p != la->why) la->why = (uint8_t)p, la->why_n = 0;
        if (p && la->why_n < WHY_MS / IDLE_MS) la->why_n++, p = 0;       /* (a card that is only slow is tried again by then) */
        p = p == 1u ? LIB_P_SILENT : p == 2u ? LIB_P_UNKNOWN : LIB_P_NONE;
        if (la->st.vol[0].state != s || (!there && (la->st.vol[0].problem != p || la->st.vol[0].on_card != (la->why != 0)))) say(la, s, p, LIB_B_NO);
        if (!there) return IDLE_MS;
    }
    if (la->ops->computer()) {                   /* (it only reads, as we do: an index there is stays in use) */
        /* (la->sound stays: the computer can't write (munix/usbmsc.h), and a new mount moves v->gen, which ends it) */
        if (la->view->x.cur >= 0) busy(la, la->done && !la->again ? LIB_B_NO : LIB_B_CABLE);
        else if ((la->st.vol[0].state != LIB_ST_FAILED || la->again) && la->st.vol[0].state != LIB_ST_USB) say(la, LIB_ST_USB, LIB_P_NONE, LIB_B_NO);
        return IDLE_MS;
    }
    if (!la->f.v || fs_state(la->f.v) != FS_READY) {
        if (elsewhere(la, LIB_P_HOME)) return 20u;
        if (la->st.vol[0].problem != LIB_P_HOME) say(la, LIB_ST_FAILED, LIB_P_HOME, LIB_B_NO);
        return IDLE_MS;
    }
    if (la->done && !la->again) return IDLE_MS;
    struct work *k = (struct work *)la->ops->take(&la->stop);
    if (!k) return IDLE_MS;
    run(la, k);
    la->f.f.sectors = 0;                         /* (its handle was in the borrowed RAM) */
    la->f.w = 0;
    la->ops->give();
    return la->done ? IDLE_MS : 20u;
}

uint32_t libapp_work(struct libapp *la)
{
    uint32_t ms = work(la);
    favs_now(la);
    return ms;
}

/* ---- a list, the favourites' among them (volume 0) */
static int wait(struct libapp *la, int (*turn)(void))    /* the favourites are in use: 1 = stop */
{
    if (turn && turn()) return 1;
    la->ops->nap(1);
    return 0;
}
/* favourite n: *num its song, or LIB_NOROW: not found. 1, 0 = the list's end, LQ_E* */
static int fav(struct libapp *la, const struct lib_list *l, uint32_t n, int (*turn)(void), struct lq_file *f, uint32_t *num)
{
    int e;
    while ((e = la->favs->row(la->favs->ctx, n, l->b, f, lq_spare(&la->q))) == LIBAPP_BUSY)
        if (wait(la, turn) || favs(la) == LQ_EIO) return LQ_EIO;
    if (e > 0 && (e = lq_match(&la->q, f, num)) == 0) e = 1;
    return e;
}
static int is_favs(const struct libapp *la, const struct lib_list *l) { return l->list == LIB_L_FAVS && la->favs; }

/* (the favourites' side of each is a function of its own: the other lists don't pay for its stack) */
static __attribute__((noinline)) int fav_rows(struct libapp *la, const struct lib_list *l, uint32_t first, uint32_t *n, struct lib_row *r, uint32_t *len,
                                              int (*turn)(void))
{
    uint32_t want = *n;
    *len = la->st.favs;
    for (*n = 0; *n < want; ++*n, r++) {
        struct lq_file f;
        uint32_t num;
        int e = fav(la, l, first + *n, turn, &f, &num);
        if (e <= 0) return e;
        if (num == LIB_NOROW) *r = (struct lib_row){ .id = { f.id[0], f.id[1] }, .flags = LIB_F_MISSING };
        else if ((e = lq_row(&la->q, num, r)) != 0) return e;
        r->flags |= LIB_F_FAV;
    }
    return LQ_OK;
}
static int rows(struct libapp *la, const struct lib_list *l, uint32_t first, uint32_t *n, struct lib_row *r, uint32_t *len, int (*turn)(void))
{
    return is_favs(la, l) ? fav_rows(la, l, first, n, r, len, turn) : lq_rows(&la->q, l, first, n, r, len);
}
static __attribute__((noinline)) int fav_song(struct libapp *la, const struct lib_list *l, uint32_t row, uint32_t *num, struct lib_rec *rec, int (*turn)(void))
{
    struct lq_file f;
    int e = fav(la, l, row, turn, &f, num);
    if (e <= 0) return e ? e : LQ_EINVAL;
    return *num == LIB_NOROW ? LQ_EINVAL : lq_rec(&la->q, *num, rec);
}
static int song(struct libapp *la, const struct lib_list *l, uint32_t row, uint32_t *num, struct lib_rec *rec, int (*turn)(void))
{
    return is_favs(la, l) ? fav_song(la, l, row, num, rec, turn) : lq_song(&la->q, l, row, num, rec);
}
static __attribute__((noinline)) int fav_find_row(struct libapp *la, const struct lib_list *l, const uint32_t id[2], uint32_t hint, uint32_t *row)
{
    *row = LIB_NOROW;
    for (uint32_t i = 0, n = la->st.favs; i <= n; i++) {         /* the hint, then all */
        uint32_t at = i ? i - 1u : hint, one = 1, len;
        struct lib_row r;
        if (at >= n) continue;
        int e = fav_rows(la, l, at, &one, &r, &len, 0);
        if (e) return e;
        if (one && r.id[0] == id[0] && r.id[1] == id[1]) { *row = at; return LQ_OK; }
    }
    return LQ_OK;
}
static int find(struct libapp *la, const struct lib_list *l, const uint32_t id[2], uint32_t hint, uint32_t *row)
{
    return is_favs(la, l) ? fav_find_row(la, l, id, hint, row) : lq_find(&la->q, l, id, hint, row);
}
/* a row's song as the favourites know it */
static int file_of(struct libapp *la, const struct lib_row *r, struct lq_file *f)
{
    struct lib_rec c;
    int e = lq_rec(&la->q, r->num, &c);
    *f = (struct lq_file){ .id = { r->id[0], r->id[1] }, .name = c.name, .size = c.size, .vol = lq_meta(&la->q)->serial };
    return e;
}
/* the favourites among n rows of songs */
static int marks(struct libapp *la, struct lib_row *r, uint32_t n)
{
    struct lq_file f[LIB_ROWS];
    uint32_t is = 0;
    int e = 0;
    if (!la->favs || !n || r->kind != LIB_R_SONG) return 0;
    for (uint32_t i = 0; i < n; i++) if ((e = file_of(la, &r[i], &f[i])) != 0) return e;
    while ((e = la->favs->are(la->favs->ctx, f, n, &is, lq_spare(&la->q))) == LIBAPP_BUSY) (void)wait(la, 0);
    if (e) return 0;                             /* (shown without: the list itself is right) */
    for (uint32_t i = 0; i < n; i++) if (is >> i & 1u) r[i].flags |= LIB_F_FAV;
    return 0;
}

/* ---- the requests */
static int32_t err(int e) { return e == LQ_EINVAL ? SYS_EINVAL : SYS_ESTATE; }       /* unreadable: as a list that is gone */

static uint16_t gen_of(const struct libapp *la, const struct lib_list *l) { return is_favs(la, l) ? la->st.c_favs : la->st.vol[0].c_lists; }

static int32_t mark(struct libapp *la, const struct appsrv_caller *c, const struct lib_list *l, k_msg_t *m)
{
    struct lib_row r;
    struct lq_file f;
    uint32_t n = 1, len, num, is = 0, why = 0;
    int e;
    if (m->w[4] > 2u) return SYS_EINVAL;
    if (!la->favs || (m->w[4] && !la->ops->may_change(c->task))) return SYS_ENOSYS;
    if ((e = rows(la, l, m->w[2], &n, &r, &len, 0)) != 0) return err(e);
    if (n && r.kind != LIB_R_SONG) return SYS_EINVAL;
    if (!n || r.id[0] != m->w[3]) return SYS_ESTATE;     /* another song by now */
    e = is_favs(la, l) ? fav(la, l, m->w[2], 0, &f, &num) : file_of(la, &r, &f);         /* (a missing one as it is kept) */
    if (e < 0) return err(e);
    while ((e = la->favs->set(la->favs->ctx, &f, m->w[4], &is, &why, lq_spare(&la->q))) == LIBAPP_BUSY) (void)wait(la, 0);
    if (e) return SYS_ESTATE;
    m->w[1] = is;
    m->w[2] = why;
    return APP_OK;
}

static void mark_playing(const struct libapp *la, struct lib_row *r, uint32_t n)
{
    for (; n--; r++) if (r->kind == LIB_R_SONG && r->id[0] == la->now[0] && r->id[1] == la->now[1]) r->flags |= LIB_F_PLAYING;
}

static int32_t search(struct libapp *la, const struct appsrv_caller *c, k_msg_t *m)
{
    struct lib_search s;
    struct lib_row *r = (struct lib_row *)(uintptr_t)m->w[2];
    uint32_t n = m->w[3] / sizeof *r;
    if (!la->q.search) return SYS_EINVAL;
    if (n > LIB_ROWS) n = LIB_ROWS;
    if (!appsrv_range(c, m->w[1], sizeof s) || (m->w[1] & 3u) || !appsrv_range(c, m->w[2], n * sizeof *r) || (m->w[2] & 3u)) return SYS_EFAULT;
    __builtin_memcpy(&s, (const void *)(uintptr_t)m->w[1], sizeof s);
    if (s.volume > 1u || !n) return SYS_EINVAL;
    if (s.volume || la->view->x.cur < 0 || s.gen != la->st.vol[0].c_lists) return SYS_ESTATE;
    int e = la->q.search(&la->q, &s, r, &n);
    for (uint32_t i = 0, k; !e && i < n; i = k + 1u) {   /* (songs among names) */
        for (k = i; k < n && r[k].kind == LIB_R_SONG; k++) { }
        e = marks(la, &r[i], k - i);
    }
    if (e) return err(e);
    mark_playing(la, r, n);
    m->w[1] = n;
    m->w[2] = s.at;
    return APP_OK;
}

static int32_t serve(struct libapp *la, const struct appsrv_caller *c, k_msg_t *m)
{
    struct lib_list l;
    uint32_t op = m->w[0], n, len, row;
    int e;
    if (!appsrv_range(c, m->w[1], sizeof l) || (m->w[1] & 3u)) return SYS_EFAULT;
    __builtin_memcpy(&l, (const void *)(uintptr_t)m->w[1], sizeof l);
    if (l.volume > 1u) return SYS_EINVAL;
    if (l.volume) return SYS_ESTATE;
    if (is_favs(la, &l)) {
        l.b = ~0u;                               /* (all of them) */
        if (favs_ready(la, 0)) return SYS_ESTATE;
    }
    if (la->view->x.cur < 0 || l.gen != gen_of(la, &l)) return SYS_ESTATE;
    if (op == LIB_FAV) return mark(la, c, &l, m);
    if (op == LIB_LIST) {
        n = m->w[4] / sizeof(struct lib_row);
        if (n > LIB_ROWS) n = LIB_ROWS;
        if (!appsrv_range(c, m->w[3], n * sizeof(struct lib_row)) || (m->w[3] & 3u)) return SYS_EFAULT;
        e = rows(la, &l, m->w[2], &n, (struct lib_row *)(uintptr_t)m->w[3], &len, 0);
        if (!e && !is_favs(la, &l)) e = marks(la, (struct lib_row *)(uintptr_t)m->w[3], n);
        if (e) return err(e);
        mark_playing(la, (struct lib_row *)(uintptr_t)m->w[3], n);
        m->w[1] = n;
        m->w[2] = len;
        return APP_OK;
    }
    if (op == LIB_FIND) {
        uint32_t id[2];
        if (!appsrv_range(c, m->w[2], sizeof id) || (m->w[2] & 3u)) return SYS_EFAULT;
        __builtin_memcpy(id, (const void *)(uintptr_t)m->w[2], sizeof id);
        if ((e = find(la, &l, id, m->w[3], &row)) != 0) return err(e);
        m->w[1] = row;
        return APP_OK;
    }
    if (m->w[3] < 4u * LIB_LETTERS_N) return SYS_EINVAL;
    if (!appsrv_range(c, m->w[2], 4u * LIB_LETTERS_N) || (m->w[2] & 3u)) return SYS_EFAULT;
    e = is_favs(la, &l) ? 0 : lq_letters(&la->q, &l, (uint32_t *)(uintptr_t)m->w[2]);
    if (e < 0) return err(e);
    m->w[1] = e ? LIB_LETTERS_N : 0u;
    return APP_OK;
}

int32_t libapp_serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct libapp *la = (struct libapp *)ctx;
    int32_t r;
    switch (m->w[0]) {
    case LIB_STATUS:
        m->w[1] = (uint32_t)(uintptr_t)&la->st;
        m->w[2] = sizeof la->st;
        m->w[3] = LIB_STATUS_VERSION;
        return APP_OK;
    case LIB_UPDATE:
        if (m->w[1]) return m->w[1] > 1u ? SYS_EINVAL : SYS_ESTATE;
        if (!la->ops->may_change(c->task)) return SYS_ENOSYS;
        if (la->st.vol[0].state <= LIB_ST_USB) return SYS_ESTATE;
        la->card_no = la->card_had = la->stuck = 0;  /* (both places are tried anew) */
        la->again = 1;
        return APP_OK;
    case LIB_LIST: case LIB_FIND: case LIB_LETTERS: case LIB_FAV: case LIB_SEARCH:
        lock(la);
        r = m->w[0] == LIB_SEARCH ? search(la, c, m) : serve(la, c, m);
        unlock(la);
        return r;
    default:
        return SYS_EINVAL;
    }
}

void libapp_init(struct libapp *la, struct fs_vol *card, struct fs_vol *home, fsw_write_fn write, struct libapp_view *view, uint32_t *buf,
                 const struct libapp_ops *ops)
{
    __builtin_memset(la, 0, sizeof *la);
    __builtin_memset(view, 0, sizeof *view);
    la->ops = ops;
    la->card = card;
    la->f.v = la->home = home;
    la->f.write = la->home_write = write;
    la->view = view;
    view->x.cur = -1;
    la->q.x = &view->x;
    la->q.buf = buf;
    la->q.cant = ops->cant;
    la->gen = card->gen;
    la->home_gen = home ? home->gen : 0;
    la->st.size = sizeof la->st;
    la->st.version = LIB_STATUS_VERSION;
    la->st.vol[0].state = LIB_ST_OPENING;
    me = la;
}

void libapp_card(struct libapp *la, fsw_write_fn write)
{
    la->card_write = write;
    settle(la, 1);
}

/* ---- a list that plays */
/* the list the number a of l is a row of; 0: it has none */
static unsigned above(unsigned list)
{
    return list == LIB_L_ARTIST_SONGS ? LIB_L_ARTISTS : list == LIB_L_ALBUM_SONGS ? LIB_L_ALBUMS : list == LIB_L_GENRE_SONGS ? LIB_L_GENRES :
           list == LIB_L_PLAYLIST_SONGS ? LIB_L_PLAYLISTS : 0u;
}
static int usable(struct libapp *la, const struct lib_list *l) { return la->view->x.cur >= 0 && l->gen == gen_of(la, l); }

int32_t libapp_src(struct libapp *la, const struct appsrv_caller *c, const k_msg_t *m, struct libapp_src *s)
{
    struct lib_list l;
    struct lib_row r;
    uint32_t n = 1, len;
    int e = 0;
    if (!appsrv_range(c, m->w[1], sizeof l) || (m->w[1] & 3u)) return SYS_EFAULT;
    __builtin_memcpy(&l, (const void *)(uintptr_t)m->w[1], sizeof l);
    if (l.volume > 1u) return SYS_EINVAL;
    lock(la);
    int32_t er = SYS_ESTATE;
    if (is_favs(la, &l)) l.b = ~0u;
    if (!l.volume && (!is_favs(la, &l) || !favs_ready(la, 0)) && usable(la, &l)) {
        *s = (struct libapp_src){ .list = l.list, .row = m->w[2] };
        unsigned up = above(l.list);
        if (up && (e = lq_id(&la->q, up, l.a, s->a)) == LQ_EINVAL && l.list == LIB_L_ALBUM_SONGS) {
            s->raw = 1;                          /* one artist's songs without an album: no row of its own, so only while
                                                    the lists stay as they are */
            s->b[0] = l.gen;
            s->b[1] = l.a;
            e = 0;
        }
        if (!e) e = rows(la, &l, m->w[2], &n, &r, &len, 0);
        if (e) er = err(e);
        else if (!n || r.kind != LIB_R_SONG || (r.flags & (LIB_F_MISSING | LIB_F_CANT))) er = SYS_EINVAL;
        else if (r.id[0] == m->w[3]) {           /* else: another song by now */
            s->song[0] = r.id[0];
            s->song[1] = r.id[1];
            er = APP_OK;
        }
    }
    unlock(la);
    return er;
}

/* s by the numbers of the lists as they are now */
static int32_t find_list(struct libapp *la, const struct libapp_src *s, struct lib_list *l)
{
    unsigned up = above(s->list);
    uint32_t num = 0;
    *l = (struct lib_list){ .list = s->list, .gen = la->st.vol[0].c_lists };
    if (la->view->x.cur < 0) return SYS_ESTATE;
    if (is_favs(la, l)) {
        l->gen = la->st.c_favs;
        l->b = s->b[0];
        return APP_OK;
    }
    if (s->raw) {
        l->a = s->b[1];
        return s->b[0] == l->gen ? APP_OK : SYS_ESTATE;
    }
    if (!up) return s->list == LIB_L_SONGS ? APP_OK : SYS_EINVAL;
    struct lib_list ul = { .list = (uint8_t)up };
    struct lib_row r;
    uint32_t n = 1, len;
    int e = lq_find(&la->q, &ul, s->a, LIB_NOROW, &num);
    if (!e && num == LIB_NOROW) return SYS_ESTATE;
    if (!e) e = lq_rows(&la->q, &ul, num, &n, &r, &len);
    if (e || !n) return SYS_ESTATE;
    l->a = r.num;
    return APP_OK;
}

int32_t libapp_src_open(struct libapp *la, const struct libapp_src *s, uint32_t *row, uint32_t *total, int (*turn)(void))
{
    struct lib_list l;
    uint32_t at = *row;
    if (lock_turn(la, turn)) return SYS_ESTATE;
    la->playing.list = 0;
    struct libapp_src now = *s;
    int32_t e = 0;
    if (la->favs && s->list == LIB_L_FAVS) {
        if (favs_ready(la, 0)) e = SYS_ESTATE;
        now.b[0] = la->favs->newest(la->favs->ctx);      /* (those added later don't move the rows) */
    }
    la->src = now;
    if (!e) e = find_list(la, &now, &l);
    if (!e && is_favs(la, &l)) *total = la->st.favs;
    else if (!e && lq_len(&la->q, &l, total)) e = SYS_ESTATE;
    if (!e && *total && at == LIB_NOROW) {
        if (find(la, &l, s->song, s->row, &at)) e = SYS_ESTATE;
        else if (at == LIB_NOROW) at = s->row;   /* gone: what is there now */
    }
    if (!e) {
        *row = *total && at >= *total ? *total - 1u : at;
        la->playing = l;
    }
    unlock_turn(la);
    return e;
}

int libapp_src_rows(struct libapp *la, uint32_t first, unsigned n, struct pg_slot *out, int (*turn)(void))
{
    unsigned i = 0;
    int e = 0;
    if (lock_turn(la, turn)) return SYS_ESTATE;
    if (!la->playing.list) e = SYS_ESTATE;
    else if (is_favs(la, &la->playing) && favs_ready(la, turn)) e = SYS_ESTATE;
    else if (!usable(la, &la->playing) && (e = find_list(la, &la->src, &la->playing)) != 0)
        la->playing.list = turn() ? la->src.list : 0u;       /* (only stopped: looked for again the next time) */
    for (; !e && i < n; i++) {
        struct lib_row r;
        struct lib_rec rec;
        struct lib_song song_;
        uint32_t one = 1, len, num;
        struct pg_slot *o = &out[i];
        if (turn()) { e = SYS_ESTATE; break; }
        /* can't be played: known without its texts, which are most of the reads (a card may have thousands in a row) */
        const int got = lq_song(&la->q, &la->playing, first + i, &num, &rec);      /* (not the favourites: below) */
        if (got == LQ_EIO) { e = SYS_ESTATE; break; }                /* (or turn said stop) */
        if (!got && lq_cant(&la->q, &rec)) { *o = (struct pg_slot){ .key.hash = 1u }; continue; }
        if (rows(la, &la->playing, first + i, &one, &r, &len, turn)) { e = SYS_ESTATE; break; }
        if (!one) break;                         /* (the list's end) */
        if (r.flags & (LIB_F_MISSING | LIB_F_CANT)) { *o = (struct pg_slot){ .key.hash = 1u }; continue; }      /* (nothing to open: skipped) */
        if (turn() || song(la, &la->playing, first + i, &num, &rec, turn)) { e = SYS_ESTATE; break; }
        lr_unpack(&rec, &song_);
        o->key.hash = rec.name;
        o->cluster = song_.cluster;
        o->size = rec.size;
        o->contiguous = song_.contiguous;
        o->kind = song_.format;                  /* (LW_*: the player's own order) */
        unsigned k = fs_utf8_fit(r.text, sizeof o->name - 1u);
        for (unsigned j = 0; j < k; j++) o->name[j] = r.text[j];
        o->name[k] = 0;
    }
    unlock_turn(la);
    return e ? e : (int)i;
}

int libapp_src_folder(struct libapp *la, uint32_t row, uint32_t *path, uint32_t max, struct fs_entry *dir)
{
    struct lib_rec rec;
    struct li_folder f;
    uint32_t num, depth = 0;
    int e = SYS_ESTATE;
    lock(la);
    if (la->playing.list && usable(la, &la->playing) && !song(la, &la->playing, row, &num, &rec, 0) &&
        !lq_folder(&la->q, rec.folder, &f, path, max, &depth)) {
        dir->cluster = f.cluster;
        dir->attr = FS_ATTR_DIR;
        dir->contiguous = li_sectors(&f) != 0;
        dir->size = (uint64_t)li_sectors(&f) * 512u;
        e = (int)depth;
    }
    unlock(la);
    return e;
}

int32_t libapp_src_at(struct libapp *la, uint32_t row, struct libapp_src *s)
{
    struct lib_row r;
    uint32_t n = 1, len;
    int32_t e = SYS_ESTATE;
    lock(la);
    if (la->playing.list && !la->src.raw && usable(la, &la->playing) &&
        !rows(la, &la->playing, row, &n, &r, &len, 0) && n) {
        *s = la->src;
        s->song[0] = r.id[0];
        s->song[1] = r.id[1];
        s->row = row;
        e = APP_OK;
    }
    unlock(la);
    return e;
}
