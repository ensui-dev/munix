/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Apps as files on a volume. See munix/appfiles.h. */
#include "munix/appfiles.h"
#include "munix/app_loader.h"

#define CHUNK 64u                                /* sectors a read: whoever plays music waits for one at most */

static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int order(const char *a, const char *b)
{
    while (*a && low(*a) == low(*b)) { a++; b++; }
    return low((unsigned char)*a) - low((unsigned char)*b);
}

/* the version as the file says it, or "" with anything in it that isn't between '+' and 'z': it goes to the screen. d is all 0 */
static void version(char *d, const char *s)
{
    for (unsigned k = 0; s[k]; k++) {
        unsigned c = (uint8_t)s[k];
        if (k == APP_VERSION_LEN - 1u || c - '+' > (unsigned)('z' - '+')) { d[0] = 0; return; }
        d[k] = (char)c;
    }
}

static unsigned judge(const struct appfiles *a, const struct mapp_header *h, uint32_t size)
{
    if (size < sizeof *h || h->magic != MAPP_MAGIC || !h->version) return APP_WHY_NOT_APP;
    if (h->version != MAPP_VERSION) return APP_WHY_NEWER;
    int vm = h->type == MAPP_TYPE_WASM;
    if (h->type == MAPP_TYPE_CONFINED) {
        uint32_t k = h->flags >> 16 & 31u;
        if (!a->safe) return APP_WHY_KIND;
        if ((h->abi >> 16) != (a->abi >> 16) || (h->abi & 0xFFFFu) > (a->abi & 0xFFFFu)) return APP_WHY_NEWER;
        if (sizeof *h + (uint64_t)h->code_size + h->data_size + (uint64_t)h->nrel * 4u != size) return APP_WHY_CUT;
        if ((uint64_t)h->data_size + h->bss_size + h->stack_size + 300u > 1u << k || size > a->arena) return APP_WHY_BIG;
        return h->perms & ~a->allow ? APP_WHY_ASKS : APP_WHY_OK;
    }
    if (!vm && h->type != MAPP_TYPE_APP) return APP_WHY_NOT_APP;
    if (vm && !a->vm) return APP_WHY_KIND;
    if (!vm && !a->bare) return APP_WHY_BARE;
    if ((h->abi >> 16) != (a->abi >> 16) || (h->abi & 0xFFFFu) > (a->abi & 0xFFFFu)) return APP_WHY_NEWER;
    if (sizeof *h + (uint64_t)h->code_size + h->data_size + (uint64_t)h->nrel * 4u != size) return APP_WHY_CUT;
    if (vm ? (uint64_t)size + (h->bss_size ? h->bss_size : 65536u) > a->vm : app_need(h) > (a->arena & ~7u) || ((size + 511u) & ~511u) > a->arena) return APP_WHY_BIG;
    return h->perms & ~a->allow ? APP_WHY_ASKS : APP_WHY_OK;
}

static void add(struct appfiles *a, struct fs_vol *v, unsigned vol, uint32_t gen, uint32_t changes)
{
    const struct fs_entry *e = a->ent;
    const struct mapp_header *h = a->sect;
    struct app_item f = { .vol = (uint8_t)vol, .how = e->contiguous ? APP_ITEM_RUN : 0, .cluster = e->cluster, .gen = gen, .changes = changes,
                         .size = e->size > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)e->size };
    f.why = APP_WHY_NOT_APP;
    if (f.size && f.cluster) {
        if (f.cluster - 2u >= v->clusters || (a->stop && a->stop()) || v->read(v->ctx, v->data_lba + (f.cluster - 2u) * v->spc, 1, a->sect))
            f.why = APP_WHY_READ;
        else
            f.why = (uint8_t)judge(a, h, f.size);
    }
    unsigned k = 0;
    if (f.why != APP_WHY_READ && f.why != APP_WHY_NOT_APP) {
        for (; k < MAPP_NAME_LEN && h->name[k]; k++) f.name[k] = h->name[k] >= ' ' && h->name[k] <= '~' ? h->name[k] : '?';
        if (h->type == MAPP_TYPE_WASM) f.how |= APP_ITEM_VM;
        if (h->type == MAPP_TYPE_CONFINED) f.how |= APP_ITEM_CONFINED;
        f.perms = h->perms;
        if (h->version == MAPP_VERSION) version(f.version, h->app_version);
    }
    if (!k)
        for (; k < MAPP_NAME_LEN && e->name[k] && e->name[k] != '.'; k++)
            f.name[k] = e->name[k] >= ' ' && e->name[k] <= '~' ? e->name[k] : '?';
    unsigned at = a->n;
    if (at == a->max) {                          /* full: one that can't start goes first, then the last of the names */
        a->more++;
        while (at && !a->f[at - 1u].why) at--;
        if (!at && !f.why) at = a->n;
        if (!at || ((f.why || !a->f[at - 1u].why) && order(f.name, a->f[at - 1u].name) >= 0)) return;
        a->n--;
        for (unsigned i = --at; i < a->n; i++) { a->f[i] = a->f[i + 1u]; a->place[i] = a->place[i + 1u]; }
        at = a->n;
    }
    for (; at && order(f.name, a->f[at - 1u].name) < 0; at--) { a->f[at] = a->f[at - 1u]; a->place[at] = a->place[at - 1u]; }
    a->f[at] = f;
    a->place[at] = APPFILES_PLACE(&f);
    a->n++;
}

static const char *const ext[1] = { "MAPP" };

/* the folder in a->ent: its apps, or (find) the folder of that name in it, then in a->ent: 1 = found */
static int folder(struct appfiles *a, struct fs_vol *v, unsigned vol, uint32_t gen, uint32_t changes, const char *find)
{
    struct fs_entry *e = a->ent;
    int r = fs_opendir(v, a->dir, e);
    if (r) return r;
    fs_dir_filter(a->dir, ext, 1);
    fs_dir_turn(a->dir, a->stop);
    while ((r = fs_readdir(a->dir, e)) > 0) {
        if (find) { if ((e->attr & FS_ATTR_DIR) && !order(e->name, find)) return 1; }
        else if (!(e->attr & FS_ATTR_DIR) && e->name[0] != '.') add(a, v, vol, gen, changes);   /* (._name: a Mac's own) */
    }
    return r;
}

int appfiles_scan(struct appfiles *a, struct fs_vol *v, unsigned vol)
{
    struct fs_entry *e = a->ent;
    struct fs_dir_pos at;
    uint32_t gen = v->gen, changes = v->changes, left = APPFILES_FOLDERS;
    int r, bad = 0;
    e->cluster = 0;                              /* the root */
    if ((r = fs_opendir(v, a->dir, e))) return r;
    for (;;) {
        fs_dir_filter(a->dir, ext, 1);
        fs_dir_turn(a->dir, a->stop);
        if ((r = fs_readdir(a->dir, e)) <= 0) return r ? r : bad;
        int home = !order(e->name, FS_HOME);
        if (!(e->attr & FS_ATTR_DIR)) {
            if (e->name[0] != '.') add(a, v, vol, gen, changes);
            continue;
        }
        if (!home && (e->name[0] == '.' || (e->attr & (FS_ATTR_HIDDEN | FS_ATTR_SYSTEM)) || !left)) continue;
        if (!home) left--;
        fs_dir_tell(a->dir, &at);
        r = home ? folder(a, v, vol, gen, changes, "APPS") : 1;
        if (r > 0) r = folder(a, v, vol, gen, changes, 0);
        if (a->stop && a->stop()) return FS_EIO;
        if (r < 0) bad = r;                      /* one bad folder doesn't hide the others' apps */
        fs_dir_back(a->dir, &at);
    }
}

int32_t appfiles_load(struct fs_vol *v, const struct app_item *f, void *dst, uint32_t max)
{
    uint32_t need = (f->size + 511u) / 512u, done = 0, c = f->cluster;
    if (need > max / 512u) return FS_ENOSPC;
    while (done < need) {
        uint32_t run = 1, want = need - done < CHUNK ? need - done : CHUNK, next = c + 1u;
        if (c - 2u >= v->clusters) return FS_ERANGE;
        while (run * v->spc < want) {            /* the clusters that follow each other, up to one read's worth */
            if (!(f->how & APP_ITEM_RUN)) {
                int e = fs_next_cluster(v, c + run - 1u, &next);
                if (e) return e;
                if (next != c + run) break;
            }
            run++;
            next = c + run;
        }
        if (run > v->clusters - (c - 2u)) return FS_ERANGE;
        uint32_t n = run * v->spc < need - done ? run * v->spc : need - done;
        for (uint32_t i = 0; i < n; i += CHUNK)
            if (v->read(v->ctx, v->data_lba + (c - 2u) * v->spc + i, n - i < CHUNK ? n - i : CHUNK, (uint8_t *)dst + (done + i) * 512u))
                return FS_EIO;
        if (v->gen != f->gen || v->changes != f->changes) return FS_ESTALE;      /* another card, or the file may be gone */
        done += n;
        if (done < need && !(f->how & APP_ITEM_RUN) && next == c + run) {
            int e = fs_next_cluster(v, c + run - 1u, &next);
            if (e) return e;
        }
        c = next;
    }
    return (int32_t)f->size;
}
