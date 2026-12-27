/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The folder browser for apps. See munix/appsrv_browser.h. */
#include <stdint.h>
#include "munix/appsrv_browser.h"
#include "munix/svc_browser.h"
#include "munix/port.h"

_Static_assert(BRS_MAX == BR_MAX && BRS_NAMEC == BR_NAMEC && BRS_NAMEC >= PG_NAME, "the app view matches the browser");

static void counts(const struct browser *br, k_msg_t *m, int at)
{
    m->w[at] = (uint32_t)br->n;
    m->w[at + 1] = (uint32_t)br->folders;
}

static int32_t serve_one(struct brapp *b, const struct appsrv_caller *c, k_msg_t *m);
static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct brapp *b = ctx;
    b->busy = 1;
    __asm volatile("" ::: "memory");
    int32_t r = serve_one(b, c, m);
    __asm volatile("" ::: "memory");
    b->busy = 0;
    return r;
}

/* sector lba of the picture's volume, left sectors to the end of its extent (1 or more): from the sectors read ahead
   into the browser's second chunk, lent until a list needs it, else through the one-sector buffer; NULL: a read error */
#define PIC_AHEAD 16u                           /* at most: a read holds the card for well under a millisecond more */
static const uint8_t *pic_sector(struct brapp *b, uint32_t lba, uint32_t left)
{
    if (b->pic_ahead_n && br_lent(&b->br) && lba - b->pic_ahead_lba < b->pic_ahead_n)
        return b->pic_ahead + (lba - b->pic_ahead_lba) * 512u;
    if (lba == b->pic_sect_lba) return b->pic_sect;
    struct fs_vol *v = b->vol[b->pic.vol <= 1u ? b->pic.vol : 0];
    if (!v) return 0;
    uint32_t size = 0;
    b->pic_ahead_n = 0;
    b->pic_ahead = br_lend(&b->br, &size);
    uint32_t n = size / 512u < PIC_AHEAD ? size / 512u : PIC_AHEAD;
    if (n > left) n = left;
    if (n > 1u && v->read(v->ctx, lba, n, b->pic_ahead) == 0) {
        b->pic_ahead_lba = lba;
        b->pic_ahead_n = n;
        return b->pic_ahead;
    }
    b->pic_sect_lba = 0;                         /* no memory, the extent's last sector, or an error in the run: alone */
    if (v->read(v->ctx, lba, 1, b->pic_sect)) return 0;
    b->pic_sect_lba = lba;
    return b->pic_sect;
}

static int32_t serve_one(struct brapp *b, const struct appsrv_caller *c, k_msg_t *m)
{
    struct browser *br = &b->br;
    if (m->w[0] == BRS_VOLS) {
        m->w[1] = (b->vol[0] ? 1u : 0u) | (b->vol[1] ? 2u : 0u);
        m->w[2] = b->vol_gen;
        return APP_OK;
    }
    if (m->w[0] == BRS_ROOT) {
        uint32_t v = m->w[1];
        if (v > 1u || !b->vol[v]) return SYS_EINVAL;
        b->owner = c->task;
        b->cur = v;
        if (br_open_root(br, b->vol[v])) return SYS_ESTATE;
        counts(br, m, 1);
        return APP_OK;
    }
    if (m->w[0] >= BRS_MORE) return b->more ? b->more(b->more_ctx, c, m) : SYS_EINVAL;   /* (no session needed) */
    if (m->w[0] == BRS_FAV || m->w[0] == BRS_FAVS)
        return b->favs ? b->favs(b->favs_ctx, c, m) : SYS_EINVAL;   /* (it asks for a session where it needs one) */
    if (c->task != b->owner) return SYS_ESTATE;   /* no session: BRS_ROOT first */
    switch (m->w[0]) {
    case BRS_ENTER: {
        int r = br_enter(br, (int)m->w[1]);
        if (r < 0) return SYS_EINVAL;
        m->w[1] = (uint32_t)r;
        counts(br, m, 2);
        return APP_OK;
    }
    case BRS_UP:
        m->w[1] = (uint32_t)br_up(br);
        counts(br, m, 2);
        return APP_OK;
    case BRS_READ: {
        uint32_t first = m->w[1], n = m->w[2], size = m->w[4];
        if ((m->w[3] & 3u) || !appsrv_range(c, m->w[3], size)) return SYS_EFAULT;
        if (n > size / (uint32_t)sizeof(struct brs_item)) n = size / (uint32_t)sizeof(struct brs_item);
        if (first > (uint32_t)br->n) first = (uint32_t)br->n;
        if (n > (uint32_t)br->n - first) n = (uint32_t)br->n - first;
        struct brs_item *out = (struct brs_item *)(uintptr_t)m->w[3];
        /* only from the chunk holding `first` (read if it is not the one in RAM): the reply says its span */
        uint32_t i = 0, cf = 0;
        int cn = n && br_at(br, (int)first) ? br_chunk(br, &cf) : 0;
        if (cn && n > cf + (uint32_t)cn - first) n = cf + (uint32_t)cn - first;
        for (; cn && i < n; i++) {
            const struct pg_slot *it = br_at(br, (int)(first + i));   /* (in the chunk: no read) */
            if (!it) break;
            struct brs_item o = { { 0 }, it->key.hash, it->key.dir ? pg_folder_id(b->cur, it->cluster) : it->size,
                                  it->key.dir ? BRS_FOLDER : BRS_FILE, { 0, 0, 0 } };
            for (int k = 0; k < PG_NAME && it->name[k]; k++) o.name[k] = it->name[k];
            out[i] = o;
        }
        m->w[1] = i;
        m->w[2] = cn ? cf : first;               /* empty or a read error: 0 copied, a chunk of 0 */
        m->w[3] = (uint32_t)cn;
        return APP_OK;
    }
    case BRS_PIC: {                              /* the playing track's picture: noted for the reads that follow */
        b->pic.kind = 0;
        b->pic_nrun = 0;
        b->pic_sect_lba = b->pic_ahead_n = 0;
        if (b->playing_pic && b->playing_pic(b->pic_ctx, &b->pic) == 0 && b->pic.kind && b->pic.vol <= 1u &&
            b->vol[b->pic.vol]) {
            uint32_t total = 0;
            if (fs_extents(b->vol[b->pic.vol], &b->pic.file, b->pic_run, 8, &b->pic_nrun, &total) && !b->pic_nrun)
                b->pic.kind = 0;
        } else {
            b->pic.kind = 0;
        }
        m->w[1] = b->pic.kind;
        m->w[2] = b->pic.kind ? b->pic.len : 0u;
        m->w[3] = b->pic.kind ? b->pic.token : 0u;
        return APP_OK;
    }
    case BRS_PIC_READ: {                         /* bytes of that picture (pic_sector) */
        uint32_t off = m->w[1], n = m->w[3];
        if (n > BRS_PIC_CHUNK) return SYS_EINVAL;
        if (n && !appsrv_range(c, m->w[2], n)) return SYS_EFAULT;
        if (!b->pic.kind) return SYS_ESTATE;     /* BRS_PIC first */
        if (off >= b->pic.len) { m->w[1] = 0; return APP_OK; }
        if (n > b->pic.len - off) n = b->pic.len - off;
        uint8_t *dst = (uint8_t *)(uintptr_t)m->w[2];
        uint32_t done = 0;
        while (done < n) {
            uint32_t fo = b->pic.off + off + done, sec = fo / 512u, lba = 0, left = 0;
            for (uint32_t r = 0, acc = 0; r < b->pic_nrun; acc += b->pic_run[r].sectors, r++)
                if (sec < acc + b->pic_run[r].sectors) {
                    lba = b->pic_run[r].lba + (sec - acc);
                    left = b->pic_run[r].sectors - (sec - acc);
                    break;
                }
            if (!lba) break;                     /* past the extents kept (a very fragmented file) */
            const uint8_t *sp = pic_sector(b, lba, left);
            if (!sp) break;
            uint32_t at = fo % 512u, k = 512u - at < n - done ? 512u - at : n - done;
            __builtin_memcpy(dst + done, sp + at, k);
            done += k;
        }
        m->w[1] = done;
        return APP_OK;
    }
    case BRS_ID:
        m->w[1] = pg_folder_id(b->cur, br->stack[br->depth].cluster);
        return APP_OK;
    case BRS_INFO: {
        if (m->w[1]) {
            if (!appsrv_range(c, m->w[1], BRS_NAMEC)) return SYS_EFAULT;
            char *t = (char *)(uintptr_t)m->w[1];
            const char *s = br_title(br);           /* at the root: the volume's name, else what it is */
            if (!br->depth) s = br->vol->label[0] ? br->vol->label : b->cur ? "Internal" : "microSD";
            int k = 0;
            for (; s[k] && k < BRS_NAMEC - 1; k++) t[k] = s[k];
            t[k] = 0;
        }
        m->w[1] = (uint32_t)br->depth;
        counts(br, m, 2);
        m->w[4] = br->skipped;
        m->w[5] = (uint32_t)br->err;
        return APP_OK;
    }
    default:
        return SYS_EINVAL;
    }
}

void brapp_init(struct brapp *b, struct appsrv *srv, struct fs_vol *microsd, struct fs_vol *internal)
{
    __builtin_memset(b, 0, sizeof *b);           /* all of it: a product may place it in NOLOAD memory */
    b->srv = srv;
    b->vol[0] = microsd;
    b->vol[1] = internal;
    appsrv_add(srv, APP_CAP_MUSIC, serve, b);
}

void brapp_pictures(struct brapp *b, int (*playing_pic)(void *ctx, struct brapp_pic *p), void *ctx)
{
    b->playing_pic = playing_pic;
    b->pic_ctx = ctx;
}

void brapp_more(struct brapp *b, appsrv_fn more, void *ctx)
{
    b->more_ctx = ctx;
    b->more = more;
}

void brapp_reset(struct brapp *b) { b->owner = 0; }

void brapp_volume(struct brapp *b, unsigned v, struct fs_vol *vol)
{
    if (v > 1u) return;
    uint32_t k = port_crit_enter();
    b->vol[v] = vol;
    b->vol_gen++;
    if (b->cur == v) b->owner = 0;
    port_crit_exit(k);
}

int brapp_busy(const struct brapp *b) { return b->busy; }

int brapp_folder(struct brapp *b, const struct k_task *t, struct fs_entry *dir)
{
    if (!t || t != b->owner) return 0;
    uint32_t k = port_crit_enter();              /* the browser's task changes the level while entering */
    br_dir_entry(&b->br, dir);
    unsigned v = b->cur ? 1u : 0u;
    port_crit_exit(k);
    return 1 + (int)v;
}
