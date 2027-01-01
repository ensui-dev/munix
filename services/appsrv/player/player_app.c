/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player for apps. See munix/appsrv_player.h. */
#include <stdint.h>
#include "munix/appsrv_player.h"
#include "munix/player.h"
#include "munix/svc_library.h"
#include "munix/fs.h"

_Static_assert((int)PL_C_NEXT == (int)PLAYER_NEXT && (int)PL_C_VOLUME == (int)PLAYER_VOLUME, "the app's commands are the player's");
_Static_assert((int)PL_REPEAT_LIST == (int)PLAYER_REPEAT_LIST && (int)PL_REPEAT_SONG == (int)PLAYER_REPEAT_SONG &&
               (int)PL_REPEAT_OFF == (int)PLAYER_REPEAT_OFF, "the app's choices are the player's");
_Static_assert(PL_DSP_ON == 1u, "player_dsp_info's flag");
_Static_assert(PLAYER_DSPOFF_NONE == PL_DSPOFF_NONE && PLAYER_DSPOFF_FORMAT == PL_DSPOFF_FORMAT &&
               PLAYER_DSPOFF_BUDGET == PL_DSPOFF_BUDGET && PLAYER_DSPOFF_MISSING == PL_DSPOFF_MISSING,
               "the app's dsp_off reasons are the player's");

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct plapp *p = ctx;
    switch (m->w[0]) {
    case PL_STATUS:
        m->w[1] = (uint32_t)(uintptr_t)&p->page;
        m->w[2] = sizeof p->page;
        m->w[3] = PL_STATUS_VERSION;
        return APP_OK;
    case PL_CMD:
        if (m->w[1] < PL_C_NEXT || m->w[1] > PL_C_VOLUME) return SYS_EINVAL;
        player_cmd((enum player_cmd)m->w[1], (int)m->w[2]);
        return APP_OK;
    case PL_OPEN: {
        struct fs_entry dir;
        int r = p->folder ? p->folder(p->folder_ctx, c->task, &dir) : 0;
        if (!r) return SYS_ESTATE;               /* no browser session */
        player_open_on((unsigned)(r - 1), &dir, m->w[1]);   /* on the volume the session browses */
        return APP_OK;
    }
    case PL_DSP_INFO: {                          /* stage w1: its id (0 past the last), settings size, PL_DSP_ON */
        uint32_t id = 0, size = 0, flags = 0;
        (void)player_dsp_info(m->w[1], &id, &size, &flags);
        m->w[1] = id;
        m->w[2] = size;
        m->w[3] = flags;
        return APP_OK;
    }
    case PL_DSP_SET: {                           /* copied out of the app before the stage looks at it */
        uint32_t len = m->w[3];
        uint8_t buf[PL_DSP_MAX];
        if (len > PL_DSP_MAX) return SYS_EINVAL;
        if (len && !appsrv_range(c, m->w[2], len)) return SYS_EFAULT;
        const uint8_t *src = (const uint8_t *)(uintptr_t)m->w[2];
        for (uint32_t i = 0; i < len; i++) buf[i] = src[i];
        int r = player_dsp_set(m->w[1], buf, len);
        return r == 0 ? APP_OK : r == -1 ? SYS_ENOSYS : SYS_EINVAL;
    }
    case PL_WHERE: {
        uint32_t path[PL_PATH_MAX];
        unsigned vol = 0;
        if (!p->where) return SYS_ENOSYS;
        if ((m->w[1] & 3u) || !appsrv_range(c, m->w[1], sizeof path)) return SYS_EFAULT;
        if (!player_count() || player_st.card_out) return SYS_ESTATE;
        int d = p->where(p->where_ctx, path, &vol);
        if (d < 0 || d > (int)PL_PATH_MAX) return SYS_ESTATE;
        uint32_t *out = (uint32_t *)(uintptr_t)m->w[1];
        for (int i = 0; i < d; i++) out[i] = path[i];
        m->w[1] = (uint32_t)d;
        m->w[2] = vol;
        return APP_OK;
    }
    case LIB_PLAY:
        return p->library ? p->library(c, m) : SYS_EINVAL;
    default:
        return SYS_EINVAL;
    }
}

void plapp_where(struct plapp *p, int (*where)(void *ctx, uint32_t *path, unsigned *vol), void *ctx)
{
    p->where = where;
    p->where_ctx = ctx;
}

void plapp_fav(struct plapp *p, uint8_t (*state)(void *ctx, uint16_t c_track, uint8_t *changes), void *ctx)
{
    p->fav = state;
    p->fav_ctx = ctx;
}

void plapp_init(struct plapp *p, struct appsrv *srv,
                int (*folder)(void *ctx, const struct k_task *t, struct fs_entry *dir), void *folder_ctx)
{
    uint8_t *b = (uint8_t *)p;
    for (unsigned i = 0; i < sizeof *p; i++) b[i] = 0;
    p->srv = srv;
    p->folder = folder;
    p->folder_ctx = folder_ctx;
    p->page.size = (uint16_t)sizeof p->page;
    p->page.version = PL_STATUS_VERSION;
    p->page.fav = PL_FAV_UNKNOWN;
    appsrv_add(srv, APP_CAP_PLAYER, serve, p);
}

static uint32_t fnv(uint32_t h, const void *d, unsigned n)
{
    const uint8_t *b = d;
    for (unsigned i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}
static void scopy(char *d, const char *s, unsigned n)
{
    unsigned i = 0, m = s ? fs_utf8_fit(s, n - 1u) : 0u;   /* whole UTF-8 characters only */
    for (; i < m; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
}
/* frames -> ms without a 64-bit division */
static uint32_t ms_of(uint32_t frames, uint32_t rate)
{
    if (!rate) return 0;
    return frames / rate * 1000u + frames % rate * 1000u / rate;
}

void plapp_update(struct plapp *p)
{
    struct pl_status *g = &p->page;
    uint8_t soon = p->soon && p->soon();         /* (before the numbers: with 0, they are the list's already) */
    int n = player_count(), at = -1;             /* at: the track's place in the whole folder (F-005) */
    uint32_t f = 0;
    static struct player_track one;              /* 200 bytes: off the caller's stack */
    char next[sizeof g->next];
    int follows = player_next(&one);             /* (first: `one` is the song playing from here on) */
    if (follows > 0) scopy(next, one.title[0] ? one.title : one.name, sizeof next);
    else scopy(next, 0, sizeof next);
    int playing = follows < 0 ? -1 : player_now(&at, &f, &one);
    if (playing < 0) return;                     /* the player is renumbering its tracks: the page stays as it is */
    uint32_t hn = fnv(2166136261u, next, sizeof next);
    const struct player_track *cur = playing ? &one : 0;
    int st = player_st.state;                    /* < 0: failed at start (-2: no volume mounted) */
    uint8_t fail = st >= 0 ? PL_FAIL_NONE : st == -2 ? PL_FAIL_NO_VOLUME : PL_FAIL_COREB;
    uint8_t state = fail ? PL_ST_FAILED : player_st.card_out ? PL_ST_CARD_OUT : player_st.paused ? PL_ST_PAUSED
                  : playing ? PL_ST_PLAYING : PL_ST_STOPPED;
    uint32_t skipped = player_st.bad_tracks;
    uint32_t ht = fnv(2166136261u, &at, sizeof at);
    if (cur) ht = fnv(ht, cur->name, PLAYER_NAMEC);
    uint32_t dir = player_st.folder_id;
    ht = fnv(ht, &dir, sizeof dir);              /* the same place and name in another folder is another track */
    ht = fnv(ht, &soon, sizeof soon);
    uint32_t hg = cur ? fnv(fnv(fnv(2166136261u, cur->title, 32), cur->artist, 32), cur->album, 32) : 0u;
    if (cur) { uint32_t pk[2] = { cur->tags, cur->pic_len }; hg = fnv(hg, pk, sizeof pk); }   /* tags read later */
    uint8_t swaps = (uint8_t)player_st.card_swaps;
    uint8_t st5[5] = { state, (uint8_t)player_st.repeat, (uint8_t)player_st.muted, fail, swaps };
    uint32_t hs = fnv(2166136261u, st5, 5);
    _Static_assert((int)PL_OPEN_VOLUME == (int)PLAYER_OPEN_VOLUME && (int)PL_OPEN_FOLDER == (int)PLAYER_OPEN_FOLDER,
                   "the page gives the player's own values");
    uint8_t open_fail = (uint8_t)player_st.open_fail;
    uint32_t err[3] = { player_st.underruns, skipped, open_fail };
    uint32_t he = fnv(2166136261u, err, sizeof err);
    uint8_t level = player_st.vol_level, limit = player_st.vol_limit, refused = player_st.vol_refused;
    uint32_t hdb = pl_vol_hdb(level), vol = (uint32_t)level | (uint32_t)limit << 8 | (uint32_t)refused << 16;
    uint8_t dsp_on = 0;                          /* any stage core B runs */
    for (unsigned i = 0;; i++) {
        uint32_t id = 0, size = 0, flags = 0;
        if (player_dsp_info(i, &id, &size, &flags)) break;
        dsp_on |= (uint8_t)(flags & PL_DSP_ON);
    }
    uint8_t dsp_off = player_st.dsp_off, dsp = (uint8_t)(dsp_on | dsp_off << 1);
    int news = ht != p->h_track || hg != p->h_tags || hs != p->h_state || he != p->h_err || vol != p->last_vol ||
               dsp != p->last_dsp || hn != p->h_next;

    uint8_t changes = p->last_changes, fav = PL_FAV_UNKNOWN;
    if (p->fav) fav = p->fav(p->fav_ctx, (uint16_t)(g->c_track + (ht != p->h_track)), &changes);
    int fav_news = fav != g->fav || changes != p->last_changes;
    news |= fav_news;

    g->seq++;                                    /* odd: being written */
    __asm volatile("" ::: "memory");
    if (ht != p->h_track) g->c_track++;
    if (hg != p->h_tags) g->c_tags++;
    if (hs != p->h_state) g->c_state++;
    if (he != p->h_err) g->c_err++;
    if (hn != p->h_next) g->c_next++;
    if (vol != p->last_vol) g->c_vol++;
    if (dsp != p->last_dsp) g->c_dsp++;
    g->state = state;
    g->fail = fail;
    g->open_fail = open_fail;
    g->dsp_on = dsp_on;
    g->dsp_off = dsp_off;
    g->card_swaps = swaps;
    g->repeat = (uint8_t)player_st.repeat;
    g->muted = (uint8_t)player_st.muted;
    g->vol_db = (uint8_t)(level ? (hdb + 1u) / 2u : 80u);   /* silent: the quietest a reader of whole dB knows */
    g->vol_level = level;
    g->vol_hdb = (uint8_t)hdb;
    g->vol_limit = limit;
    g->vol_refused = refused;
    g->track = (uint16_t)(at < 0 ? 0 : at);
    g->tracks = (uint16_t)n;
    g->place_soon = soon;
    g->pos_ms = cur ? ms_of(f, cur->rate) : 0u;
    g->len_ms = cur ? ms_of(cur->frames, cur->rate) : 0u;
    g->fmt = cur ? cur->fmt : 0u;
    g->rate = cur ? cur->rate : 0u;
    g->bits = cur ? cur->bits : 0u;
    g->channels = cur ? cur->ch : 0u;
    scopy(g->title, cur ? cur->title : 0, sizeof g->title);
    scopy(g->artist, cur ? cur->artist : 0, sizeof g->artist);
    scopy(g->album, cur ? cur->album : 0, sizeof g->album);
    scopy(g->file, cur ? cur->name : 0, sizeof g->file);
    scopy(g->folder, player_st.folder_name, sizeof g->folder);
    g->folder_id = dir;
    g->file_hash = cur ? cur->hash : 0u;
    scopy(g->next, next, sizeof g->next);
    g->fav = fav;
    g->c_fav = (uint8_t)(g->c_fav + fav_news);
    p->last_changes = changes;
    g->underruns = player_st.underruns;
    g->skipped = skipped;
    __asm volatile("" ::: "memory");
    g->seq++;                                    /* even: whole */
    p->h_track = ht; p->h_tags = hg; p->h_state = hs; p->h_err = he; p->h_next = hn; p->last_vol = vol; p->last_dsp = dsp;
    if (news) appsrv_signal(p->srv, APP_EV_PLAYER);
}
