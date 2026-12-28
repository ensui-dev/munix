/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Library screens' data: ui_library.h. */
#include "ui_library.h"
#include "munix/svc_library.h"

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
static struct ul_mem *mem;                       /* the rows win_first.. (win_n of them) and the letters: the app's, shared */
static uint32_t win_first, win_n;
static int letters_n;                            /* -1: not read for this list yet */
static int known;                                /* the open list was read since it was opened or changed */
static const volatile struct lib_status *page;
static struct lib_status st;
static int vol, stale;                           /* stale: a request found the lists changed */
static uint32_t seen_id[2];                      /* the selected row's identity */
static int seen_row;
static char m1[48], m2[48];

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
static int has_all(const struct level *v) { return v->l.list == LIB_L_ARTIST_ALBUMS || v->l.list == LIB_L_GENRE_ARTISTS; }
static uint16_t gen_of(unsigned list, unsigned v) { return list == LIB_L_FAVS ? st.c_favs : st.vol[v].c_lists; }
void ul_drop(void) { win_n = 0; letters_n = -1; }
static void drop(void) { ul_drop(); known = 0; }

/* rows into the window so that row i is in it. A list screen shows up to 10 rows, asked for from the top one down: one
   row further down keeps the 10 above it, one further up starts just before it, so scrolling reads every third row */
static int load(uint32_t i)
{
    struct level *v = top();
    if (i >= win_first && i < win_first + win_n) return 1;
    uint32_t f = i, len = 0;
    if (win_n && i == win_first + win_n && i >= LIB_ROWS - 2u) f = i - (LIB_ROWS - 2u);
    else if (win_n && i < win_first && i + 3u > win_first) f = i > 2u ? i - 2u : 0;
    mem = ul_mem();
    int32_t n = lib_rows(&v->l, f, LIB_ROWS, mem->row, &len);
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
static const struct lib_row *row_at(uint32_t i) { return load(i) ? &mem->row[i - win_first] : 0; }

static const char *text_of(const struct lib_row *r)
{
    if (r->flags & LIB_F_VARIOUS) return "Various artists";
    if (!(r->flags & LIB_F_UNKNOWN)) return r->text;
    return r->kind == LIB_R_ALBUM ? "Unknown album" : r->kind == LIB_R_GENRE ? "Unknown genre" : "Unknown artist";
}

static int enter(unsigned list, uint32_t a, uint32_t b, const uint32_t *id, uint32_t row, uint32_t songs, const char *title)
{
    if (n_lv == LEVELS) return 0;
    struct level *v = &lv[n_lv];
    *v = (struct level){ .l = { (uint8_t)list, (uint8_t)(list == LIB_L_FAVS ? 0 : vol), gen_of(list, (unsigned)vol), a, b },
                         .id = { id ? id[0] : 0, id ? id[1] : 0 }, .row = row, .songs = songs };
    cat(v->title, sizeof v->title, title);
    n_lv++;
    drop();
    (void)load(0);                               /* (its length) */
    return 1;
}

/* ---- the first screen ------------------------------------------------------------------------------------------- */
enum { R_FAVS, R_ARTISTS, R_ALBUMS, R_SONGS, R_GENRES, R_LISTS, R_STORAGE, R_LEFT, R_UPDATE, R_N };
static const char *const root_name[R_N] = { "Favourites", "Artists", "Albums", "Songs", "Genres", "Playlists", "Storage",
                                            "Only in Folders", "Read music again" };
static const uint8_t root_list[R_STORAGE] = { LIB_L_FAVS, LIB_L_ARTISTS, LIB_L_ALBUMS, LIB_L_SONGS, LIB_L_GENRES,
                                              LIB_L_PLAYLISTS };
static uint8_t no_favs;
void ul_no_favs(int none) { no_favs = none != 0; }
static int ready(int v) { return st.vol[v].state == LIB_ST_READY; }
static int root_has(int r)
{
    const struct lib_vol *v = &st.vol[vol];
    if (r == R_FAVS) return !no_favs && st.c_favs;          /* (0: the service has no list of them) */
    if (r == R_LISTS) return v->playlists != 0;
    if (r == R_STORAGE) return ready(0) && ready(1) && st.vol[0].songs && st.vol[1].songs;
    if (r == R_LEFT) return v->left_out != 0;
    return 1;
}
static int root_row(int i)                       /* the i-th row that is there: R_*, -1 past the last */
{
    for (int r = 0; r < R_N; r++)
        if (root_has(r) && i-- == 0) return r;
    return -1;
}
/* every song is read, its place in the lists is being worked out: some time with many songs, and no count moves */
#define SORTING(v) ((v)->to_read && (v)->read == (v)->to_read)
/* a new reading was asked for and the service hasn't begun (it may wait for memory): shown as begun from the key on */
static uint8_t asked;
static void ask(void) { if (lib_update((uint32_t)vol) == APP_OK) asked = 1; }

static void root_item(int i, struct ui_item *it, char *l, unsigned ls, char *val, unsigned vs)
{
    const struct lib_vol *v = &st.vol[vol];
    const uint32_t n[R_STORAGE] = { st.favs, v->artists, v->albums, v->songs, v->genres, v->playlists };
    int r = root_row(i);
    if (r < 0) return;
    cat(l, ls, root_name[r]);
    if (r < R_STORAGE) {
        cat_n(val, vs, n[r]);
    } else if (r == R_STORAGE) {
        cat(val, vs, vol ? "Internal" : "microSD");
    } else if (r == R_LEFT) {                    /* (news, not a list: dimmed) */
        it->enabled = 0;
        cat_n(val, vs, v->left_out);
    } else if (!v->busy && !asked) {                       /* the last reading failed: the old lists are still there, and why */
        if (!v->problem || v->problem == LIB_P_LEFT_OUT) return;
        l[0] = 0;
        cat(l, ls, "Read again");                /* (short: the reason needs the room in every theme) */
        cat(val, vs, v->problem == LIB_P_ROOM || v->problem == LIB_P_PIECES ? "Storage full" : "Failed");
    } else {                                     /* while it reads, the same row says how far it is */
        it->enabled = 0;
        l[0] = 0;
        cat(l, ls, "Updating");
        if (!v->busy) return;
        if (v->busy == LIB_B_PAUSE) { cat(val, vs, "When paused"); return; }
        if (SORTING(v)) { cat(val, vs, "Sorting"); return; }
        cat_n(val, vs, v->read);
        if (v->to_read) { cat(val, vs, " of "); cat_n(val, vs, v->to_read); }
    }
}

/* ---- the shell's callbacks -------------------------------------------------------------------------------------- */
static const char *l_title(void *c) { (void)c; return n_lv ? top()->title : "Library"; }
static int l_count(void *c)
{
    (void)c;
    if (n_lv) {
        if (!known && !top()->len) (void)load(0);    /* (after a change: its length may be another) */
        return (int)top()->len + has_all(top());
    }
    int n = 0;
    while (root_row(n) >= 0) n++;
    return n;
}
static void l_item(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    if (!n_lv) { root_item(i, it, l, ls, v, vs); return; }
    const struct level *t = top();
    if (has_all(t) && i-- == 0) {
        cat(l, ls, "All songs");
        cat_n(v, vs, t->songs);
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
    if (!n_lv || i < has_all(top())) return 0;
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
    if (i < 0) { ask(); return 0; }   /* "Try again" under l_msg's text */
    if (!n_lv) {
        int r = root_row(i);
        if (r >= 0 && r < R_STORAGE) return enter(root_list[r], 0, 0, 0, (uint32_t)i, 0, root_name[r]);
        if (r == R_STORAGE) { vol ^= 1; return 3; }
        if (r == R_UPDATE && !st.vol[vol].busy && !asked) ask();   /* (its status says the rest) */
        return 0;
    }
    const struct level *t = top();
    if (has_all(t) && i-- == 0)
        return enter(t->l.list == LIB_L_ARTIST_ALBUMS ? LIB_L_ARTIST_SONGS : LIB_L_GENRE_SONGS, t->l.a, 0, t->id, 0, 0, t->title);
    const struct lib_row *p = row_at((uint32_t)i);
    if (!p) return 0;
    struct lib_row r = *p;                       /* (the window is read over) */
    uint32_t at = (uint32_t)(i + has_all(t));
    switch (r.kind) {
    case LIB_R_SONG: {
        int32_t e = lib_play(&t->l, (uint32_t)i, &r);
        if (e == SYS_ESTATE) stale = 1;
        if (e != APP_OK) return 0;
        ui_chosen();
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
    int r = (int)top()->row;
    n_lv--;
    drop();
    return 1 + r;
}
_Static_assert(LIB_LETTERS_N == UI_LETTERS, "the shell's letters are the service's");
static const uint32_t *l_letters(void *c, int *names, int *off, const char **unit)
{
    (void)c;
    if (!n_lv) return 0;
    if (letters_n < 0) {
        mem = ul_mem();
        int32_t n = lib_letters(&top()->l, mem->letter);
        if (n == SYS_ESTATE) stale = 1;
        if (n < 0) return 0;
        letters_n = n;
    }
    if (letters_n != (int)LIB_LETTERS_N) return 0;
    unsigned l = top()->l.list;
    *names = (int)top()->len;
    *off = has_all(top());
    *unit = l == LIB_L_SONGS ? "song" : l == LIB_L_ALBUMS ? "album" : l == LIB_L_GENRES ? "genre" : "artist";
    return mem->letter;
}
static const char *l_empty(void *c)
{
    (void)c;
    unsigned l = n_lv ? top()->l.list : 0;
    return l == LIB_L_FAVS ? "No favourites yet" : l == LIB_L_PLAYLISTS ? "No playlists" : "No music here";
}
static int l_msg(void *c, const char *t[3])
{
    static const char *const why[][2] = {        /* LIB_P_*: about the internal storage, where the lists are kept */
        [LIB_P_NONE] = { "", "Folders still works" },
        [LIB_P_ROOM] = { "Internal storage is full", m2 },
        [LIB_P_PIECES] = { "Free space is in small pieces", m2 },
        [LIB_P_READONLY] = { "Internal storage is read-only", "Folders still works" },
        [LIB_P_EJECT] = { "Internal storage not ejected", "Eject it on a computer" },
        [LIB_P_WRITE] = { "Saving the lists failed", "Folders still works" },
        [LIB_P_LEFT_OUT] = { "", "" },
        [LIB_P_FOLDER] = { "The library's folder is full", "Folders still works" },
        [LIB_P_HOME] = { "Internal storage failed", "Folders still works" },
    };
    (void)c;
    const struct lib_vol *v = &st.vol[vol];
    if (n_lv && top()->l.list == LIB_L_FAVS) return 0;   /* (both volumes': there with either) */
    m1[0] = m2[0] = 0;
    t[0] = ""; t[1] = m1; t[2] = m2;
    switch (v->state) {
    case LIB_ST_READY: return 0;
    case LIB_ST_FIRST:
        t[0] = SORTING(v) ? "Sorting your music" : "Reading your music";
        cat_n(m1, sizeof m1, v->read);
        if (v->to_read && !SORTING(v)) { cat(m1, sizeof m1, " of "); cat_n(m1, sizeof m1, v->to_read); }
        cat(m1, sizeof m1, " songs");
        /* (LIB_B_PAUSE: the count stands still, so why comes before what else can be done) */
        t[2] = v->busy == LIB_B_PAUSE ? "Continues when the music pauses" : "You can play from Folders meanwhile";
        return 1;
    case LIB_ST_USB: t[0] = "Connected to a computer"; t[1] = "Eject the player there first"; return 1;
    case LIB_ST_NONE: t[0] = "No microSD card"; t[1] = "Put in a card with music"; return 1;
    case LIB_ST_EMPTY: t[0] = "No music found"; t[1] = "Copy music to the player"; return 1;
    case LIB_ST_FAILED:
        if (asked) { t[0] = "Reading your music"; t[2] = "You can play from Folders meanwhile"; return 1; }
        t[0] = "Can't build the library";
        if (v->problem < sizeof why / sizeof why[0]) { t[1] = why[v->problem][0]; t[2] = why[v->problem][1]; }
        cat(m2, sizeof m2, "Needs ");            /* (the lists' whole file, not what is missing) */
        cat_n(m2, sizeof m2, v->need_mb);
        cat(m2, sizeof m2, v->problem == LIB_P_PIECES ? " MB in one piece" : " MB free");
        return v->problem == LIB_P_HOME ? 3 : 2;   /* (the storage itself failed: asking again changes nothing) */
    default: return 1;                           /* its index is being looked for: nothing yet */
    }
}

/* ---- changes ---------------------------------------------------------------------------------------------------- */
/* a volume without lists gives way to one that has them; both without: the one that will have some, else the card */
static void pick_volume(void)
{
    if (ready(vol)) return;
    int o = vol ^ 1, r = st.vol[vol].state, q = st.vol[o].state;
    if (q == LIB_ST_READY || (q == LIB_ST_FIRST && r != LIB_ST_FIRST && r != LIB_ST_OPENING)) vol = o;
    else if (r == LIB_ST_NONE && q != LIB_ST_NONE) vol = o;
}

/* the opened lists in the library's new state, each found again in the one above; returns the row to select */
static int resync(int v0)
{
    int keep = 0, r = seen_row, cut = 0;
    uint32_t row = LIB_NOROW;
    drop();
    for (; keep < n_lv && !cut; keep++) {
        struct level *v = &lv[keep];
        if (v->l.list != LIB_L_FAVS && (vol != v0 || !ready(vol))) { cut = 1; r = 0; break; }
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
    st = n;
    if (!lists) return any;
    stale = 0;
    pick_volume();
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
        seen_id[0] = mem->row[i - win_first].id[0];
        seen_id[1] = mem->row[i - win_first].id[1];
    }
}
void ul_track(void) { win_n = 0; }
int ul_reading(void) { return st.vol[vol].state == LIB_ST_FIRST || (!n_lv && st.vol[vol].busy); }

int ul_init(struct ui_lib_ops *o)
{
    page = lib_status_page();
    if (!page) return 0;
    n_lv = vol = stale = seen_row = asked = 0;
    drop();
    (void)app_page_read(page, &st, sizeof st);
    pick_volume();
    *o = (struct ui_lib_ops){ 0, l_title, l_count, l_item, l_open, l_up, l_letters, l_empty, l_msg, l_why };
    return 1;
}
