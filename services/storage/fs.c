/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * FAT32 and exFAT, read-only. See munix/fs.h. Written from the published on-disk format descriptions
 * (Microsoft FAT32 "fatgen103", Microsoft exFAT specification); no code from other implementations.
 */
#include <stdint.h>
#include "munix/fs.h"

#define END_OF_CHAIN 0xFFFFFFFFu

#ifdef CFG_STORAGE_FOLDER
const char fs_home[] = CFG_STORAGE_FOLDER;
#else
const char fs_home[] = ".munix";
#endif

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

static uint32_t clus_lba(const struct fs_vol *v, uint32_t c) { return v->data_lba + (c - 2u) * v->spc; }
static int clus_ok(const struct fs_vol *v, uint32_t c) { return c >= 2u && c < v->clusters + 2u; }

static char ascii(uint32_t u) { return u >= 32u && u < 127u ? (char)u : '?'; }

/* a long name's UTF-16 unit u appended to name (UTF-8, at most FS_NAME_MAX bytes, never a part of a character):
   a high surrogate waits in *hi for its low half; a lone half or a control character is '?'. Returns 0 once a
   character no longer fits (the name ends before it). */
static int put16(char *name, uint32_t *n, uint16_t *hi, uint32_t u)
{
    if (u >= 32u && u < 127u && !*hi) {         /* the common case: ASCII, one byte */
        if (*n + 1u > FS_NAME_MAX) return 0;
        name[(*n)++] = (char)u;
        return 1;
    }
    uint32_t c;
    if (u >= 0xD800u && u < 0xDC00u) {          /* high surrogate: wait for the low one */
        if (*hi && !put16(name, n, &(uint16_t){ 0 }, '?')) return 0;
        *hi = (uint16_t)u;
        return 1;
    }
    if (u >= 0xDC00u && u < 0xE000u) {
        if (!*hi) { c = '?'; } else { c = 0x10000u + ((uint32_t)(*hi - 0xD800u) << 10) + (u - 0xDC00u); *hi = 0; }
    } else {
        if (*hi) { *hi = 0; if (!put16(name, n, hi, '?')) return 0; }
        c = u < 32u || u == 127u ? '?' : u;
    }
    unsigned len = c < 0x80u ? 1u : c < 0x800u ? 2u : c < 0x10000u ? 3u : 4u;
    if (*n + len > FS_NAME_MAX) return 0;
    char *o = name + *n;
    if (len == 1) o[0] = (char)c;
    else if (len == 2) { o[0] = (char)(0xC0u | c >> 6); o[1] = (char)(0x80u | (c & 63u)); }
    else if (len == 3) { o[0] = (char)(0xE0u | c >> 12); o[1] = (char)(0x80u | (c >> 6 & 63u)); o[2] = (char)(0x80u | (c & 63u)); }
    else { o[0] = (char)(0xF0u | c >> 18); o[1] = (char)(0x80u | (c >> 12 & 63u)); o[2] = (char)(0x80u | (c >> 6 & 63u));
           o[3] = (char)(0x80u | (c & 63u)); }
    *n += len;
    return 1;
}

/* up to 11 characters, one byte (w = 1) or UTF-16LE (w = 2) each, to the first 0, trailing spaces dropped; FAT32's
   "NO NAME" = none, and so is a field of zeros (some formatters leave it empty) */
static void set_label(struct fs_vol *v, const uint8_t *s, int w)
{
    int n = 0;
    for (int i = 0; i < 11; i++) {
        uint32_t c = w == 1 ? s[i] : (uint32_t)(s[2 * i] | s[2 * i + 1] << 8);
        if (!c) break;
        v->label[i] = ascii(c);
        if (c != ' ') n = i + 1;
    }
    v->label[n] = 0;
    static const char none[] = "NO NAME";
    int k = 0;
    while (k < 8 && v->label[k] == none[k]) k++;
    if (w == 1 && k == 8) v->label[0] = 0;
}

/* v's fields from the boot sector, read into the FAT window's memory */
static int mount_core(struct fs_vol *v, fs_read_fn read, void *ctx, uint32_t start, uint32_t sectors)
{
    const uint8_t *b = (const uint8_t *)v->fat_buf;
    v->start = start;
    v->sectors = sectors;
    v->fat_cached = 0xFFFFFFFFu;
    v->clusters = 0;
    v->type = 0;
    v->label[0] = 0;
    if (read(ctx, start, 1, v->fat_buf))
        return FS_EIO;
    if (b[510] != 0x55u || b[511] != 0xAAu)
        return FS_EFORMAT;

    if (b[3] == 'E' && b[4] == 'X' && b[5] == 'F' && b[6] == 'A' && b[7] == 'T' && b[8] == ' ') {
        if (b[108] != 9u || b[109] > 16u || b[110] < 1u)   /* 512-byte sectors, <= 32 MiB clusters, >= 1 FAT */
            return FS_EFORMAT;
        v->type = FS_EXFAT;
        v->spc = 1u << b[109];
        v->fat_lba = start + le32(b + 80);
        v->fat_sectors = le32(b + 84);
        v->data_lba = start + le32(b + 88);
        v->clusters = le32(b + 92);
        v->root = le32(b + 96);
        v->serial = le32(b + 100);
    } else {
        uint32_t bps = le16(b + 11), spc = b[13], rsvd = le16(b + 14), nfats = b[16];
        uint32_t fatsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
        uint32_t tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);
        if (bps != 512u || !spc || (spc & (spc - 1u)) || !rsvd || !nfats || !fatsz || le16(b + 17))
            return FS_EFORMAT;                   /* root entry count must be 0 on FAT32 */
        v->type = FS_FAT32;
        v->spc = spc;
        v->fat_lba = start + rsvd;
        v->fat_sectors = fatsz;
        if (tot > sectors || fatsz > tot / nfats || tot <= rsvd + nfats * fatsz)      /* (no wrap: the product is at most tot) */
            return FS_EFORMAT;
        v->data_lba = start + rsvd + nfats * fatsz;
        v->clusters = (tot - rsvd - nfats * fatsz) / spc;
        if (v->clusters < 65525u)                /* FAT12 / FAT16 by the spec's rule: not supported */
            return FS_EFORMAT;
        v->root = le32(b + 44);
        v->serial = le32(b + 67);
        set_label(v, b + 71, 1);
    }
    uint32_t fat = v->fat_lba - start, data = v->data_lba - start;       /* all of it within the volume, no sum wraps */
    if (data >= sectors || fat >= sectors || v->fat_sectors > sectors - fat || !clus_ok(v, v->root) ||
        (uint64_t)v->clusters * v->spc > sectors - data)
        return FS_EFORMAT;
    return FS_OK;
}

int fs_mount(struct fs_vol *v, fs_read_fn read, void *ctx, uint32_t start, uint32_t sectors)
{
    v->read = read;
    v->ctx = ctx;
    v->share = 0;
    v->gen = v->changes = 0;
    return mount_core(v, read, ctx, start, sectors);
}

/* ---- a shared volume: steps in the device's task (named in blk.c, which runs no others) ---- */
struct mount_step { struct fs_vol *v; const struct fs_share *s; fs_read_fn read; void *ctx; uint32_t start, sectors; };
int fs_mount_step(void *arg)
{
    struct mount_step *m = arg;
    struct fs_vol *v = m->v;
    v->gen |= 1u;
    __asm volatile("" ::: "memory");
    v->share = m->s;
    v->read = m->read;
    v->ctx = m->ctx;
    int e = m->read ? mount_core(v, m->s->raw, m->s->raw_ctx, m->start, m->sectors) : FS_EIO;
    if (e) { v->clusters = 0; v->type = 0; }     /* (no cluster is in it: opening fails) */
    __asm volatile("" ::: "memory");
    v->gen++;
    return e;
}
int fs_mount_shared(struct fs_vol *v, const struct fs_share *s, fs_read_fn read, void *ctx, uint32_t start,
                    uint32_t sectors)
{
    struct mount_step m = { v, s, read, ctx, start, sectors };
    return s->run(s->ctx, fs_mount_step, &m);
}
void fs_unmount_shared(struct fs_vol *v)
{
    struct mount_step m = { v, v->share, 0, 0, 0, 0 };
    if (v->share) (void)v->share->run(v->share->ctx, fs_mount_step, &m);
}

/* the chain from cluster c: *len clusters that follow each other (at most limit, at most to the end of the window), then
   *next, which may be c + *len again where the window or the limit ended */
struct chain_step { struct fs_vol *v; uint32_t gen, c, limit, len, next; };
int fs_chain_step(void *arg)
{
    struct chain_step *k = arg;
    struct fs_vol *v = k->v;
    if (v->gen != k->gen)
        return FS_ESTALE;
    if (!clus_ok(v, k->c))
        return FS_ERANGE;
    uint32_t sec = k->c / 128u;                  /* 4-byte entries on both formats */
    if (sec >= v->fat_sectors)
        return FS_ERANGE;
    uint32_t base = sec - sec % FS_FAT_WINDOW, cnt = v->fat_sectors - base;
    if (cnt > FS_FAT_WINDOW)
        cnt = FS_FAT_WINDOW;
    if (v->fat_cached != base) {
        v->fat_cached = 0xFFFFFFFFu;             /* a failed read leaves nothing cached */
        int e = v->share ? v->share->raw(v->share->raw_ctx, v->fat_lba + base, cnt, v->fat_buf)
                         : v->read(v->ctx, v->fat_lba + base, cnt, v->fat_buf);
        if (e)
            return FS_EIO;
        v->fat_cached = base;
    }
    uint32_t c = k->c, end = (base + cnt) * 128u, mask = v->type == FS_FAT32 ? 0x0FFFFFFFu : 0xFFFFFFFFu, n;
    const uint32_t *f = v->fat_buf + (c - base * 128u);
    if (k->limit < end - c)
        end = c + k->limit;
    do {
        n = *f++ & mask;
        c++;
    } while (n == c && c < end);
    k->len = c - k->c;
    k->next = n >= (0xFFFFFFF8u & mask) ? END_OF_CHAIN : n;
    if (!clus_ok(v, c - 1u) || (k->next != END_OF_CHAIN && !clus_ok(v, n)))
        return FS_ERANGE;                        /* free (0), bad (0x...7) or out of range inside a chain */
    return FS_OK;
}
int (*fs_late)(void);
static int chain(struct fs_vol *v, struct chain_step *k)
{
    if (fs_late && fs_late()) return FS_EIO;
    if (!v->share)
        return fs_chain_step(k);
    return v->share->run(v->share->ctx, fs_chain_step, k);
}

int fs_next_cluster(struct fs_vol *v, uint32_t c, uint32_t *next)
{
    struct chain_step k = { .v = v, .gen = v->gen, .c = c, .limit = 1 };
    int e = chain(v, &k);
    if (!e)
        *next = k.next;
    return e;
}

int fs_opendir(struct fs_vol *v, struct fs_dir *d, const struct fs_entry *dir)
{
    *d = (struct fs_dir){ .v = v, .gen = v->gen, .buf_lba = 0xFFFFFFFFu };
    if (d->gen & 1u)
        return FS_ESTALE;
    __asm volatile("" ::: "memory");
    if (!dir || !dir->cluster) {
        d->cluster = v->root;                    /* the root uses the FAT on both formats */
        d->root = 1;
    } else {
        if (!(dir->attr & FS_ATTR_DIR))
            return FS_EFORMAT;
        d->cluster = dir->cluster;
        if (dir->contiguous) {
            uint64_t cb = (uint64_t)v->spc * 512u;
            uint64_t nc = (dir->size + cb - 1u) / cb;
            if (!nc)
                d->end = 1;
            d->contiguous = 1;
            d->left = nc ? (uint32_t)(nc - 1u) : 0u;
        }
    }
    d->first = d->mark = d->cluster;
    int ok = clus_ok(v, d->cluster);
    __asm volatile("" ::: "memory");
    return v->gen != d->gen ? FS_ESTALE : ok ? FS_OK : FS_ERANGE;
}

/* the next 32-byte directory record, a pointer into the window (good until the next call); 1 = got, 0 = end of the
   directory */
static int next_rec(struct fs_dir *d, const uint8_t **out)
{
    if (d->gen != d->v->gen)                     /* (also for what is in the window: never a half of each) */
        return FS_ESTALE;
    if (d->end)
        return 0;
    if (d->off >= 512u) {
        d->off = 0;
        if (++d->sec >= d->v->spc) {
            d->sec = 0;
            if ((d->seen += d->v->spc) >= FS_DIR_SECTORS) return FS_ERANGE;
            if (d->contiguous) {
                if (!d->left) { d->end = 1; return 0; }
                d->left--;
                d->cluster++;
            } else {
                struct chain_step k = { .v = d->v, .gen = d->gen, .c = d->cluster, .limit = 1 };
                int e = chain(d->v, &k);
                if (e)
                    return e;
                if (k.next == END_OF_CHAIN) { d->end = 1; return 0; }
                /* a ring: back at the start, or at the mark, which moves on after 1, 2, 4, 8, ... clusters (Brent) */
                if (k.next == d->first || k.next == d->mark) return FS_ERANGE;
                if (!(d->seen & (d->seen - 1u))) d->mark = k.next;
                d->cluster = k.next;
            }
        }
    }
    if (!clus_ok(d->v, d->cluster))
        return FS_ERANGE;
    uint32_t lba = clus_lba(d->v, d->cluster) + d->sec;
    if (d->buf_lba == 0xFFFFFFFFu || lba < d->buf_lba || lba - d->buf_lba >= d->buf_n) {
        uint32_t n = d->v->spc - d->sec;        /* the rest of this cluster, at most the window */
        if (n > FS_DIR_WINDOW)
            n = FS_DIR_WINDOW;
        d->buf_lba = 0xFFFFFFFFu;
        int e = (fs_late && fs_late()) || (d->turn && d->turn()) ? -1 : d->v->read(d->v->ctx, lba, n, d->buf);
        if (d->gen != d->v->gen)                 /* (lba may be of another volume by now) */
            return FS_ESTALE;
        if (e)
            return FS_EIO;
        d->buf_lba = lba;
        d->buf_n = n;
    }
    *out = (const uint8_t *)d->buf + (lba - d->buf_lba) * 512u + d->off;
    d->off += 32u;
    return 1;
}

/* the filter (fs_dir_filter): do the name's n UTF-16 units end in "." + one of the extensions? ASCII,
   case-insensitive; no filter: yes */
static unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32u : c; }
static int ext_ok(const struct fs_dir *d, const uint16_t *u, unsigned n)
{
    if (!d->exts)
        return 1;
    unsigned dot = n;
    while (dot && u[dot - 1u] != '.')
        dot--;
    if (!dot)
        return 0;
    for (unsigned k = 0; k < d->nexts; k++) {
        const char *x = d->exts[k];
        unsigned i = 0;
        while (dot + i < n && x[i] && u[dot + i] < 0x80u && lower(u[dot + i]) == lower((unsigned char)x[i]))
            i++;
        if (dot + i == n && !x[i])
            return 1;
    }
    return 0;
}

static int readdir_fat32(struct fs_dir *d, struct fs_entry *e)
{
    const uint8_t *r;
    uint16_t lfn[260];
    int have_lfn = 0, lfn_n = 0;
    uint8_t lfn_sum = 0, lfn_next = 0;
    for (;;) {
        int g = next_rec(d, &r);
        if (g <= 0)
            return g;
        if (r[0] == 0x00u) {                     /* end marker */
            d->end = 1;
            return 0;
        }
        if (r[0] == 0xE5u) {                     /* deleted */
            have_lfn = 0;
            continue;
        }
        if ((r[11] & 0x3Fu) == 0x0Fu) {          /* long-name piece, last piece first */
            uint8_t seq = r[0] & 0x1Fu;
            if (r[0] & 0x40u) {
                have_lfn = 1;
                lfn_n = seq * 13;
                lfn_sum = r[13];
                lfn_next = seq;
                if (lfn_n > 255) { have_lfn = 0; continue; }
            }                                    /* (every piece is needed, so all of lfn[0 .. lfn_n) gets written) */
            if (!have_lfn || seq != lfn_next || r[13] != lfn_sum || seq == 0) {
                have_lfn = 0;
                continue;
            }
            static const uint8_t pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (int i = 0; i < 13; i++)
                lfn[(seq - 1) * 13 + i] = (uint16_t)le16(r + pos[i]);
            lfn_next = (uint8_t)(seq - 1u);
            continue;
        }
        if (r[11] & 0x08u) {                     /* volume label */
            if (d->root) set_label(d->v, r, 1);
            have_lfn = 0;
            continue;
        }
        /* short entry: checksum of the 11-byte name decides whether the long name belongs to it */
        uint8_t sum = 0;
        for (int i = 0; i < 11; i++)
            sum = (uint8_t)(((sum & 1u) << 7) + (sum >> 1) + r[i]);
        uint32_t n = 0;
        int is_dir = (r[11] & 0x10u) != 0;
        if (have_lfn && lfn_next == 0 && sum == lfn_sum) {   /* the long name, UTF-16 into UTF-8 */
            int units = 0;
            while (units < lfn_n && lfn[units] != 0x0000u && lfn[units] != 0xFFFFu)
                units++;
            if (!is_dir && !ext_ok(d, lfn, (unsigned)units)) { have_lfn = 0; continue; }   /* no name built */
            uint16_t hi = 0;
            int room = 1;
            for (int i = 0; room && i < units; i++)
                room = put16(e->name, &n, &hi, lfn[i]);
            if (room && hi) (void)put16(e->name, &n, &(uint16_t){ 0 }, '?');
        } else {
            if (!is_dir && d->exts) {            /* the 8.3 extension */
                uint16_t x[4] = { '.', 0, 0, 0 };
                unsigned xn = 1;
                for (int i = 8; i < 11 && r[i] != ' '; i++)
                    x[xn++] = r[i];
                if (xn == 1 || !ext_ok(d, x, xn)) { have_lfn = 0; continue; }
            }
            for (int i = 0; i < 8 && r[i] != ' '; i++)
                e->name[n++] = ascii(i == 0 && r[0] == 0x05u ? 0xE5u : r[i]);
            if (r[8] != ' ') {
                e->name[n++] = '.';
                for (int i = 8; i < 11 && r[i] != ' '; i++)
                    e->name[n++] = ascii(r[i]);
            }
        }
        e->name[n] = 0;
        have_lfn = 0;
        if (e->name[0] == '.' && (e->name[1] == 0 || (e->name[1] == '.' && e->name[2] == 0)))
            continue;
        e->attr = r[11];
        e->contiguous = 0;
        e->cluster = le16(r + 20) << 16 | le16(r + 26);
        e->size = le32(r + 28);
        e->time = le16(r + 24) << 16 | le16(r + 22);
        return 1;
    }
}

static int readdir_exfat(struct fs_dir *d, struct fs_entry *e)
{
    const uint8_t *r;
    uint16_t u[255];                             /* the name's UTF-16 units: the filter looks at its end first */
    int held = 0;                                /* r is a record not looked at yet */
    for (;;) {
        int g = held ? 1 : next_rec(d, &r);
        held = 0;
        if (g <= 0)
            return g;
        if (r[0] == 0x00u) {                     /* end of directory */
            d->end = 1;
            return 0;
        }
        if (r[0] == 0x83u && d->root) {          /* the volume label: up to 11 UTF-16 characters */
            uint8_t lb[22] = { 0 };
            for (uint32_t i = 0; i < 2u * (r[1] < 11u ? r[1] : 11u); i++) lb[i] = r[2 + i];
            set_label(d->v, lb, 2);
            continue;
        }
        if (r[0] != 0x85u)                       /* only in-use file entries start a set */
            continue;
        uint32_t sec_count = r[1];
        uint8_t attr = (uint8_t)le16(r + 4);
        uint32_t time = le32(r + 12);
        if (sec_count < 2u)
            continue;
        if ((g = next_rec(d, &r)) <= 0)
            return g < 0 ? g : FS_EFORMAT;
        if (r[0] != 0xC0u) {                     /* a stream extension must follow; else a set cut off in the middle (a
                                                    power cut), and this record may be the next set's first */
            held = 1;
            continue;
        }
        uint32_t name_len = r[3];
        e->contiguous = (r[1] & 0x02u) ? 1u : 0u;
        e->cluster = le32(r + 20);
        e->size = le64(r + 24);
        e->attr = attr;
        e->time = time;
        uint32_t n = 0, units = 0;               /* bytes of UTF-8 out, UTF-16 units in */
        for (uint32_t k = 2; k <= sec_count; k++) {
            if ((g = next_rec(d, &r)) <= 0)
                return g < 0 ? g : FS_EFORMAT;
            if (r[0] < 0xC0u) { held = 1; break; }       /* cut off, as above */
            if (r[0] != 0xC1u)                   /* file name entries; others (vendor) are skipped */
                continue;
            for (int i = 0; i < 15 && units < name_len; i++, units++)
                u[units] = (uint16_t)le16(r + 2 + 2 * i);
        }
        if (held)
            continue;
        if (!(attr & 0x10u) && !ext_ok(d, u, units))
            continue;                            /* filtered out: no name built */
        uint16_t hi = 0;
        int room = 1;
        for (uint32_t i = 0; room && i < units; i++)
            room = put16(e->name, &n, &hi, u[i]);
        if (room && hi) (void)put16(e->name, &n, &(uint16_t){ 0 }, '?');
        e->name[n] = 0;
        return 1;
    }
}

int fs_readdir(struct fs_dir *d, struct fs_entry *e)
{
    return d->v->type == FS_EXFAT ? readdir_exfat(d, e) : readdir_fat32(d, e);
}

void fs_dir_filter(struct fs_dir *d, const char *const *exts, unsigned n)
{
    d->exts = n ? exts : 0;
    d->nexts = exts ? n : 0u;
}

int fs_extents(struct fs_vol *v, const struct fs_entry *e, struct fs_extent *x, uint32_t max, uint32_t *n,
               uint32_t *total)
{
    *n = 0;
    if (total)
        *total = 0;
    if (!e->cluster || !e->size)
        return FS_OK;
    uint32_t gen = v->gen;
    if (gen & 1u)
        return FS_ESTALE;
    uint64_t cb = (uint64_t)v->spc * 512u;
    if (e->size > v->clusters * cb)              /* larger than its volume (first: near 2^64 the next sum wraps) */
        return FS_ERANGE;
    uint64_t need = (e->size + cb - 1u) / cb;    /* clusters holding the data */
    if (!clus_ok(v, e->cluster))
        return FS_ERANGE;
    if (e->contiguous) {
        if (e->cluster - 2u + need > v->clusters)
            return FS_ERANGE;
        if (total)
            *total = 1;
        if (!max)
            return FS_ENOSPC;
        x[0].lba = clus_lba(v, e->cluster);
        x[0].sectors = (uint32_t)(need * v->spc);
        *n = 1;
        return FS_OK;
    }
    uint32_t runs = 0, run_start = e->cluster, run_len = 1;
    uint64_t left = need - 1u;                   /* clusters after the run's last one */
    int full = 0;
    struct chain_step k = { .v = v, .gen = gen, .c = e->cluster };
    for (unsigned steps = 0;;) {
        if (steps++ >= FS_STEPS) return FS_ERANGE;               /* a chain can be a ring, as long as the size lets it */
        k.next = END_OF_CHAIN;
        if (left) {
            k.limit = left < 0xFFFFFFFFu ? (uint32_t)left : 0xFFFFFFFFu;
            int r = chain(v, &k);
            if (r)
                return r;
            if (k.next == END_OF_CHAIN)
                return FS_EFORMAT;               /* the chain is shorter than the size */
            run_len += k.len - 1u;
            left -= k.len;                       /* (len <= left: its last step is to next) */
            uint32_t last = k.c + k.len - 1u;
            k.c = k.next;
            if (k.next == last + 1u) { run_len++; continue; }
        }
        if (runs < max) {
            x[runs].lba = clus_lba(v, run_start);
            x[runs].sectors = run_len * v->spc;
        } else {
            full = 1;
        }
        runs++;
        if (k.next == END_OF_CHAIN)
            break;
        run_start = k.next;
        run_len = 1;
    }
    *n = runs < max ? runs : max;
    if (total)
        *total = runs;
    return full ? FS_ENOSPC : FS_OK;
}
