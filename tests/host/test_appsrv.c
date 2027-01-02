/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/appsrv and its six services on the host (tools/tests/test_appsrv_host.py), under ASan + UBSan. The kernel
 * calls, the display and the player are fakes that record what they are asked; the browser, the file system (a FAT32
 * image, argv[1]) and the settings are the real ones. Checked: grants by permission with badges, dispatch by badge,
 * the front-app rule, pointer checks against the caller's region, the lease and its flushes, the input queue with
 * wheel detents, the browser session and PL_OPEN of its folder, the player's status page (sequence word, change
 * counters, events only for news), settings by key, the system page and the kept state.
 */
#include <stdint.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/appsrv.h"
#include "munix/appsrv_disp.h"
#include "munix/appsrv_input.h"
#include "munix/appsrv_player.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_settings.h"
#include "munix/appsrv_system.h"
#include "munix/svc_browser.h"
#include "munix/svc_settings.h"
#include "munix/svc_library.h"
#include "munix/disp.h"
#include "munix/player.h"
#include "munix/port.h"
#include "munix/ksys.h"
#include "munix/coreb_module.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* ---- fake kernel ---- */
static struct k_task app, other, sys;           /* two user tasks and a privileged one */
static uint8_t region[8192] __attribute__((aligned(8)));
static struct { struct k_task *t; unsigned cap; struct k_endpoint *ep; uint8_t badge; } grants[16];
static int ngrants;
static uint32_t signalled;
void k_ep_init(struct k_endpoint *ep) { memset(ep, 0, sizeof *ep); }
int k_cap_grant_badge(struct k_task *t, unsigned cap, struct k_endpoint *ep, uint8_t badge)
{
    grants[ngrants].t = t; grants[ngrants].cap = cap; grants[ngrants].ep = ep; grants[ngrants].badge = badge;
    ngrants++;
    return K_OK;
}
void k_signal(struct k_task *t, uint32_t bits) { if (t == &app) signalled |= bits; }
int k_user_range(const struct k_task *t, uintptr_t p, uint32_t n)
{
    (void)t;
    uintptr_t a = (uintptr_t)region;
    return p >= a && n <= sizeof region && p - a <= sizeof region - n;
}
/* the server task's loop: one request, then out of it. busy: 1 from before the look at who asks until the answer */
static struct appsrv one;
static jmp_buf out;
static int recvs, seen_busy;
static struct k_task *asks;
int k_recv(struct k_endpoint *ep, k_msg_t *m, uint32_t *tok)
{
    if (ep != &one.ep) return K_EINVAL;
    seen_busy += one.busy ? 100 : 0;             /* (waiting for a request: never) */
    if (recvs++) longjmp(out, 1);
    *m = (k_msg_t){ { 1u << 24 | 5u, 0, 0, 0, 0, 0 } };
    *tok = 77;
    return K_OK;
}
int k_reply(uint32_t tok, const k_msg_t *m) { (void)tok; (void)m; return K_OK; }
struct k_task *k_caller(uint32_t tok) { (void)tok; seen_busy += one.busy; return asks; }
static int32_t busy_fn(void *ctx, const struct appsrv_caller *c, k_msg_t *m) { (void)ctx; (void)c; (void)m; seen_busy += one.busy; return APP_OK; }
static int serve_one_request(struct k_task *t)
{
    asks = t;
    recvs = seen_busy = 0;
    one = (struct appsrv){ .fn = { busy_fn } };
    if (!setjmp(out)) appsrv_task(&one);
    asks = 0;
    return seen_busy;
}
uint64_t sys_call4(uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)   /* app_page_read's yield */
{
    (void)nr; (void)a0; (void)a1; (void)a2; (void)a3;
    return 0;
}
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t s) { (void)s; }

/* ---- fake display ---- */
static uint16_t fb[DISP_W * DISP_H];
static int fills, texts, blits, touches, flushes, waits;
static int last_fill[4], last_touch[4];
static volatile uint32_t *mir_req, *mir_done;
void disp_fill(int x0, int y0, int x1, int y1, uint16_t c) { (void)c; fills++; last_fill[0] = x0; last_fill[1] = y0; last_fill[2] = x1; last_fill[3] = y1; }
int disp_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale) { (void)x; (void)y; (void)s; (void)fg; (void)bg; (void)scale; texts++; return 0; }
void disp_blit(int x, int y, int w, int h, const uint16_t *px) { (void)x; (void)y; (void)w; (void)h; (void)px; blits++; }
void disp_touch_rect(int x0, int y0, int x1, int y1) { touches++; last_touch[0] = x0; last_touch[1] = y0; last_touch[2] = x1; last_touch[3] = y1; }
void disp_flush(void) { flushes++; if (mir_req) (*mir_req)++; }
void disp_wait(void) { waits++; if (mir_done && mir_req) *mir_done = *mir_req; }
static int lent;
uint16_t *disp_fb(void) { return lent ? 0 : fb; }
static void on_spare(void) { lent = 1; }
void disp_mirror(volatile uint32_t *req, volatile uint32_t *done, volatile uint32_t *last_us) { mir_req = req; mir_done = done; (void)last_us; }

/* ---- fake player ---- */
struct player_stats player_st;
static struct player_track trk[3];
static int ntrk, head_t = -1, cmds, last_cmd, last_arg, opens;
static uint32_t head_f, open_cluster, open_hash;
void player_cmd(enum player_cmd c, int arg) { cmds++; last_cmd = (int)c; last_arg = arg; }
/* move_in >= 0: the player takes another part of the folder just after that many more head reads: the same track plays
   on, its number one less and its table entry moved, the part starting one place later */
volatile uint32_t player_tracks_seq;
static int base, move_in = -1;
int player_head(int *t, uint32_t *f)
{
    *t = head_t; *f = head_f;
    int on = head_t >= 0;
    if (move_in >= 0 && move_in-- == 0) {
        for (int i = 0; i + 1 < ntrk; i++) trk[i] = trk[i + 1];
        trk[ntrk - 1] = (struct player_track){ .name = "OTHER.WAV" };
        head_t--; base++;
        player_tracks_seq += 2;
    }
    return on;
}
int player_count(void) { return ntrk; }
int player_base(void) { return base; }
int player_track(int i, struct player_track *o) { if (i < 0 || i >= ntrk) return -1; *o = trk[i]; return 0; }
static unsigned open_vol = 9;
void player_open_on(unsigned v, const struct fs_entry *d, uint32_t h)
{
    opens++; open_cluster = d->cluster; open_hash = h; open_vol = v;
}
/* one DSP stage, the EQ: takes blocks of 1..8 bytes whose first byte is not 0xFF */
static uint8_t dsp_got[PL_DSP_MAX];
static uint32_t dsp_len, dsp_sets;
int player_dsp_info(unsigned i, uint32_t *id, uint32_t *size, uint32_t *flags)
{
    if (i) return -1;
    *id = PL_DSP_EQ; *size = 8; *flags = dsp_sets ? 1u : 0u;
    return 0;
}
int player_dsp_set(uint32_t id, const void *p, uint32_t len)
{
    if (id != PL_DSP_EQ) return -1;
    if (len > 8 || (len && ((const uint8_t *)p)[0] == 0xFF)) return -2;
    memcpy(dsp_got, p, len);
    dsp_len = len;
    dsp_sets++;
    return 0;
}

/* ---- the card: a FAT32 image ---- */
static FILE *img;
static int reads, no_runs;                       /* the reads so far; no_runs: a read of several sectors fails */
static int rd(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    reads++;
    if (no_runs && n > 1) return -1;
    if (fseek(img, (long)lba * 512L, SEEK_SET)) return -1;
    return fread(buf, 512, n, img) == n ? 0 : -1;
}

/* ---- settings in RAM ---- */
static uint8_t disk[16 * 512];
static int srd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; memcpy(b, disk + lba * 512u, n * 512u); return 0; }
static int swr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; memcpy(disk + lba * 512u, b, n * 512u); return 0; }
static const struct cfg_io sio = { 0, srd, swr };
static int locks;
static void lk(void *c) { (void)c; locks++; }
static void ulk(void *c) { (void)c; locks--; }
static uint32_t now_ms(void) { return 5000; }

/* ---- the playing track's picture: bytes 700 .. 27,699 of "A song.flac" in the root ---- */
#define PIC_OFF 700u
#define PIC_LEN 27000u
static struct br_chunk chunk2;                   /* the browser's second chunk, lent to BRS_PIC_READ */
static uint8_t song[30000 + 512];
static struct fs_entry song_e;
static int song_pic(void *ctx, struct brapp_pic *p)
{
    (void)ctx;
    p->file = song_e; p->off = PIC_OFF; p->len = PIC_LEN; p->token = 9; p->kind = BRS_PIC_JPEG; p->vol = 0;
    return 0;
}
static uint16_t changed_key;
static void changed(void *c, uint16_t k) { (void)c; changed_key = k; }

static int powered_off;
static uint32_t pol_off, pol_bl;
static int to_loader;
static void power_off(void *c, int loader) { (void)c; powered_off++; to_loader = loader; }
static uint32_t try_bl = 99, try_ms;
static int try_keep;
static void light_try(void *c, uint32_t bl, uint32_t ms, int keep) { (void)c; try_bl = bl; try_ms = ms; try_keep = keep; }
static void policy(void *c, uint32_t s, uint32_t b) { (void)c; pol_off = s; pol_bl = b; }

static struct appsrv srv, srv_io;               /* the quick services; the browser in its own */
static struct dispapp dsp;
static struct inapp inp;
static struct plapp pla;
static int soon;
static int is_soon(void) { return soon; }
static struct brapp bra;
static struct setapp sta;
static struct sysapp sya;
static struct fs_vol vol;
static struct cfg_store store;
static struct settings set;

/* a request through capability slot cap, as the kernel stamps it */
static int32_t call(struct appsrv *s, struct k_task *t, unsigned cap, k_msg_t *m)
{
    m->w[0] = (m->w[0] & SYS_REQ_MASK) | (cap + 1u) << 24;
    struct appsrv_caller c = { s, t, 1 };
    int32_t r = appsrv_dispatch(s, &c, m);
    return r;
}
static k_msg_t msg(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f)
{
    k_msg_t m = { { a, b, c, d, e, f } };
    return m;
}
static int brs_folder(void *ctx, const struct k_task *t, struct fs_entry *d) { return brapp_folder(ctx, t, d); }

static int where_n;
static int stays;
static void stay_paused(void *c) { (void)c; stays++; }
static int where_cb(void *ctx, uint32_t *path, unsigned *vol)
{
    (void)ctx;
    for (int i = 0; i < where_n && i < (int)PL_PATH_MAX; i++) path[i] = 100u + (uint32_t)i;
    *vol = 1;
    return where_n;
}

int main(int argc, char **argv)
{
    if (argc < 2 || !(img = fopen(argv[1], "rb"))) return 2;
    fseek(img, 0, SEEK_END);
    uint32_t sectors = (uint32_t)(ftell(img) / 512);
    CHECK(fs_mount(&vol, rd, 0, 0, sectors) == 0);
    app.flags = other.flags = K_TASK_USER;

    CHECK(serve_one_request(&app) == 2);         /* busy at the look at who asks, and in the service */
    CHECK(serve_one_request(0) == 1);            /* its app was stopped before: no service is called */

    appsrv_init(&srv);
    appsrv_init(&srv_io);
    dispapp_init(&dsp, &srv, APP_FB_COLUMNS_RTL, 0x30415041u, 7, (const void *)&vol);
    inapp_init(&inp, &srv);
    memset(&bra, 0xA5, sizeof bra);              /* a product may place it in NOLOAD memory: init clears it all */
    brapp_init(&bra, &srv_io, &vol, 0);
    CHECK(!brapp_busy(&bra) && bra.cur == 0 && bra.vol_gen == 0 && bra.owner == 0);
    plapp_init(&pla, &srv, brs_folder, &bra);
    CHECK(cfg_open(&store, &sio, 0, 8, 2) == CFG_FRESH);
    settings_load(&set, &store);
    set.lock = lk; set.unlock = ulk;
    setapp_init(&sta, &srv, &set, now_ms, changed, 0);
    sysapp_init(&sya, &srv, power_off, policy, 0);
    sya.stay_paused = stay_paused;

    /* grants: what the server serves and the app may use, each slot with its badge */
    uint32_t got = appsrv_grant(&srv, &app, MAPP_P_DISPLAY | MAPP_P_INPUT | MAPP_P_PLAYER | MAPP_P_MUSIC);
    CHECK(got == (MAPP_P_DISPLAY | MAPP_P_INPUT | MAPP_P_PLAYER));     /* the browser is the other server's */
    CHECK(appsrv_grant(&srv_io, &app, MAPP_P_MUSIC) == MAPP_P_MUSIC);
    int badges_ok = 1;
    for (int i = 0; i < ngrants; i++) badges_ok &= grants[i].badge == grants[i].cap + 1u;
    CHECK(ngrants == 4 && badges_ok && grants[3].ep == &srv_io.ep);

    /* dispatch: by badge; the badge is gone from w0 when the service sees it */
    k_msg_t m = msg(APP_GFX_INFO, 0, 0, 0, 0, 0);
    struct appsrv_caller c0 = { &srv, &app, 1 };
    CHECK(appsrv_dispatch(&srv, &c0, &m) == SYS_ENOSYS);              /* no badge */
    m = msg(1, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, 7, &m) == SYS_ENOSYS);                      /* a slot nobody serves */
    CHECK(call(&srv_io, &app, APP_CAP_DISPLAY, &m) == SYS_ENOSYS);     /* served by the other server only */

    /* display: the front app only; window calls clipped */
    m = msg(APP_GFX_INFO, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == SYS_ESTATE);        /* not the front app yet */
    appsrv_set_front(&srv, &app);
    /* news only of what the app may ask about, whichever server has the slot */
    const uint32_t always = APP_EV_INPUT | APP_EV_LEASE | APP_EV_MEMORY, all = always | APP_EV_PLAYER | APP_EV_SYSTEM | APP_EV_LIBRARY;
    signalled = 0; appsrv_signal(&srv, all); CHECK(signalled == (always | APP_EV_PLAYER | APP_EV_LIBRARY));
    int g0 = ngrants;
    appsrv_grant(&srv, &app, MAPP_P_DISPLAY | MAPP_P_INPUT);
    signalled = 0; appsrv_signal(&srv, all); CHECK(signalled == always);
    signalled = 0; appsrv_signal(&srv, APP_EV_PLAYER | APP_EV_SYSTEM | APP_EV_LIBRARY); CHECK(signalled == 0);
    appsrv_grant(&srv, &app, MAPP_P_SYSTEM);
    signalled = 0; appsrv_signal(&srv, all); CHECK(signalled == (always | APP_EV_SYSTEM));
    appsrv_grant(&srv, &app, MAPP_P_DISPLAY | MAPP_P_INPUT | MAPP_P_PLAYER | MAPP_P_MUSIC);
    ngrants = g0; signalled = 0;
    dispapp_window(&dsp, 0, 20, DISP_W, DISP_H - 20, 0);
    m = msg(APP_GFX_INFO, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == APP_OK && m.w[1] == DISP_W && m.w[2] == DISP_H - 20u);
    CHECK(call(&srv, &other, APP_CAP_DISPLAY, &m) == SYS_ESTATE);
    m = msg(APP_GFX_FILL, (uint32_t)(-10 & 0xFFFF) | 5u << 16, 50u | 400u << 16, 0xF800, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == APP_OK && last_fill[0] == 0 && last_fill[1] == 25 &&
          last_fill[2] == 39 && last_fill[3] == DISP_H - 1 && flushes == 1);
    memcpy(region, "HELLO", 5);
    m = msg(APP_GFX_TEXT, 4u | 4u << 16, 0xFFFF, (uint32_t)(uintptr_t)region, 5, 1);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == APP_OK && texts == 1);
    m = msg(APP_GFX_TEXT, 4u | 4u << 16, 0xFFFF, (uint32_t)(uintptr_t)fb, 5, 1);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == SYS_EFAULT);       /* not the app's memory */
    m = msg(APP_GFX_BLIT, 0, 4u | 3u << 16, (uint32_t)(uintptr_t)region, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == APP_OK && blits == 3);
    /* the lease: the fullscreen app only */
    m = msg(APP_GFX_LEASE, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == SYS_ESTATE);
    dispapp_window(&dsp, 0, 0, DISP_W, DISP_H, &app);
    m = msg(APP_GFX_LEASE, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == APP_OK && m.w[1] == (uint32_t)(uintptr_t)fb &&
          m.w[2] == APP_FB_COLUMNS_RTL && m.w[3] == (DISP_W | (uint32_t)DISP_H << 16) && m.w[4] == 0x30415041u);
    const struct app_display_page *pg = (const struct app_display_page *)(uintptr_t)m.w[5];
    CHECK(pg == &dsp.page && pg->tables_id == 7 && pg->tables == (const void *)&vol && pg->size == sizeof *pg);
    struct app_rect *rr = (struct app_rect *)(void *)(region + 64);
    rr[0] = (struct app_rect){ 10, 20, 30, 40 };
    rr[1] = (struct app_rect){ -5, 230, 400, 300 };
    int t0 = touches, f0 = flushes;
    m = msg(APP_GFX_FLUSH, (uint32_t)(uintptr_t)rr, 2, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == APP_OK && touches == t0 + 2 && flushes == f0 + 1 &&
          last_touch[0] == 0 && last_touch[1] == 230 && last_touch[2] == DISP_W - 1 && last_touch[3] == DISP_H - 1);
    CHECK(pg->flush_queued != pg->flush_done);                         /* a flush is running */
    m = msg(APP_GFX_FLUSH, (uint32_t)(uintptr_t)rr, 5, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == SYS_EINVAL);
    m = msg(APP_GFX_FLUSH, (uint32_t)(uintptr_t)(region + sizeof region - 8), 2, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == SYS_EFAULT);
    m = msg(APP_GFX_SYNC, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_DISPLAY, &m) == APP_OK && waits == 1 && pg->flush_queued == pg->flush_done);
    signalled = 0;
    dispapp_revoke(&dsp);                                              /* the system takes the screen back */
    m = msg(APP_GFX_FLUSH, 0, 0, 0, 0, 0);
    CHECK(signalled == APP_EV_LEASE && call(&srv, &app, APP_CAP_DISPLAY, &m) == SYS_ESTATE);

    /* the frame buffer lent while the screen is off */
    k_msg_t le = msg(APP_GFX_LEASE, 0, 0, 0, 0, 0), re = msg(APP_GFX_RELEASE, 0, 0, 0, 0, 0), fl = msg(APP_GFX_FLUSH, 0, 0, 0, 0, 0);
#define DO(m0) (m = (m0), call(&srv, &app, APP_CAP_DISPLAY, &m))
    CHECK(DO(le) == APP_OK && DO(fl) == APP_OK);
    signalled = 0;
    CHECK(DO(re) == APP_OK && !lent && !signalled);                    /* nobody wants it: as before */
    dsp.spare = on_spare;
    CHECK(DO(le) == APP_OK && DO(re) == APP_OK && !lent && !signalled);   /* the screen is on: only released */
    CHECK(DO(le) == APP_OK && DO(fl) == APP_OK);
    dispapp_hold(&dsp, 1);
    CHECK(!lent && dispapp_drawn(&dsp) == (pg->flush_queued == pg->flush_done));   /* the app hasn't let go of it */
    CHECK(DO(re) == APP_OK && lent && !signalled);
    CHECK(DO(le) == SYS_ESTATE && DO(fl) == SYS_ESTATE);               /* gone: no lease before it is back */
    int f1 = flushes, t1 = touches;
    dispapp_hold(&dsp, 0);
    CHECK(!signalled && flushes == f1 && touches == t1 && !dispapp_drawn(&dsp) && DO(le) == SYS_ESTATE);
    lent = 0;
    dispapp_again(&dsp);
    CHECK(signalled == APP_EV_LEASE && !dispapp_drawn(&dsp));
    CHECK(DO(le) == APP_OK && !dispapp_drawn(&dsp));                   /* the light waits for the picture, not the lease */
    signalled = 0;
    CHECK(DO(re) == APP_OK && !lent && signalled == APP_EV_LEASE);     /* it still thought the screen was off: told again */
    CHECK(DO(le) == APP_OK && DO(fl) == APP_OK);
    disp_wait();
    CHECK(dispapp_drawn(&dsp));
    dispapp_hold(&dsp, 1);
    dispapp_hold(&dsp, 0);                                             /* off and on before the app noticed */
    signalled = 0;
    CHECK(DO(re) == APP_OK && !lent && signalled == APP_EV_LEASE);
    dsp.spare = 0;
    waits = 1;

    /* input: in order, with the wheel's detents; the front app only */
    signalled = 0;
    inapp_push(&inp, APP_KEY_DOWN, APP_IN_PRESS, 0, 100);
    inapp_push(&inp, APP_KEY_WHEEL, APP_IN_TURN, -3, 120);
    CHECK(signalled == APP_EV_INPUT && inapp_age(&inp, 1100) == 1000);
    m = msg(APP_IN_GET, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == APP_OK && m.w[1] == 1 && m.w[2] == APP_KEY_DOWN && m.w[4] == 100);
    m = msg(APP_IN_GET, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == APP_OK && m.w[2] == APP_KEY_WHEEL && (int32_t)m.w[5] == -3);
    m = msg(APP_IN_GET, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == APP_OK && m.w[1] == 0);
    CHECK(call(&srv, &other, APP_CAP_INPUT, &m) == SYS_ESTATE);
    for (int i = 0; i < 40; i++) inapp_push(&inp, APP_KEY_A, APP_IN_PRESS, 0, 200);
    CHECK(inp.dropped == 10);                    /* (the last two places wait for releases) */
    inapp_push(&inp, APP_KEY_A, APP_IN_PRESS, 0, 205);
    inapp_clear(&inp);
    inapp_push(&inp, APP_KEY_A, APP_IN_RELEASE, 0, 206);
    /* two keys and the wheel, an app that reads too slowly: each key it is told of goes down and up in turn, whatever is lost */
    {
        uint32_t rnd = 1, down = 0, seen = 0, lost = inp.dropped;
        for (int i = 0; i < 200000; i++) {
            rnd = rnd * 1664525u + 1013904223u;
            uint8_t key = rnd >> 30 & 1u ? APP_KEY_A : APP_KEY_B;
            uint32_t b = 1u << key, act = rnd >> 24 & 7u;
            if (act < 3u) { inapp_push(&inp, key, down & b ? APP_IN_RELEASE : APP_IN_PRESS, 0, 207); down ^= b; }
            else if (act < 5u) { if (down & b) inapp_push(&inp, key, APP_IN_REPEAT, 0, 207); }
            else if (act < 6u) inapp_push(&inp, APP_KEY_WHEEL, APP_IN_TURN, 1, 207);
            else if (i % 2000 > 900 || act == 6u) {
                m = msg(APP_IN_GET, 0, 0, 0, 0, 0);
                CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == APP_OK);
                if (!m.w[1] || m.w[2] == APP_KEY_WHEEL) continue;
                b = 1u << m.w[2];
                CHECK(m.w[3] == APP_IN_PRESS ? !(seen & b) : (seen & b) != 0);
                if (m.w[3] == APP_IN_PRESS) seen |= b;
                if (m.w[3] == APP_IN_RELEASE) seen &= ~b;
            }
        }
        CHECK(inp.dropped > lost + 1000u);
        for (unsigned k = APP_KEY_A; k <= APP_KEY_B; k++) if (down >> k & 1u) inapp_push(&inp, (uint8_t)k, APP_IN_RELEASE, 0, 208);
    }
    inapp_push(&inp, APP_KEY_A, APP_IN_PRESS, 0, 209);
    inapp_clear(&inp);
    /* A is still held when the next app starts: nothing of it reaches that app until it is pressed again */
    inapp_push(&inp, APP_KEY_A, APP_IN_REPEAT, 0, 210);
    inapp_push(&inp, APP_KEY_A, APP_IN_RELEASE, 0, 220);
    CHECK(inapp_age(&inp, 1000) == 0);
    inapp_push(&inp, APP_KEY_A, APP_IN_PRESS, 0, 230);
    inapp_push(&inp, APP_KEY_A, APP_IN_RELEASE, 0, 240);
    CHECK(inp.head - inp.tail == 2);
    inapp_clear(&inp);                           /* nothing is held */
    inapp_push(&inp, APP_KEY_A, APP_IN_LONG, 0, 250);
    CHECK(inp.head - inp.tail == 1);
    /* held at the change, let go unseen (no app ran): the next press counts; another key and the wheel always do */
    inapp_push(&inp, APP_KEY_B, APP_IN_PRESS, 0, 260);
    inapp_clear(&inp);
    inapp_push(&inp, APP_KEY_B, APP_IN_LONG, 0, 270);
    inapp_push(&inp, APP_KEY_WHEEL, APP_IN_TURN, 1, 280);
    inapp_push(&inp, APP_KEY_UP, APP_IN_PRESS, 0, 290);
    CHECK(inp.head - inp.tail == 2);
    inapp_push(&inp, APP_KEY_B, APP_IN_PRESS, 0, 300);
    inapp_push(&inp, APP_KEY_B, APP_IN_REPEAT, 0, 310);
    CHECK(inp.head - inp.tail == 4);
    inapp_push(&inp, APP_KEY_B, APP_IN_RELEASE, 0, 320);
    inapp_push(&inp, APP_KEY_UP, APP_IN_RELEASE, 0, 320);
    inapp_clear(&inp);

    /* the wheel: the system's until the front app asks for its turns; given back, refused and forgotten */
    CHECK(!inapp_wheel(&inp));
    m = msg(APP_IN_WHEEL, 1, 0, 0, 0, 0);
    CHECK(call(&srv, &other, APP_CAP_INPUT, &m) == SYS_ESTATE && !inapp_wheel(&inp));
    m = msg(APP_IN_WHEEL, 1, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == APP_OK && inapp_wheel(&inp));
    m = msg(APP_IN_WHEEL, 2, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == SYS_EINVAL && inapp_wheel(&inp));
    m = msg(APP_IN_WHEEL, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == APP_OK && !inapp_wheel(&inp));
    m = msg(APP_IN_WHEEL, 1, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_INPUT, &m) == APP_OK);
    inapp_clear(&inp);                           /* the next app has to ask itself */
    CHECK(!inapp_wheel(&inp));

    /* browser: a session per app, opened at a volume's root */
    m = msg(BRS_READ, 0, 1, (uint32_t)(uintptr_t)region, 60, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == SYS_ESTATE);      /* no session yet */
    m = msg(BRS_ROOT, 1, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == SYS_EINVAL);      /* no internal volume here */
    m = msg(BRS_ROOT, 0, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 3 && m.w[2] == 1);
    struct brs_item *it = (struct brs_item *)(void *)region;
    m = msg(BRS_READ, 0, 10, (uint32_t)(uintptr_t)region, 10 * sizeof *it, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 3);
    CHECK(strcmp(it[0].name, "Ambient") == 0 && it[0].kind == BRS_FOLDER && it[1].kind == BRS_FILE &&
          strcmp(it[1].name, "A song.flac") == 0 && it[1].hash == br_name_hash("A song.flac"));
    /* folder ids: a row's and the listed folder's are the player's (pg_folder_id); a file's row keeps its size */
    uint32_t row_id = it[0].size;
    CHECK(row_id > 1u && it[1].size == bra.br.ch[0]->item[1].size);
    m = msg(BRS_ID, 0, 0, 0, 0, 0);
    CHECK(call(&srv_io, &other, APP_CAP_MUSIC, &m) == SYS_ESTATE);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == pg_folder_id(0, 0));     /* the root */
    m = msg(BRS_READ, 0, 10, (uint32_t)(uintptr_t)(region + sizeof region - 100), 600, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == SYS_EFAULT);
    CHECK(call(&srv_io, &other, APP_CAP_MUSIC, &m) == SYS_ESTATE);    /* the session is the app's */
    m = msg(BRS_ENTER, 1, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 0);        /* a file: not entered */
    char *title = (char *)region + 1024;
    m = msg(BRS_INFO, (uint32_t)(uintptr_t)title, 0, 0, 0, 0);     /* the root: the volume has no name */
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 0 && strcmp(title, "microSD") == 0);
    struct fs_vol *rv = bra.br.vol;
    strcpy(rv->label, "MY MUSIC");                                 /* a card's own name; the inside storage keeps its row's */
    m = msg(BRS_INFO, (uint32_t)(uintptr_t)title, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && strcmp(title, "MY MUSIC") == 0);
    bra.cur = 1;
    m = msg(BRS_INFO, (uint32_t)(uintptr_t)title, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && strcmp(title, "Internal") == 0);
    bra.cur = 0;
    rv->label[0] = 0;
    m = msg(BRS_ENTER, 0, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 1 && m.w[2] == 2);
    m = msg(BRS_INFO, (uint32_t)(uintptr_t)title, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 1 && strcmp(title, "Ambient") == 0);
    m = msg(BRS_ID, 0, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == row_id);

    /* player: PL_OPEN plays the caller's browser folder */
    m = msg(PL_OPEN, 1234, 0, 0, 0, 0);
    CHECK(call(&srv, &other, APP_CAP_PLAYER, &m) == SYS_ESTATE && opens == 0);
    struct fs_entry here;
    CHECK(brapp_folder(&bra, &app, &here));
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && opens == 1 && open_hash == 1234 &&
          open_cluster == here.cluster && here.cluster != 0 && open_vol == 0);
    CHECK(pg_folder_id(open_vol, open_cluster) == row_id);
    CHECK(brapp_folder(&bra, &app, &here) == 1);   /* 1 + the session's volume: the microSD */
    /* the internal user volume (here the same image as volume 1): a folder browsed there plays from volume 1 */
    brapp_volume(&bra, 1, &vol);
    m = msg(BRS_ROOT, 1, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 3);
    CHECK(brapp_folder(&bra, &app, &here) == 2);
    m = msg(BRS_ID, 0, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == pg_folder_id(1, 0));
    m = msg(BRS_READ, 0, 1, (uint32_t)(uintptr_t)region, sizeof *it, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && it[0].size == (row_id | 0x80000000u));
    m = msg(PL_OPEN, 77, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && opens == 2 && open_vol == 1 && open_hash == 77);
    /* PL_WHERE: the open track's folder, for an app that may use the player */
    {
        uint32_t *path = (uint32_t *)region;
        m = msg(PL_WHERE, (uint32_t)(uintptr_t)path, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_ENOSYS);      /* an image that does not tell */
        plapp_where(&pla, where_cb, 0);
        where_n = 2;
        int had = ntrk;
        ntrk = 0;                                /* no track open */
        m = msg(PL_WHERE, (uint32_t)(uintptr_t)path, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_ESTATE);
        ntrk = 1;
        player_st.card_out = 1;                  /* its card is out */
        m = msg(PL_WHERE, (uint32_t)(uintptr_t)path, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_ESTATE);
        player_st.card_out = 0;
        m = msg(PL_WHERE, (uint32_t)(uintptr_t)path, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && m.w[1] == 2 && m.w[2] == 1 && path[0] == 100 && path[1] == 101);
        where_n = 0;
        m = msg(PL_WHERE, (uint32_t)(uintptr_t)path, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && m.w[1] == 0);
        where_n = 9;                             /* more than the array holds: refused, nothing past it */
        m = msg(PL_WHERE, (uint32_t)(uintptr_t)path, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_ESTATE);
        m = msg(PL_WHERE, (uint32_t)(uintptr_t)path + 2u, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_EFAULT);
        m = msg(PL_WHERE, 0, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_EFAULT);
        ntrk = had;
    }
    brapp_volume(&bra, 1, 0);
    m = msg(BRS_ROOT, 0, 0, 0, 0, 0);
    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK);

    /* the picture's bytes: the same through every way they are read, with the lists read in between */
    {
        static struct fs_dir d;
        struct fs_entry e;
        CHECK(fs_opendir(&vol, &d, 0) == 0);
        while (fs_readdir(&d, &e) > 0)
            if (strcmp(e.name, "A song.flac") == 0) song_e = e;
        struct fs_extent x[8];
        uint32_t nx = 0, tot = 0, got = 0;
        CHECK(song_e.size == 30000 && fs_extents(&vol, &song_e, x, 8, &nx, &tot) == 0 && nx);
        for (uint32_t i = 0; i < nx && got + x[i].sectors * 512u <= sizeof song + 4096u; i++)
            for (uint32_t k = 0; k < x[i].sectors && got + 512u <= sizeof song; k++, got += 512u)
                CHECK(rd(0, x[i].lba + k, 1, song + got) == 0);
        brapp_pictures(&bra, song_pic, 0);
        uint8_t *to = region + 4096;
        for (int way = 0; way < 3; way++) {      /* no second chunk, one, one with every longer read failing */
            if (way == 1) br_second_chunk(&bra.br, &chunk2);
            no_runs = way == 2;
            m = msg(BRS_PIC, 0, 0, 0, 0, 0);
            CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == BRS_PIC_JPEG && m.w[2] == PIC_LEN);
            int r0 = reads;
            uint32_t off = 0;
            while (off < PIC_LEN) {              /* in order, as the decoder reads */
                m = msg(BRS_PIC_READ, off, (uint32_t)(uintptr_t)to, 512, 0, 0);
                CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] && !memcmp(to, song + PIC_OFF + off, m.w[1]));
                if (!m.w[1]) break;
                off += m.w[1];
            }
            CHECK(off == PIC_LEN);
            if (way == 0) CHECK(reads - r0 == 54);
            if (way == 1) CHECK(reads - r0 <= 5);        /* 54 sectors, 15 a read, the last one perhaps alone */
            uint32_t rnd = 1;
            for (int i = 0; i < 400; i++) {      /* anywhere, any length and alignment, a list now and then */
                rnd = rnd * 1103515245u + 12345u;
                uint32_t o = (rnd >> 8) % PIC_LEN, n = 1u + (rnd >> 3) % 512u, at = rnd >> 28 & 3u;
                m = msg(BRS_PIC_READ, o, (uint32_t)(uintptr_t)(to + at), n, 0, 0);
                CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == (n < PIC_LEN - o ? n : PIC_LEN - o) &&
                      !memcmp(to + at, song + PIC_OFF + o, m.w[1]));
                if (i % 7 == 0) {
                    int enter = i % 2;           /* a list read may take the lent memory back */
                    m = enter ? msg(BRS_ENTER, 0, 0, 0, 0, 0) : msg(BRS_ROOT, 0, 0, 0, 0, 0);
                    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK);
                    m = msg(BRS_READ, 0, 1, (uint32_t)(uintptr_t)region, sizeof *it, 0);
                    CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK && m.w[1] == 1);
                    if (enter) {
                        CHECK(strcmp(it[0].name, "01 Morning.flac") == 0);
                        m = msg(BRS_UP, 0, 0, 0, 0, 0);
                        CHECK(call(&srv_io, &app, APP_CAP_MUSIC, &m) == APP_OK);
                    } else {
                        CHECK(strcmp(it[0].name, "Ambient") == 0);
                    }
                }
            }
        }
        no_runs = 0;
        brapp_pictures(&bra, 0, 0);
    }
    m = msg(PL_CMD, PL_C_VOLUME, (uint32_t)-2, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && last_cmd == PLAYER_VOLUME && last_arg == -2);
    m = msg(PL_CMD, 99, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_EINVAL);
    /* the DSP chain: the stages by index, settings copied out of the caller, refusals passed on */
    m = msg(PL_DSP_INFO, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && m.w[1] == PL_DSP_EQ && m.w[2] == 8 && m.w[3] == 0);
    m = msg(PL_DSP_INFO, 1, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && m.w[1] == 0);            /* past the last */
    uint8_t *blk = (uint8_t *)region + 2048;
    blk[0] = 1; blk[1] = 2; blk[2] = 3;
    m = msg(PL_DSP_SET, PL_DSP_EQ, (uint32_t)(uintptr_t)blk, 3, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && dsp_len == 3 && dsp_got[2] == 3);
    m = msg(PL_DSP_INFO, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && m.w[3] == PL_DSP_ON);
    m = msg(PL_DSP_SET, 0x58585858u, (uint32_t)(uintptr_t)blk, 3, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_ENOSYS);                       /* no such stage */
    blk[0] = 0xFF;
    m = msg(PL_DSP_SET, PL_DSP_EQ, (uint32_t)(uintptr_t)blk, 3, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_EINVAL && dsp_sets == 1);    /* refused by the stage */
    m = msg(PL_DSP_SET, PL_DSP_EQ, (uint32_t)(uintptr_t)blk, PL_DSP_MAX + 1u, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_EINVAL);                       /* too long */
    m = msg(PL_DSP_SET, PL_DSP_EQ, (uint32_t)(uintptr_t)fb, 3, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_EFAULT && dsp_sets == 1);     /* not the caller's */
    m = msg(PL_DSP_SET, PL_DSP_EQ, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && dsp_len == 0);           /* off */
    /* the status page: whole between updates, counters move only with news, events only for news */
    m = msg(PL_STATUS, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == APP_OK && m.w[3] == PL_STATUS_VERSION &&
          m.w[2] == sizeof(struct pl_status));
    const struct pl_status *ps = (const struct pl_status *)(uintptr_t)m.w[1];
    ntrk = 2;
    strcpy(trk[0].name, "01 a.flac"); trk[0].rate = 44100; trk[0].frames = 44100u * 200u; trk[0].fmt = FMT_FLAC;
    strcpy(trk[0].title, "Morning"); trk[0].bits = 16; trk[0].ch = 2;
    strcpy(trk[1].name, "02 b.flac"); trk[1].bad = 1;
    player_st.bad_tracks = 1;
    head_t = 0; head_f = 44100u * 61u + 22050u;
    player_st.vol_level = 41; player_st.vol_limit = 81;
    signalled = 0;
    plapp_update(&pla);
    CHECK((ps->seq & 1u) == 0 && ps->seq == 2 && ps->state == PL_ST_PLAYING && ps->pos_ms == 61500 &&
          ps->len_ms == 200000 && ps->tracks == 2 && ps->skipped == 1 && strcmp(ps->title, "Morning") == 0 &&
          strcmp(ps->file, "01 a.flac") == 0 && ps->rate == 44100 && ps->fmt == FMT_FLAC);
    CHECK(signalled == APP_EV_PLAYER);
    uint16_t ct = ps->c_track, cg = ps->c_tags;
    signalled = 0;
    head_f += 44100u;                                                  /* a second later: the position only */
    plapp_update(&pla);
    CHECK(signalled == 0 && ps->pos_ms == 62500 && ps->c_track == ct);
    strcpy(trk[0].artist, "The Lanterns");                             /* the tags arrive */
    plapp_update(&pla);
    CHECK(signalled == APP_EV_PLAYER && ps->c_tags == (uint16_t)(cg + 1u) && ps->c_track == ct);
    /* the player takes the folder's next part during the track, between the reads of the head and of the track: the
       page shows the same track at the same place, no news; while the numbers change it stays as it was */
    static struct player_track was[3];
    memcpy(was, trk, sizeof was);
    trk[2] = trk[1];
    trk[1] = trk[0];
    strcpy(trk[0].name, "00 before.flac");
    strcpy(trk[2].name, "02 b.flac");
    ntrk = 3; head_t = 1;
    plapp_update(&pla);
    uint16_t cr = ps->c_track;
    CHECK(ps->track == 1 && strcmp(ps->file, "01 a.flac") == 0);
    signalled = 0;
    move_in = 0;
    plapp_update(&pla);
    CHECK(move_in == -1 && head_t == 0 && base == 1 && signalled == 0 && ps->track == 1 && ps->c_track == cr &&
          strcmp(ps->file, "01 a.flac") == 0);
    plapp_update(&pla);
    CHECK(signalled == 0 && ps->track == 1 && ps->c_track == cr);
    uint32_t sq = ps->seq;
    player_tracks_seq++;
    head_t = 2;
    plapp_update(&pla);
    CHECK(signalled == 0 && ps->seq == sq && ps->track == 1 && strcmp(ps->file, "01 a.flac") == 0);
    player_tracks_seq++;
    memcpy(trk, was, sizeof was);
    ntrk = 2; head_t = 0; base = 0;
    plapp_update(&pla);
    ct = ps->c_track;
    /* the same track number and file name in another folder: another track */
    signalled = 0;
    strcpy(player_st.folder, "/CD1");
    strcpy(player_st.folder_name, "Cd1");
    player_st.folder_id = 0x80000007u;
    plapp_update(&pla);
    CHECK(signalled == APP_EV_PLAYER && ps->c_track == (uint16_t)(ct + 1u) && ps->folder_id == 0x80000007u &&
          strcmp(ps->folder, "Cd1") == 0);
    signalled = 0;
    plapp_update(&pla);
    CHECK(signalled == 0 && ps->c_track == (uint16_t)(ct + 1u));
    /* the song that follows: its title, else its file's name; empty while it isn't known or its tags aren't read */
    {
        struct player_track was1 = trk[1];
        uint16_t cn = ps->c_next, cg = ps->c_tags;
        CHECK(!ps->next[0]);
        trk[1].tags = 1;
        strcpy(trk[1].title, "\xE5\xA4\x9C after");
        player_st.next_t1 = 2;
        signalled = 0;
        plapp_update(&pla);
        CHECK(signalled == APP_EV_PLAYER && !strcmp(ps->next, "\xE5\xA4\x9C after") && ps->c_next == (uint16_t)(cn + 1u));
        CHECK(ps->track == 0 && ps->c_track == (uint16_t)(ct + 1u) && ps->c_tags == cg);
        signalled = 0;
        plapp_update(&pla);
        CHECK(signalled == 0 && ps->c_next == (uint16_t)(cn + 1u));
        trk[1].title[0] = 0;
        plapp_update(&pla);
        CHECK(ps->next[0] && !strncmp(ps->next, trk[1].name, strlen(ps->next)) && ps->c_next == (uint16_t)(cn + 2u));
        trk[1].tags = 0;
        plapp_update(&pla);
        CHECK(!ps->next[0] && ps->c_next == (uint16_t)(cn + 3u));
        trk[1] = was1;
        player_st.next_t1 = 0;
    }
    /* the numbers are about to change: said, and taken back, also when they stay the same */
    {
        uint16_t c = ps->c_track, n = ps->tracks;
        CHECK(!ps->place_soon);
        pla.soon = is_soon;
        for (int i = 0; i < 4; i++) {
            soon = !(i & 1);
            signalled = 0;
            plapp_update(&pla);
            CHECK(signalled == APP_EV_PLAYER && ps->place_soon == soon && ps->c_track == (uint16_t)(c + 1 + i) &&
                  ps->track == 0 && ps->tracks == n);
            signalled = 0;
            plapp_update(&pla);
            CHECK(!signalled && ps->c_track == (uint16_t)(c + 1 + i));
        }
        pla.soon = 0;
    }
    signalled = 0;
    player_st.paused = 1;
    plapp_update(&pla);
    CHECK(signalled == APP_EV_PLAYER && ps->state == PL_ST_PAUSED && ps->fail == PL_FAIL_NONE);
    /* a player that could not start: PL_ST_FAILED and why, news once */
    player_st.paused = 0;
    uint16_t cst = ps->c_state;
    signalled = 0;
    player_st.state = -1;
    plapp_update(&pla);
    CHECK(signalled == APP_EV_PLAYER && ps->state == PL_ST_FAILED && ps->fail == PL_FAIL_COREB &&
          ps->c_state == (uint16_t)(cst + 1u));
    signalled = 0;
    plapp_update(&pla);
    CHECK(signalled == 0 && ps->c_state == (uint16_t)(cst + 1u));
    player_st.state = -2;
    plapp_update(&pla);
    CHECK(signalled == APP_EV_PLAYER && ps->state == PL_ST_FAILED && ps->fail == PL_FAIL_NO_VOLUME &&
          ps->c_state == (uint16_t)(cst + 2u));
    player_st.state = 1;
    plapp_update(&pla);
    CHECK(ps->state == PL_ST_PLAYING && ps->fail == PL_FAIL_NONE);
    /* a card that was away and back between two looks: the state is the same, the count and c_state tell (M-057) */
    {
        uint16_t cc = ps->c_state;
        uint8_t cw = ps->card_swaps;
        signalled = 0;
        player_st.card_swaps++;
        plapp_update(&pla);
        CHECK(signalled == APP_EV_PLAYER && ps->state == PL_ST_PLAYING && ps->card_swaps == (uint8_t)(cw + 1u) &&
              ps->c_state == (uint16_t)(cc + 1u));
        signalled = 0;
        plapp_update(&pla);
        CHECK(signalled == 0 && ps->c_state == (uint16_t)(cc + 1u));
    }
    /* the EQ: running (a block was set above), and why it runs fewer bands, news once per change */
    CHECK(ps->dsp_on == 1 && ps->dsp_off == PL_DSPOFF_NONE);
    uint16_t cd = ps->c_dsp;
    signalled = 0;
    player_st.dsp_off = PL_DSPOFF_FORMAT;
    plapp_update(&pla);
    CHECK(signalled == APP_EV_PLAYER && ps->dsp_off == PL_DSPOFF_FORMAT && ps->c_dsp == (uint16_t)(cd + 1u));
    signalled = 0;
    plapp_update(&pla);
    CHECK(signalled == 0 && ps->c_dsp == (uint16_t)(cd + 1u));
    player_st.dsp_off = PL_DSPOFF_NONE;
    plapp_update(&pla);
    CHECK(ps->dsp_off == PL_DSPOFF_NONE && ps->c_dsp == (uint16_t)(cd + 2u));
    /* the volume: the level, its attenuation, the limit; news for a step the limit refused too */
    CHECK(ps->vol_level == 41 && ps->vol_hdb == 80 && ps->vol_db == 40 && ps->vol_limit == 81 && ps->vol_refused == 0);
    {
        uint16_t cv = ps->c_vol;
        player_st.vol_level = 81; signalled = 0;
        plapp_update(&pla);
        CHECK(signalled == APP_EV_PLAYER && ps->c_vol == (uint16_t)(cv + 1u) && ps->vol_hdb == 40 && ps->vol_db == 20);
        player_st.vol_refused++; signalled = 0;
        plapp_update(&pla);
        CHECK(signalled == APP_EV_PLAYER && ps->c_vol == (uint16_t)(cv + 2u) && ps->vol_refused == 1 && ps->vol_level == 81);
        player_st.vol_limit = 60; player_st.vol_level = 60; signalled = 0;
        plapp_update(&pla);
        CHECK(signalled == APP_EV_PLAYER && ps->c_vol == (uint16_t)(cv + 3u) && ps->vol_limit == 60 && ps->vol_hdb == 61 &&
              ps->vol_db == 31);
        player_st.vol_level = 0;                 /* silent, not muted */
        plapp_update(&pla);
        CHECK(ps->vol_level == 0 && ps->vol_hdb == PL_VOL_SILENT && ps->vol_db == 80 && !ps->muted);
        signalled = 0;
        plapp_update(&pla);
        CHECK(signalled == 0);
        /* an app sets the limit through the settings only */
        int nc = cmds;
        m = msg(PL_CMD, (uint32_t)PLAYER_VOL_LIMIT, 100, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_PLAYER, &m) == SYS_EINVAL && cmds == nc);
    }
    struct pl_status copy;
    CHECK(app_page_read(ps, &copy, sizeof copy) && copy.pos_ms == ps->pos_ms);

    /* settings by key: the system's keys only, checked, applied, the lock held */
    appsrv_grant(&srv, &app, MAPP_P_SETTINGS | MAPP_P_SYSTEM);
    uint8_t *v = region + 2048;
    m = msg(SET_GET, SET_K_VOL_LIMIT, (uint32_t)(uintptr_t)v, 4, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SETTINGS, &m) == APP_OK && m.w[1] == 1 && v[0] == 81 && locks == 0);
    v[0] = 61;
    m = msg(SET_PUT, SET_K_VOL_LIMIT, (uint32_t)(uintptr_t)v, 1, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SETTINGS, &m) == APP_OK && set.v.vol_limit == 61 && changed_key == SET_K_VOL_LIMIT &&
          set.user_dirty && locks == 0);
    v[0] = 0;
    CHECK(call(&srv, &app, APP_CAP_SETTINGS, &m) == SYS_EINVAL && set.v.vol_limit == 61);
    v[0] = 90;                                   /* the volume itself is the player's: no way around the limit */
    m = msg(SET_PUT, SET_K_VOL_LEVEL, (uint32_t)(uintptr_t)v, 1, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SETTINGS, &m) != APP_OK && set.v.vol_level == 41);
    m = msg(SET_GET, 0x5000, (uint32_t)(uintptr_t)v, 4, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SETTINGS, &m) == SYS_EINVAL);      /* not a system key */
    m = msg(SET_GET, 0x0777, (uint32_t)(uintptr_t)v, 4, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SETTINGS, &m) == APP_OK && m.w[1] == 0);        /* unknown here: unset */
    m = msg(SET_GET, SET_K_SCREEN_OFF, (uint32_t)(uintptr_t)fb, 4, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SETTINGS, &m) == SYS_EFAULT);

    /* system: the page, the callbacks, the kept state per app id */
    m = msg(SYSI_STATUS, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && m.w[3] == SYSI_STATUS_VERSION);
    const struct sys_status *ss = (const struct sys_status *)(uintptr_t)m.w[1];
    signalled = 0;
    struct sysapp_now sn = { 3900, 76, 0, 0, SYSI_USB_NONE, 1, 10, 3, 0 };
    sysapp_update(&sya, &sn);
    CHECK(signalled == APP_EV_SYSTEM && ss->battery_pct == 76 && ss->c_battery == 1 && (ss->seq & 1u) == 0);
    signalled = 0;
    sn.uptime_s = 11;
    sysapp_update(&sya, &sn);
    CHECK(signalled == 0 && ss->uptime_s == 11);
    uint16_t cu = ss->c_usb;
    sn.resume_in_s = 5;                          /* the pause when USB power arrives: each second is news */
    sysapp_update(&sya, &sn);
    CHECK(signalled == APP_EV_SYSTEM && SYSI_STATUS_HAS(ss->size, resume_in_s) && ss->resume_in_s == 5 &&
          ss->c_usb == (uint16_t)(cu + 1u));
    signalled = 0;
    sysapp_update(&sya, &sn);
    CHECK(signalled == 0 && ss->c_usb == (uint16_t)(cu + 1u));
    sn.resume_in_s = 0;
    sysapp_update(&sya, &sn);
    CHECK(signalled == APP_EV_SYSTEM && ss->resume_in_s == 0);
    sysapp_versions(&sya, "0.1.0-dev", "my player", "0.2.3-alpha.1", "Japanese");
    CHECK(SYSI_STATUS_HAS(ss->size, variation) && strcmp(ss->variation, "Japanese") == 0);
    CHECK(SYSI_STATUS_HAS(ss->size, read_errs) && ss->read_errs == 3 && strcmp(ss->kernel, "0.1.0-dev") == 0 &&
          strcmp(ss->product, "0.2.3-alpha.1") == 0 && SYSI_STATUS_HAS(ss->size, name) && strcmp(ss->name, "my player") == 0);
    sysapp_versions(&sya, "0.1.0-a-very-long-pre-release", 0, 0, 0);   /* cut to fit, NUL-terminated */
    CHECK(strlen(ss->kernel) == 15 && ss->product[0] == 0 && ss->name[0] == 0);
    CHECK(SYSI_STATUS_HAS(ss->size, product_version) && strcmp(ss->kernel_version, "0.1.0-a-very-long-pre-release") == 0 && !ss->product_version[0] && !ss->variation[0]);
    sysapp_versions(&sya, "0.1.0", "x", "2027.12.31-beta.1+build.20270102", "");   /* 32: one more than fits */
    CHECK(strcmp(ss->product, "2027.12.31-beta") == 0 && strcmp(ss->product_version, "2027.12.31-beta.1+build.2027010") == 0);
    m = msg(SYSI_POLICY, 60, 80, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && pol_off == 60 && pol_bl == 80);
    m = msg(SYSI_POLICY, 60, 101, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_EINVAL);
    m = msg(SYSI_POLICY, 60, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_EINVAL);
    m = msg(SYSI_LIGHT_TRY, 0, 15000, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_ENOSYS);        /* this system has none */
    sya.light_try = light_try;
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && try_bl == 0 && try_ms == 15000 && try_keep == -1 && pol_bl == 80);
    m = msg(SYSI_LIGHT_TRY, 5, 15000, 71, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && try_bl == 5 && try_keep == 70);
    m = msg(SYSI_LIGHT_TRY, 5, 15000, 102, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_EINVAL);
    m = msg(SYSI_LIGHT_TRY, 5, 15000, 1, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_EINVAL);
    m = msg(SYSI_LIGHT_TRY, 101, 15000, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_EINVAL);
    m = msg(SYSI_LIGHT_TRY, 5, SYSI_TRY_MAX + 1u, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_EINVAL && try_ms == 15000);
    m = msg(SYSI_STAY_PAUSED, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK);
    CHECK(stays == 1);
    sysapp_app(&sya, "org.munix.ui", 12);
    memcpy(region + 3000, "screen=2", 8);
    m = msg(SYSI_STATE_SAVE, (uint32_t)(uintptr_t)(region + 3000), 8, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK);
    m = msg(SYSI_STATE_SAVE, (uint32_t)(uintptr_t)region, 257, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_EINVAL);
    sysapp_app(&sya, "org.munix.ui", 12);                             /* restarted: offered again */
    m = msg(SYSI_STATE_LOAD, (uint32_t)(uintptr_t)(region + 3100), 64, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && m.w[1] == 8 && memcmp(region + 3100, "screen=2", 8) == 0);
    sysapp_app(&sya, "org.example.game", 16);                         /* another app: nothing */
    m = msg(SYSI_STATE_LOAD, (uint32_t)(uintptr_t)(region + 3100), 64, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && m.w[1] == 0);
    sysapp_app(&sya, "org.munix.ui", 12);                             /* and the first one again: its own is still there */
    m = msg(SYSI_STATE_LOAD, (uint32_t)(uintptr_t)(region + 3100), 64, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && m.w[1] == 8);
    m = msg(SYSI_POWER_OFF, 0, 0, 0, 0, 0);
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == APP_OK && powered_off == 1 && !to_loader);
    /* the boot loader: only in an image that can, and while a computer uses the player */
    m = msg(SYSI_LOADER, 0, 0, 0, 0, 0);
    sya.page.usb = SYSI_USB_PC;
    CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == SYS_ENOSYS && powered_off == 1);
    sya.page.can |= SYSI_CAN_LOADER;
    for (unsigned u = SYSI_USB_NONE; u <= SYSI_USB_PC; u++) {
        sya.page.usb = (uint8_t)u;
        m = msg(SYSI_LOADER, 0, 0, 0, 0, 0);
        CHECK(call(&srv, &app, APP_CAP_SYSTEM, &m) == (u == SYSI_USB_PC ? APP_OK : SYS_EINVAL) && powered_off == (u == SYSI_USB_PC ? 2 : 1));
    }
    CHECK(to_loader == 1);
    sya.page.can &= ~SYSI_CAN_LOADER;
    sya.page.usb = SYSI_USB_NONE;
    CHECK(SYSI_STATUS_HAS(ss->size, can) && ss->can == SYSI_CAN_POWER_OFF);
    static struct sysapp without;                                     /* an image that cannot switch itself off */
    static struct appsrv srv2;
    sysapp_init(&without, &srv2, 0, policy, 0);
    CHECK(without.page.can == 0);
    sysapp_can(&without, SYSI_CAN_FAVS);         /* each part adds its own */
    sysapp_can(&without, SYSI_CAN_EQ);
    CHECK(without.page.can == (SYSI_CAN_EQ | SYSI_CAN_FAVS));
    sysapp_can(&sya, SYSI_CAN_EQ);
    CHECK(ss->can == (SYSI_CAN_POWER_OFF | SYSI_CAN_EQ));

    /* a privileged task of the system calls with the badge it sets itself, and passes every region check */
    m = msg(APP_GFX_INFO | (APP_CAP_DISPLAY + 1u) << 24, 0, 0, 0, 0, 0);
    struct appsrv_caller cs = { &srv, &sys, 1 };
    CHECK(appsrv_dispatch(&srv, &cs, &m) == APP_OK);
    CHECK(srv.refused > 0 && srv.calls > srv.refused);

    fprintf(stderr, "%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
