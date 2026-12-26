/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/storage/pager.c on the host: test_pager IMAGE FOLDER PER_PAGE [ORDER]
   prints the folder's counts, then every entry in page order (ORDER: the pages in this order, e.g. "3,0,1": a page
   reached first through the ones before it), one line each: page, d / f, hash, name */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/pager.h"
#include "../../services/player/chunkwalk.h"

static FILE *img;
static void b_turn(void);
static int nested, reads;
static int rd(void *c, uint32_t lba, uint32_t n, void *b)
{
    if (fseek(img, (long)lba * 512L, SEEK_SET)) return -1;
    int ok = fread(b, 512, n, img) == n ? 0 : -1;
    /* interleave: pager A's reads let pager B run a whole pass in between (as the browser's and the player's tasks
       do when both wait for the card) */
    if (c && !nested && ++reads % 7 == 0) { nested = 1; b_turn(); nested = 0; }
    return ok;
}
static int is_play(const char *n)
{
    static const char *const ext[] = { ".wav", ".flac", ".mp3", ".dsf", ".dff" };
    size_t l = strlen(n);
    for (unsigned i = 0; i < 5; i++) {
        size_t k = strlen(ext[i]);
        if (l > k && strncasecmp(n + l - k, ext[i], k) == 0) return 1;
    }
    return 0;
}
static int keep(const struct fs_entry *e)
{
    if (e->name[0] == '.') return 0;
    if (e->attr & FS_ATTR_DIR) return PG_FOLDER;
    return is_play(e->name) && e->size ? 1 : 0;
}
static struct fs_vol vol;
static struct fs_dir dir;
static struct fs_entry ent;
static struct pager pg;
static struct pg_slot slot[256];
#define SAMP 96
static struct pg_key samp[SAMP];
static uint16_t count[SAMP + 1], heap[256];
/* pager B (interleave mode): its own volume, scratch, slots, samples and heap */
static struct fs_vol vol_b;
static struct fs_dir dir_b;
static struct fs_entry ent_b;
static struct pager pg_b;
static struct pg_slot slot_b[256];
static struct pg_key samp_b[SAMP];
static uint16_t count_b[SAMP + 1], heap_b[256];
static uint32_t pos_b;
static int b_on;
static void b_turn(void)
{
    if (!b_on || !pg_b.total) return;
    uint32_t first = 0;
    int c = pg_chunk(&pg_b, pos_b, slot_b, &first, &dir_b, &ent_b);
    if (c <= 0) { printf("B chunk %u error %d\n", pos_b, c); exit(1); }
    for (int k = 0; k < c; k++)
        printf("B %u %c %08x %s\n", first + (uint32_t)k, slot_b[k].key.dir ? 'd' : 'f', slot_b[k].key.hash, slot_b[k].name);
    pos_b = (pos_b + 997u) % pg_b.total;         /* hop about: every chunk sooner or later */
}
/* a folder by path from the root */
static int find_folder(struct fs_vol *v, struct fs_dir *d, struct fs_entry *e, const char *path_in, struct fs_entry *at)
{
    *at = (struct fs_entry){ .cluster = 0, .attr = FS_ATTR_DIR };
    char path[512];
    snprintf(path, sizeof path, "%s", path_in);
    for (char *part = strtok(path, "/"); part; part = strtok(0, "/")) {
        int found = 0;
        if (fs_opendir(v, d, at)) return -1;
        while (fs_readdir(d, e) > 0)
            if ((e->attr & FS_ATTR_DIR) && strcmp(e->name, part) == 0) { found = 1; break; }
        if (!found) return -1;
        *at = *e;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 5) return 2;
    img = fopen(argv[1], "rb");
    if (!img) return 2;
    fseek(img, 0, SEEK_END);
    uint32_t sectors = (uint32_t)(ftell(img) / 512);
    /* argv[5] = "@FOLDER:PER": interleave pager B on FOLDER (its reads plain) with A (A's reads run B's passes) */
    int inter = argc > 5 && argv[5][0] == '@';
    if (fs_mount(&vol, rd, inter ? &vol : 0, 0, sectors)) { printf("mount failed\n"); return 1; }
    struct fs_entry at;
    if (find_folder(&vol, &dir, &ent, argv[2], &at)) { printf("no folder %s\n", argv[2]); return 1; }
    unsigned per = (unsigned)atoi(argv[3]), max = (unsigned)atoi(argv[4]);
    if (inter) {
        char spec[256];
        snprintf(spec, sizeof spec, "%s", argv[5] + 1);
        char *colon = strchr(spec, ':');
        if (!colon) return 2;
        *colon = 0;
        struct fs_entry bt;
        if (fs_mount(&vol_b, rd, 0, 0, sectors) || find_folder(&vol_b, &dir_b, &ent_b, spec, &bt)) return 1;
        if (pg_open(&pg_b, &vol_b, &bt, keep, (unsigned)atoi(colon + 1), max, samp_b, count_b, SAMP, heap_b, &dir_b,
                    &ent_b)) return 1;
        b_on = 1;
        argc = 5;                                /* A in order */
    }
    /* PG_FILTER set: the file system's filter on the playable extensions (fs_dir_filter; the same lines expected) */
    static const char *const exts[] = { "wav", "FLAC", "mp3", "DSF", "dff" };
    if (getenv("PG_FILTER")) { pg.exts = exts; pg.nexts = 5; }
    /* PG_FIRST set: pg_open_first, its top printed as a chunk at 0, then the rest as below (the same lines expected) */
    int first_mode = getenv("PG_FIRST") != 0;
    int n0 = 0;
    if (first_mode) {
        n0 = pg_open_first(&pg, &vol, &at, keep, per, max, samp, count, SAMP, heap, &dir, &ent, slot);
        if (n0 < 0) { printf("pg_open_first failed %d\n", n0); return 1; }
    } else if (pg_open(&pg, &vol, &at, keep, per, max, samp, count, SAMP, heap, &dir, &ent)) {
        printf("pg_open failed %d\n", pg.err);
        return 1;
    }
    printf("total %u dirs %u left_out %u nsamp %u\n", pg.total, pg.dirs, pg.left_out, pg.nsamp);
    uint32_t shown = 0;                          /* positions printed so far, in order (chunks may overlap) */
    if (first_mode) {
        if ((unsigned)n0 > per || (uint32_t)n0 != (pg.total < per ? pg.total : per)) { printf("top bad %d\n", n0); return 1; }
        for (int k = 0; k < n0; k++)
            printf("A %d %c %08x %s\n", k, slot[k].key.dir ? 'd' : 'f', slot[k].key.hash, slot[k].name);
        shown = (uint32_t)n0;
    }
    /* argv[5] = "FIND:HEX,...": the chunk holding the entry with each name hash (pg_chunk_of), its rows printed; each
       chunk is preceded by "F first count" */
    if (argc > 5 && strncmp(argv[5], "FIND:", 5) == 0) {
        for (char *t = strtok(argv[5] + 5, ","); t; t = strtok(0, ",")) {
            uint32_t first = 0;
            int c = pg_chunk_of(&pg, (uint32_t)strtoul(t, 0, 16), slot, &first, &dir, &ent);
            printf("F %u %d\n", first, c);
            for (int k = 0; k < c; k++)
                printf("A %u %c %08x %s\n", first + (uint32_t)k, slot[k].key.dir ? 'd' : 'f', slot[k].key.hash, slot[k].name);
        }
        return 0;
    }
    /* argv[5] = "WALK:N:DROP": N steps from position 0 across the chunks as the player takes them (chunkwalk.h, its
       step_track), forward, then N back; DROP > 0: every entry whose hash divides by it is not kept (no room) */
    unsigned steps, drop;
    if (argc > 5 && sscanf(argv[5], "WALK:%u:%u", &steps, &drop) == 2) {
        static uint32_t at_pos[256];
        struct chunkwalk w;
        int have = 0, cur = -1, chunks = 0;
        uint32_t want = 0;
        for (unsigned s = 0; s <= 2u * steps; s++) {
            int dir_ = s <= steps ? 1 : -1;
            int j = s ? cur + dir_ : -1;
            for (int tries = 0; j < 0 || j >= have; tries++) {
                if (tries > 8) { printf("walk stuck\n"); return 1; }
                if (s || tries) want = chunkwalk_edge(&w, dir_, pg.total);
                uint32_t first = 0;
                int c = pg_chunk(&pg, want, slot, &first, &dir, &ent);
                if (c <= 0) { printf("walk: chunk %u error %d\n", want, c); return 1; }
                chunks++;
                chunkwalk_load(&w, first, (uint32_t)c, want);
                have = 0;
                for (int k = 0; k < c; k++) {
                    if (drop && slot[k].key.hash % drop == 0) continue;
                    at_pos[have++] = first + (uint32_t)k;
                    chunkwalk_keep(&w, (uint32_t)k);
                }
                j = chunkwalk_from(&w, dir_) + dir_;
            }
            cur = j;
            printf("W %u\n", at_pos[cur]);
        }
        printf("chunks %d\n", chunks);
        return 0;
    }
    /* argv[5] = "EARLY:BACK:SLOTS": the folder played forward from its first chunk, each next chunk loaded during the
       last track of the one before (player.c early_chunk): SLOTS entries after the key of the entry BACK + 1 from the
       chunk's end, in one pass; the last track must be in it, BACK - 1 entries in, and the step goes on from there */
    unsigned back, slots;
    if (argc > 5 && sscanf(argv[5], "EARLY:%u:%u", &back, &slots) == 2) {
        uint32_t first = 0;
        int c = pg_chunk(&pg, 0, slot, &first, &dir, &ent);
        if (c <= 0) return 1;
        for (int k = 0; k < c; k++) printf("W %u %08x\n", first + (uint32_t)k, slot[k].key.hash);
        while (first + (uint32_t)c < pg.total) {
            struct pg_key key = slot[(unsigned)c - back - 1u].key;
            uint32_t kpos = first + (uint32_t)c - back - 1u, last = slot[c - 1].key.hash, end = first + (uint32_t)c;
            uint16_t whole = pg.per_page;
            pg.per_page = (uint16_t)slots;
            c = pg_chunk_near(&pg, &key, kpos, 1, slot, &first, &dir, &ent);
            pg.per_page = whole;
            if (c <= (int)back || first + back != end || slot[back - 1u].key.hash != last) {
                printf("early: %d from %u, old end %u\n", c, first, end);
                return 1;
            }
            for (int k = (int)back; k < c; k++) printf("W %u %08x\n", first + (uint32_t)k, slot[k].key.hash);
        }
        return 0;
    }
    /* the chunks in order, or (argv[5]) the chunk of each listed position */
    char *list = argc > 5 ? argv[5] : 0;
    uint32_t pos = first_mode && !list ? shown : 0;
    char *tok = list ? strtok(list, ",") : 0;
    for (;;) {
        if (list) { if (!tok) break; pos = (uint32_t)strtoul(tok, 0, 10); tok = strtok(0, ","); }
        else if (pos >= pg.total) break;
        uint32_t first = 0;
        int c = pg_chunk(&pg, pos, slot, &first, &dir, &ent);
        if (c < 0) { printf("chunk %u error %d\n", pos, c); return 1; }
        if (c == 0 || pos < first || pos >= first + (uint32_t)c || (unsigned)c > per) {
            printf("chunk %u bad: first %u count %d\n", pos, first, c);
            return 1;
        }
        for (int k = 0; k < c; k++) {
            if (!list && first + (uint32_t)k < shown) continue;   /* printed already: chunks may overlap */
            printf("A %u %c %08x %s\n", first + (uint32_t)k, slot[k].key.dir ? 'd' : 'f', slot[k].key.hash, slot[k].name);
        }
        if (!list) { pos = first + (uint32_t)c; if (pos > shown) shown = pos; }
    }
    return 0;
}
