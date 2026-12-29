/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Playlist files (services/library/playlists/m3u.c): lines, paths, damaged and random files. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/libid.h"
#include "munix/m3u.h"
#include "munix/pager.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static const char *text;
static uint32_t size, fail_at = ~0u;
static int rd(void *c, uint32_t off, void *dst, uint32_t n)
{
    (void)c;
    CHECK(n && off < size && n <= size - off);
    if (off + n > fail_at) return -1;
    memcpy(dst, text + off, n);
    return 0;
}
static struct m3u *m;
static void file(const void *t, uint32_t n) { text = t; size = n; m->size = n; m->at = 0; }
#define FILE_IS(s) file(s, sizeof(s) - 1u)

/* the identity of a path from the top, the plain way */
static uint64_t id_of(const char *path)
{
    char part[300];
    uint64_t id = LIB_ROOT_ID;
    for (;;) {
        size_t n = strcspn(path, "/");
        memcpy(part, path, n);
        part[n] = 0;
        if (!path[n]) return lib_song_id(id, pg_name_hash(part));
        id = lib_folder_id(id, pg_name_hash(part));
        path += n + 1u;
    }
}
static void lies_in(const char *path)            /* "" or "A/B" */
{
    char part[300];
    m->base[0] = LIB_ROOT_ID;
    m->depth = 0;
    while (*path) {
        size_t n = strcspn(path, "/");
        memcpy(part, path, n);
        part[n] = 0;
        m->base[m->depth + 1u] = lib_folder_id(m->base[m->depth], pg_name_hash(part));
        m->depth++;
        path += n + (path[n] != 0);
    }
}
static void is(const char *line, int plain, const char *path, const char *folder)
{
    struct m3u_song s;
    file(line, (uint32_t)strlen(line));
    CHECK(m3u_next(m) == M3U_ENTRY);
    int r = m3u_song(m, plain, &s);
    if (!path) { if (r) printf("%s\n", line); CHECK(!r); return; }
    const char *name = strrchr(path, '/');
    if (!r || lib_song_id(s.in, s.name) != id_of(path)) printf("%s\n", line);
    CHECK(r && lib_song_id(s.in, s.name) == id_of(path) && s.name == pg_name_hash(name ? name + 1 : path));
    CHECK(s.folder == (folder ? pg_name_hash(folder) : 0));
    CHECK(m3u_next(m) == M3U_END && m3u_next(m) == M3U_END);
}

static void paths(void)
{
    lies_in("Lists/Mine");
    is("a.flac", 1, "Lists/Mine/a.flac", 0);
    is("./a.flac", 1, "Lists/Mine/a.flac", 0);
    is("B/a.flac", 1, "Lists/Mine/B/a.flac", "B");
    is("B\\C\\a.flac", 1, "Lists/Mine/B/C/a.flac", "C");
    is("..\\a.flac", 1, "Lists/a.flac", 0);
    is("../../Music/X//./a.flac", 1, "Music/X/a.flac", "X");
    is("../../../../a.flac", 1, "a.flac", 0);
    is("Q/../a.flac", 1, "Lists/Mine/a.flac", 0);
    is("/Music/a.flac", 1, "Music/a.flac", "Music");
    is("\\Music\\a.flac", 1, "Music/a.flac", "Music");
    is("E:\\Music\\a.flac", 1, "Music/a.flac", "Music");
    is("e:/Music/a.flac", 1, "Music/a.flac", "Music");
    is("E:a.flac", 1, "a.flac", 0);
    is("lOWER/A.FLAC", 1, "Lists/Mine/Lower/a.flac", "LOWER");
    is(".hidden/...", 1, "Lists/Mine/.hidden/...", ".hidden");
    /* from an Android player's card */
    is("/storage/1A2B-3c4D/Music/a.flac", 1, "Music/a.flac", "Music");
    is("/storage/1A2B-3C4D/a.flac", 1, "a.flac", 0);
    is("/mnt/media_rw/1A2B-3C4D/Music/B/a.flac", 1, "Music/B/a.flac", "B");
    is("file:///storage/1A2B-3C4D/My%20Music/a.flac", 1, "My Music/a.flac", "My Music");
    is("/storage/1A2B-3C4/Music/a.flac", 1, "storage/1A2B-3C4/Music/a.flac", "Music");
    is("/storage/1A2B-3C4DE/a.flac", 1, "storage/1A2B-3C4DE/a.flac", "1A2B-3C4DE");
    is("/storage/1A2B-3C4D", 1, "storage/1A2B-3C4D", "storage");
    is("/storage/1A2B", 1, "storage/1A2B", "storage");
    is("/storage/Music/a.flac", 1, "storage/Music/a.flac", "Music");
    is("storage/1A2B-3C4D/a.flac", 1, "Lists/Mine/storage/1A2B-3C4D/a.flac", "1A2B-3C4D");
    /* text */
    is("\xE3\x81\x82/\xC3\xA9.mp3", 1, "Lists/Mine/\xE3\x81\x82/\xC3\xA9.mp3", "\xE3\x81\x82");
    is("Caf\xE9/\x80\x99\xFF.mp3", 1, "Lists/Mine/Caf\xC3\xA9/\xE2\x82\xAC\xE2\x84\xA2\xC3\xBF.mp3", "Caf\xC3\xA9");
    is("\xC3\xA9/\xE9.mp3", 1, "Lists/Mine/\xC3\x83\xC2\xA9/\xC3\xA9.mp3", "\xC3\x83\xC2\xA9");       /* one bad name: the whole line */
    is("\xC0\xAF.mp3", 1, "Lists/Mine/\xC3\x80\xC2\xAF.mp3", 0);           /* not a "/" in disguise */
    /* written as an address */
    is("My%20Song.mp3", 1, "Lists/Mine/My%20Song.mp3", 0);
    is("My%20Song.mp3", 0, "Lists/Mine/My Song.mp3", 0);
    is("A%2fb%C3%a9.mp3", 0, "Lists/Mine/A/b\xC3\xA9.mp3", "A");
    is("100%.mp3", 0, 0, 0);
    is("100%zz.mp3", 0, 0, 0);
    is("100%, 5%20.mp3", 0, "Lists/Mine/100%, 5 .mp3", 0);
    is("%00a.mp3", 0, "Lists/Mine/%00a.mp3", 0);
    is("file:///Music/My%20Song.mp3", 1, "Music/My Song.mp3", "Music");
    is("FILE://host/E:/Music/a.mp3", 1, "Music/a.mp3", "Music");
    is("file://host", 1, 0, 0);
    /* no files */
    is("http://example.org/a.mp3", 1, 0, 0);
    is("files://a/a.mp3", 1, 0, 0);
    is("filx:///a.mp3", 1, 0, 0);
    is("Music/", 1, 0, 0);
    is("..", 1, 0, 0);
    is("E:", 1, 0, 0);
    /* too deep: from 2 folders 30 more are the limit */
    char deep[200] = "";
    for (int i = 0; i < 30; i++) strcat(deep, "d/");
    strcat(deep, "a.mp3");
    struct m3u_song s;
    file(deep, (uint32_t)strlen(deep));
    CHECK(m3u_next(m) == M3U_ENTRY && m3u_song(m, 1, &s));
    memmove(deep + 2, deep, strlen(deep) + 1u);
    file(deep, (uint32_t)strlen(deep));
    CHECK(m3u_next(m) == M3U_ENTRY && !m3u_song(m, 1, &s));
}

static void lines(void)
{
    lies_in("");
    FILE_IS("\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:12,Someone - Something\r\na.mp3 \t\r\n\r\n   \r\rb.mp3\nc.mp3");
    CHECK(m3u_next(m) == M3U_ENTRY && !strcmp(m->line, "a.mp3"));
    CHECK(m3u_next(m) == M3U_ENTRY && !strcmp(m->line, "b.mp3"));
    CHECK(m3u_next(m) == M3U_ENTRY && !strcmp(m->line, "c.mp3") && m3u_next(m) == M3U_END);
    FILE_IS("\xEF\xBB\xBF" "a.mp3\n\xEF\xBB\xBF" "b");
    CHECK(m3u_next(m) == M3U_ENTRY && !strcmp(m->line, "a.mp3"));
    CHECK(m3u_next(m) == M3U_ENTRY && !strcmp(m->line, "\xEF\xBB\xBF" "b"));      /* a mark only at the start */
    FILE_IS("\xFF\xFE" "a\0\n\0" "b\0");
    CHECK(m3u_next(m) == M3U_END && m3u_next(m) == M3U_END);
    FILE_IS("\xFE\xFF\0a\0\n\0b");
    CHECK(m3u_next(m) == M3U_END);
    FILE_IS("\xFE\xFE");
    CHECK(m3u_next(m) == M3U_ENTRY);
    FILE_IS("");
    CHECK(m3u_next(m) == M3U_END);
    FILE_IS("a\0b.mp3");
    CHECK(m3u_next(m) == M3U_ENTRY && strlen(m->line) == 7u);
    /* the longest line, and longer ones */
    static char t[4 * M3U_LINE];
    for (uint32_t n = M3U_LINE - 2u; n < M3U_LINE + 3u; n++) {
        memset(t, 'x', sizeof t);
        strcpy(t + n, "\nb");
        file(t, n + 2u);
        CHECK(m3u_next(m) == (n < M3U_LINE ? M3U_ENTRY : M3U_LONG));
        CHECK(n >= M3U_LINE || strlen(m->line) == n);
        CHECK(m3u_next(m) == M3U_ENTRY && !strcmp(m->line, "b"));
        t[0] = '#';                              /* a long remark is no entry */
        file(t, n + 2u);
        CHECK(m3u_next(m) == M3U_ENTRY && !strcmp(m->line, "b") && m3u_next(m) == M3U_END);
    }
    /* a read that fails */
    memset(t, 'x', 200);
    for (int i = 9; i < 200; i += 10) t[i] = '\n';
    file(t, 200);
    fail_at = 128;
    int n = 0, r;
    while ((r = m3u_next(m)) == M3U_ENTRY) n++;
    CHECK(r == M3U_EIO && n == 12);
    fail_at = ~0u;
}

static uint32_t seed = 1;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; return seed ^= seed << 5; }
static void anything(void)
{
    static const char some[] = "aZ/\\.%:20\n\r# fil\xC3\xA9\xE9\xEF\xBB\xBF\xFF\xFE\t";
    for (int k = 0; k < 200000; k++) {
        uint32_t n = rnd() % 200u;
        char *t = malloc(n + 1u);                /* (its own block: a read past the end is seen) */
        for (uint32_t i = 0; i < n; i++) t[i] = rnd() % 8u ? some[rnd() % sizeof some] : (char)rnd();
        file(t, n);
        m->depth = rnd() % (M3U_DEPTH + 1u);
        struct m3u_song s;
        uint32_t count = 0;
        int r;
        while ((r = m3u_next(m)) > 0) {
            CHECK(++count <= n);
            if (r == M3U_ENTRY) for (int p = 0; p < 2; p++) if (m3u_song(m, p, &s)) CHECK(s.name);
        }
        CHECK(r == M3U_END);
        free(t);
    }
}

int main(void)
{
    m = calloc(1, sizeof *m);
    m->rd = rd;
    paths();
    lines();
    anything();
    free(m);
    puts("ok");
    return 0;
}
