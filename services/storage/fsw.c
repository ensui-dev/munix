/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * FAT32 and exFAT, the first writes. See munix/fsw.h. Written from the published on-disk format descriptions
 * (Microsoft FAT32 "fatgen103", Microsoft exFAT specification); no code from other implementations.
 */
#include <stdint.h>
#include "munix/fsw.h"

#define EOC      0xFFFFFFFFu
#define SLOTS    16u                             /* directory records in a sector */
#define DATE     (46u << 9 | 1u << 5 | 1u)       /* 2026-01-01: the player has no calendar */

static uint32_t g16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t g32(const uint8_t *p) { return g16(p) | g16(p + 2) << 16; }
static void s16(uint8_t *p, uint32_t x) { p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); }
static void s32(uint8_t *p, uint32_t x) { s16(p, x); s16(p + 2, x >> 16); }
static uint32_t clus_lba(const struct fs_vol *v, uint32_t c) { return v->data_lba + (c - 2u) * v->spc; }
static int clus_ok(const struct fs_vol *v, uint32_t c) { return c >= 2u && c < v->clusters + 2u; }

/* FNV-1a over a sector: what was written against what is read back */
static uint32_t sum(const uint32_t *b)
{
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < 128u; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

/* in the caller's task; what was read counts only if the volume is still the one opened */
static int rd(struct fsw *w, uint32_t lba, uint32_t n, void *b)
{
    int e = w->v->read(w->v->ctx, lba, n, b);
    __asm volatile("" ::: "memory");
    return w->v->gen != w->vgen ? FSW_ESTALE : e ? FS_EIO : 0;
}

/* One write, in turn with everybody's reads: on a shared volume in the task of its block server. The volume is looked
   at in the same step, so a write never lands on a card put in meanwhile. meta: the FAT, the bitmap or a folder: a
   window of the FAT read before is out of date, and so is what others found on the volume (v->changes). */
struct write_step { struct fsw *w; uint32_t lba, n; const void *b; int meta; };
int fsw_write_step(void *arg)
{
    struct write_step *k = arg;
    struct fs_vol *v = k->w->v;
    if (v->gen != k->w->vgen) return FSW_ESTALE;
    int e = k->w->write(v->share ? v->share->raw_ctx : v->ctx, k->lba, k->n, k->b);
    if (k->meta) {                               /* (after an error too: it may have been written all the same) */
        v->fat_cached = EOC;
        v->changes++;
    }
    return e ? FS_EIO : 0;
}

/* the only way to the device: never the boot sector, never outside the volume */
static int out(struct fsw *w, uint32_t lba, uint32_t n, const void *b, int meta)
{
    const struct fs_vol *v = w->v;
    if (!n || lba <= v->start || n > v->sectors || lba - v->start > v->sectors - n) return FS_ERANGE;
    struct write_step k = { w, lba, n, b, meta };
    if (w->turn) w->turn(w->turn_ctx, 1);
    int e = v->share ? v->share->run(v->share->ctx, fsw_write_step, &k) : fsw_write_step(&k);
    if (w->turn) w->turn(w->turn_ctx, 0);
    if (!v->share) return e;
    return e == 0 || e == FSW_ESTALE ? e : FS_EIO;
}

/* w->buf to a sector of the FAT, the bitmap or a folder, read back; w->buf holds it afterwards */
static int put(struct fsw *w, uint32_t lba)
{
    uint32_t h = sum(w->buf);
    int e = out(w, lba, 1, w->buf, 1);
    if (!e) e = rd(w, lba, 1, w->buf);
    return e ? e : sum(w->buf) == h ? 0 : FS_EIO;
}

/* ---- opening --------------------------------------------------------------------------------------------------- */
void fsw_close(struct fsw *w) { w->v = w->sound = 0; w->gen++; }

int fsw_open(struct fsw *w, struct fs_vol *v, fsw_write_fn write, uint32_t *win, uint32_t nwin)
{
    const uint8_t *b = (const uint8_t *)w->buf;
    w->gen++;
    w->v = v;
    w->vgen = v->gen;
    w->write = write;
    w->win = win && nwin ? win : w->buf;
    w->nwin = win && nwin ? nwin : 1u;
    w->nmap = w->nfats = w->info_lba = 0;
    int dirty = 0, e = fs_state(v) != FS_READY ? FSW_ESTALE : rd(w, v->start, 1, w->buf);
    if (!e && !write) e = FSW_EROFS;
    if (!e && v->type == FS_EXFAT) {
        uint32_t flags = g16(b + 106);
        if (b[110] != 1u || (flags & 5u)) e = FSW_EROFS;      /* two FATs (TexFAT), or a failing medium */
        dirty = (flags & 2u) != 0;
        uint32_t c = v->root, seen = 0;
        while (!e && !w->nmap) {                 /* the root's bitmap record */
            for (uint32_t s = 0; !e && !w->nmap && s < v->spc; s++) {
                if ((e = rd(w, clus_lba(v, c) + s, 1, w->buf))) break;
                for (unsigned i = 0; i < SLOTS && !e; i++) {
                    const uint8_t *r = b + 32u * i;
                    if (!r[0]) { e = FS_EFORMAT; break; }
                    if (r[0] != 0x81u || (r[1] & 1u)) continue;
                    struct fs_entry m = { .cluster = g32(r + 20), .size = g32(r + 24) };
                    uint32_t total;
                    if (m.size < (v->clusters + 7u) / 8u) { e = FS_EFORMAT; break; }
                    if ((e = fs_extents(v, &m, w->map, 4, &w->nmap, &total)) == FS_ENOSPC) e = FSW_EROFS;
                    break;
                }
            }
            if (!e && !w->nmap) {
                e = (seen += v->spc) >= FS_DIR_SECTORS ? FS_ERANGE : fs_next_cluster(v, c, &c);      /* (a ring, as below) */
                if (!e && c == EOC) e = FS_EFORMAT;
            }
        }
    } else if (!e) {
        w->nfats = b[16];
        uint32_t info = g16(b + 48);
        if (info && info != 0xFFFFu && info < g16(b + 14)) w->info_lba = v->start + info;
        if (g16(b + 40) & 0x80u) e = FSW_EROFS;  /* only one of the FATs is kept up to date */
        if (!e) e = rd(w, v->fat_lba, 1, w->buf);
        if (!e && (w->buf[1] & 0x0C000000u) != 0x0C000000u) dirty = 1;   /* clean, and no disk error */
    }
    if (!e && dirty && (w->sound != v || w->sound_gen != v->gen)) e = FSW_EDIRTY;        /* (or found safe: fswcheck.h) */
    if (e) w->v = 0;
    return e;
}

/* ---- clusters -------------------------------------------------------------------------------------------------- */
/* the sector of the bitmap that holds cluster index i's bit */
static uint32_t bit_lba(const struct fsw *w, uint32_t i)
{
    uint32_t s = i / 4096u;
    for (uint32_t k = 0; k < w->nmap; k++) {
        if (s < w->map[k].sectors) return w->map[k].lba + s;
        s -= w->map[k].sectors;
    }
    return 0;
}

/* marks clusters c .. c + n - 1 used (a chain that ends there, on FAT32) or free */
static int mark(struct fsw *w, uint32_t c, uint32_t n, int used)
{
    struct fs_vol *v = w->v;
    uint32_t last = c + n - 1u;
    int e = 0;
    while (!e && c <= last) {
        if (v->type == FS_EXFAT) {
            uint32_t i = c - 2u, lba = bit_lba(w, i);
            if (!lba) return FS_EFORMAT;
            if ((e = rd(w, lba, 1, w->buf))) break;
            do {
                uint32_t m = 1u << (i & 31u);
                if (used) w->buf[i / 32u % 128u] |= m; else w->buf[i / 32u % 128u] &= ~m;
                i++; c++;
            } while (c <= last && i % 4096u);
            e = put(w, lba);
        } else {
            uint32_t s = c / 128u, from = c;
            for (uint32_t k = w->nfats; !e && k--;) {         /* the first FAT last: it is the one computers read */
                uint32_t lba = v->fat_lba + k * v->fat_sectors + s;
                if ((e = rd(w, lba, 1, w->buf))) break;
                for (c = from; c <= last && c / 128u == s; c++)
                    w->buf[c % 128u] = (w->buf[c % 128u] & 0xF0000000u) | (!used ? 0u : c == last ? 0x0FFFFFFFu : c + 1u);
                e = put(w, lba);
            }
        }
    }
    return e;
}

/* FAT32's free-space record: only advice for a computer, so an error here is none, and a torn one is ignored there */
static void info(struct fsw *w, uint32_t used, uint32_t freed)
{
    uint8_t *b = (uint8_t *)w->buf;
    if (!w->info_lba || rd(w, w->info_lba, 1, w->buf)) return;
    if (g32(b) != 0x41615252u || g32(b + 484) != 0x61417272u || g32(b + 488) == EOC) return;
    s32(b + 488, g32(b + 488) + freed - used);
    (void)put(w, w->info_lba);
}

/* a run of n free clusters, *c its first. FAT32: rather one whose FAT sectors are all its own, so that a torn FAT
   sector takes no other file's chain with it */
static int find_run(struct fsw *w, uint32_t n, uint32_t *c)
{
    struct fs_vol *v = w->v;
    int ex = v->type == FS_EXFAT;
    uint32_t end = v->clusters + 2u, run = 0, any = 0, avail = 0, after = 0, own = 0;
    const uint32_t per = ex ? 4096u : 128u;      /* clusters a sector tells about */
    for (uint32_t at = ex ? 0 : 2u, stop = ex ? v->clusters : end; at < stop;) {
        uint32_t s = at / per, k = w->nwin, lba = ex ? bit_lba(w, at) : v->fat_lba + s;
        if (!lba) return FS_EFORMAT;
        if (ex) while (k > 1u && bit_lba(w, at - at % per + (k - 1u) * per) != lba + k - 1u) k--;
        else if (k > v->fat_sectors - s) k = v->fat_sectors - s;
        int e = rd(w, lba, k, w->win);
        if (e) return e;
        for (; at < stop && at / per < s + k; at++) {
            uint32_t x = at - s * per;
            int is_free = ex ? !(w->win[x / 32u] >> (x & 31u) & 1u) : !(w->win[x] & 0x0FFFFFFFu);
            if (!is_free) { run = own = 0; continue; }
            avail++;
            run++;
            if (run >= n && !any) any = at + 1u - n;
            if (!ex) {
                own = own ? own + 1u : at % per == 0;      /* counted from a FAT sector's start */
                if (own >= n && ((at + 1u) % per == 0 || at + 1u == stop)) {
                    *c = at + 1u - own;
                    return 0;
                }
            }
        }
        if (any && (ex || ++after > 256u)) break;                    /* (long enough looked for a better one) */
    }
    if (!any) return avail >= n ? FSW_EPIECES : FSW_ENOSPC;
    *c = ex ? any + 2u : any;
    return 0;
}

/* ---- folders --------------------------------------------------------------------------------------------------- */
/* "NAME.EXT" into the 11 bytes of a FAT entry; 0 if it is no such name */
static int name_ch(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '~'; }
static int short11(const char *name, uint8_t *o)
{
    unsigned i = 0, k = 0;
    for (unsigned j = 0; j < 11u; j++) o[j] = ' ';
    for (; name[i] && name[i] != '.'; i++, k++) {
        if (k == 8u || !name_ch(name[i])) return 0;
        o[k] = (uint8_t)name[i];
    }
    if (!k) return 0;
    if (!name[i]) return 1;
    for (i++, k = 8; name[i]; i++, k++) {
        if (k == 11u || !name_ch(name[i])) return 0;
        o[k] = (uint8_t)name[i];
    }
    return k > 8u;
}

/* a hidden folder's name: a dot and 1 to 12 small letters, digits, '_' or '-' (FAT32: one long-name record). Its length,
   or 0 */
static unsigned dotted(const char *name)
{
    unsigned n = 1;
    if (name[0] != '.') return 0;
    for (; name[n]; n++)
        if (n == 13u || !((name[n] >= 'a' && name[n] <= 'z') || (name[n] >= '0' && name[n] <= '9') || name[n] == '_' ||
                          name[n] == '-'))
            return 0;
    return n > 1u ? n : 0u;
}
/* the checksum a long-name record has of its short name */
static uint32_t short_sum(const uint8_t *s)
{
    uint32_t h = 0;
    for (unsigned i = 0; i < 11u; i++) h = ((h << 7 | h >> 1) + s[i]) & 0xFFu;
    return h;
}
/* where character i of a long-name record lies */
static unsigned long_at(unsigned i) { return i < 5u ? 1u + 2u * i : i < 11u ? 14u + 2u * (i - 5u) : 28u + 2u * (i - 11u); }

struct walk { uint32_t c, s, left, seen; int nofat; };        /* a place in a folder: cluster, sector in it; sectors done */
static int walk_start(const struct fsw *w, const struct fs_entry *dir, struct walk *k)
{
    const struct fs_vol *v = w->v;
    *k = (struct walk){ .c = v->root };
    if (dir && dir->cluster) {
        if (!(dir->attr & FS_ATTR_DIR)) return FSW_EPARAM;
        k->c = dir->cluster;
        k->nofat = dir->contiguous;
        k->left = dir->contiguous ? (uint32_t)((dir->size + v->spc * 512u - 1u) / (v->spc * 512u)) : 0u;
    }
    return clus_ok(v, k->c) ? 0 : FS_ERANGE;
}
/* 1 = moved to the folder's next sector, 0 = it was the last */
static int walk_next(struct fsw *w, struct walk *k)
{
    if (++k->s < w->v->spc) return 1;
    k->s = 0;
    if ((k->seen += w->v->spc) >= FS_DIR_SECTORS) return FS_ERANGE;      /* as in reading: a chain can be a ring */
    if (k->nofat) {
        if (k->left <= 1u) return 0;
        k->left--;
        return clus_ok(w->v, ++k->c) ? 1 : FS_ERANGE;
    }
    int e = fs_next_cluster(w->v, k->c, &k->c);
    return e ? e : k->c != EOC;
}
static uint32_t walk_lba(const struct fsw *w, const struct walk *k) { return clus_lba(w->v, k->c) + k->s; }

static uint32_t upper(uint32_t c) { return c >= 'a' && c <= 'z' ? c - 32u : c; }

struct found { struct walk at; uint32_t slot, recs; struct fs_entry e; };
/* the entry called name: 0, FSW_ENOENT or an error. e.name is not filled in */
static int find(struct fsw *w, const struct fs_entry *dir, const char *name, struct found *f)
{
    uint8_t want[11];
    const uint8_t *b = (const uint8_t *)w->buf;
    struct walk k;
    int e, m, ex = w->v->type == FS_EXFAT;
    unsigned len = 0, dot = dotted(name);
    uint32_t mark_of = 0x100u;                   /* FAT32, a dotted name: the checksum in the record before, if it fits */
    if (!dot && !short11(name, want)) return FSW_EPARAM;
    while (name[len]) len++;
    if ((e = walk_start(w, dir, &k))) return e;
    unsigned need = 0, pos = 0;                  /* exFAT: records of the set still to come, letters compared */
    int same = 0;
    do {
        if ((e = rd(w, walk_lba(w, &k), 1, w->buf))) return e;
        for (unsigned i = 0; i < SLOTS; i++) {
            const uint8_t *r = b + 32u * i;
            if (!r[0]) return FSW_ENOENT;
            if (!ex) {
                unsigned j = 0;
                if (dot) {
                    uint32_t was = mark_of;
                    mark_of = 0x100u;
                    if (r[0] == 0x41u && r[11] == 0x0Fu) {   /* a name of one record */
                        while (j < dot && upper(g16(r + long_at(j))) == upper((uint8_t)name[j])) j++;
                        if (j == dot && (j == 13u || !g16(r + long_at(j)))) mark_of = r[13];
                        continue;
                    }
                    if (r[0] == 0xE5u || (r[11] & 0x08u) || was != short_sum(r)) continue;
                } else {
                    if (r[0] == 0xE5u || (r[11] & 0x08u)) continue;
                    while (j < 11u && r[j] == want[j]) j++;
                    if (j < 11u) continue;
                }
                *f = (struct found){ .at = k, .slot = i, .recs = 1,
                                     .e = { .attr = r[11], .cluster = g16(r + 20) << 16 | g16(r + 26), .size = g32(r + 28) } };
                return 0;
            }
            if (r[0] == 0x85u) {
                *f = (struct found){ .at = k, .slot = i, .recs = 1u + r[1], .e = { .attr = r[4] } };
                need = r[1];
                pos = same = 0;
                continue;
            }
            if (!need) continue;
            need--;
            if (r[0] == 0xC0u) {
                same = r[3] == len;
                f->e.contiguous = (r[1] & 2u) != 0;
                f->e.cluster = g32(r + 20);
                f->e.size = (uint64_t)g32(r + 28) << 32 | g32(r + 24);
            } else if (r[0] == 0xC1u) {
                for (unsigned j = 0; j < 15u && pos < len; j++, pos++)
                    if (upper(g16(r + 2 + 2 * j)) != upper((uint8_t)name[pos])) same = 0;
            }
            if (!need && same && pos == len) return 0;
        }
    } while ((m = walk_next(w, &k)) > 0);
    return m < 0 ? m : FSW_ENOENT;
}

/* a new entry of n records (all in one sector) into the folder's first gap */
static int insert(struct fsw *w, const struct fs_entry *dir, const uint8_t *rec, unsigned n)
{
    uint8_t *b = (uint8_t *)w->buf;
    int e, m, ex = w->v->type == FS_EXFAT;
    struct walk k;
    uint32_t tail = 0;                           /* the sector whose end mark has to become fillers, */
    unsigned tail_at = 0, gap = 0;               /* from this record on */
    if ((e = walk_start(w, dir, &k))) return e;
    do {
        uint32_t lba = walk_lba(w, &k);
        if ((e = rd(w, lba, 1, w->buf))) return e;
        for (unsigned i = gap = 0; i < SLOTS; i++) {
            int end = tail || !b[32u * i];       /* nothing is in use from here on */
            if (!end) {
                gap = (ex ? !(b[32u * i] & 0x80u) : b[32u * i] == 0xE5u) ? gap + 1u : 0u;
                if (gap < n) continue;
            }
            unsigned at = end ? i - gap : i + 1u - n;
            if (at + n > SLOTS) {                /* no room behind the mark here: the entry goes to the next sector */
                tail = lba;
                tail_at = i;
                break;
            }
            if (end && at + n < SLOTS) b[32u * (at + n)] = 0;        /* the end mark moves behind the entry */
            else if (end) {                      /* ... to the next sector: made sure of first */
                struct walk x = k;
                if ((m = walk_next(w, &x)) < 0) return m;
                if (m) {
                    uint32_t nx = walk_lba(w, &x);
                    if ((e = rd(w, nx, 1, w->buf))) return e;
                    if (b[0]) { b[0] = 0; if ((e = put(w, nx))) return e; }
                    if ((e = rd(w, lba, 1, w->buf))) return e;
                }
            }
            /* An exFAT entry is several records, and so is a dotted name on FAT32. First all of it with every record
               marked unused, then their type bytes with one write: a cut in between leaves nothing a computer would
               call an error. The records behind an end mark hold anything: they are made ends of their own first, or a
               torn write could show them. */
            if (n > 1u && end) {
                uint32_t old = 0;
                for (unsigned j = at + 1u; j < at + n; j++) { old |= b[32u * j]; b[32u * j] = 0; }
                if (old && (e = put(w, lba))) return e;
                b[32u * at] = ex ? 0x05u : 0xE5u;
            }
            for (unsigned j = 0; j < 32u * n; j++)
                if (j & 31u) b[32u * at + j] = rec[j];
                else if (j) b[32u * at + j] = ex ? rec[j] & 0x7Fu : 0xE5u;      /* (one record: its first byte stays) */
            if ((e = put(w, lba))) return e;
            for (unsigned j = 0; j < n; j++) b[32u * (at + j)] = rec[32u * j];
            if ((e = put(w, lba))) return e;
            if (!tail) return 0;
            if ((e = rd(w, tail, 1, w->buf))) return e;              /* now the entry comes into sight */
            for (unsigned j = tail_at; j < SLOTS; j++) b[32u * j] = ex ? 0x05u : 0xE5u;
            return put(w, tail);
        }
    } while ((m = walk_next(w, &k)) > 0);
    return m < 0 ? m : FSW_EDIRFULL;
}

/* the records of an entry; returns how many. as: a dotted name's short one (FAT32) */
static unsigned make_rec(const struct fs_vol *v, uint8_t *r, const char *name, const char *as, uint32_t attr, uint32_t c,
                         uint32_t bytes)
{
    for (unsigned i = 0; i < 96u; i++) r[i] = 0;
    if (v->type == FS_FAT32) {
        unsigned dot = dotted(name);
        if (dot) {
            (void)short11(as, r + 32);
            for (unsigned i = 0; i < 13u; i++) s16(r + long_at(i), i < dot ? (uint8_t)name[i] : i == dot ? 0u : 0xFFFFu);
            r[0] = 0x41;
            r[11] = 0x0F;
            r[13] = (uint8_t)short_sum(r + 32);
            r += 32;
        } else {
            (void)short11(name, r);
        }
        r[11] = (uint8_t)attr;
        s16(r + 16, DATE); s16(r + 18, DATE); s16(r + 24, DATE);
        s16(r + 20, c >> 16);
        s16(r + 26, c);
        s32(r + 28, attr & FS_ATTR_DIR ? 0u : bytes);
        return dot ? 2u : 1u;
    }
    unsigned len = 0;
    uint32_t h = 0, k = 0;
    for (; name[len]; len++) {
        s16(r + 64 + 2 + 2 * len, (uint8_t)name[len]);
        h = ((h << 15 | h >> 1) + upper((uint8_t)name[len])) & 0xFFFFu;
        h = (h << 15 | h >> 1) & 0xFFFFu;        /* the high byte is 0 */
    }
    r[0] = 0x85; r[1] = 2;
    s16(r + 4, attr);
    s32(r + 8, DATE << 16); s32(r + 12, DATE << 16); s32(r + 16, DATE << 16);
    r[32] = 0xC0; r[33] = 3;                     /* clusters in one piece, no FAT chain */
    r[35] = (uint8_t)len;
    s16(r + 36, h);
    s32(r + 40, bytes);                          /* all of it valid */
    s32(r + 52, c);
    s32(r + 56, bytes);
    r[64] = 0xC1;
    for (unsigned i = 0; i < 96u; i++)
        if (i != 2u && i != 3u) k = ((k << 15 | k >> 1) + r[i]) & 0xFFFFu;
    s16(r + 2, k);
    return 3;
}

/* 0: there is such a name, FSW_ENOENT: there is none. Never inlined: what a search needs (0.3 KB) is off the stack again
   before anything is written */
static __attribute__((noinline)) int there(struct fsw *w, const struct fs_entry *dir, const char *name)
{
    struct found f;
    return find(w, dir, name, &f);
}

/* n clusters used and named by an entry; on an error after the marking they are given back where that is safe */
static int add(struct fsw *w, const struct fs_entry *dir, const char *name, const char *as, uint32_t attr, uint32_t c,
               uint32_t n, uint32_t bytes)
{
    uint8_t rec[96];
    int e = insert(w, dir, rec, make_rec(w->v, rec, name, as, attr, c, bytes));
    if (e) {                                     /* (after an I/O error the entry may be there all the same) */
        if (e == FSW_EDIRFULL && there(w, dir, name) == FSW_ENOENT) (void)mark(w, c, n, 0);
        return e;
    }
    info(w, n, 0);
    return 0;
}

int fsw_mkdir(struct fsw *w, const struct fs_entry *dir, const char *name, struct fs_entry *made)
{
    struct fs_vol *v = w->v;
    uint32_t c;
    if (!v) return FSW_ESTALE;
    int e = there(w, dir, name);
    if (e != FSW_ENOENT) return e ? e : FSW_EEXIST;
    uint32_t attr = FS_ATTR_DIR;
    char as[9];
    if (dotted(name)) {
        attr |= FS_ATTR_HIDDEN;                  /* (Windows shows names with a dot) */
        unsigned n = 0;
        for (; n < 6u && name[n + 1u]; n++) as[n] = (char)upper((uint8_t)name[n + 1u]);
        as[n] = '~';
        as[n + 2u] = 0;
        for (char d = '1'; v->type == FS_FAT32; d++) {       /* a short name nobody has */
            as[n + 1u] = d;
            if ((e = there(w, dir, as)) == FSW_ENOENT) break;
            if (e || d == '9') return e ? e : FSW_EEXIST;
        }
    }
    if ((e = find_run(w, 1, &c))) return e;
    for (unsigned i = 0; i < 128u * w->nwin; i++) w->win[i] = 0;     /* emptied while still free: the folder is never
                                                                        seen with old bytes */
    for (uint32_t s = 0; s < v->spc;) {
        uint32_t k = v->spc - s < w->nwin ? v->spc - s : w->nwin;
        if ((e = out(w, clus_lba(v, c) + s, k, w->win, 1))) return e;
        s += k;
    }
    if (v->type == FS_FAT32) {                   /* "." and ".." */
        uint8_t *b = (uint8_t *)w->buf;
        uint32_t up = dir && dir->cluster && dir->cluster != v->root ? dir->cluster : 0u;
        for (unsigned i = 0; i < 128u; i++) w->buf[i] = 0;
        for (unsigned k = 0; k < 2u; k++) {
            uint8_t *r = b + 32u * k;
            (void)make_rec(v, r, "X", 0, FS_ATTR_DIR, k ? up : c, 0);
            r[0] = '.';
            if (k) r[1] = '.';
        }
        if ((e = put(w, clus_lba(v, c)))) return e;
    }
    if ((e = mark(w, c, 1, 1)) || (e = add(w, dir, name, as, attr, c, 1, v->spc * 512u))) return e;
    if (made) *made = (struct fs_entry){ .attr = (uint8_t)attr, .contiguous = v->type == FS_EXFAT, .cluster = c,
                                         .size = v->type == FS_EXFAT ? v->spc * 512u : 0u };
    return 0;
}

int fsw_create(struct fsw *w, const struct fs_entry *dir, const char *name, uint32_t sectors, struct fsw_file *o)
{
    struct fs_vol *v = w->v;
    uint32_t c, n;
    if (!v) return FSW_ESTALE;
    if (name[0] == '.') return FSW_EPARAM;
    if (!sectors || sectors >= 0x800000u) return FSW_EPARAM;         /* below 4 GiB */
    int e = there(w, dir, name);
    if (e != FSW_ENOENT) return e ? e : FSW_EEXIST;
    n = (sectors + v->spc - 1u) / v->spc;
    if ((e = find_run(w, n, &c)) || (e = mark(w, c, n, 1)) || (e = add(w, dir, name, 0, 0x20u, c, n, sectors * 512u))) return e;
    *o = (struct fsw_file){ clus_lba(v, c), sectors, w->gen };
    return 0;
}

int fsw_find(struct fsw *w, const struct fs_entry *dir, const char *name, struct fsw_file *o)
{
    struct found f;
    struct fs_extent x;
    uint32_t n, total;
    if (!w->v) return FSW_ESTALE;
    int e = find(w, dir, name, &f);
    if (e) return e;
    if ((f.e.attr & FS_ATTR_DIR) || !f.e.size || (f.e.size & 511u) || f.e.size >> 32) return FSW_EPARAM;
    e = fs_extents(w->v, &f.e, &x, 1, &n, &total);
    if (e) return e == FS_ENOSPC ? FSW_EPIECES : e;
    *o = (struct fsw_file){ x.lba, (uint32_t)(f.e.size / 512u), w->gen };
    return 0;
}

int fsw_delete(struct fsw *w, const struct fs_entry *dir, const char *name)
{
    struct fs_vol *v = w->v;
    struct found f;
    uint8_t *b = (uint8_t *)w->buf;
    int e;
    if (!v) return FSW_ESTALE;
    if (name[0] == '.') return FSW_EPARAM;
    if ((e = find(w, dir, name, &f))) return e;
    if (f.e.attr & FS_ATTR_DIR) return FSW_EPARAM;
    struct walk k = f.at;                        /* the entry first; an exFAT set may reach into the next sector */
    for (uint32_t i = f.slot, left = f.recs; left;) {
        if ((e = rd(w, walk_lba(w, &k), 1, w->buf))) return e;
        for (; i < SLOTS && left; i++, left--)
            if (v->type == FS_EXFAT) b[32u * i] &= 0x7Fu; else b[32u * i] = 0xE5u;
        if ((e = put(w, walk_lba(w, &k)))) return e;
        i = 0;
        if (left && (e = walk_next(w, &k)) <= 0) return e ? e : FS_EFORMAT;
    }
    uint32_t n = (uint32_t)((f.e.size + v->spc * 512u - 1u) / (v->spc * 512u)), c = f.e.cluster, freed = 0;
    if (!c || !n) return 0;
    if (f.e.contiguous) {
        if (!clus_ok(v, c) || n > v->clusters + 2u - c) return FS_ERANGE;
        return mark(w, c, n, 0);
    }
    e = 0;
    while (!e && c != EOC && freed < v->clusters) {                  /* the chain, a run at a time */
        uint32_t from = c, nx, len = 0;
        do {
            if ((e = fs_next_cluster(v, c, &nx))) break;
            len++;
            if (nx != c + 1u) break;
            c = nx;
        } while (len < 0x10000u);
        if (len && !e) { e = mark(w, from, len, 0); freed += len; }
        c = nx;
    }
    if (v->type == FS_FAT32) info(w, 0, freed);
    return e;
}

/* ---- in steps: at every moment an entry names all but one step's clusters -------------------------------------- */
/* where an entry lies and what it says; its records are in one sector, else FSW_EPARAM. Never inlined, as there() */
struct place { uint32_t lba, slot, recs, c, bytes; int nofat; };
static __attribute__((noinline)) int locate(struct fsw *w, const struct fs_entry *dir, const char *name, struct place *p)
{
    struct found f;
    int e = find(w, dir, name, &f);
    if (e) return e;
    *p = (struct place){ walk_lba(w, &f.at), f.slot, f.recs, f.e.cluster, (uint32_t)f.e.size, f.e.contiguous };
    if ((f.e.attr & FS_ATTR_DIR) || f.e.size >> 32 || f.slot + f.recs > SLOTS) return FSW_EPARAM;
    /* (find leaves the entry's sector in w->buf) */
    return w->v->type == FS_EXFAT && (f.recs < 3u || ((const uint8_t *)w->buf)[32u * (f.slot + 1u)] != 0xC0u) ? FSW_EPARAM : 0;
}
/* an exFAT entry's checksum, after a change */
static void seal(uint8_t *r, uint32_t recs)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < 32u * recs; i++)
        if (i != 2u && i != 3u) k = ((k << 15 | k >> 1) + r[i]) & 0xFFFFu;
    s16(r + 2, k);
}
/* the entry names `bytes` bytes from cluster c on: one write */
static int say(struct fsw *w, const struct place *p, uint32_t c, uint32_t bytes)
{
    uint8_t *r = (uint8_t *)w->buf + 32u * p->slot;
    int e = rd(w, p->lba, 1, w->buf);
    if (e) return e;
    if (w->v->type == FS_FAT32) {
        s16(r + 20, c >> 16);
        s16(r + 26, c);
        s32(r + 28, bytes);
    } else {
        s32(r + 40, bytes); s32(r + 44, 0);
        s32(r + 52, c);
        s32(r + 56, bytes); s32(r + 60, 0);
        seal(r, p->recs);
    }
    return put(w, p->lba);
}
/* how many of n clusters from c on one step takes: what one sector of the FAT tells about, or FSW_STEP bytes and at
   most one sector of the bitmap */
static uint32_t piece(const struct fs_vol *v, uint32_t c, uint32_t n)
{
    uint32_t k = 128u - c % 128u;
    if (v->type == FS_EXFAT) {
        uint32_t edge = 4096u - (c - 2u) % 4096u;
        k = v->spc < FSW_STEP / 512u ? FSW_STEP / 512u / v->spc : 1u;
        if (k > edge) k = edge;
    }
    return k < n ? k : n;
}
/* FAT32: cluster c's chain goes on at `to`. The first FAT last, as in mark() */
static int chain(struct fsw *w, uint32_t c, uint32_t to)
{
    struct fs_vol *v = w->v;
    int e = 0;
    for (uint32_t k = w->nfats; !e && k--;) {
        uint32_t lba = v->fat_lba + k * v->fat_sectors + c / 128u;
        if ((e = rd(w, lba, 1, w->buf))) break;
        w->buf[c % 128u] = (w->buf[c % 128u] & 0xF0000000u) | to;
        e = put(w, lba);
    }
    return e;
}

int fsw_create_steps(struct fsw *w, const struct fs_entry *dir, const char *name, uint32_t sectors, struct fsw_file *o)
{
    struct fs_vol *v = w->v;
    struct place p;
    uint32_t c, n, k;
    if (!v) return FSW_ESTALE;
    if (name[0] == '.') return FSW_EPARAM;
    if (!sectors || sectors >= 0x800000u) return FSW_EPARAM;
    int e = there(w, dir, name);
    if (e != FSW_ENOENT) return e ? e : FSW_EEXIST;
    n = (sectors + v->spc - 1u) / v->spc;
    if ((e = find_run(w, n, &c))) return e;
    k = piece(v, c, n);
    if ((e = mark(w, c, k, 1)) || (e = add(w, dir, name, 0, 0x20u, c, k, (k < n ? k * v->spc : sectors) * 512u))) return e;
    if (k < n && (e = locate(w, dir, name, &p))) return e;
    for (uint32_t done = k; done < n; done += k) {
        k = piece(v, c + done, n - done);        /* marked, then linked, then said */
        if ((e = mark(w, c + done, k, 1)) || (v->type == FS_FAT32 && (e = chain(w, c + done - 1u, c + done)))) return e;
        if ((e = say(w, &p, c, (done + k < n ? (done + k) * v->spc : sectors) * 512u))) return e;
        info(w, k, 0);
    }
    *o = (struct fsw_file){ clus_lba(v, c), sectors, w->gen };
    return 0;
}

int fsw_rename(struct fsw *w, const struct fs_entry *dir, const char *name, const char *to)
{
    struct place p;
    uint8_t rec[96], *r = (uint8_t *)w->buf;
    if (!w->v) return FSW_ESTALE;
    if (name[0] == '.') return FSW_EPARAM;
    int e = there(w, dir, to);
    if (e != FSW_ENOENT) return e ? e : FSW_EEXIST;
    if ((e = locate(w, dir, name, &p)) || (e = rd(w, p.lba, 1, w->buf))) return e;
    r += 32u * p.slot;
    (void)make_rec(w->v, rec, to, 0, 0, 0, 0);
    if (w->v->type == FS_FAT32) {
        for (unsigned i = 0; i < 11u; i++) r[i] = rec[i];
        r[12] = 0;                               /* (how a computer shows a short name's letters) */
    } else {
        if (p.recs != 3u || r[64] != 0xC1u) return FSW_EPARAM;
        r[35] = rec[35];
        r[36] = rec[36]; r[37] = rec[37];
        for (unsigned i = 64; i < 96u; i++) r[i] = rec[i];
        seal(r, 3);
    }
    return put(w, p.lba);
}

/* the n clusters an entry's size speaks of are there, one after the other: no end, free or bad one among them. And the
   chain ends there, or at most one step later (a cut between the link and the size): one that runs in a circle never does */
static int sound(struct fsw *w, uint32_t c, uint32_t n)
{
    if (!clus_ok(w->v, c) || n > w->v->clusters) return FS_EFORMAT;
    for (uint32_t i = 1; i <= n + 128u; i++) {
        int e = fs_next_cluster(w->v, c, &c);
        if (e && e != FS_ERANGE) return e;
        if (e) return i <= n ? FS_EFORMAT : 0;   /* (what comes behind the size isn't touched) */
        if (c == EOC) return i < n ? FS_EFORMAT : 0;
    }
    return FS_EFORMAT;
}

int fsw_delete_steps(struct fsw *w, const struct fs_entry *dir, const char *name)
{
    struct fs_vol *v = w->v;
    struct place p;
    if (!v) return FSW_ESTALE;
    if (name[0] == '.') return FSW_EPARAM;
    int e = locate(w, dir, name, &p);
    if (e) return e;
    uint32_t n = (p.bytes + (v->spc * 512u - 1u)) / (v->spc * 512u), c = p.c, bytes = p.bytes;
    if (!c || !n) return fsw_delete(w, dir, name);
    if (p.nofat ? !clus_ok(v, c) || n > v->clusters + 2u - c : (e = sound(w, c, n)) != 0) return e ? e : FS_EFORMAT;
    while (n) {
        uint32_t k = 1, most = piece(v, c, n), nx = c + 1u;
        if (p.nofat) { k = most; nx = c + k; }
        else for (; k < n; k++) {
            if ((e = fs_next_cluster(v, c + k - 1u, &nx))) return e;
            if (nx != c + k || k == most) break;
        }
        if (k < n) e = say(w, &p, nx, bytes -= k * v->spc * 512u);           /* the entry goes on behind them, */
        else if (!(e = rd(w, p.lba, 1, w->buf))) {                           /* or goes, */
            for (uint32_t i = 0; i < p.recs; i++) {
                uint8_t *r = (uint8_t *)w->buf + 32u * (p.slot + i);
                *r = v->type == FS_EXFAT ? *r & 0x7Fu : 0xE5u;
            }
            e = put(w, p.lba);
        }
        if (e || (e = mark(w, c, k, 0))) return e;                           /* and then they are free */
        if (v->type == FS_FAT32) info(w, 0, k);
        n -= k;
        c = nx;
    }
    return 0;
}

int fsw_over(struct fsw *w, const struct fsw_file *f, uint32_t s, uint32_t n, const void *buf)
{
    if (!w->v || f->gen != w->gen) return FSW_ESTALE;
    if (!n || s >= f->sectors || n > f->sectors - s) return FSW_EPARAM;
    return out(w, f->lba + s, n, buf, 0);
}
