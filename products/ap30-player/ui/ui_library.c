/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Library screens' data: ui_library.h. */
#include "ui_library.h"
#include "munix/svc_library.h"
#include "munix/svc_apps.h"
#include "munix/sys.h"

#define LEVELS 4                                 /* lists open at most: genres, a genre, its artist, an album */
struct level {
    struct lib_list l;
    uint32_t id[2];                              /* the identity it was opened from (none: a list of the first screen) */
    uint32_t len;
    uint32_t row;                                /* the row it was opened from, in the list above */
    uint32_t songs;                              /* the songs of what it was opened from: its "All songs" row */
    char title[64];
};
static struct level lv[LEVELS];
static int n_lv;                                 /* 0: the first screen */
static struct { struct lib_row row[LIB_ROWS]; uint32_t letter[LIB_LETTERS_N]; } mem;    /* the rows win_first.. (win_n of them) and the letters on show */
static uint32_t win_first, win_n;
static uint8_t lent;                             /* the rows' memory is the folders' */
_Static_assert(sizeof mem.row >= UL_LEND, "the folders' window fits");
void *ul_lend(int take)
{
    if (take) { lent = 1; win_n = 0; }
    return lent ? mem.row : 0;
}
static int letters_n;                            /* -1: not read for this list yet */
static int known;                                /* the open list was read since it was opened or changed */
static const volatile struct lib_status *page;
static struct lib_status st;
static int vol, stale;                           /* stale: a request found the lists changed */
static uint32_t seen_id[2];                      /* the selected row's identity */
static int seen_row;
static char m1[48];                              /* a line put together: for the home's message or a chosen app's help, never both on show */

static void cat(char *d, unsigned n, const char *s)      /* whole characters only */
{
    unsigned k = 0;
    while (d[k]) k++;
    while (*s) {
        unsigned l = 1;
        while ((s[l] & 0xC0) == 0x80) l++;
        if (k + l >= n) break;
        while (l--) d[k++] = *s++;
    }
    d[k] = 0;
}
static void cat_n(char *d, unsigned n, uint32_t v)       /* 5204 -> "5,204" */
{
    char t[16];
    unsigned k = sizeof t, i = 0;
    t[--k] = 0;
    do {
        if (i && i % 3u == 0) t[--k] = ',';
        t[--k] = (char)('0' + v % 10u);
        v /= 10u;
        i++;
    } while (v);
    cat(d, n, t + k);
}
static void cat_year(char *d, unsigned n, uint32_t y)
{
    char t[6];
    unsigned k = sizeof t;
    t[--k] = 0;
    do { t[--k] = (char)('0' + y % 10u); y /= 10u; } while (y && k);
    cat(d, n, t + k);
}

/* ---- the open list ---------------------------------------------------------------------------------------------- */
static struct level *top(void) { return &lv[n_lv - 1]; }
/* "All songs" stands above an artist's albums and a genre's artists */
#define NOT_NOW (LIB_F_MISSING | LIB_F_CANT)      /* a song listed that can't be played now */
#define L_APPS 0xF0u                             /* struct lib_list list: the apps, a list of our own */
#define L_FIND 0xF1u                             /* likewise: what the search found */
static int in_find(void) { return n_lv && top()->l.list == L_FIND; }
static const struct lib_row *find_row(uint32_t i);
static void find_again(void);
static int in_apps(void) { return n_lv && top()->l.list == L_APPS; }
static uint8_t no_favs;
void ul_no_favs(int none) { no_favs = none != 0; }
static int favs(void) { return !no_favs && st.c_favs; }  /* (0: the service has no list of them) */
/* rows above the service's: "All songs", and Favourites above the playlists */
static int has_all(const struct level *v)
{
    return v->l.list == LIB_L_ARTIST_ALBUMS || v->l.list == LIB_L_GENRE_ARTISTS || (v->l.list == LIB_L_PLAYLISTS && favs());
}
static uint16_t gen_of(unsigned list, unsigned v) { return list == LIB_L_FAVS ? st.c_favs : st.vol[v].c_lists; }
static void drop(void) { win_n = 0; letters_n = -1; known = 0; }

/* rows into the window so that row i is in it. A list screen shows up to 10 rows, asked for from the top one down: one
   row further down keeps the 10 above it, one further up starts just before it, so scrolling reads every third row */
static int load(uint32_t i)
{
    struct level *v = top();
    if (v->l.list == L_APPS || v->l.list == L_FIND) return 0;
    if (i >= win_first && i < win_first + win_n) return 1;
    if (v->l.list == LIB_L_PLAYLISTS && !st.vol[vol].playlists) {    /* (without any the service has no such list) */
        v->len = 0;
        known = 1;
        return 0;
    }
    uint32_t f = i, len = 0;
    if (win_n && i == win_first + win_n && i >= LIB_ROWS - 2u) f = i - (LIB_ROWS - 2u);
    else if (win_n && i < win_first && i + 3u > win_first) f = i > 2u ? i - 2u : 0;
    lent = 0;
    int32_t n = lib_rows(&v->l, f, LIB_ROWS, mem.row, &len);
    if (n < 0) {
        win_n = 0;
        if (n == SYS_ESTATE) stale = 1;
        return 0;
    }
    win_first = f;
    win_n = (uint32_t)n;
    v->len = len;
    known = 1;
    return i < f + win_n;
}
static const struct lib_row *row_at(uint32_t i) { return in_find() ? find_row(i) : load(i) ? &mem.row[i - win_first] : 0; }

static const char *text_of(const struct lib_row *r)
{
    if (r->flags & LIB_F_VARIOUS) return "Various artists";
    if (!(r->flags & LIB_F_UNKNOWN)) return r->text;
    return r->kind == LIB_R_ALBUM ? "Unknown album" : r->kind == LIB_R_GENRE ? "Unknown genre" : "Unknown artist";
}

enum { R_ARTISTS, R_ALBUMS, R_SONGS, R_GENRES, R_LISTS, R_FOLDERS, R_AGAIN, R_APPS, R_SETTINGS, R_N };
static int root_at(int r);
static int left;                                 /* how many lists were open when the home was asked for, still as they were */
static int enter(unsigned list, uint32_t a, uint32_t b, const uint32_t *id, uint32_t row, uint32_t songs, const char *title)
{
    if (n_lv == LEVELS) return 0;
    left = 0;
    struct level *v = &lv[n_lv];
    *v = (struct level){ .l = { (uint8_t)list, (uint8_t)(list == LIB_L_FAVS ? 0 : vol), gen_of(list, (unsigned)vol), a, b },
                         .id = { id ? id[0] : 0, id ? id[1] : 0 }, .row = row, .songs = songs };
    cat(v->title, sizeof v->title, title);
    n_lv++;
    drop();
    (void)load(0);                               /* (its length) */
    return 1;
}

/* ---- the apps on the card and the internal volume (munix/svc_apps.h) ---------------------------------------------- */
#define APPS_BYTES (APPS_MAX * (unsigned)sizeof(struct app_item))
static struct app_item *app;                     /* APPS_MAX of them, borrowed while the list is open; NULL: no room for them */
static struct app_item app_end;                  /* the one that ended last, while app_ended says how */
static uint8_t can_apps, app_ended, app_unsafe, app_go;
static uint8_t info;                             /* what an app uses is open beside the list: 1 + its row */
static uint32_t app_n, app_cut, app_unread;     /* the apps in the list; more than fit; bit v: volume v not read to its end */
void ul_apps(int can) { can_apps = can != 0; }
int ul_leaving(void) { return app_go; }
static void apps_drop(void)
{
    info = 0;
    if (app) (void)sys_mem_put(app, APPS_BYTES);
    app = 0;
    app_ended = 0;
}
static int app_same(const struct app_item *a, const struct app_item *b) { return a->vol == b->vol && a->cluster == b->cluster && a->size == b->size; }
/* those that run first, each part by name */
static int app_after(const struct app_item *a, const struct app_item *b)
{
    if (!a->why != !b->why) return a->why != 0;
    for (unsigned i = 0; i < sizeof a->name; i++) {
        int x = a->name[i], y = b->name[i];
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y || !x) return x > y;
    }
    return 0;
}
/* the list anew; returns the row of the app at (NULL: none) in it, else row, kept in the list */
static int apps_read(const struct app_item *at, int row)
{
    struct app_item was = { 0 };
    info = 0;
    if (at) was = *at;                           /* (it may lie in the list) */
    if (!app) app = sys_mem_get(APPS_BYTES, SYS_MEM_ASK);
    app_unread = app_cut = 0;
    int32_t n = app ? apps_list(app, APPS_MAX, &app_cut, &app_unread) : 0;
    if (n == SYS_ESTATE) n = apps_list(app, APPS_MAX, &app_cut, &app_unread);
    if (n < 0) { n = 0; app_unread = 1; }
    for (int i = 1; i < n; i++) {
        struct app_item t = app[i];
        int k = i;
        for (; k && app_after(&app[k - 1], &t); k--) app[k] = app[k - 1];
        app[k] = t;
    }
    app_n = (uint32_t)n;
    if (n && (app_unread || app_cut)) n++;       /* (a last row says that some may be missing) */
    top()->len = (uint32_t)n;
    known = 1;
    for (int i = 0; at && i < (int)app_n; i++) if (app_same(&app[i], &was)) return i;
    return row < n ? row : n ? n - 1 : 0;
}
static int apps_enter(int row)
{
    left = 0;
    n_lv = 1;
    lv[0] = (struct level){ .l = { .list = L_APPS }, .row = (uint32_t)row };
    cat(lv[0].title, sizeof lv[0].title, "Apps");
    drop();
    (void)apps_read(0, 0);
    return 1;
}
/* what an app uses, and where it is: always the same rows, so that apps can be compared. Only for apps that can be opened: those get
   the screen and the keys at most, and one that asks for anything else isn't opened (APP_WHY_ASKS), so the rest is a No for all */
enum { I_FILES, I_SCREEN, I_MUSIC, I_SETTINGS, I_PLACE, I_VERSION, I_N };
static void kb(char *t, unsigned n, uint32_t bytes)
{
    cat_year(t, n, (bytes + 1023u) / 1024u);
    cat(t, n, " KB");
}
static void info_item(int i, char *l, unsigned ls, char *v, unsigned vs)
{
    static const char row[I_N][2][10] = { { "Files", "None" }, { "Screen", "Yes" }, { "Music", "No" }, { "Settings", "No" },
                                          { "Stored on", "Card" }, { "Version", "" } };
    const struct app_item *a = &app[info - 1];
    if (i >= I_N) return;
    if (i == I_VERSION) {                        /* (without a valid version, its size stands in the row) */
        cat(l, ls, a->version[0] ? row[i][0] : "Size");
        if (a->version[0]) cat(v, vs, a->version);
        else kb(v, vs, a->size);
        return;
    }
    cat(l, ls, row[i][0]);
    cat(v, vs, i == I_PLACE && a->vol ? "Player" : i == I_SCREEN && !(a->perms & MAPP_P_DISPLAY) ? "No"
                   : i == I_FILES && a->perms & MAPP_P_DATA ? "Its own" : row[i][1]);
}
static void info_help(int i, const char *t[2])
{
    static const char *const say[I_N][2] = {
        [I_FILES] = { "It can't see any of your files.", "" },
        [I_SCREEN] = { "", "" },
        [I_MUSIC] = { "It can't play, stop or change", "your music." },
        [I_SETTINGS] = { "It can't change the settings.", "" },
        [I_PLACE] = { "Copy or delete it", "with a computer." },
        [I_VERSION] = { m1, "" },
    };
    t[0] = say[i][0];
    t[1] = say[i][1];
    if (i == I_SCREEN) {
        int shows = app[info - 1].perms & MAPP_P_DISPLAY, keys = app[info - 1].perms & MAPP_P_INPUT;
        t[0] = shows ? keys ? "It has the whole screen, and" : "It has the whole screen." : keys ? "It shows nothing, but it gets" : "It shows nothing.";
        if (keys) t[1] = "the keys while it runs.";
    }
    if (i == I_FILES && app[info - 1].perms & MAPP_P_DATA) {
        t[0] = "It sees only what it saved itself,";
        t[1] = "up to 4 KB on your card.";
    }
    if (i != I_VERSION) return;
    m1[0] = 0;
    cat(m1, sizeof m1, "The app takes up ");
    kb(m1, sizeof m1, app[info - 1].size);
    cat(m1, sizeof m1, ".");
    if (app[info - 1].version[8]) {              /* more than the row has room for: whole, above it */
        t[0] = app[info - 1].version;
        t[1] = m1;
    }
}
/* ui_lib_ops side */
static int l_side(void *c, int i, int go, const char **name)
{
    (void)c;
    if (!in_apps() || !app || i < 0 || i >= (int)app_n) return 0;
    if (go) {
        if (app[i].why) return 0;
        if (go > 1) info = (uint8_t)(i + 1);
    } else {
        if (!info) return 0;
        *name = app[i].name;
    }
    return 1 + (i == info - 1);
}
static void app_item(int i, struct ui_item *it, char *l, unsigned ls, char *val, unsigned vs)
{
    static const char *const why[] = { "", "Can't read", "Not an app", "Incomplete", "Not yet", "Other version", "Too big", "Not allowed", "Unprotected" };
    if (!app || i >= (int)top()->len + I_N) return;
    if (info) { info_item(i, l, ls, val, vs); return; }
    if (i >= (int)app_n) { cat(l, ls, "Some may be missing"); it->enabled = 0; return; }
    cat(l, ls, app[i].name);
    if (!app[i].why) return;
    it->enabled = 0;
    cat(val, vs, why[app[i].why < sizeof why / sizeof why[0] ? app[i].why : APP_WHY_KIND]);
}
static int l_help(void *c, int i, const char *t[2])
{
    static const char again[] = "Copy it to the card again.";
    static const char *const why[][2] = {
        [APP_WHY_OK] = { "Can't see any of your files.", "Function brings you back here." },
        [APP_WHY_READ] = { "The card can't read this file.", again },
        [APP_WHY_NOT_APP] = { "There is no app in this file.", "" },
        [APP_WHY_CUT] = { "A part of this file is missing.", again },
        [APP_WHY_KIND] = { "This player can't run apps", "of this kind yet." },
        [APP_WHY_NEWER] = { "It was made for another", "version of MUNIX." },
        [APP_WHY_BIG] = { "It needs more memory", "than this player has." },
        [APP_WHY_ASKS] = { "It asks for more than apps", "from a card may use." },
        [APP_WHY_BARE] = { "The player isn't protected from", "this app, so it can't run here." },
        [APP_WHY_UNSAFE] = { "This app didn't pass the safety", "check, so it can't run here." },
    };
    (void)c;
    if (!in_apps() || !app || !top()->len || i < 0) return 0;
    if (info && i < I_N) { info_help(i, t); return 1; }
    if (i >= (int)top()->len) return 0;
    if (i >= (int)app_n) {
        t[0] = app_unread ? "Not all files could be read." : "The list ends after 64 apps.";
        t[1] = app_unread ? "Go back and try again." : "Remove some to see the others.";
        return 1;
    }
    const struct app_item *a = &app[i];
    int ended = app_ended >= APPS_END_CRASHED && app_same(a, &app_end);
    unsigned y = ended && app_unsafe ? APP_WHY_UNSAFE : a->why;
    m1[0] = 0;
    cat(m1, sizeof m1, a->name);
    if (ended && !app_unsafe) {
        int crash = app_ended == APPS_END_CRASHED;
        cat(m1, sizeof m1, crash ? " had to be stopped." : " couldn't be started.");
        t[0] = m1;
        t[1] = crash ? "It failed or didn't answer." : again;
        return 1;
    }
    if (y >= sizeof why / sizeof why[0]) y = APP_WHY_KIND;       /* (a reason this page doesn't know) */
    t[0] = y == APP_WHY_OK && a->perms & MAPP_P_DATA ? "Sees only what it saves on the card." : why[y][0];
    t[1] = why[y][1];
    return 1;
}
/* no volume of the card (LIB_ST_NONE): there is none, or what is the matter with the one that is in; put: what to do with none */
static __attribute__((noinline)) int no_card(const struct lib_vol *v, const char *t[3], const char *put)
{
    const char *a = "No card.", *c = 0;
    if (v->on_card) {
        a = "One moment";                        /* (not sure yet) */
        put = "";
        if (v->problem == LIB_P_SILENT) { a = "The card doesn't answer."; put = "Take it out and back in."; }
        if (v->problem == LIB_P_UNKNOWN) { a = "Can't read this card."; put = "Damaged or from another device."; c = "Nothing on it was changed."; }
    }
    t[0] = a;
    t[1] = put;
    t[2] = c;
    return 1;
}
static int apps_msg(const char *t[3])
{
    if (top()->len) return 0;
    t[0] = "No apps yet";
    t[1] = "Search online for \xe2\x80\x9cMUNIX apps\xe2\x80\x9d";
    t[2] = "and copy the files onto your card.";
    if (!app) { t[0] = "Not enough memory just now."; t[1] = "Go back and try again."; t[2] = 0; }
    else if (st.vol[0].state == LIB_ST_USB) { t[0] = "Connected to a computer."; t[1] = "Unplug the cable to see your apps."; t[2] = 0; }
    else if (st.vol[0].state == LIB_ST_NONE) return no_card(&st.vol[0], t, "Put one in to use its apps.");
    else if (app_unread) { t[0] = "No apps found."; t[1] = "Not all files could be read."; t[2] = "Go back and try again."; }
    return 1;
}
static int app_open(int i)
{
    if (info) i = info - 1;
    if (!app || i >= (int)app_n || app[i].why) return 0;
    if (apps_open(&app[i]) == APP_OK) { app_go = 1; return 0; }
    stale = 1;                                   /* (the card changed: the list is read again) */
    return 0;
}
int ul_apps_back(int *row)
{
    int32_t code = 0, end = can_apps ? apps_last(&app_end, &code) : 0;
    if (end <= APPS_END_NONE) return 0;
    (void)apps_enter(root_at(R_APPS));
    app_ended = (uint8_t)end;
    app_unsafe = end == APPS_END_NOT_STARTED && code == APP_WHY_UNSAFE;      /* (any other number is not for the screen) */
    *row = apps_read(&app_end, 0);
    return 1;
}

/* ---- search: the text typed, and the first FIND_ROWS songs, artists and albums with it in their name ---------------- */
#define FIND_ROWS 48u                            /* (more than anyone looks through: another letter is quicker) */
#define FIND_STEP 3u                             /* asked for at once: a screenful of the letters' (a key waits for no more) */
static struct lib_row *found;                    /* borrowed while the list shows; NULL: not now */
static struct { struct lib_search q; uint8_t run, more, n, old, top; } fi;    /* run: 1 looks for artists and albums with a word that
                                                    begins with the text, 2 for such songs, 3 and 4 for the others that have
                                                    it, 0 done; more: than fit; old: rows of the last text, shown until this
                                                    one's are there; top: where this run ends (find_top) */
static int ready(int v);
static void find_len(void) { top()->len = (fi.n > fi.old ? fi.n : fi.old) + (uint32_t)(!fi.run && fi.more); }
/* artists and albums take half of the room there is, and leave the rest for the songs */
static void find_top(void) { fi.top = (uint8_t)(fi.run & 1u ? (fi.n + FIND_ROWS + 1u) / 2u : FIND_ROWS); }
static void find_again(void)
{
    if (fi.old < fi.n) fi.old = fi.n;
    fi.q.at = fi.n = fi.more = 0;
    fi.q.gen = top()->l.gen;
    fi.q.volume = top()->l.volume;
    fi.run = fi.q.text[0] != 0;
    if (!fi.run) fi.old = 0;
    find_top();
    find_len();
}
static const struct lib_row *find_row(uint32_t i)
{
    return found && i < (fi.n > fi.old ? fi.n : fi.old) && (found[i].id[0] | found[i].id[1]) ? &found[i] : 0;
}
int ul_find_step(int on)
{
    if (!on || !in_find()) {                     /* (its memory goes back; looked for again when the list shows) */
        if (!found) return UL_FIND_DONE;
        (void)sys_mem_put(found, (FIND_ROWS + 1u) * (uint32_t)sizeof *found);
        found = 0;
        if (in_find()) find_again();
        return UL_FIND_DONE;
    }
    if (!fi.run) return UL_FIND_DONE;
    if (!found) {
        found = sys_mem_get((FIND_ROWS + 1u) * (uint32_t)sizeof *found, SYS_MEM_ASK);
        if (!found) return UL_FIND_LATE;
        for (unsigned i = 0; i <= FIND_ROWS; i++) found[i] = (struct lib_row){ 0 };
    }
    uint32_t room = fi.top - fi.n + 1u, at = LIB_NOROW;     /* (one more than fits: then there are more) */
    fi.q.kinds = (fi.run & 1u ? LIB_S_ARTISTS | LIB_S_ALBUMS : LIB_S_SONGS) | (fi.run < 3 ? LIB_S_BEGINS : LIB_S_WITHIN);
    int32_t n = lib_search_rows(&fi.q, room < FIND_STEP ? room : FIND_STEP, found + fi.n, &at);
    if (n == SYS_ESTATE) stale = 1;
    if (n < 0) { fi.run = 0; n = 0; }
    fi.n = (uint8_t)(fi.n + n);
    fi.q.at = at;
    if (fi.n > fi.top) { fi.n = fi.top; fi.more = 1; at = LIB_NOROW; }
    if (fi.run && at == LIB_NOROW) {
        fi.run = (uint8_t)((fi.run + 1u) % 5u);
        if (fi.run == 3 && fi.more) fi.run = 4;  /* (artists or albums that begin with it had no room: no others either) */
        fi.q.at = 0;
        find_top();
    }
    if (fi.n == FIND_ROWS && fi.more) fi.run = 0;
    if (!fi.run) fi.old = 0;
    find_len();
    return UL_FIND_NEWS;
}
static void find_title(void)
{
    top()->title[0] = 0;
    cat(top()->title, sizeof top()->title, fi.q.text[0] ? "Search: " : "Search");
    cat(top()->title, sizeof top()->title, fi.q.text);
}
static int8_t can;                               /* the image has it: 0 not asked yet, 1 yes, -1 no */
static int l_find(void *c, unsigned op, int row, const char **text)
{
    unsigned k = 0;
    (void)c;
    *text = fi.q.text;
    if (op == UI_FIND_SHOWS) return in_find() ? fi.run || fi.more || !fi.q.text[0] ? 1 : 2 : 0;
    if (op == UI_FIND_CAN || op == UI_FIND_OPEN) {
        if (n_lv || vol || !ready(vol)) return 0;   /* (the service searches the card's lists only) */
        if (!can) {                              /* (of lists that don't exist: nothing is read) */
            struct lib_row r;
            uint32_t at;
            fi.q = (struct lib_search){ .text = "a", .gen = (uint16_t)(st.vol[vol].c_lists + 1u), .volume = (uint8_t)vol, .kinds = LIB_S_SONGS };
            can = lib_search_rows(&fi.q, 1, &r, &at) == SYS_EINVAL ? -1 : 1;
        }
        if (can < 0 || op == UI_FIND_CAN) return can > 0;
        fi.q.text[0] = 0;
        fi.n = fi.old = 0;
        left = 0;
        n_lv = 1;
        lv[0] = (struct level){ .l = { L_FIND, (uint8_t)vol, st.vol[vol].c_lists, 0, 0 }, .row = (uint32_t)row };
        drop();
    } else {
        while (fi.q.text[k]) k++;
        if (op == UI_FIND_ERASE) {
            if (!k) return 0;
            while (k && (fi.q.text[--k] & 0xC0) == 0x80) { }
            fi.q.text[k] = 0;
        } else {
            char b[4] = { (char)op, 0, 0, 0 };
            if (op == ' ' && (!k || fi.q.text[k - 1] == ' ')) return 1;
            if (op >= 0x800u) { b[0] = (char)(0xE0u | op >> 12); b[1] = (char)(0x80u | (op >> 6 & 63u)); b[2] = (char)(0x80u | (op & 63u)); }
            cat(fi.q.text, sizeof fi.q.text, b);
        }
    }
    known = 1;
    find_title();
    find_again();
    return 1;
}
static void find_item(int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    const struct lib_row *r = find_row((uint32_t)i);
    if (!r) {
        it->enabled = 0;
        if (!fi.run && fi.more && i + 1 == (int)top()->len) cat(l, ls, "More with another letter");
        return;
    }
    cat(l, ls, text_of(r));
    if (r->kind != LIB_R_SONG) { cat(v, vs, r->kind == LIB_R_ALBUM ? "Album" : "Artist"); return; }
    it->icon = r->flags & LIB_F_PLAYING ? UI_ICON_PLAY : UI_ICON_NOTE;
    if (r->flags & NOT_NOW) { it->enabled = 0; cat(v, vs, r->flags & LIB_F_MISSING ? "Not found" : "Can't play"); return; }
    cat(v, vs, r->text2);
    it->enabled |= UI_ITEM_YIELD;
}

/* ---- the first screen: the player's home ------------------------------------------------------------------------- */
static const char *const root_name[R_N] = { "Artists", "Albums", "Songs", "Genres", "Playlists", "Folders", "Try again", "Apps", "Settings" };
static const uint8_t root_list[R_FOLDERS] = { LIB_L_ARTISTS, LIB_L_ALBUMS, LIB_L_SONGS, LIB_L_GENRES, LIB_L_PLAYLISTS };
static int seen_root;                            /* R_*: the row selected there */
static uint8_t asked;                            /* a new reading was asked for and the service hasn't begun (it may wait for
                                                    memory): shown as begun from the key on */
static int ready(int v) { return st.vol[v].state == LIB_ST_READY; }
static int root_has(int r)
{
    const struct lib_vol *v = &st.vol[vol];
    if (r == R_LISTS) return ready(vol) && (favs() || v->playlists);
    if (r < R_FOLDERS) return ready(vol);
    if (r == R_APPS) return can_apps;
    if (r == R_AGAIN)                            /* (not where asking again changes nothing) */
        return v->state == LIB_ST_FAILED && v->problem != LIB_P_HOME && v->problem != LIB_P_DAMAGED &&
               (v->problem != LIB_P_EJECT || v->on_card) && !asked;
    return 1;                                    /* (Folders: the lists have one volume's music, the folders both's) */
}
static int root_row(int i)                       /* the i-th row that is there: R_*, -1 past the last */
{
    for (int r = 0; r < R_N; r++)
        if (root_has(r) && i-- == 0) return r;
    return -1;
}
static int root_at(int r)                        /* the place of R_* r; the first row when it isn't there */
{
    int i = 0;
    for (int k = 0; k < r; k++) i += root_has(k);
    return root_has(r) ? i : 0;
}
/* every song is read, its place in the lists is being worked out: some time with many songs, and no count moves */
#define SORTING(v) ((v)->to_read && (v)->read == (v)->to_read)
static void ask(void) { if (lib_update((uint32_t)vol) == APP_OK) asked = 1; }

static void root_item(int i, struct ui_item *it, char *l, unsigned ls, char *val, unsigned vs)
{
    const struct lib_vol *v = &st.vol[vol];
    const uint32_t n[R_FOLDERS] = { v->artists, v->albums, v->songs, v->genres, v->playlists + (uint32_t)favs() };
    int r = root_row(i);
    if (r < 0) return;
    cat(l, ls, root_name[r]);
    if (r < R_FOLDERS) {
        cat_n(val, vs, n[r]);
    } else if (r == R_FOLDERS && ready(vol) && v->left_out) {    /* (songs that didn't fit in the lists) */
        cat_n(val, vs, v->left_out);
        cat(val, vs, " more");
    } else if (r == R_AGAIN) {
        it->enabled |= UI_ITEM_DOES;
    }
}
/* Settings' row "Read the card again": how far a reading is, or why the last one failed; go: asks for one */
static int l_again(void *c, int go, char *val, unsigned vs)
{
    const struct lib_vol *v = &st.vol[vol];
    (void)c;
    int can = (v->state == LIB_ST_READY || v->state == LIB_ST_EMPTY || v->state == LIB_ST_FAILED) && !v->busy && !asked;
    if (go) {
        if (can) ask();
        return can;
    }
    if (!vs) return can;
    if (v->state == LIB_ST_NONE) cat(val, vs, !v->on_card ? "No card" : v->problem == LIB_P_SILENT ? "No answer" : v->problem == LIB_P_UNKNOWN ? "Can't read" : "One moment");
    else if (can && v->problem && v->problem != LIB_P_LEFT_OUT)
        cat(val, vs, v->problem == LIB_P_ROOM || v->problem == LIB_P_PIECES ? "Storage full" : "Failed");
    else if (asked) cat(val, vs, "Starting");
    else if (v->busy == LIB_B_PAUSE) cat(val, vs, "When paused");
    else if (v->busy == LIB_B_CABLE || v->state == LIB_ST_USB) cat(val, vs, "When unplugged");
    else if (!can && v->state != LIB_ST_OPENING) {
        if (SORTING(v)) { cat(val, vs, "Sorting"); return can; }
        if (!v->to_read && !v->read) { cat(val, vs, "Looking"); return can; }
        cat_n(val, vs, v->read);
        if (v->to_read) { cat(val, vs, " of "); cat_n(val, vs, v->to_read); }
        else cat(val, vs, " found");
    }
    return can;
}

/* ---- the shell's callbacks -------------------------------------------------------------------------------------- */
static const char *l_title(void *c) { (void)c; return !n_lv ? "Home" : info ? app[info - 1].name : top()->title; }
static int l_count(void *c)
{
    (void)c;
    if (n_lv) {
        if (!known && !top()->len) (void)load(0);    /* (after a change: its length may be another) */
        return info ? I_N : (int)top()->len + has_all(top());
    }
    int n = 0;
    while (root_row(n) >= 0) n++;
    return n;
}
static void l_item(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    if (!n_lv) { root_item(i, it, l, ls, v, vs); return; }
    if (in_apps()) { app_item(i, it, l, ls, v, vs); return; }
    if (in_find()) { find_item(i, it, l, ls, v, vs); return; }
    const struct level *t = top();
    if (has_all(t) && i-- == 0) {
        int fav = t->l.list == LIB_L_PLAYLISTS;
        cat(l, ls, fav ? "Favourites" : "All songs");
        cat_n(v, vs, fav ? st.favs : t->songs);
        return;
    }
    const struct lib_row *r = row_at((uint32_t)i);
    if (!r) return;
    unsigned list = t->l.list;
    if (r->kind == LIB_R_SONG) {
        it->icon = r->flags & LIB_F_PLAYING ? UI_ICON_PLAY : UI_ICON_NOTE;
        if (r->flags & NOT_NOW) it->enabled = 0;
        if (list == LIB_L_ALBUM_SONGS && r->track) {
            if (r->disc > 1u) { cat_year(l, ls, r->disc); cat(l, ls, "-"); }
            cat_year(l, ls, r->track);
            cat(l, ls, " ");
        }
    }
    cat(l, ls, text_of(r));
    if (r->kind == LIB_R_SONG && r->flags & NOT_NOW) {   /* (OK says why: l_why) */
        cat(v, vs, r->flags & LIB_F_MISSING ? "Not found" : "Can't play");
        return;
    }
    /* the value is what differs from row to row: the length where the artist is the same, else the artist */
    if (r->kind == LIB_R_SONG && (list == LIB_L_ALBUM_SONGS || list == LIB_L_ARTIST_SONGS)) {
        char b[16];
        if (r->len_s) cat(v, vs, ui_fmt_time(b, r->len_s));
    } else if (r->kind == LIB_R_SONG || list == LIB_L_ALBUMS) {
        cat(v, vs, r->text2);
        it->enabled |= UI_ITEM_YIELD;
    } else if (r->kind == LIB_R_ALBUM) {
        if (r->year) cat_year(v, vs, r->year);
    } else if (r->kind != LIB_R_ARTIST) {
        cat_n(v, vs, r->songs);
    }
}
static int l_why(void *c, int i, const char *t[2])
{
    (void)c;
    if (!n_lv || in_apps() || i < has_all(top())) return 0;
    const struct lib_row *r = row_at((uint32_t)(i - has_all(top())));
    if (!r || r->kind != LIB_R_SONG || !(r->flags & NOT_NOW)) return 0;
    int gone = (r->flags & LIB_F_MISSING) != 0;
    t[0] = gone ? "File not found" : "Can't play this song";
    t[1] = gone ? "Moved, or its card is out" :
           r->why == LIB_N_FORMAT ? "Can't read this format yet" :
           r->why == LIB_N_SOUND ? "Rate or channels don't fit" : 0;     /* (more reasons may follow) */
    return 1;
}
static int l_open(void *c, int i)
{
    (void)c;
    if (!n_lv) {
        int r = root_row(i);
        if (r == R_FOLDERS) return 4;
        if (r == R_SETTINGS) return 5;
        if (r == R_APPS) return apps_enter(i);
        if (r == R_AGAIN) ask();                 /* (its status says the rest) */
        if (r >= 0 && r < R_FOLDERS) return enter(root_list[r], 0, 0, 0, (uint32_t)i, 0, root_name[r]);
        return 0;
    }
    if (in_apps()) return app_open(i);
    const struct level *t = top();
    if (has_all(t) && i-- == 0 && t->l.list == LIB_L_PLAYLISTS) return enter(LIB_L_FAVS, 0, 0, 0, 0, 0, "Favourites");
    if (i < 0)
        return enter(t->l.list == LIB_L_ARTIST_ALBUMS ? LIB_L_ARTIST_SONGS : LIB_L_GENRE_SONGS, t->l.a, 0, t->id, 0, 0, t->title);
    const struct lib_row *p = row_at((uint32_t)i);
    if (!p) return 0;
    struct lib_row r = *p;                       /* (the window is read over) */
    uint32_t at = (uint32_t)(i + has_all(t));
    switch (r.kind) {
    case LIB_R_SONG: {
        struct lib_list all = t->l;
        uint32_t k = (uint32_t)i;
        if (in_find()) {                         /* (it plays among all songs, and they go on from it) */
            all.list = LIB_L_SONGS;
            if (lib_find(&all, r.id, 0, &k) != APP_OK || k == LIB_NOROW) { stale = 1; return 0; }
        }
        int32_t e = lib_play(&all, k, &r);
        if (e == SYS_ESTATE) stale = 1;
        if (e != APP_OK) return 0;
        ui_chosen(r.flags & LIB_F_PLAYING ? 0 : text_of(&r), 0);
        return 2;
    }
    case LIB_R_ARTIST:
        if (t->l.list == LIB_L_GENRE_ARTISTS) return enter(LIB_L_GENRE_ALBUMS, t->l.a, r.num, r.id, at, r.songs, text_of(&r));
        return enter(LIB_L_ARTIST_ALBUMS, r.num, 0, r.id, at, r.songs, text_of(&r));
    case LIB_R_ALBUM: return enter(LIB_L_ALBUM_SONGS, r.num, 0, r.id, at, r.songs, text_of(&r));
    case LIB_R_GENRE: return enter(LIB_L_GENRE_ARTISTS, r.num, 0, r.id, at, r.songs, text_of(&r));
    case LIB_R_PLAYLIST: return enter(LIB_L_PLAYLIST_SONGS, r.num, 0, r.id, at, r.songs, text_of(&r));
    default: return 0;
    }
}
static int l_up(void *c)
{
    (void)c;
    if (!n_lv) return 0;
    int r = info;
    info = 0;
    if (r) return r;
    r = (int)top()->row;
    if (in_apps()) { apps_drop(); r = root_at(R_APPS); }
    n_lv--;
    drop();
    if (in_find()) find_again();
    return 1 + r;
}
/* 0: the first screen is open, else 1 + the row to select there; go 1: leaves the opened lists for it, 2: back to them */
static int l_home(void *c, int go)
{
    (void)c;
    if (go == 2) {                               /* (nothing was opened and no list changed since: the levels are still there) */
        if (n_lv || !left) return 0;
        n_lv = left;
        left = 0;
        drop();
        if (in_apps()) (void)apps_read(0, 0);
        if (in_find()) find_again();
        return 1;
    }
    if (!n_lv) return 0;
    int r = (int)lv[0].row;
    if (go && in_apps()) { apps_drop(); r = root_at(R_APPS); }
    if (go) { left = n_lv; n_lv = 0; drop(); }
    return 1 + r;
}
_Static_assert(LIB_LETTERS_N == UI_LETTERS, "the shell's letters are the service's");
static const uint32_t *l_letters(void *c, int *names, int *off, const char **unit)
{
    (void)c;
    if (!n_lv || in_apps() || in_find()) return 0;
    if (letters_n < 0) {
        int32_t n = lib_letters(&top()->l, mem.letter);
        if (n == SYS_ESTATE) stale = 1;
        if (n < 0) return 0;
        letters_n = n;
    }
    if (letters_n != (int)LIB_LETTERS_N) return 0;
    unsigned l = top()->l.list;
    *names = (int)top()->len;
    *off = has_all(top());
    *unit = l == LIB_L_SONGS ? "song" : l == LIB_L_ALBUMS ? "album" : l == LIB_L_GENRES ? "genre" : "artist";
    return mem.letter;
}
static const char *l_empty(void *c)
{
    (void)c;
    unsigned l = n_lv ? top()->l.list : 0;
    return l == L_FIND ? fi.run ? "" : "Nothing found" : l == LIB_L_FAVS ? "No favourites yet" : l == LIB_L_PLAYLISTS ? "No playlists" : "No music here";
}
static int l_msg(void *c, const char *t[3])
{
    static const char unsaved[] = "Your lists can't be saved.";
    static const char *const why[][3] = {        /* LIB_P_*: about the player's own storage, after unsaved; about the card,
                                                    two lines. A computer can only read the player's: no advice to repair or
                                                    eject it */
        [LIB_P_NONE] = { "", unsaved, "" },
        [LIB_P_ROOM] = { m1, "No room for your lists.", m1 },     /* (m1: both say the same, but for the place) */
        [LIB_P_PIECES] = { m1, "No room in one piece.", m1 },
        [LIB_P_READONLY] = { "The player's storage is locked.", unsaved, "The card is locked." },
        [LIB_P_EJECT] = { "The player wasn't ejected.", "The card wasn't ejected.", "Eject it on the computer." },
        [LIB_P_WRITE] = { "Writing to the player failed.", unsaved, "Writing to the card failed." },
        [LIB_P_LEFT_OUT] = { "", unsaved, "" },
        [LIB_P_FOLDER] = { "The library's folder is full.", unsaved, "The library's folder is full." },
        [LIB_P_HOME] = { "The player's storage failed.", unsaved, "The player's storage failed." },
        [LIB_P_DAMAGED] = { "The player's storage is damaged.", "Damaged folders found.", "Repair the card on a computer." },
        [LIB_P_READ] = { "", "Can't read this card.", "Take it out and back in." },
    };
    (void)c;
    const struct lib_vol *v = &st.vol[vol];
    if (in_apps()) return apps_msg(t);
    if (n_lv) return 0;                          /* (lists that go are left at once: ul_news) */
    m1[0] = 0;
    t[0] = ""; t[1] = m1; t[2] = 0;
    switch (v->state) {
    case LIB_ST_READY: return 0;
    case LIB_ST_FIRST:
        if (!v->to_read) {                       /* (its folders are being counted) */
            t[0] = "Looking for your music";
            t[1] = "You can play from Folders.";
            if (v->read) { cat_n(m1, sizeof m1, v->read); cat(m1, sizeof m1, v->read == 1 ? " song found" : " songs found"); t[1] = m1; }
            return 1;
        }
        t[0] = SORTING(v) ? "Sorting your music" : v->busy == LIB_B_PAUSE ? "Waiting for a pause" : "Reading your music";
        cat_n(m1, sizeof m1, v->read);
        if (!SORTING(v)) { cat(m1, sizeof m1, " of "); cat_n(m1, sizeof m1, v->to_read); }
        cat(m1, sizeof m1, " songs");
        return 1;
    /* (the computer only reads: nothing to eject there, and ejecting would change nothing) */
    case LIB_ST_USB: t[0] = "Connected to a computer."; t[1] = "Unplug the cable to read your music."; return 1;
    case LIB_ST_NONE: return no_card(v, t, "Put one in, or play from Folders.");
    case LIB_ST_EMPTY: t[0] = "No music on this card."; t[1] = "Copy some to it with a computer."; return 1;
    case LIB_ST_FAILED:
        if (asked) { t[0] = "Looking for your music"; t[1] = "You can play from Folders."; return 1; }
        t[0] = unsaved;                          /* (a reason this page doesn't know: without one) */
        t[1] = "";
        if (v->problem < sizeof why / sizeof why[0]) {
            const char *const *w = why[v->problem];
            t[1] = w[v->on_card ? 2 : 0];
            if (v->on_card || t[1] == m1) t[0] = w[1];
        }
        cat(m1, sizeof m1, "They need ");        /* (the lists' whole file, not what is missing) */
        cat_n(m1, sizeof m1, v->need_mb);
        cat(m1, sizeof m1, v->on_card ? " MB on the card." : " MB inside the player.");
        return 1;
    default: return 1;                           /* its index is being looked for: nothing yet */
    }
}
static int l_done(void *c)                       /* how much of a first reading is done, in 1/1000; -1: no such thing */
{
    const struct lib_vol *v = &st.vol[vol];
    (void)c;
    if (n_lv || v->state != LIB_ST_FIRST || !v->to_read) return -1;
    return v->read >= v->to_read ? 1000 : (int)(v->read * 1000u / v->to_read);   /* (32 bits: up to four million songs) */
}

static int l_waits(void *c)                      /* the lists are being made */
{
    (void)c;
    return !n_lv && (st.vol[vol].state == LIB_ST_FIRST || (st.vol[vol].state == LIB_ST_FAILED && asked));
}

/* ---- changes ---------------------------------------------------------------------------------------------------- */
/* a volume without lists gives way to one that has more to show; with nothing on either it is the card's to say so */
static int worth(int v)
{
    static const uint8_t w[] = { [LIB_ST_NONE] = 0, [LIB_ST_EMPTY] = 0, [LIB_ST_FAILED] = 1, [LIB_ST_USB] = 2,
                                 [LIB_ST_OPENING] = 3, [LIB_ST_FIRST] = 4, [LIB_ST_READY] = 5 };
    unsigned s = st.vol[v].state;
    return s < sizeof w ? w[s] : 0;
}
static void pick_volume(void)
{
    if (worth(vol ^ 1) > worth(vol) || (vol && !worth(1))) vol ^= 1;
}

/* the opened lists in the library's new state, each found again in the one above; returns the row to select */
static int resync(int v0)
{
    int keep = 0, r = seen_row, cut = 0, first = !n_lv;
    if (info) seen_row = info - 1;
    if (in_apps()) return apps_read(app && seen_row >= 0 && seen_row < (int)app_n ? &app[seen_row] : 0, seen_row);
    left = 0;
    uint32_t row = LIB_NOROW;
    drop();
    if (n_lv && lv[0].l.list == L_FIND) {        /* with other lists: what was typed is looked for again */
        if (vol == v0 && ready(vol) && lv[0].l.gen == st.vol[vol].c_lists) return r < 0 ? 0 : r;
        n_lv = ready(vol);
        if (!n_lv) return 0;
        lv[0].l.gen = st.vol[vol].c_lists;
        lv[0].l.volume = (uint8_t)vol;
        find_again();
        return 0;
    }
    for (; keep < n_lv && !cut; keep++) {
        struct level *v = &lv[keep];
        /* (the favourites are both volumes', so they stay open, and the list of playlists above them) */
        int stays = v->l.list == LIB_L_FAVS || (v->l.list == LIB_L_PLAYLISTS && keep + 1 < n_lv && lv[keep + 1].l.list == LIB_L_FAVS);
        if (!stays && (vol != v0 || !ready(vol))) { cut = 1; r = 0; break; }
        v->l.gen = gen_of(v->l.list, v->l.volume);
        v->len = 0;
        if (!v->id[0] && !v->id[1]) continue;
        const struct level *up = &lv[keep - 1];
        int is_all = v->l.list == LIB_L_ARTIST_SONGS || v->l.list == LIB_L_GENRE_SONGS;
        if (is_all) { v->l.a = up->l.a; continue; }      /* (opened from the row "All songs") */
        struct lib_row one;
        uint32_t len;
        if (lib_find(&up->l, v->id, v->row - (uint32_t)has_all(up), &row) != APP_OK || row == LIB_NOROW ||
            lib_rows(&up->l, row, 1, &one, &len) != 1) {
            r = (int)v->row;                     /* gone: the list it was in, where it was */
            cut = 1;
            break;
        }
        v->row = row + (uint32_t)has_all(up);
        v->songs = one.songs;
        if (v->l.list == LIB_L_GENRE_ALBUMS) { v->l.a = up->l.a; v->l.b = one.num; }
        else v->l.a = one.num;
    }
    n_lv = keep;
    if (n_lv) {
        (void)load(0);
        if (!cut && (seen_id[0] || seen_id[1]) &&
            lib_find(&top()->l, seen_id, (uint32_t)(seen_row - has_all(top())), &row) == APP_OK && row != LIB_NOROW)
            r = (int)row + has_all(top());
    } else if (first) {
        r = root_at(seen_root);
    }
    int n = l_count(0);
    return r >= n ? (n ? n - 1 : 0) : r < 0 ? 0 : r;
}

int ul_news(int *row)
{
    struct lib_status n = st;
    int v0 = vol;
    if (!page || !app_page_read(page, &n, sizeof n)) return 0;
    int lists = stale || n.vol[0].c_lists != st.vol[0].c_lists || n.vol[1].c_lists != st.vol[1].c_lists ||
                n.c_favs != st.c_favs || n.vol[vol].state != st.vol[vol].state;
    int any = lists || n.c_state != st.c_state || n.vol[vol].read != st.vol[vol].read ||
              n.vol[vol].to_read != st.vol[vol].to_read;
    if (n.c_state != st.c_state) asked = 0;      /* (it has begun, or something else is new) */
    int was = !n_lv && ready(vol), at0 = !n_lv ? root_row(seen_row) : 0, rows = !n_lv ? l_count(0) : 0;
    st = n;
    seen_root = at0 > 0 ? at0 : 0;
    if (!lists && (n_lv || l_count(0) == rows)) return any;      /* (the first screen's rows come and go with the state) */
    stale = 0;
    pick_volume();
    if (!was && !n_lv && ready(vol) && seen_root != R_SETTINGS) seen_root = 0;   /* (the lists are there: at the first) */
    *row = resync(v0);
    return 2;
}
void ul_seen(int row)
{
    uint32_t i = n_lv ? (uint32_t)(row - has_all(top())) : 0;
    int in = n_lv && row >= has_all(top()) && i >= win_first && i < win_first + win_n;
    if (row == seen_row && !in && (!win_n || n_lv)) return;      /* (A-Z may have read other rows) */
    seen_row = row;
    seen_id[0] = seen_id[1] = 0;
    if (in) {
        seen_id[0] = mem.row[i - win_first].id[0];
        seen_id[1] = mem.row[i - win_first].id[1];
    }
}
void ul_track(void) { win_n = 0; if (in_find()) find_again(); }
int ul_song_row(int at, int n)
{
    int i = n_lv && !in_find() ? (int)top()->len - n + at : -1;
    const struct lib_row *r = i >= 0 ? row_at((uint32_t)i) : 0;
    return r && r->kind == LIB_R_SONG && r->flags & LIB_F_PLAYING ? 1 + i + has_all(top()) : 0;
}
int ul_reading(int upkeep) { return st.vol[vol].state == LIB_ST_FIRST || (upkeep && st.vol[vol].busy); }

int ul_init(struct ui_lib_ops *o)
{
    page = lib_status_page();
    if (!page) return 0;
    n_lv = left = vol = stale = seen_row = seen_root = asked = 0;
    app = 0;
    app_ended = app_go = 0;
    found = 0;
    can = 0;
    drop();
    (void)app_page_read(page, &st, sizeof st);
    pick_volume();
    *o = (struct ui_lib_ops){ 0, l_title, l_count, l_item, l_open, l_up, l_letters, l_empty, l_msg, l_why, l_home, l_done, l_waits, l_again, l_help, l_find, l_side };
    return 1;
}
