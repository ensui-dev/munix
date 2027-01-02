/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The UI app (specs services.md § 9; D-031): the UI shell (ui/shell) with the scene (ui/scene, ui/scenes) as a
 * fullscreen native app on app ABI 1.3. It draws straight into the frame buffer it leases (APP_GFX_LEASE) with the
 * base's one copy of the board's fonts and themes (the display page's shared tables), and sends only the scene's
 * rectangles (APP_GFX_FLUSH). Everything else comes through its capabilities:
 *   the folder browser (BRS_*) for the folder screens, the player (PL_*) for playback and its status page for the
 *   bars and Now playing, the settings (SET_*) for the UI preferences, the system (SYSI_*) for the battery, the
 *   screen policy and the state kept across a restart (the screen and the selections).
 */
#include <stdint.h>
#include "munix/app.h"
#include "munix/svc_player.h"
#include "munix/svc_browser.h"
#include "munix/svc_settings.h"
#include "munix/svc_system.h"
#include "munix/svc_theme.h"
#include "munix/glyph_cache.h"
#include "munix/ui.h"
#include "munix/ui_themefile.h"
#include "munix/ui_shell_view.h"
/* theme files are for a look that takes its shades from the theme: one with shades of its own leaves them out (and 2 KB of
   memory with them); a file chosen before stays in the settings */
#if defined UI_SHELL_FIXED && UI_SHELL_FIXED & 1u
#define THEME_FILES 0
#else
#define THEME_FILES 1
#endif
#include "munix/ui_scene.h"
#include "munix/ui_look.h"
#include "munix/ui_shell.h"
#include "munix/jpeg.h"
#include "ui_nowmsg.h"
#include "ui_library.h"
#include "ui_bt.h"
#include "munix/svc_library.h"

static struct app_lease lease;
static struct ui_canvas cv;
static struct ui_shell sh;
static struct ui_scene scene;
static struct ui_now now;
static const uint8_t *inset;
static int inset_rows;
static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;

/* ---- small text helpers (no libc) ---------------------------------------------------------------------------- */
static unsigned slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }
static void scpy(char *d, unsigned n, const char *s)
{
    unsigned k = 0;
    while (s[k] && k + 1 < n) { d[k] = s[k]; k++; }
    d[k] = 0;
}
struct buf { char s[96]; unsigned n; };
static void b_str(struct buf *b, const char *s) { while (*s && b->n + 1 < sizeof b->s) b->s[b->n++] = *s++; b->s[b->n] = 0; }
static void b_dec(struct buf *b, uint32_t v)
{
    char t[12];
    int k = 0;
    do { t[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k) { char c[2] = { t[--k], 0 }; b_str(b, c); }
}
static void logs(const char *s) { (void)sys_log(s, slen(s)); }

/* ---- the lease and the draw ---------------------------------------------------------------------------------- */
static int held;                                 /* the frame buffer is ours: only then is it drawn into */
static int lease_take(void)
{
    if (app_gfx_lease(&lease) != APP_OK) return -1;
    const struct app_display_page *pg = lease.page;
    int rtl = lease.format == APP_FB_COLUMNS_RTL;
    if (!pg || pg->size < sizeof *pg ||
        ui_tables_use(pg->tables, pg->tables_id, rtl, lease.w, lease.h)) { logs("UI: NO SHARED TABLES"); return -2; }
    if (!rtl) { logs("UI: NOT A SCREEN IN COLUMNS"); return -2; }        /* (munix/ui_columns.h) */
    ui_canvas_columns_rtl(&cv, lease.fb, lease.w, lease.h);
    inset = ui_tab->inset;
    inset_rows = ui_tab->inset_rows;
    ui_scene_init(&scene, &cost);               /* the panel's content is not what the scene last built: all again */
    held = 1;
    return 0;
}

static uint32_t flush_rects(void)
{
    if (!sh.ndrawn) return 0;
    struct app_rect rc[APP_FLUSH_RECTS];
    int n = sh.ndrawn < (int)APP_FLUSH_RECTS ? sh.ndrawn : (int)APP_FLUSH_RECTS;   /* the scene: <= 4 */
    uint32_t px = 0;
    for (int i = 0; i < n; i++) {
        const struct ui_box *b = &sh.drawn[i];
        rc[i] = (struct app_rect){ (int16_t)b->x0, (int16_t)b->y0, (int16_t)b->x1, (int16_t)b->y1 };
        px += (uint32_t)(b->x1 - b->x0 + 1) * (uint32_t)(b->y1 - b->y0 + 1);
    }
    (void)app_gfx_flush(rc, (unsigned)n);
    return px;
}

#ifdef UI_BENCH                                  /* T23: a file with bench(), which runs before the UI */
#include UI_BENCH
#endif

/* ---- the folder browser --------------------------------------------------------------------------------------- */
#define WIN 12
_Static_assert(WIN * sizeof(struct brs_item) == UL_LEND, "the window in the library's memory");
static int win_first = -1, win_n;                /* (good only while ul_lend(0) gives the memory) */
/* the list is drawn without reading (UI backlog C-9): while a frame is drawn, a row outside the window draws empty
   and the page's rows are noted; the main loop reads the window after the frame is sent and draws again. So a key
   moves the selection at once, and the names follow when the card has read them (one pass of a large folder takes
   about 0.24 s, and a page across two chunks two passes). A page just read is drawn before the keys that came
   during its read. While a key repeats or the wheel turns, frames read as they draw, as before: a held key pages
   through the list, and each page must show its names (drawn empty, each was off screen before its read ended).
   The fill never repeats itself: after a failed read (until the folder changes), or when the page did not fit in
   one window, frames read as they draw too */
#define FAST_MS 300u                             /* a repeat (every 120 ms) or a detent this recent: keys come fast */
static int draw_lazy, draw_lo, draw_hi, draw_miss, draw_skip, win_bad, fast_seen;
static uint32_t fast_ms;
static int entries;
static char ftitle_s[BRS_NAMEC];
static uint32_t list_id;                         /* the listed folder's id (BRS_ID), 0: none */
#define PATH_MAX_DEPTH 8                         /* the browser's levels below the root */
static uint32_t path[PATH_MAX_DEPTH];            /* the folders entered from the root, by name hash (kept, A-4) */
static uint16_t path_row[PATH_MAX_DEPTH];        /* and the row each was entered from: Back selects it (M-032) */
static int path_n;                               /* > PATH_MAX_DEPTH: deeper than kept */

/* the volumes (BRS_ROOT's: 0 the microSD, 1 the internal user volume): with both, the folder screen's top is a
   list of the two, and Back at a volume's root goes there; with one, its root is the top as before */
static uint8_t vols[2];
static int nvols, cur_v, vlist;
/* the volume the user is on by choice (cur_v is the one shown): when it goes for a moment (a card swap or a card
   fault) the folder screen shows the other one, and goes back to this one and its kept path (keep_n levels of path)
   when it is there again; moving on the other volume makes it the chosen one. lost: the screen is not on that
   kept path (the volume went or did not answer), so keep_n is not taken from path_n */
static int want_v, keep_n, lost;
static const char *const vol_names[2] = { "microSD", "Internal" };
static int32_t vol_open(int v)                   /* SYS_ESTATE: it is there, and its top can't be read */
{
    sys_msg m;
    return brs_call(BRS_ROOT, (uint32_t)v, 0, 0, 0, &m);
}
static int vol_root(int v) { return vol_open(v) == APP_OK; }
static const char *cant_read(int v) { return v ? "Can't read this storage" : "Can't read this card"; }
/* which volumes are there (BRS_VOLS: nothing read), and the counter that changes with them */
static uint32_t vols_gen;
static void vols_probe(void)
{
    sys_msg m;
    nvols = 0;
    if (brs_call(BRS_VOLS, 0, 0, 0, 0, &m) != APP_OK) return;
    vols_gen = m.w[2];
    for (int v = 0; v < 2; v++)
        if (m.w[1] >> v & 1u) vols[nvols++] = (uint8_t)v;
}

/* no rows, and it may be worth another look (each second, by the main loop): AGAIN_ALWAYS while no volume answers (its
   card may be starting); a folder that could not be read AGAIN_BAD times, each costing the card's time, then only when
   it is opened again or a volume comes or goes (M-066); an empty one never */
#define AGAIN_BAD 3
#define AGAIN_ALWAYS 255
static uint8_t again_n;
static int bad_folder;                           /* the listed folder could not be read */
static void browser_reopen(void);
static void folder_info(void)
{
    static int again;
    sys_msg m;
    int32_t r = brs_call(BRS_INFO, (uint32_t)(uintptr_t)ftitle_s, 0, 0, 0, &m);
    if (r == SYS_ESTATE && !again) {            /* the session ended (a card swap): open it again, once */
        again = 1;
        browser_reopen();
        again = 0;
        return;
    }
    int bad = r != APP_OK || (!m.w[2] && m.w[5]);
    if (!bad) again_n = 0;
    else if (!bad_folder) again_n = AGAIN_BAD;
    bad_folder = bad;
    sh.folder_empty = !bad ? 0 : r == APP_OK && !m.w[1] ? cant_read(cur_v) : "Can't read this folder";
    if (r == APP_OK) entries = (int)m.w[2];
    else { entries = 0; ftitle_s[0] = 0; }
    list_id = r == APP_OK && brs_call(BRS_ID, 0, 0, 0, 0, &m) == APP_OK ? m.w[1] : 0u;
    if (!ftitle_s[0]) scpy(ftitle_s, sizeof ftitle_s, nvols > 1 ? vol_names[cur_v] : "Folders");
    win_first = -1;
    win_bad = 0;
}
static const struct brs_item *in_win(int i)
{
    const struct brs_item *win = ul_lend(0);
    return win && win_first >= 0 && i >= win_first && i < win_first + win_n ? &win[i - win_first] : 0;
}
static const struct brs_item *item_at(int i)
{
    if (i < 0 || i >= entries) return 0;
    if (!in_win(i)) {
        struct brs_item *win = ul_lend(1);
        /* a read copies from one chunk only (the browser's chunks vary in size): a short reply ends at a chunk's
           border, so the rest of the window is read from the next chunk. A page across the border then stays in
           the window whole, instead of each redraw reading one side again (ap30emu, 2,100 tracks: 810 directory
           reads to open the folder before, 450 after) */
        int first = i >= 2 ? i - 2 : 0;
        int n = brs_read((uint32_t)first, WIN, win);
        if (n > 0 && n < WIN && first + n < entries) {
            int m = brs_read((uint32_t)(first + n), (uint32_t)(WIN - n), win + n);
            if (m > 0) n += m;
        }
        if (n > 0 && i >= first + n) {           /* (two chunks shorter than the window: from i) */
            first = i;
            n = brs_read((uint32_t)first, WIN, win);
        }
        if (n <= 0) { win_first = -1; return 0; }
        win_first = first;
        win_n = n;
    }
    return in_win(i);
}
static const char *f_title(void *c) { (void)c; return vlist ? "Folders" : ftitle_s; }
static int f_count(void *c) { (void)c; return vlist ? nvols : entries; }
/* the track the player has open is row i (S-2): its place among the folder's files (they are the list's last rows,
   in the player's order), the file's name (the player's copy is cut at 39 bytes) and the folder's id (M-027). A
   folder's row: the folder that track is in, by its id (A-9) */
static struct pl_status pl;
static int vol_past;                             /* the last volume news was a detent past the limit (L-14) */
/* by the hash of its whole name: the name on the page may be cut, and its place is one in another list when the library
   plays (L-7) */
static int is_file(const struct brs_item *b) { return b->kind == BRS_FILE && pl.file_hash && b->hash == pl.file_hash; }
static int is_playing(const struct brs_item *b)
{
    if (!b || !pl.tracks || (pl.state != PL_ST_PLAYING && pl.state != PL_ST_PAUSED)) return 0;   /* (no track yet: none) */
    if (b->kind == BRS_FOLDER) return pl.folder_id && pl.folder_id == b->size;
    return pl.folder_id && pl.folder_id == list_id && is_file(b);
}
static void f_item(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    if (vlist) {
        it->icon = UI_ICON_FOLDER;
        scpy(l, ls, i >= 0 && i < nvols ? vol_names[vols[i]] : "?");
        if (vs) v[0] = 0;
        return;
    }
    const struct brs_item *b;
    if (draw_lazy && !win_bad && (win_first < 0 || ul_lend(0))) {    /* (in a frame: no read, C-9; but rows that showed and were written over are read at once) */
        if (i < draw_lo) draw_lo = i;
        if (i > draw_hi) draw_hi = i;
        b = in_win(i);
        if (!b && i >= 0 && i < entries) {       /* not read yet: an empty row */
            draw_miss = 1;
            it->icon = UI_ICON_NONE;
            if (ls) l[0] = 0;
            if (vs) v[0] = 0;
            return;
        }
    } else {
        b = item_at(i);
    }
    it->icon = is_playing(b) ? UI_ICON_PLAY : b && b->kind == BRS_FOLDER ? UI_ICON_FOLDER : UI_ICON_NOTE;
    if (b && b->kind == BRS_FOLDER) it->enabled |= UI_ITEM_OPENS;
    scpy(l, ls, b ? b->name : "?");
    if (vs) v[0] = 0;
}
/* after a frame with rows not read: the window from the page's first row (two above it, as item_at reads), so the
   whole page is in it; 1 when it was read */
static int fill_page(void)
{
    if (!draw_miss) return 0;
    draw_miss = 0;
    win_first = -1;
    if (!item_at(draw_lo)) win_bad = 1;         /* a failed read: frames read as before (and show "?") */
    else if (draw_hi >= win_first + win_n) draw_skip = 1;   /* (chunks shorter than the page: the next frame reads) */
    return 1;
}
static int f_open(void *c, int i)
{
    (void)c;
    bad_folder = 0;                              /* (opened by the user: worth all its looks) */
    if (vlist) {                                 /* a volume: its root */
        int32_t e = i < 0 || i >= nvols ? SYS_EINVAL : vol_open(vols[i]);
        if (e != APP_OK && e != SYS_ESTATE) return 0;
        cur_v = want_v = vols[i];
        lost = 0;
        vlist = 0;
        path_n = 0;
        folder_info();
        if (e != APP_OK) again_n = 0;            /* (it stays and says so; looking again would show the other volume) */
        return 1;
    }
    const struct brs_item *b = item_at(i);
    if (!b) return 0;
    uint32_t hash = b->hash;
    sys_msg m;
    int32_t r = brs_call(BRS_ENTER, (uint32_t)i, 0, 0, 0, &m);
    if (r == SYS_ESTATE) {                       /* the session ended (a card swap): where the user was, again */
        browser_reopen();                        /* (it placed the selection) */
        return 0;
    }
    if (r != APP_OK) return 0;
    if (m.w[1]) {
        want_v = cur_v;                          /* (a move on the other volume: now the chosen one) */
        lost = 0;
        if (path_n < PATH_MAX_DEPTH) {
            path[path_n] = hash;
            path_row[path_n] = (uint16_t)i;
        }
        path_n++;
        folder_info();
        return 1;
    }
    int same = is_playing(b);
    char name[BRS_NAMEC];
    scpy(name, sizeof name, b->name);
    if (pl_open(hash) != APP_OK) return 0;
    ui_chosen(same ? 0 : name, 1);
    return 2;
}
static int f_up(void *c)
{
    (void)c;
    bad_folder = 0;
    sys_msg m;
    if (vlist) return 0;                         /* the top: back to the menu */
    if (lost) browser_reopen();                  /* the other volume stands in for the kept folder's: back from that folder
                                                    if its card answers again (A-10) */
    int32_t r = vlist ? SYS_ESTATE : brs_call(BRS_UP, 0, 0, 0, 0, &m);
    if (r == SYS_ESTATE && !vlist) {             /* the session ended (a card swap): the kept folder again, and up */
        browser_reopen();
        if (!lost && !vlist) r = brs_call(BRS_UP, 0, 0, 0, 0, &m);
    }
    if (r == SYS_ESTATE) {                       /* (not back yet, or the list of the volumes) */
        return sh.sel[UI_SCR_FOLDERS] + 1;
    }
    if (r != APP_OK || !m.w[1]) {
        vols_probe();                            /* (a card may have come or gone meanwhile) */
        if (nvols < 2) return 0;
        vlist = 1;                               /* a volume's root: the list of volumes */
        path_n = 0;
        return nvols > 1 && vols[1] == cur_v ? 2 : 1;
    }
    want_v = cur_v;
    lost = 0;
    if (path_n) path_n--;
    folder_info();
    return path_n < PATH_MAX_DEPTH ? path_row[path_n] + 1 : 1;
}

/* the kept folder entered again from the root, level by level: 1 = all of it (a folder gone or renamed stops there) */
static int path_enter(int n)
{
    sys_msg m;
    for (int k = 0; k < n; k++) {
        int i = 0, found = -1;
        for (const struct brs_item *b; found < 0 && (b = item_at(i)) && b->kind == BRS_FOLDER; i++)
            if (b->hash == path[k]) found = i;   /* folders come first */
        if (found < 0 || brs_call(BRS_ENTER, (uint32_t)found, 0, 0, 0, &m) != APP_OK || !m.w[1]) {
            path_n = k;
            return 0;
        }
        path_row[k] = (uint16_t)found;
        folder_info();
    }
    path_n = n;
    return 1;
}

/* the folder screen: a card swap or a card fault changes BRS_VOLS's counter, which the player's state may never
   show (a card that went silent and answered again, a card out and in within the player's settling time), so the
   folder screen asks each second (nothing is read) */
static int vols_changed(void)
{
    sys_msg m;
    return brs_call(BRS_VOLS, 0, 0, 0, 0, &m) == APP_OK && m.w[2] != vols_gen;
}

/* the browser ended the session (the card was pulled or put in): open the root again and the kept path in it, as
   far as it is still there; the folder screen starts over at the top of where it lands */
static void themes_changed(void);
static void browser_reopen(void)
{
    themes_changed();
    static int k_rows, k_vlist, k_sel, k_first;  /* the kept folder's list and its selection */
    if (!lost && cur_v == want_v) {
        keep_n = path_n;
        k_rows = vlist ? nvols : entries;
        k_vlist = vlist;
        k_sel = sh.sel[UI_SCR_FOLDERS];
        k_first = sh.first[UI_SCR_FOLDERS];
    }
    int n = keep_n > PATH_MAX_DEPTH ? 0 : keep_n, had = nvols, want = 0, other = -1;
    vols_probe();
    if (had < 2 && nvols > 1 && !n) vlist = 1;   /* a second volume came, the user at a top: the list of the two */
    for (int k = 0; k < nvols; k++) {
        if (vols[k] == want_v) want = 1;
        else if (other < 0) other = vols[k];
    }
    lost = 1;                                    /* (until the kept path is entered: a session ending meanwhile
                                                    reopens without taking path_n as the path) */
    path_n = 0;
    if (want && vol_root(want_v)) {              /* the chosen volume: its kept path again */
        cur_v = want_v;
        if (vlist && nvols < 2) vlist = 0;       /* (the list of volumes stays the list while there are two) */
        folder_info();
        if (!vlist) (void)path_enter(n);
        if (cur_v == want_v) lost = 0;           /* (not when a session ending in between moved it) */
    } else if (other >= 0 && vol_root(other)) {  /* that one is gone: the other, at its top, until it is back */
        cur_v = other;
        vlist = 0;
        folder_info();
    } else {                                    /* none answers: an empty list, looked at again each second; the
                                                    path stays kept for when the volume is back */
        entries = 0;
        win_first = -1;
        vlist = 0;
        bad_folder = 0;
        again_n = AGAIN_ALWAYS;
        sh.folder_empty = want ? cant_read(want_v) : 0;
        scpy(ftitle_s, sizeof ftitle_s, want ? vol_names[want_v] : "No microSD");
    }
    /* the kept folder again, with as many rows: its selection too, so a card that stopped answering for a moment moves
       nothing (M-057) */
    int same = !lost && cur_v == want_v && path_n == keep_n && vlist == k_vlist && (vlist ? nvols : entries) == k_rows;
    sh.sel[UI_SCR_FOLDERS] = same ? k_sel : 0;
    sh.first[UI_SCR_FOLDERS] = same ? k_first : 0;
    if (sh.scr == UI_SCR_FOLDERS) sh.dirty = UI_DIRTY_ALL;
}

/* ---- Settings > About: the versions and the diagnostics (for a tester's report) ------------------------------- */
static const volatile struct pl_status *plp;
static const volatile struct sys_status *ssp;
static struct sys_status ss;
/* (from the pages' copies, which the main loop keeps current while About is open: M-036) */
static int f_about(void *c, int i, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    static const char *const labs[] = { "Kernel", "Firmware", "Uptime", "Battery", "Voltage", "Underruns",
                                        "Skipped files", "Read errors", "Variation" };
    int has = ssp && SYSI_STATUS_HAS(ss.size, read_errs), whole = ssp && SYSI_STATUS_HAS(ss.size, product_version);
    const char *kv = whole ? ss.kernel_version : has ? ss.kernel : "", *pv = whole ? ss.product_version : has ? ss.product : "";
    const char *name = ssp && SYSI_STATUS_HAS(ss.size, name) ? ss.name : "";    /* (the firmware's own; it may have none) */
    if (i == UI_ABOUT_NAME) return (int)ui_put(v, vs, 0, name);
    const char *var = ssp && SYSI_STATUS_HAS(ss.size, variation) ? ss.variation : "";
    if (i >= 2) i = i == 2 && var[0] ? 8 : i - (var[0] != 0);   /* (below Firmware, only where there is one) */
    if (i < 0 || i >= (var[0] ? 9 : 8)) return 0;
    if (!ls || !vs) return 1;
    unsigned k = 0;
    k = ui_put(l, ls, k, labs[i]);
    k = 0;
    v[0] = 0;
    switch (i) {
    case 0: k = ui_put(v, vs, k, "MUNIX "); k = ui_put(v, vs, k, kv[0] ? kv : "?"); break;
    case 1:
        if (name[0]) { k = ui_put(v, vs, k, name); k = ui_put(v, vs, k, " "); }
        k = ui_put(v, vs, k, pv[0] ? pv : "?");
        break;
    case 2: {
        uint32_t t = ssp ? ss.uptime_s : 0u;
        if (t >= 3600u) { k = ui_put_num(v, vs, k, t / 3600u, 1); k = ui_put(v, vs, k, " h "); k = ui_put_num(v, vs, k, t / 60u % 60u, 1); k = ui_put(v, vs, k, " min"); }
        else if (t >= 60u) { k = ui_put_num(v, vs, k, t / 60u, 1); k = ui_put(v, vs, k, " min"); }
        else { k = ui_put_num(v, vs, k, t, 1); k = ui_put(v, vs, k, " s"); }
        break;
    }
    case 3:
        if (!ssp) { k = ui_put(v, vs, k, "?"); break; }
        k = ui_put_num(v, vs, k, ss.battery_pct, 1); k = ui_put(v, vs, k, " %");
        if (ss.charging) k = ui_put(v, vs, k, ", charging");
        break;
    case 4:                                      /* (a row of its own: with the level it cut "Battery", M-023) */
        if (!ssp) { k = ui_put(v, vs, k, "?"); break; }
        k = ui_put_num(v, vs, k, ss.battery_mv / 1000u, 1); k = ui_put(v, vs, k, ".");
        k = ui_put_num(v, vs, k, ss.battery_mv / 100u % 10u, 1); k = ui_put_num(v, vs, k, ss.battery_mv / 10u % 10u, 1);
        k = ui_put(v, vs, k, " V");
        break;
    case 5: k = ui_put_num(v, vs, k, plp ? pl.underruns : 0u, 1); break;
    case 6: k = ui_put_num(v, vs, k, plp ? pl.skipped : 0u, 1); break;
    case 7: k = ui_put_num(v, vs, k, has ? ss.read_errs : 0u, 1); break;
    case 8: k = ui_put(v, vs, k, var); break;
    }
    return 1;
}

/* ---- the player ----------------------------------------------------------------------------------------------- */
static char n_title[40], n_artist[33], n_album[33], n_format[40], n_levels[16], n_next[32];
static char eq_note[32];                         /* why the file playing runs fewer EQ bands, or none (L-13) */
_Static_assert(sizeof eq_note >= sizeof "off (DSD)" + 12, "the EQ note and a longer format name");

static void p_pp(void *c) { (void)c; (void)pl_cmd(PL_C_PAUSE, 0); }
static void p_skip(void *c, int d) { (void)c; (void)pl_cmd(d > 0 ? PL_C_NEXT : PL_C_PREV, 0); }
static void p_act(void *c, unsigned a)           /* a key's action (B-7); the player steps 10 s a seek */
{
    (void)c;
    if (a == UI_ACT_MUTE) (void)pl_cmd(PL_C_MUTE, !pl.muted);
    else (void)pl_cmd(PL_C_SEEK, a == UI_ACT_FWD ? 1 : -1);
}
_Static_assert(PL_PATH_MAX <= PATH_MAX_DEPTH, "PL_WHERE's path fits");
/* the playing track as a favourite: asked once a track while the menu is open (fav_known), and at a change */
static int fav_st = -1, fav_known;
static uint32_t fav_track;
static uint8_t fav_c;                            /* pl_status c_fav: the list changed */
static int p_fav(int go)
{
    sys_msg m;
    if (fav_track != pl.c_track || fav_c != pl.c_fav) fav_known = 0;
    if (fav_known && (!go || fav_st < 0 || (fav_st & UI_FAV_NONE))) return fav_st;
    int32_t r = brs_call(BRS_FAV, 0, 0, !go ? 0u : fav_st > 0 && (fav_st & UI_FAV_YES) ? 2u : 1u, pl.c_track, &m);
    /* SYS_ESTATE: no track, or another one by now (its news is on the way) */
    fav_st = r == SYS_ESTATE ? UI_FAV_NONE : r != APP_OK ? -1 : (m.w[1] ? UI_FAV_YES : 0) | UI_FAV_WHY((int)(m.w[2] & 7u));
    fav_known = 1;
    fav_track = pl.c_track;
    fav_c = pl.c_fav;
    return fav_st;
}
/* the track menu (B-8) */
static int p_track(void *c, int row, int go)
{
    (void)c;
    if (row == UI_TRK_FAV) return p_fav(go);
    if (row == UI_TRK_REPEAT) {
        static const uint8_t rep[UI_REP_N] = { PL_REPEAT_OFF, PL_REPEAT_LIST, PL_REPEAT_SONG };
        int at = pl.repeat == PL_REPEAT_SONG ? UI_REP_SONG : pl.repeat == PL_REPEAT_OFF ? UI_REP_OFF : UI_REP_LIST;
        if (go) (void)pl_cmd(PL_C_REPEAT, 1 + rep[(at + (go > 0 ? 1 : UI_REP_N - 1)) % UI_REP_N]);
        return at;
    }
    if (row != UI_TRK_SHOW) return 0;
    uint32_t at[PL_PATH_MAX], v = 0;             /* its folder, from the root down (nothing is read for it) */
    int32_t n = pl_where(at, &v);
    if (n < 0 || n > (int32_t)PL_PATH_MAX || !pl.tracks) return 0;
    if (!go) return 1;
    if (vlist || lost || list_id != pl.folder_id) {
        vols_probe();
        want_v = cur_v = (int)v;
        vlist = lost = 0;
        path_n = keep_n = 0;
        for (int32_t k = 0; k < n; k++) path[k] = at[k];
        if (!vol_root(cur_v)) { browser_reopen(); return 0; }
        folder_info();
        if (!path_enter((int)n) || list_id != pl.folder_id) return 0;    /* (as far as it was found) */
    }
    int i = entries - (int)pl.tracks + (int)pl.track;   /* the files are the list's last rows, in the player's order */
    const struct brs_item *b = i >= 0 ? item_at(i) : 0;
    if (b && is_file(b)) return 1 + i;
    for (i = 0; i < entries; i++)                /* (it plays from another list, L-7) */
        if ((b = item_at(i)) && is_file(b)) return 1 + i;
    return 0;
}
/* back from the song: its row in the list that is open. The files are a list's last rows, in the player's order */
static int p_song_row(void *c, int lib)
{
    (void)c;
    if (!pl.tracks) return 0;
    if (lib) return ul_song_row((int)pl.track, (int)pl.tracks);
    int i = entries - (int)pl.tracks + (int)pl.track;
    return !vlist && !lost && i >= 0 && i < entries && is_playing(item_at(i)) ? 1 + i : 0;
}
static void p_vol(void *c, int d) { (void)c; (void)pl_cmd(PL_C_VOLUME, d); }
static int p_stay(void *c) { (void)c; return sysi_stay_paused() == APP_OK; }
static int p_loader(void *c, int go)
{
    (void)c;
    if (!ssp || ss.usb != SYSI_USB_PC) return 0;
    sys_msg m = { { SYSI_LOADER, 0, 0, 0, 0, 0 } };
    if (go) (void)app_req(APP_CAP_SYSTEM, &m);
    return 1;
}
static void p_off(void *c)                       /* Settings > Power off: the system saves and switches off; it comes back
                                                    only where it cannot */
{
    (void)c;
    sys_msg m = { { SYSI_POWER_OFF, 0, 0, 0, 0, 0 } };
    (void)app_req(APP_CAP_SYSTEM, &m);
    logs("UI: NO POWER OFF");
}

static void fourcc_name(char *d, uint32_t f)
{
    const char *s = f == 0x45564157u ? "WAV" : f == 0x43614C66u ? "FLAC" : f == 0x3347504Du ? "MP3" :
                    f == 0x46445344u || f == 0x49445344u ? "DSD" : f == 0x7375704Fu ? "OPUS" : "";
    scpy(d, 8, s);
}
/* WAV, FLAC, DSF, DSDIFF: every sample of the recording is in the file. A format not listed is taken as compressed */
static int fmt_lossless(uint32_t f)
{
    return f == 0x45564157u || f == 0x43614C66u || f == 0x46445344u || f == 0x49445344u;
}
/* a track without tags: its file name without its playable extension (.wav .flac .mp3 .dsf .dff .opus), case kept
   (A-6) */
static void file_title(char *d, int n, const char *f)
{
    static const char ext[6][6] = { ".WAV", ".FLAC", ".MP3", ".DSF", ".DFF", ".OPUS" };
    int len = 0;
    while (f[len]) len++;
    for (int e = 0; e < 6; e++) {
        int el = 0;
        while (ext[e][el]) el++;
        if (len <= el) continue;
        int i = 0;
        while (i < el && (f[len - el + i] & ~0x20) == (ext[e][i] & ~0x20)) i++;
        if (i == el) { len -= el; break; }
    }
    int k = 0;
    for (; k < len && k < n - 1; k++) d[k] = f[k];
    d[k] = 0;
}
/* nothing loaded for this long: Now playing says so (L-16). Not at once: after a start the player still opens the
   track to go on with */
#define IDLE_MSG_MS 2000u
static uint8_t idle;                             /* 0 a track is loaded, 1 none since idle_ms, 2 the message shows */
static uint32_t idle_ms;
static uint32_t bad_seen;                        /* the skipped files counted when something last played; 0 with every song
                                                    chosen, as the player counts anew with each folder or list (M-078) */
static int bad_known;
static uint8_t chosen;                           /* 1: since a song was chosen the page still shows the one before it, */
static struct now_pick pick;                     /* whose count says nothing about the new list (ui_nowmsg.h) */
static char n_pick[40];                          /* its name as its row had it: the page shows that meanwhile; "": as it was */
static uint32_t pick_hash;                       /* the file that came for it: n_pick is its title until its tags are read */
static uint8_t refused;                          /* the chosen file was skipped and another plays: said on the song for */
static uint32_t refused_ms;                      /* REFUSED_MS, or until a key (M-221) */
#define REFUSED_MS 6000u
static int picked(void) { return chosen && n_pick[0]; }
static void now_from_page(void);
static void pic_refresh(void);
static uint32_t page_text(void) { return pl.title[0] ? ui_hash_str(ui_hash_str(UI_HASH_INIT, pl.title), pl.album) : 0u; }
void ui_chosen(const char *name, int file)
{
    bad_seen = 0;
    bad_known = chosen = 1;
    now_pick_start(&pick, &pl, page_text(), sys_time_ms());
    pick_hash = 0;
    refused = 0;
    idle = 0;
    n_pick[0] = 0;
    if (!name) return;                           /* (the song that plays, from its start: its page is right) */
    if (file) file_title(n_pick, sizeof n_pick, name);
    else scpy(n_pick, sizeof n_pick, name);
    now_from_page();
    pic_refresh();
}
static struct ui_shell_ops ops;                  /* (below, with the callbacks) */
static void now_from_page(void)
{
    if (pl.title[0]) scpy(n_title, sizeof n_title, pl.title);
    else file_title(n_title, sizeof n_title, pl.file);
    scpy(n_artist, sizeof n_artist, pl.artist);
    scpy(n_album, sizeof n_album, pl.album);
    struct buf b = { { 0 }, 0 };
    char fn[8];
    fourcc_name(fn, pl.fmt);
    if (fn[0] && pl.rate) {
        b_str(&b, fn); b_str(&b, " ");           /* "FLAC 96 / 24": the file's figures, not the output's (L-11) */
        b_dec(&b, pl.rate / 1000u);
        if (pl.rate % 1000u) { b_str(&b, "."); b_dec(&b, pl.rate % 1000u / 100u); }
        /* the depth only where the file keeps every sample: MP3 and Opus are decoded to 16 bits whatever they hold (M-075) */
        if (pl.bits && fmt_lossless(pl.fmt)) { b_str(&b, " / "); b_dec(&b, pl.bits); }
    }
    scpy(n_format, sizeof n_format, b.s);
    /* the info line's right side: the processing state (EQ on, or empty: the path bit-perfect); the volume is in
       the status bar on every screen (UI backlog L-9), one form in one place */
    scpy(n_levels, sizeof n_levels, pl.dsp_on ? "EQ" : "");
    /* the EQ row's note (L-13), in the player's words: its format leaves no time for the bands, or for some, or the EQ's
       module could not be loaded; the count is the player's to know (its limits change as decoders get faster). Short: it
       fits beside "EQ" after every preset */
    static const char off[][8] = { [PL_DSPOFF_NONE] = "", [PL_DSPOFF_FORMAT] = "off", [PL_DSPOFF_BUDGET] = "reduced", [PL_DSPOFF_MISSING] = "failed" };
    struct buf e = { { 0 }, 0 };
    if (pl.dsp_off < sizeof off / sizeof off[0]) b_str(&e, off[pl.dsp_off]);
    if (pl.dsp_off == PL_DSPOFF_FORMAT && fn[0]) {
        b_str(&e, " (");
        if (pl.rate > 96000u && fn[0] != 'D') b_dec(&e, pl.rate / 1000u);    /* (FLAC has it, only not this fast: its rate */
        else b_str(&e, fn);                      /* is the reason, as the song's page writes it. " kHz" has no room) */
        b_str(&e, ")");
    }
    scpy(eq_note, sizeof eq_note, e.s);
    now.title = n_title;
    now.artist = n_artist;
    now.album = n_album;
    now.track = pl.tracks && !pl.place_soon ? pl.track + 1u : 0u;   /* (after a start its place in the folder, then in the list: only that) */
    now.tracks = pl.tracks;
    now.elapsed = pl.pos_ms / 1000u;
    now.length = pl.len_ms / 1000u;
    now.playing = now_playing(&pl);
    if (now.playing > 0 && ss.resume_in_s) now.playing = 0;   /* (a song chosen while a plug-in mutes the output: it waits, L-15) */
    /* the player failed (UI backlog L-12): the cause and the fix. No volume at all mounted includes the internal
       storage, which always mounts when it is sound, so it means damaged storage, not a missing card */
    now.problem = now.fix = now.msg_head = 0;
    now.idle = 0;
    if (chosen) {
        int r = now_pick_step(&pick, &pl, page_text(), !n_pick[0] || ui_hash_str(UI_HASH_INIT, n_pick) == ui_hash_str(UI_HASH_INIT, n_title),
                              sys_time_ms());
        chosen = r == NOW_PICK_WAIT;
        if (r == NOW_PICK_CAME) pick_hash = pl.file_hash;
        if (r == NOW_PICK_REFUSED) { refused = 1; refused_ms = sys_time_ms(); }
    }
    if (!pl.title[0] && n_pick[0] && pick_hash && pl.file_hash == pick_hash) scpy(n_title, sizeof n_title, n_pick);
    if (plp && !chosen && (now.playing >= 0 || !bad_known)) { bad_seen = pl.skipped; bad_known = 1; }
    if (now.playing >= 0) idle = 0;
    else if (!idle) { idle = 1; idle_ms = sys_time_ms(); }
    if (picked() && idle != 2 && pl.state != PL_ST_FAILED) {   /* its name now, all else with the player's word for it */
        scpy(n_title, sizeof n_title, n_pick);
        n_artist[0] = n_album[0] = n_format[0] = 0;
        now.track = now.tracks = now.elapsed = now.length = 0;
        now.playing = !ss.resume_in_s;
    }
    if (idle == 2) {                             /* nothing loaded, and nothing on its way (L-16) */
        now.msg_head = "Nothing playing";
        now.problem = ops.lib ? "Choose a song at home" : "Choose a track in Folders";
        now.idle = 1;
        if (bad_known && pl.skipped != bad_seen) {   /* a song was chosen, and no file of its list could be played */
            now.msg_head = "Can't play this file";   /* (damaged, or fine but nothing here decodes it: the page can't say) */
            now.problem = ops.lib ? "Choose another" : "Choose another in Folders";
            now.idle = 0;
        }
    }
    const char *unopened = now_open_fail(&pl);
    if (unopened) {                              /* (M-066) */
        now.msg_head = 0;
        now.problem = unopened;
        now.fix = "Choose another in Folders";
    }
    if (pl.state == PL_ST_FAILED) {
        now.msg_head = 0;
        now.playing = -1;
        now.title = "Can't play";
        if (pl.fail == PL_FAIL_NO_VOLUME) {
            now.problem = "No storage could be read";
            now.fix = "Restart the player. If it stays, check its storage on a computer";
        } else {
            now.problem = "The decoder did not start";
            now.fix = "Restart the player";
        }
    }
    now.format = n_format;
    now.levels = n_levels;
    now.out = ops.bt ? bt_out() : 0;
    sh.soon = ops.bt && bt_soon();
    now.note[0] = 0;
    if (ops.bt) (void)bt_lost(now.note);
    if (refused && !now.note[0]) {
        now.note[0] = "That file can't be played";
        now.note[1] = n_pick;
        now.note[2] = "The next one plays instead.";
    }
    n_next[0] = 0;                               /* what follows by itself (a repeated song is no news) */
    if (pl.size >= offsetof(struct pl_status, next) + sizeof pl.next && pl.repeat != PL_REPEAT_SONG && !pl.place_soon && !picked())
        file_title(n_next, sizeof n_next, pl.next);
    now.next = n_next;
    /* the volume, 0 to 100 or in dB (UI backlog L-9, L-14) */
    now.volume = UI_VOL_ON | pl.vol_level | UI_VOL_LIMIT(pl.vol_limit) | (pl.muted ? UI_VOL_MUTED : 0u)
                 | (sh.p.vol_show == 1 ? UI_VOL_DB(pl.vol_hdb) : sh.p.vol_show ? UI_VOL_PCT : 0u) | (vol_past ? UI_VOL_REFUSED : 0u);
}

/* ---- the cover: the playing track's embedded picture ------------------------------------------------------------- */
/* The base only hands out the picture's bytes (BRS_PIC, BRS_PIC_READ); the decoder (services/image) runs in the app, once
   a song. What it makes is packed (munix/ui_look.h lk_pack) and kept, so a screen with the cover draws at once, and nothing
   is read again for it.
   A decode takes 0.2 s to seconds, so it never runs inside a frame (M-039): the box stays empty and the main loop decodes a
   slice (one MCU row) a pass, with keys, the time and track changes served in between. */
/* memory beside the app's own (munix/sys.h), each piece only while it is of use:
     the decoder's         from the first slice of a cover to its last
     the packed cover      from the first cover on; it is a cache then: given back when memory is wanted and no cover is shown
     the glyphs' ring      from the first text that needs it; given back when memory is wanted and nothing on the screen uses it
   Without them: the empty box; titles in a built-in size, and boxes for characters. Asked for again after MEM_AGAIN_MS */
struct dec { struct jpeg_dec jd; uint16_t line[LK_PACK_LINE]; uint8_t work[12288u - sizeof(struct jpeg_dec) - 2u * LK_PACK_LINE] __attribute__((aligned(4))); };
_Static_assert(sizeof(struct dec) == 12288u, "whole KiB");
struct cov { struct lk_pack pack; struct lk_packer to; };
static struct dec *dec;
static struct cov *cov;
static uint8_t mem_asked;                        /* somebody wants memory (APP_EV_MEMORY) and hasn't got it yet, as far as is known */
/* characters beyond the built-in font (F-006): the font service's glyphs through a cache; no service: boxes */
static struct gc gcache;
static int gc_on;
static uint32_t gc_seen_ms;
static uint32_t pic_pos;
static uint32_t pic_kind;
/* now.cover_ctx: which picture (a hash of it), and in its lowest bits whether it is here */
#define COV_ID(p) ((uint32_t)(uintptr_t)(p) & ~3u)
#define COV_WAITS 1u
#define COV_HERE 2u
static uint32_t cov_id;                          /* whose it is; 0: nobody's (yet) */
static uint8_t cov_run;                          /* a decode is under way */
#define MEM_AGAIN_MS 500u
static uint8_t cov_late;                         /* no memory for it at cov_late_ms: again after MEM_AGAIN_MS */
static uint32_t cov_late_ms;
static uint32_t pic_read(void *ctx, uint8_t *dst, uint32_t n)
{
    (void)ctx;
    uint32_t got = 0;
    while (got < n) {
        uint32_t k = n - got < BRS_PIC_CHUNK ? n - got : BRS_PIC_CHUNK;
        sys_msg m;
        if (brs_call(BRS_PIC_READ, pic_pos, (uint32_t)(uintptr_t)(dst + got), k, 0, &m) != APP_OK || !m.w[1]) break;
        pic_pos += m.w[1];
        got += m.w[1];
    }
    return got;
}
static int cover_paint(void *ctx, struct ui *u, int x, int y, int s)
{
    (void)s;
    if (cov && ((uint32_t)(uintptr_t)ctx & COV_HERE)) lk_cover(u, x, y, &cov->pack, sh.p.cover_full);
    else lk_cover_wait(u, x, y);
    return 0;
}
static int cover_due(void) { return now.cover && !picked() && !((uint32_t)(uintptr_t)now.cover_ctx & COV_HERE); }
/* no decode (any more): its memory is free */
static void cover_drop(void)
{
    cov_run = 0;
    if (dec) (void)sys_mem_put(dec, sizeof *dec);
    dec = 0;
}
/* the next slice; after the last the box is drawn. A picture that cannot be decoded: the empty box's icon */
static void cover_step(void)
{
    struct jpeg_info in;
    int e;
    if (!cov_run) {
        if (!cov) cov = sys_mem_get(sizeof *cov, SYS_MEM_ASK);
        if (cov && !dec) dec = sys_mem_get(sizeof *dec, SYS_MEM_ASK | SYS_MEM_BRIEF);
        cov_late = !dec;
        if (cov_late) { cov_late_ms = sys_time_ms(); return; }
        pic_pos = 0;
        cov_id = 0;
        e = jpeg_begin(&dec->jd, pic_read, 0, LK_COVER, LK_COVER, dec->work, sizeof dec->work, &in);
        if (e == JPEG_OK) {
            lk_pack_start(&cov->to, &cov->pack, dec->line, in.out_w, in.out_h);
            cov_run = 1;
            return;
        }
    } else {
        e = jpeg_slice(&dec->jd, lk_pack_row, &cov->to);
    }
    if (e == JPEG_MORE) return;
    cover_drop();
    if (e == JPEG_OK) {
        lk_pack_end(&cov->to);
        cov_id = COV_ID(now.cover_ctx);
        now.cover_ctx = (void *)(uintptr_t)(cov_id | COV_HERE);
    } else {
        now.cover = 0;
        now.cover_ctx = 0;
    }
    sh.dirty = UI_DIRTY_ALL;
}
/* after a track change: is there a picture, and which one: by its length and a few of its bytes, so that the next track
   of an album keeps the cover that is on the screen */
static void pic_refresh(void)
{
    if (picked()) {                              /* (not the one before it) */
        now.cover = cover_paint;
        now.cover_ctx = (void *)(uintptr_t)COV_WAITS;
        return;
    }
    sys_msg m;
    if (brs_call(BRS_PIC, 0, 0, 0, 0, &m) != APP_OK) m.w[1] = m.w[2] = m.w[3] = 0;
    pic_kind = m.w[1];
    cov_run = 0;                                 /* (the reads are the new picture's from here) */
    now.cover = 0;
    now.cover_ctx = 0;
    if (pic_kind != BRS_PIC_JPEG) return;
    uint32_t len = m.w[2], h = ui_hash_u32(UI_HASH_INIT, len), b[16];
    for (uint32_t k = 1; k < 4u; k++) {
        for (unsigned i = 0; i < 16; i++) b[i] = 0;
        pic_pos = len / 4u * k;
        if (pic_read(0, (uint8_t *)b, sizeof b) != sizeof b) h = ui_hash_u32(h, m.w[3]);   /* (short: this track's) */
        for (unsigned i = 0; i < 16; i++) h = ui_hash_u32(h, b[i]);
    }
    now.cover = cover_paint;
    h = (h | 4u) & ~3u;
    now.cover_ctx = (void *)(uintptr_t)(h | (h == cov_id ? COV_HERE : COV_WAITS));
}

/* ---- theme files (UI backlog S-1, S-6): munix/svc_theme.h, munix/ui_themefile.h ------------------------------- */
#if THEME_FILES
static struct { struct { char name[THM_NAME]; uint16_t sw[2]; } item[THM_MAX]; uint32_t file[UI_THM_APP_MAX / 4u]; } themes;
static int th_n = -1;                            /* files listed (themes.item); -1: not read since the volumes last changed */
static uint32_t th_buf[UI_THM_APP_MAX / 4u];     /* the app part of the file in use */
static struct ui_thm th_file;
static struct ui_theme th_theme;
#endif

#if THEME_FILES
static uint32_t crc32(uint32_t crc, const void *p, uint32_t n)   /* (a nibble at a time: 2 KB, once a theme) */
{
    static const uint32_t t[16] = { 0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u,
                                    0x4DB26158u, 0x5005713Cu, 0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
                                    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu };
    const uint8_t *b = p;
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        crc = crc >> 4 ^ t[crc & 15u];
        crc = crc >> 4 ^ t[crc & 15u];
    }
    return ~crc;
}
static void themes_read(void)
{
    struct thm_item it;
    uint32_t gen;
    th_n = 0;
    for (uint32_t i = 0; i < THM_MAX && thm_list(i, &it, &gen) == 1; i++) {
        struct ui_thm_file h;                    /* its header, for the two colours */
        if (thm_read(it.name, 0, &h, sizeof h, &gen) != (int32_t)sizeof h) continue;
        for (unsigned k = 0; k < THM_NAME; k++) themes.item[th_n].name[k] = it.name[k];
        themes.item[th_n].name[THM_NAME - 1u] = 0;
        themes.item[th_n].sw[0] = h.col[UI_THC_BG];
        themes.item[th_n].sw[1] = h.col[UI_THC_BOOT_FIELD];
        th_n++;
    }
}
static int t_item(void *c, int i, char *l, unsigned ls, uint16_t sw[2])
{
    (void)c;
    if (th_n < 0) themes_read();
    if (i < 0 || i >= th_n) return 0;
    if (!ls) return 1;
    scpy(l, ls, themes.item[i].name);
    sw[0] = themes.item[i].sw[0];
    sw[1] = themes.item[i].sw[1];
    return 1;
}
/* the file of this name as the theme: 1, or 0 when it is not there or not sound (the theme shown stays). It is read
   beside the one in use, and taken only once it is sound */
_Static_assert(sizeof themes.file >= sizeof th_buf, "a theme file's app part");
static int theme_use(const char name[THM_NAME])
{
    struct ui_thm f;
    uint32_t gen;
    void *file = themes.file;
    int32_t n = thm_read(name, 0, file, sizeof th_buf, &gen);
    int base = -1;
    if (n > 0 && !ui_thm_open(&f, file, (uint32_t)n, ui_tab->columns_rtl, crc32))
        base = ui_thm_base(&f, ui_themes, ui_tab->nthemes);
    if (base < 0) {
        logs("UI: THEME FILE NOT USED");
        return 0;
    }
    __builtin_memcpy(th_buf, file, f.f->app_len);
    (void)ui_thm_open(&th_file, th_buf, f.f->app_len, ui_tab->columns_rtl, crc32);
    (void)ui_thm_theme(&th_file, ui_themes, ui_tab->nthemes, &th_theme);
    ui_shell_theme_file(&sh, &th_theme, &th_file);
    return 1;
}
static int t_load(void *c, int i)
{
    (void)c;
    return i >= 0 && i < th_n && theme_use(themes.item[i].name);
}
/* the volumes changed: the list is read again when it is next shown; a chosen theme whose file was away is used once
   it is back (one in use stays: it is in RAM) */
static void themes_changed(void)
{
    th_n = -1;
    if (!sh.c) return;
    if (sh.p.theme_file[0] && !sh.ext) (void)theme_use(sh.p.theme_file);
    ui_shell_themes_changed(&sh);
}
#else
#define t_item 0
#define t_load 0
static void themes_changed(void) { }
#endif

/* ---- preferences: the settings keys; screen off and backlight through the system's policy ---------------------- */
static struct ui_prefs kept;
static uint32_t get_u(uint32_t key, uint32_t dflt, unsigned bytes)
{
    uint8_t v[4] = { 0 };
    int32_t n = set_get(key, v, sizeof v);
    if (n != (int32_t)bytes) return dflt;
    return bytes == 2u ? (uint32_t)v[0] | (uint32_t)v[1] << 8 : v[0];
}
static void prefs_load(struct ui_prefs *p)
{
    ui_prefs_defaults(p);
    p->theme = (uint8_t)get_u(SETK_THEME, p->theme, 1);
    int32_t tn = set_get(SETK_THEME_FILE, p->theme_file, sizeof p->theme_file);
    for (unsigned k = tn > 0 && tn < (int32_t)sizeof p->theme_file ? (unsigned)tn : 0u; k < sizeof p->theme_file; k++)
        p->theme_file[k] = 0;                    /* (zero-filled: the name as THM_READ takes it) */
    p->wheel = (uint8_t)get_u(SETK_WHEEL, p->wheel, 1);
    p->cover_full = (uint8_t)get_u(SETK_COVER, p->cover_full, 1);
    p->batt_pct = (uint8_t)get_u(SETK_BATT_PCT, p->batt_pct, 1);
    p->text_size = (uint8_t)get_u(SETK_TEXT_SIZE, p->text_size, 1);
    p->np_layout = (uint8_t)get_u(SETK_NP_LAYOUT, p->np_layout, 1);
    p->density = (uint8_t)get_u(SETK_DENSITY, p->density, 1);
    p->font = (uint8_t)get_u(SETK_FONT, p->font, 1);
    p->screen_off_s = (uint16_t)get_u(SETK_SCREEN_OFF, p->screen_off_s, 2);
    unsigned bl = get_u(SETK_BACKLIGHT, p->backlight, 1);
    if (bl) p->backlight = (uint8_t)bl;          /* (0, dark, isn't taken up at a start: the light is the default's) */
    uint32_t vs = get_u(SETK_VOL_SHOW, 0, 1);
    p->vol_show = vs <= 2u ? (uint8_t)vs : 0;
    uint32_t vl = get_u(SETK_VOL_LIMIT, p->vol_limit, 1);
    if (vl >= 1u && vl <= 100u) p->vol_limit = (uint8_t)vl;
    uint8_t eq[96];                             /* the EQ key's block (up to 4 + 10 x 9 bytes): its preset, or Custom */
    uint8_t km[UI_KEYMAP_BYTES];
    int32_t kn = set_get(SETK_KEYMAP, km, sizeof km);
    ui_keymap_from_pairs(km, kn > 0 ? (unsigned)kn : 0u, p);
    int32_t n = set_get(SETK_EQ, eq, sizeof eq);
    if (n >= 0) ui_eq_from_block(eq, (unsigned)n, p);   /* a preset, the band editor's bands, or Custom */
}
static void put_u8(uint32_t key, uint8_t v) { (void)set_put(key, &v, 1); }
static void prefs_keep(void *c, const struct ui_prefs *p)
{
    (void)c;
    if (p->theme != kept.theme) put_u8(SETK_THEME, p->theme);
    unsigned tn = slen(p->theme_file), tk = 0;
    while (tk < tn && p->theme_file[tk] == kept.theme_file[tk]) tk++;
    if (tk < tn || kept.theme_file[tn]) (void)set_put(SETK_THEME_FILE, p->theme_file, tn);
    if (p->wheel != kept.wheel) put_u8(SETK_WHEEL, p->wheel);
    if (p->cover_full != kept.cover_full) put_u8(SETK_COVER, p->cover_full);
    if (p->batt_pct != kept.batt_pct) put_u8(SETK_BATT_PCT, p->batt_pct);
    if (p->vol_limit != kept.vol_limit) put_u8(SETK_VOL_LIMIT, p->vol_limit);   /* (the base has the player keep to it) */
    if (p->vol_show != kept.vol_show) {
        put_u8(SETK_VOL_SHOW, p->vol_show);
        if (plp) now_from_page();                /* (the status bar's text) */
    }
    if (p->text_size != kept.text_size) put_u8(SETK_TEXT_SIZE, p->text_size);
    if (p->np_layout != kept.np_layout) put_u8(SETK_NP_LAYOUT, p->np_layout);
    if (p->density != kept.density) put_u8(SETK_DENSITY, p->density);
    if (p->font != kept.font) put_u8(SETK_FONT, p->font);
    int keys = 0;
    for (int k = 0; k < UI_KEYS; k++) keys |= p->keymap[k] != kept.keymap[k] || p->keylong[k] != kept.keylong[k];
    if (keys) {                                  /* the key remaps (an empty map is stored as absent) */
        uint8_t km[UI_KEYMAP_BYTES];
        (void)set_put(SETK_KEYMAP, km, ui_keymap_pairs(p, km));
    }
    int gains = 0;
    for (int k = 0; k < UI_EQ_NB; k++) gains |= p->eq_g[k] != kept.eq_g[k];
    if (p->eq != kept.eq && p->eq < UI_EQ_PRESETS) {   /* stored, and applied by the base when the key changes */
        uint8_t blk[UI_EQ_BLOCK_MAX];
        unsigned n = ui_eq_block(p->eq, blk, sizeof blk);
        if (n) (void)set_put(SETK_EQ, blk, n);
    } else if (p->eq == UI_EQ_BANDS && (p->eq != kept.eq || gains)) {   /* the band editor (UI backlog B-1) */
        uint8_t blk[UI_EQ_BANDS_BLOCK_MAX];
        unsigned n = ui_eq_bands_block(p->eq_g, blk, sizeof blk);
        if (n) (void)set_put(SETK_EQ, blk, n);
    }
    if (p->screen_off_s != kept.screen_off_s || p->backlight != kept.backlight) {
        sys_msg m = { { SYSI_POLICY, p->screen_off_s, p->backlight, 0, 0, 0 } };   /* applied and saved */
        (void)app_req(APP_CAP_SYSTEM, &m);
    }
    kept = *p;
}

/* shown, not kept; keep >= 0 is what comes back, kept in the same step so that it doesn't show in between */
static void light_try(int percent, uint32_t ms, int keep)
{
    sys_msg m = { { SYSI_LIGHT_TRY, (uint32_t)percent, ms, (uint32_t)(keep + 1), 0, 0 } };
    if (keep >= 0) kept.backlight = (uint8_t)keep;
    (void)app_req(APP_CAP_SYSTEM, &m);
}

static struct ui_shell_ops ops = { 0, f_title, f_count, f_item, f_open, f_up, p_pp, p_skip, p_vol, prefs_keep, f_about, t_item, t_load,
                                   0, pl_vol_hdb, p_act, p_track, 0, p_stay, p_song_row, 0, 0 };   /* (power_off, loader, bt: set where the system can) */
static struct ui_lib_ops lib_ops;

/* the library, or Settings with its row for reading the card again, is showing */
static int lib_on(void)
{
    return ops.lib && (sh.scr == UI_SCR_LIB || (sh.scr == UI_SCR_SETTINGS && !sh.sub));
}

/* ---- the state kept across a restart (SYSI_STATE_*): the screen and the selections ------------------------------ */
#define STATE_MAGIC 0x34534955u                  /* "UIS4": with the folder path, the track menu's and the library's place */
struct kept_state {
    uint32_t magic;
    uint8_t scr, depth, pad[2];                  /* depth: path entries kept, 0xFF = deeper than kept */
    int16_t sel[UI_SCRS], first[UI_SCRS];
    uint32_t path[PATH_MAX_DEPTH];
};
static struct kept_state last_saved;
static void state_save(void)
{
    int pn = lost ? keep_n : path_n;             /* (off the kept path: the chosen volume's path) */
    struct kept_state k = { STATE_MAGIC, (uint8_t)(sh.scr == UI_SCR_TRACK ? sh.trk_from : sh.scr), (uint8_t)(pn > PATH_MAX_DEPTH ? 0xFF : pn), { 0 },
                            { 0 }, { 0 }, { 0 } };
    for (int i = 0; i < UI_SCRS; i++) { k.sel[i] = (int16_t)sh.sel[i]; k.first[i] = (int16_t)sh.first[i]; }
    for (int i = 0; i < PATH_MAX_DEPTH && i < pn; i++) k.path[i] = path[i];
    const uint8_t *a = (const uint8_t *)&k, *b = (const uint8_t *)&last_saved;
    unsigned i = 0;
    while (i < sizeof k && a[i] == b[i]) i++;
    if (i == sizeof k) return;
    last_saved = k;
    (void)sysi_state_save(&k, sizeof k);
}
static uint8_t fresh;                            /* switched on: the song it was at shows as soon as the player has it,
                                                    unless a key came first */
#define FRESH_MS 5000u                           /* (a slow card; later it would take the screen from under someone) */
static void state_load(void)
{
    struct kept_state k;
    if (sysi_state_load(&k, sizeof k) != (int32_t)sizeof k || k.magic != STATE_MAGIC) { fresh = ops.lib != 0; return; }
    /* the folder screen keeps its folder and place when the whole path is found again (and was kept: deeper than
       PATH_MAX_DEPTH starts at the root); otherwise it starts at the deepest folder found, at its top */
    int whole = k.depth <= PATH_MAX_DEPTH;
    if (whole) {
        for (int i = 0; i < k.depth; i++) path[i] = k.path[i];
        whole = path_enter(k.depth);
    }
    if (k.scr < UI_SCR_TRACK && (k.scr != UI_SCR_LIB || ops.lib)) sh.scr = k.scr == UI_SCR_MENU && ops.lib ? UI_SCR_LIB : k.scr;
    for (int i = 0; i < UI_SCRS; i++)
        if (i != UI_SCR_FOLDERS || whole) { sh.sel[i] = k.sel[i]; sh.first[i] = k.first[i]; }
    sh.sel[UI_SCR_LIB] = sh.first[UI_SCR_LIB] = 0;   /* (the opened lists aren't kept: its first screen) */
    if (sh.sel[UI_SCR_FOLDERS] >= entries || sh.first[UI_SCR_FOLDERS] > sh.sel[UI_SCR_FOLDERS])   /* the folder changed */
        sh.sel[UI_SCR_FOLDERS] = sh.first[UI_SCR_FOLDERS] = 0;
    sh.dirty = UI_DIRTY_ALL;
    last_saved = k;
    logs("UI: STATE RESTORED");
}

/* ---- events ----------------------------------------------------------------------------------------------------- */
static void refused_end(uint32_t ms)
{
    refused = 0;
    now_from_page();
    ui_shell_event(&sh, UI_EV_STATE, 0, ms);
}
static int wheel_mine;                           /* (what the system last heard from us) */
static void input(uint32_t ms)
{
    struct app_event e;
    while (app_input_get(&e) == 1) {
        fresh = 0;
        if (refused && sys_time_ms() - refused_ms > 500u) refused_end(ms);   /* (not the press that chose it) */
        if (e.key == APP_KEY_WHEEL) {
            if (e.type == APP_IN_TURN && e.detents) {
                ui_shell_event(&sh, UI_EV_WHEEL, e.detents, ms);
                fast_ms = ms; fast_seen = 1;     /* (C-9: lists read as they draw meanwhile) */
            }
            continue;
        }
        if (e.type == APP_IN_REPEAT) { fast_ms = ms; fast_seen = 1; }
        ui_shell_key(&sh, e.key, e.type, ms);    /* (its actions: Settings > Keys) */
    }
}

static void player_news(uint32_t ms)
{
    struct pl_status n = pl;                    /* (filled by app_page_read; the copy keeps the compiler sure of it) */
    if (!plp || !app_page_read(plp, &n, sizeof n)) return;
    int track = n.c_track != pl.c_track || n.c_tags != pl.c_tags;
    int vol = n.c_vol != pl.c_vol;                /* the status bar's volume only (L-9): no cover refresh */
    int state = n.c_state != pl.c_state || n.c_err != pl.c_err || n.open_fail != pl.open_fail;
    int sec = n.pos_ms / 1000u != pl.pos_ms / 1000u;
    /* a card swap, as the player saw it; one that was back before the page could show it, by the count (M-057) */
    int card = (n.state == PL_ST_CARD_OUT) != (pl.state == PL_ST_CARD_OUT) || n.card_swaps != pl.card_swaps;
    int next = n.c_next != pl.c_next;
    int dsp = n.c_dsp != pl.c_dsp;                /* the EQ runs or not, or fewer bands (M-022, L-13) */
    if (vol) vol_past = n.vol_refused != pl.vol_refused;   /* a detent past the limit (L-14) */
    int limit = n.vol_limit != pl.vol_limit;      /* Max volume was set, and may have lowered the volume: only the bar
                                                    changes, an overlay would hide the row being set */
    pl = n;
    if (card) browser_reopen();
    int was = picked();
    now_from_page();
    track |= was && !picked();
    if (track || (card && pl.state != PL_ST_CARD_OUT)) {   /* (a card back: a cover its pull cut short) */
        pic_refresh();
        ui_shell_event(&sh, UI_EV_TRACK, 0, ms);
        ul_track();                              /* (the library's rows: which one plays) */
    }
    if (state || ((dsp || next) && !track)) ui_shell_event(&sh, UI_EV_STATE, 0, ms);   /* (the info line's EQ, the EQ row) */
    if (vol && !track) ui_shell_event(&sh, limit ? UI_EV_STATE : UI_EV_VOLUME, 0, ms);
    if (sec && !track) ui_shell_event(&sh, UI_EV_TICK, 0, ms);
}

static void system_news(uint32_t ms)
{
    struct sys_status n = ss;
    if (!ssp || !app_page_read(ssp, &n, sizeof n)) return;
    int bat = n.c_battery != ss.c_battery;
    if (n.usb != ss.usb && sh.scr == UI_SCR_SETTINGS) sh.dirty = UI_DIRTY_ALL;   /* (Loader mode's row) */
    ss = n;
    if (sh.resume_s != n.resume_in_s) {          /* (the page's fields past an older system's stay 0) */
        sh.resume_s = n.resume_in_s;
        now_from_page();
        ui_shell_event(&sh, UI_EV_STATE, 0, ms);
    }
    now.battery = ss.battery_pct;
    if (bat) ui_shell_event(&sh, UI_EV_BATTERY, 0, ms);
    int open = sh.scr == UI_SCR_SETTINGS && sh.sub == UI_SUB_BT, row = sh.sel[UI_SCR_SETTINGS];
    if (ops.bt && bt_news(&row)) {
        now_from_page();
        ui_shell_event(&sh, UI_EV_STATE, 0, ms);
        if (open) ui_shell_page_row(&sh, row);
    }
}

/* Large text can be drawn (F-5): every metrics-only font of the Large roles has its complete strike in the list (the
   image's font file, D-039). Without it the shell keeps Normal */
static int large_ok(void)
{
    if (!gc_on) return 0;
    for (unsigned t = 0; t < ui_tab->nthemes; t++)   /* (the shared tables' count: MUNIX_APP) */
        for (unsigned st = 0; st < 2; st++) {
            const struct ui_type *ty = &ui_themes[t].type_large[st];
            const struct ui_font *r[6] = { ty->caption, ty->body, ty->label, ty->title, ty->heading, ty->hero };
            for (unsigned k = 0; k < 6; k++)
                if (ui_is_stored(r[k], &r[k]->glyph['a' - 0x20]) && !gc_complete(&gcache, r[k])) return 0;
        }
    return 1;
}

/* the parts this image doesn't have: their rows aren't shown */
static void parts_news(void)
{
    uint32_t can = ssp && SYSI_STATUS_HAS(ss.size, can) ? ss.can : 0u;
    ui_shell_lacks(&sh, (can & SYSI_CAN_EQ ? 0u : UI_SHELL_NO_EQ) | (gc_on ? 0u : UI_SHELL_NO_LARGE));
    ul_no_favs(!(can & SYSI_CAN_FAVS));
    ul_apps((can & SYSI_CAN_APPS) != 0);
    if (can & SYSI_CAN_BT && !ops.bt && bt_init()) { ops.bt = &bt_page_ops; now_from_page(); }
}

/* somebody wants memory: what nothing on the screen needs goes back, the least missed first, until they have enough */
static void mem_spare(int on)
{
    struct sys_mem_info i;
    if (!(mem_asked = sys_mem_info(&i) == SYS_OK && i.wanted)) return;
    if (cov && !cov_run && !(on && (sh.scr == UI_SCR_NOW || sh.scr == UI_SCR_TRACK))) {
        (void)sys_mem_put(cov, sizeof *cov);     /* (decoded again when the song is next shown) */
        cov = 0;
        cov_id = 0;
        if (now.cover) now.cover_ctx = (void *)(uintptr_t)(COV_ID(now.cover_ctx) | COV_WAITS);
        if (!(mem_asked = sys_mem_info(&i) == SYS_OK && i.wanted)) return;
    }
    if (gcache.ring && (!on || !gcache.nrec)) {
        uint8_t *p = gcache.ring;
        uint32_t n = gcache.ring_size;
        gc_lend(&gcache, 0, 0);
        (void)sys_mem_put(p, n);
    }
}

static uint8_t ring_late;                        /* no memory for the glyphs' ring at ring_late_ms: again after MEM_AGAIN_MS */
static uint32_t ring_late_ms;
static void fonts_news(void)                     /* (at start, and when the font set changed) */
{
    static uint8_t said;
    int ok = large_ok();
    if (!ok && !said) { said = 1; logs("UI: NO IMAGE FONT, TITLES IN A BUILT-IN SIZE"); }
    ui_shell_large_ok(&sh, ok && !ring_late);
}
/* the glyphs' ring: a text just drawn needs it (gc.wants), or it was late. Smaller is better than none. 1: draw again */
static int ring_take(void)
{
    int was = ring_late;
    uint8_t *p = 0;
    uint32_t kb = 10;                            /* 8: more than the cache's 128 characters take at 16 px */
    while (!p && kb > 6u) { kb -= 2u; p = sys_mem_get(kb * 1024u, kb == 6u ? SYS_MEM_ASK : 0u); }
    if (p) gc_lend(&gcache, p, kb * 1024u);
    ring_late = !p;
    ring_late_ms = sys_time_ms();
    if (!p && was) return 0;
    fonts_news();
    ui_font_changed();                           /* (the same names, other glyphs) */
    sh.dirty = UI_DIRTY_ALL;
    return 1;
}

int app_main(const struct app_start *st)
{
    if (lease_take()) { logs("UI: NO LEASE"); return 1; }
    gc_on = gc_init(&gcache, 0, 0, 0) == 0;   /* none: boxes */
    if (gc_on) ui_font_set_ext(gc_ext(&gcache));
    plp = pl_status_page();
    ssp = sysi_status_page();
#ifdef UI_BENCH
    if (st->arg_len == 5 && ((const char *)st->arg)[0] == 'b')   /* "bench" */
        bench();
#endif
    struct ui_prefs p;
    prefs_load(&p);
    kept = p;
    vols_probe();                                /* the microSD first, else the internal user volume */
    cur_v = want_v = nvols ? vols[0] : 0;
    if (nvols) (void)vol_root(cur_v);
    vlist = nvols > 1;
    folder_info();
    if (plp) (void)app_page_read(plp, &pl, sizeof pl);
    if (ssp) (void)app_page_read(ssp, &ss, sizeof ss);
    now = (struct ui_now){ 0 };
    now.eq[0] = 5; now.eq[1] = 9; now.eq[2] = 3; now.eq[3] = 7;
    now_from_page();
    now.battery = ss.battery_pct;
    pic_refresh();
    if (ssp && SYSI_STATUS_HAS(ss.size, can) && (ss.can & SYSI_CAN_POWER_OFF)) ops.power_off = p_off;
    if (ssp && SYSI_STATUS_HAS(ss.size, can) && (ss.can & SYSI_CAN_LOADER)) ops.loader = p_loader;
#if THEME_FILES
    if (ui_tab->nthemes == 1) {                  /* one theme: a row to choose it only where themes can come as files */
        struct thm_item it;
        uint32_t gen;
        if (thm_list(0, &it, &gen) == SYS_EINVAL) ops.theme_item = 0;
    }
#endif
    if (ul_init(&lib_ops)) ops.lib = &lib_ops;   /* (its first screen is the home) */
    const char *said = sh.folder_empty;
    ui_shell_init(&sh, &cv, inset, inset_rows, &p, &ops, &now);
    sh.light = light_try;
    sh.folder_empty = said;                      /* (the folder was read before the shell began) */
    sh.eq_note = eq_note;                        /* (the EQ row's note, kept current by now_from_page: L-13) */
    parts_news();
    fonts_news();          /* (Large only while the image's strikes are there: F-5) */
#if THEME_FILES
    if (p.theme_file[0]) (void)theme_use(sh.p.theme_file);   /* (not there: the built-in theme until it is) */
#endif
    state_load();
    if (ops.lib) {                               /* an app has ended: back to where it was opened */
        int row;
        if (ul_apps_back(&row)) { sh.scr = UI_SCR_LIB; fresh = 0; ui_shell_lib_row(&sh, row); }
    }
    ui_scene_init(&scene, &cost);
    logs("UI: RUNNING");
    uint32_t again_ms = 0;
    int was_folders = 0;
    uint32_t on_ms = sys_time_ms();
    for (;;) {
        if (fresh && (now.playing >= 0 || sys_time_ms() - on_ms > FRESH_MS)) {
            fresh = 0;
            if (now.playing >= 0) ui_shell_event(&sh, UI_EV_NOW, 0, sys_time_ms());   /* (from home: to the song) */
        }
        /* with the screen off nothing is drawn: the shell keeps what changed, and the first pass after the screen
           comes back draws it (the panel kept its picture meanwhile) */
        int on = !ssp || ss.screen_on;
        if (!on) ui_shell_dim_end(&sh);
        if (!on && held) {                       /* the frame buffer's memory is free for others meanwhile */
            (void)app_gfx_sync(&lease);
            (void)app_gfx_release();
            held = 0;
        }
        if (on && !held && !lease_take()) sh.dirty = UI_DIRTY_ALL;    /* (not to be had yet: APP_EV_LEASE comes, or the next pass) */
        if (on && held) {
            (void)app_gfx_sync(&lease);
            draw_lazy = !draw_skip && !(fast_seen && sys_time_ms() - fast_ms < FAST_MS);
            draw_skip = 0;
            draw_lo = 0x7fffffff;
            draw_hi = -1;
            ui_shell_draw_scene(&sh, &scene);
            if (gcache.wants && !ring_late && ring_take()) ui_shell_draw_scene(&sh, &scene);   /* (nothing was sent yet) */
            draw_lazy = 0;
            (void)flush_rects();
        }
        if (fill_page()) {                       /* the rows the frame left empty (C-9): that frame again first, */
            sh.dirty = UI_DIRTY_ALL;             /* before the keys that came during the read */
            continue;
        }
        if (ui_shell_scrolls(&sh) != wheel_mine) {   /* the wheel is ours only while it scrolls something */
            wheel_mine = !wheel_mine;
            (void)app_input_wheel(wheel_mine);
        }
        state_save();
        if (sh.scr != UI_SCR_TRACK) fav_known = 0;   /* (asked again when the track menu opens) */
        if (ops.lib) ul_seen(sh.sel[UI_SCR_LIB]);   /* (drawn above: found again when the lists change) */
        uint32_t wait = SYS_FOREVER;
        /* the cover, a slice a pass: only on the song and its options */
        int cover = cover_due() && (sh.scr == UI_SCR_NOW || sh.scr == UI_SCR_TRACK) && (!ssp || ss.screen_on);
        if (!cover) {
            cover_drop();
        } else {
            uint32_t late = cov_late ? sys_time_ms() - cov_late_ms : MEM_AGAIN_MS;
            if (late >= MEM_AGAIN_MS) { cover_step(); late = 0; }
            cover = !cov_late && (cover_due() || sh.dirty);
            if (cov_late) wait = MEM_AGAIN_MS - late;
        }
        if (mem_asked) mem_spare(!ssp || ss.screen_on);
        /* sleep until news, or the next second of the play position */
        if (pl.state == PL_ST_PLAYING && (!ssp || ss.screen_on) && wait > 1000u - pl.pos_ms % 1000u + 5u)
            wait = 1000u - pl.pos_ms % 1000u + 5u;
        /* the folder screen: the volumes looked at again each second (an empty one: no card yet) */
        int folders = sh.scr == UI_SCR_FOLDERS && (!ssp || ss.screen_on);
        if (sh.scr == UI_SCR_FOLDERS && !was_folders && bad_folder) again_n = AGAIN_BAD;   /* (the screen opened again) */
        was_folders = sh.scr == UI_SCR_FOLDERS;
        int themes = sh.scr == UI_SCR_SETTINGS && sh.sub == UI_SUB_THEME && (!ssp || ss.screen_on);
        int about = sh.scr == UI_SCR_SETTINGS && sh.sub == UI_SUB_ABOUT && (!ssp || ss.screen_on);
        if ((folders || about || themes) && wait > 1000u) wait = 1000u;   /* (About: its uptime each second) */
        int reading = lib_on() && (!ssp || ss.screen_on) && ul_reading(sh.scr == UI_SCR_SETTINGS);
        if (reading && wait > 500u) wait = 500u;     /* (its progress comes without an event) */
        if (reading && !sh.dirty) {
            uint32_t t = ui_shell_waits(&sh, sys_time_ms());
            if (t < wait) wait = t;
        }
        int finds = ops.lib ? ul_find_step(lib_on() && (!ssp || ss.screen_on)) : UL_FIND_DONE;
        if (finds == UL_FIND_NEWS) { sh.dirty = UI_DIRTY_ALL; wait = 0; }       /* (a key in between comes first) */
        else if (finds == UL_FIND_LATE && wait > MEM_AGAIN_MS) wait = MEM_AGAIN_MS;
        uint32_t st = ui_shell_time(&sh, sys_time_ms());           /* the volume overlay's end (L-9) */
        if (st < wait) wait = st + 1u;
        if (idle == 1 && pl.state != PL_ST_FAILED) {     /* (L-16's message, when its time comes) */
            uint32_t d = sys_time_ms() - idle_ms;
            if (d >= IDLE_MSG_MS) {
                idle = 2;
                now_from_page();
                ui_shell_event(&sh, UI_EV_STATE, 0, sys_time_ms());
                continue;
            }
            if (IDLE_MSG_MS - d < wait) wait = IDLE_MSG_MS - d;
        }
        if (gc_on && (!ssp || ss.screen_on) && gc_again(&gcache, sys_time_ms(), &wait)) {   /* (M-069) */
            ui_font_changed();
            sh.dirty = UI_DIRTY_ALL;
            continue;
        }
        if (ring_late && (!ssp || ss.screen_on)) {
            if (sys_time_ms() - ring_late_ms >= MEM_AGAIN_MS && ring_take()) continue;
            if (wait > MEM_AGAIN_MS) wait = MEM_AGAIN_MS;
        }
        if (picked()) {                          /* (never begun: the page as the player has it) */
            uint32_t d = sys_time_ms() - pick.ms;
            if (d > NOW_CHOSEN_MS) {
                now_from_page();
                pic_refresh();
                ui_shell_event(&sh, UI_EV_TRACK, 0, sys_time_ms());
                continue;
            }
            if (NOW_CHOSEN_MS - d < wait) wait = NOW_CHOSEN_MS - d + 1u;
        }
        if (refused) {
            uint32_t d = sys_time_ms() - refused_ms;
            if (d >= REFUSED_MS) { refused_end(sys_time_ms()); continue; }
            if (REFUSED_MS - d < wait) wait = REFUSED_MS - d;
        }
        if (cover) wait = 0;                     /* (more of the cover: only a look at what came) */
        uint32_t got = 0;
        (void)sys_wait(APP_EV_INPUT | APP_EV_PLAYER | APP_EV_SYSTEM | APP_EV_LEASE | APP_EV_LIBRARY | APP_EV_MEMORY, wait, &got);
        uint32_t ms = sys_time_ms();
        if (got & APP_EV_LEASE) {               /* the system took the screen back, or has it for us again */
            held = 0;
            got |= APP_EV_SYSTEM;                /* (whether the screen is on) */
        }
        if (got & APP_EV_MEMORY) mem_asked = 1;
        if (got & APP_EV_INPUT) input(ms);
        if (ops.lib && ul_leaving()) { state_save(); return 0; }   /* (an app was opened: the system starts us again after it) */
        (void)ui_shell_time(&sh, ms);
        if (ms - gc_seen_ms >= 1000u) {          /* a new font set (a card swap): the cache starts over */
            gc_seen_ms = ms;
            if (!gc_on) {
                gc_on = gc_init(&gcache, 0, 0, 0) == 0;
                if (gc_on) { ui_font_set_ext(gc_ext(&gcache)); parts_news(); sh.dirty = UI_DIRTY_ALL; }
                fonts_news();
            } else if (gc_check(&gcache)) {
                ui_font_changed();               /* (the scene starts over: the same names, other glyphs) */
                sh.dirty = UI_DIRTY_ALL;
                fonts_news();
            }
        }
        player_news(ms);
        if (sh.scr == UI_SCR_SETTINGS && sh.sub == UI_SUB_ABOUT) {   /* About: its values as they are now */
            got |= APP_EV_SYSTEM;
            sh.dirty = UI_DIRTY_ALL;
        }
        if (got & APP_EV_SYSTEM) system_news(ms);
        if (ops.lib && (lib_on() || (got & APP_EV_LIBRARY))) {
            int row = 0, r = ul_news(&row);
            if (r == 2) ui_shell_lib_row(&sh, row);
            else if (r && lib_on()) sh.dirty = UI_DIRTY_ALL;
        }
        if (themes && vols_changed()) { browser_reopen(); sh.dirty = UI_DIRTY_ALL; }   /* (a card came or went) */
        if (folders && sh.scr == UI_SCR_FOLDERS) {
            if (vols_changed()) {
                bad_folder = 0;
                browser_reopen();
            } else if (entries == 0 && !vlist && again_n && ms - again_ms >= 1000u) {
                again_ms = ms;
                uint8_t left = again_n;
                browser_reopen();                /* (by way of the root, which can be read: the count is kept here) */
                if (bad_folder && left != AGAIN_ALWAYS) again_n = (uint8_t)(left - 1u);
            }
        }
    }
}
