/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* What only the music library asks of the tag readers (munix/tags.h): in a file of its own, so that an image without a
   library has none of it. */
#include "munix/tags.h"

/* the genres ID3v1 numbers (the ID3v2.3.0 informal standard, appendix A) */
static const char genres[] =
    "Blues\0Classic Rock\0Country\0Dance\0Disco\0Funk\0Grunge\0Hip-Hop\0Jazz\0Metal\0New Age\0Oldies\0Other\0Pop\0R&B\0"
    "Rap\0Reggae\0Rock\0Techno\0Industrial\0Alternative\0Ska\0Death Metal\0Pranks\0Soundtrack\0Euro-Techno\0Ambient\0"
    "Trip-Hop\0Vocal\0Jazz+Funk\0Fusion\0Trance\0Classical\0Instrumental\0Acid\0House\0Game\0Sound Clip\0Gospel\0Noise\0"
    "Alternative Rock\0Bass\0Soul\0Punk\0Space\0Meditative\0Instrumental Pop\0Instrumental Rock\0Ethnic\0Gothic\0"
    "Darkwave\0Techno-Industrial\0Electronic\0Pop-Folk\0Eurodance\0Dream\0Southern Rock\0Comedy\0Cult\0Gangsta\0Top 40\0"
    "Christian Rap\0Pop/Funk\0Jungle\0Native American\0Cabaret\0New Wave\0Psychedelic\0Rave\0Showtunes\0Trailer\0Lo-Fi\0"
    "Tribal\0Acid Punk\0Acid Jazz\0Polka\0Retro\0Musical\0Rock & Roll\0Hard Rock\0";
#define NGENRES 80u

/* "(RX)" remix, "(CR)" cover, in either case */
static int rx_cr(const char *p)
{
    int a = p[1] & ~32, b = p[1] ? p[2] & ~32 : 0;
    return ((a == 'R' && b == 'X') || (a == 'C' && b == 'R')) && p[3] == ')';
}

/* number >= 0: that one's name. Else g holds a number alone, or numbers in brackets before a name, as ID3v2.3 writes
   them: "17", "(17)", "(17)Rock" */
static void id3_genre(char *g, int number)
{
    const char *p = g;
    unsigned v = NGENRES;
    if (number >= 0) { g[0] = 0; p = ""; v = (unsigned)number; }
    else {
        while (*p == '(' && p[1] != '(') {
            const char *q = p + 1;
            unsigned x = 0, digits = 0;
            for (; *q >= '0' && *q <= '9' && digits < 4u; q++, digits++) x = x * 10u + (unsigned)(*q - '0');
            if (!(digits && *q == ')') && !rx_cr(p)) break;   /* a name in brackets */
            if (digits && v == NGENRES) v = x;
            p = digits ? q + 1 : p + 4;
        }
        if (*p == '(' && p[1] == '(') p++;          /* a name that begins with one is written with two */
        if (p == g) {
            unsigned x = 0, digits = 0;
            for (; p[digits] >= '0' && p[digits] <= '9' && digits < 4u; digits++) x = x * 10u + (unsigned)(p[digits] - '0');
            if (!digits || p[digits]) return;       /* a name as it is */
            v = x;
            p += digits;
        }
    }
    if (*p) {                                   /* the name behind the numbers */
        while ((*g++ = *p++) != 0) { }
        return;
    }
    const char *n = genres;
    if (v >= NGENRES) n = "";
    else for (; v; v--) while (*n++) { }
    while ((*g++ = *n++) != 0) { }
}

int tags_read_lib(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t, struct tags_lib *l,
                  uint8_t work[TAGS_WORK])
{
    return tags_read_more(rd, ctx, size, t, l, id3_genre, work);
}
