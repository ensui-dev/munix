/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Theme files for apps. See munix/appsrv_theme.h. */
#include <stddef.h>
#include <stdint.h>
#include "munix/appsrv_theme.h"
#include "munix/ui_themefile.h"

#define HEAD ((uint32_t)sizeof(struct ui_thm_file))
#define RUNS (UI_THM_MAX / 512u)                 /* a file in one-sector pieces still fits */
_Static_assert(THM_NAME == UI_THM_NAME && UI_THM_MAX <= 0xFFFFu, "the file's name and lengths");
_Static_assert(sizeof(struct thmapp_ref) == 28 && sizeof(struct thm_item) == 28, "sizes as documented");
_Static_assert(HEAD <= 512u, "the fixed fields are in the first sector");

static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int name_is(const char *a, const char *b)  /* without case (ASCII) */
{
    while (*a && low((unsigned char)*a) == low((unsigned char)*b)) a++, b++;
    return !*a && !*b;
}
static int order(const char *a, const char *b)   /* zero-filled names: without case, then exactly */
{
    for (unsigned i = 0; i < THM_NAME; i++) {
        int d = low((unsigned char)a[i]) - low((unsigned char)b[i]);
        if (d) return d;
    }
    for (unsigned i = 0; i < THM_NAME; i++)
        if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
    return 0;
}

/* sector k of a file into the browser's sector buffer (NULL: not read). The volume is looked up each time: a card pulled
   meanwhile is NULL here */
static const uint8_t *sector(struct brapp *b, unsigned vol, const struct fs_extent *x, uint32_t nx, uint32_t k)
{
    struct fs_vol *v = b->vol[vol];
    b->pic_sect_lba = 0;                         /* BRS_PIC_READ's sector is gone: it reads its own again */
    for (uint32_t i = 0; v && i < nx; k -= x[i].sectors, i++)
        if (k < x[i].sectors) return v->read(v->ctx, x[i].lba + k, 1, b->pic_sect) ? 0 : b->pic_sect;
    return 0;
}

/* a file's fixed fields: 1 = a theme file of this version and order whose lengths fit the file */
static int head_ok(const struct ui_thm_file *f, uint64_t size, int columns)
{
    if (f->magic != UI_THM_MAGIC || f->version != UI_THM_VERSION || f->columns != columns || f->len != size ||
        f->app_len < HEAD || f->app_len > UI_THM_APP_MAX || (f->app_len & 3u) || f->app_len > f->len)
        return 0;
    unsigned i = 0;
    while (i < THM_NAME && f->name[i] >= 0x20 && f->name[i] <= 0x7E) i++;
    if (!i || i == THM_NAME) return 0;
    while (i < THM_NAME)
        if (f->name[i++]) return 0;
    return 1;
}

static void add(struct thmapp *a, const struct ui_thm_file *f, const struct fs_entry *e, unsigned vol)
{
    uint32_t at = 0;
    for (; at < a->n; at++) {
        int d = order(f->name, a->ref[at].name);
        if (!d) return;                          /* listed already: the internal volume's, or its folder's first */
        if (d < 0) break;
    }
    for (uint32_t i = a->n; i > at; i--) a->ref[i] = a->ref[i - 1u];
    struct thmapp_ref *r = &a->ref[at];
    __builtin_memcpy(r->name, f->name, THM_NAME);
    r->cluster = e->cluster;
    r->len = (uint16_t)f->len;
    r->app_len = (uint16_t)f->app_len;
    r->vol = (uint8_t)vol;
    r->contiguous = e->contiguous;
    r->pad[0] = r->pad[1] = 0;
    a->n++;
}

static void scan_volume(struct thmapp *a, unsigned vol)
{
    static const char *const path[2] = { "MUNIX", "THEMES" };
    static const char *const ext[1] = { "MTHM" };
    struct brapp *b = a->b;
    struct fs_vol *v = b->vol[vol];
    struct fs_dir *d = &b->br.dir;               /* the browser opens it anew for each of its passes */
    struct fs_entry *e = &b->br.ent;
    if (!v) return;
    struct fs_entry at = { .cluster = 0 };       /* the root */
    for (unsigned k = 0; k < 2; k++) {
        int found = 0;
        if (fs_opendir(v, d, &at)) return;
        while (!found && fs_readdir(d, e) > 0) found = (e->attr & FS_ATTR_DIR) && name_is(e->name, path[k]);
        if (!found) return;
        at.cluster = e->cluster;
        at.contiguous = e->contiguous;
        at.size = e->size;
        at.attr = e->attr;
    }
    if (fs_opendir(v, d, &at)) return;
    fs_dir_filter(d, ext, 1);
    while (a->n < a->max && fs_readdir(d, e) > 0) {
        if ((e->attr & FS_ATTR_DIR) || e->name[0] == '.' || e->size < HEAD || e->size > UI_THM_MAX) continue;
        struct fs_extent x[RUNS];
        uint32_t nx = 0, total = 0;
        if (fs_extents(v, e, x, RUNS, &nx, &total)) continue;
        const struct ui_thm_file *f = (const struct ui_thm_file *)(const void *)sector(b, vol, x, nx, 0);
        if (f && head_ok(f, e->size, a->columns)) add(a, f, e, vol);
    }
}

/* the list under the browser's volumes as they are now */
static void fresh(struct thmapp *a)
{
    if (a->listed && a->gen == a->b->vol_gen) return;
    a->gen = a->b->vol_gen;                      /* (taken first: a volume that goes during the walk starts it again) */
    a->listed = 1;
    a->n = 0;
    scan_volume(a, THM_INTERNAL);                /* first: its names win */
    scan_volume(a, THM_MICROSD);
}

static int32_t more(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct thmapp *a = ctx;
    struct brapp *b = a->b;
    switch (m->w[0]) {
    case THM_LIST: {
        uint32_t i = m->w[1];
        if (m->w[3] < sizeof(struct thm_item)) return SYS_EINVAL;
        if ((m->w[2] & 3u) || !appsrv_range(c, m->w[2], sizeof(struct thm_item))) return SYS_EFAULT;
        fresh(a);
        struct thm_item *out = (struct thm_item *)(uintptr_t)m->w[2];
        if (i < a->n) {
            const struct thmapp_ref *r = &a->ref[i];
            struct thm_item o = { { 0 }, r->len, r->app_len, r->vol, { 0, 0, 0 } };
            __builtin_memcpy(o.name, r->name, THM_NAME);
            *out = o;
        }
        m->w[1] = i < a->n;
        m->w[2] = a->gen;
        return APP_OK;
    }
    case THM_READ: {
        uint32_t off = m->w[2], n = m->w[4], i = 0;
        if (n > UI_THM_MAX) return SYS_EINVAL;
        if (!appsrv_range(c, m->w[1], THM_NAME) || (n && !appsrv_range(c, m->w[3], n))) return SYS_EFAULT;
        char name[THM_NAME];                     /* copied first: the app may change it meanwhile */
        __builtin_memcpy(name, (const void *)(uintptr_t)m->w[1], THM_NAME);
        fresh(a);
        while (i < a->n && order(name, a->ref[i].name)) i++;
        if (i == a->n) return SYS_ESTATE;
        const struct thmapp_ref *r = &a->ref[i];
        struct fs_vol *v = b->vol[r->vol];
        if (off > r->len) off = r->len;
        if (n > r->len - off) n = r->len - off;
        struct fs_entry e = { .cluster = r->cluster, .size = r->len, .contiguous = r->contiguous };
        struct fs_extent x[RUNS];
        uint32_t nx = 0, total = 0;
        if (!v || fs_extents(v, &e, x, RUNS, &nx, &total)) return SYS_ESTATE;
        uint8_t *dst = (uint8_t *)(uintptr_t)m->w[3];
        for (uint32_t done = 0; done < n; ) {
            uint32_t at = (off + done) % 512u, k = 512u - at < n - done ? 512u - at : n - done;
            const uint8_t *s = sector(b, r->vol, x, nx, (off + done) / 512u);
            if (!s) return SYS_ESTATE;
            __builtin_memcpy(dst + done, s + at, k);
            done += k;
        }
        if (a->gen != b->vol_gen) return SYS_ESTATE;   /* a volume went or came meanwhile: list again */
        m->w[1] = n;
        m->w[2] = a->gen;
        return APP_OK;
    }
    default:
        return SYS_EINVAL;
    }
}

void thmapp_init(struct thmapp *a, struct brapp *b, struct thmapp_ref *ref, uint32_t max, int columns)
{
    *a = (struct thmapp){ .b = b, .ref = ref, .max = max, .columns = columns != 0 };
    brapp_more(b, more, a);
}
