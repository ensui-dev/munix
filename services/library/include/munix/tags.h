/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Tag readers (M12a part 2; specs storage.md § Media library): title, artist, album, track number, year from
 *  - ID3v2.2 / 2.3 / 2.4 (in front of MP3 files, also of FLAC files and as an "id3 " chunk inside WAV), with the
 *    ISO-8859-1, UTF-16 (BOM), UTF-16BE and UTF-8 text encodings and unsynchronisation; ID3v1 at the end as fallback;
 *  - FLAC Vorbis comments (VORBIS_COMMENT block; keys case-insensitive);
 *  - WAV RIFF LIST/INFO (INAM, IART, IPRD, ITRK / IPRT, ICRD, IGNR);
 *  - Opus comment headers (keys as FLAC's), and the ID3v2 tag a DSF file's header points to;
 *  - the item list of MPEG-4 files (.m4a).
 * Written from the public format descriptions: the ID3 v2.2.0 / v2.3.0 / v2.4.0 informal standards and the ID3v1
 * layout (id3.org), the Vorbis comment specification and RFC 9639 (Xiph.Org, IETF), the RIFF INFO list of the
 * Multimedia Programming Interface and Data Specifications 1.0 (IBM / Microsoft, 1991), RFC 3533 (Ogg pages), RFC 7845
 * (Opus in Ogg), the DSF file format specification 1.01 (Sony, 2005), ISO/IEC 14496-12 (the boxes of MPEG-4 files) and
 * Apple's description of the metadata item list (QuickTime File Format).
 *
 * Also where the embedded cover picture is (ID3v2 APIC / PIC, FLAC PICTURE; the front cover when there are
 * several): its byte range in the file and its kind, for services/image to decode in place. A picture inside
 * unsynchronised or compressed ID3 data has no usable raw range and is left out.
 * And the large parts a decoder only skips (TAGS_SKIP_MIN bytes and more: every cover, usable or not, other binary
 * frames, FLAC padding), in the file's order: the player need not read them for it (M-052).
 * Every length in the file is untrusted: the reader goes through a callback with bounds, reads at most TAGS_BUDGET
 * bytes per file, and skips frames it does not need (embedded pictures) without reading them. Text is kept as UTF-8,
 * truncated at a character boundary. Portable C (host-tested and fuzzed: tools/tests/test_tags_host.py).
 */
#ifndef MUNIX_TAGS_H
#define MUNIX_TAGS_H

#include <stdint.h>

#define TAGS_TEXT 48u                   /* bytes per field, NUL included */
#define TAGS_BUDGET 65536u              /* bytes read per file, at most */

#define TAGS_SKIPS 4u                   /* ranges kept, at most; further ones are not reported */
#define TAGS_SKIP_MIN 16384u
struct tags_skip { uint32_t off, len; };

struct tags {
    char title[TAGS_TEXT], artist[TAGS_TEXT], album[TAGS_TEXT];
    uint16_t track, year;
    uint8_t found;                      /* TAGS_* bits of what was read */
    uint8_t pic_kind;                   /* TAGS_PIC_*: 0 = no picture */
    uint8_t pic_type;                   /* the APIC / PICTURE type: 3 = front cover */
    uint32_t pic_off, pic_len;          /* the picture's bytes in the file */
    struct tags_skip skip[TAGS_SKIPS];  /* ascending, apart from each other, inside the file */
    uint8_t nskip;
};
enum { TAGS_PIC_JPEG = 1, TAGS_PIC_PNG = 2, TAGS_PIC_OTHER = 3 };
enum { TAGS_ID3V2 = 1, TAGS_ID3V1 = 2, TAGS_VORBIS = 4, TAGS_RIFF = 8, TAGS_MP4 = 16 };

/* read n bytes at byte offset off of the file into dst; returns the bytes read (fewer at the end), < 0 on error */
typedef int (*tags_read_fn)(void *ctx, uint32_t off, void *dst, uint32_t n);

/* the container is recognised from the content (ID3v2 / fLaC / RIFF WAVE; ID3v1 at the end of anything). Returns
   the TAGS_* bits found (0 = no tags; the fields are then empty). */
int tags_read(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t);

/* the same, and what only the music library asks for: longer texts, the album artist, the names to sort by, the genre (ID3's numbers as their
   names; a file with several: the first) and the disc's number (0: none). A text too long for its field ends with
   U+2026, inside the size. work: the caller's, for one text (tags_read has it on its stack: 0.5 KB). */
#define TAGS_LIB_TEXT 64u
#define TAGS_SORT_TEXT 46u              /* 15 kana and the 0 */
#define TAGS_WORK 512u
struct tags_lib {
    char title[TAGS_LIB_TEXT], artist[TAGS_LIB_TEXT], album[TAGS_LIB_TEXT], album_artist[TAGS_LIB_TEXT];
    char genre[TAGS_LIB_TEXT];
    char sort[4][TAGS_SORT_TEXT];       /* what the first four are to be sorted by (a Japanese name's reading, as a rule) */
    uint8_t disc;
};
int tags_read_lib(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t, struct tags_lib *l,
                  uint8_t work[TAGS_WORK]);
/* between the two files. genre: g's ID3 genre text becomes a name; number >= 0: that genre's name */
typedef void (*tags_genre_fn)(char *g, int number);
int tags_read_more(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t, struct tags_lib *l, tags_genre_fn genre,
                   uint8_t work[TAGS_WORK]);

/* what the file's header says about its sound, for a track not decoded yet (M-060). rate: the output's (DSD: the PCM
   made of it); 0 = not known. frames at that rate; 0 = not known. An MP3's length is Xing's count, else estimated from
   its first frame's bitrate. FLAC, WAV, MP3, DSF, Opus (without its length: tags_seconds). 1 = the rate is known. */
struct tags_format { uint32_t rate, frames; uint8_t ch, bits; };
int tags_format(tags_read_fn rd, void *ctx, uint32_t size, struct tags_format *f);
/* the length in seconds of an Opus or MPEG-4 file; 0 = not known. Opus: from the file's end, up to 64 KB back, but as a
   rule the last page's own length: for lists, not on the way to playing */
uint32_t tags_seconds(tags_read_fn rd, void *ctx, uint32_t size, uint8_t work[TAGS_WORK]);

#endif
