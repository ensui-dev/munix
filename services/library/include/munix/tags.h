/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Tag readers (M12a part 2; specs storage.md § Media library): title, artist, album, track number, year from
 *  - ID3v2.2 / 2.3 / 2.4 (in front of MP3 files, also of FLAC files and as an "id3 " chunk inside WAV), with the
 *    ISO-8859-1, UTF-16 (BOM), UTF-16BE and UTF-8 text encodings and unsynchronisation; ID3v1 at the end as fallback;
 *  - FLAC Vorbis comments (VORBIS_COMMENT block; keys case-insensitive);
 *  - WAV RIFF LIST/INFO (INAM, IART, IPRD, ITRK / IPRT, ICRD).
 * Written from the public format descriptions: the ID3 v2.2.0 / v2.3.0 / v2.4.0 informal standards and the ID3v1
 * layout (id3.org), the Vorbis comment specification and RFC 9639 (Xiph.Org, IETF), the RIFF INFO list of the
 * Multimedia Programming Interface and Data Specifications 1.0 (IBM / Microsoft, 1991).
 *
 * Every length in the file is untrusted: the reader goes through a callback with bounds, reads at most TAGS_BUDGET
 * bytes per file, and skips frames it does not need (embedded pictures) without reading them. Text is kept as UTF-8,
 * truncated at a character boundary. Portable C (host-tested and fuzzed: tools/tests/test_tags_host.py).
 */
#ifndef MUNIX_TAGS_H
#define MUNIX_TAGS_H

#include <stdint.h>

#define TAGS_TEXT 48u                   /* bytes per field, NUL included */
#define TAGS_BUDGET 65536u              /* bytes read per file, at most */

struct tags {
    char title[TAGS_TEXT], artist[TAGS_TEXT], album[TAGS_TEXT];
    uint16_t track, year;
    uint8_t found;                      /* TAGS_* bits of what was read */
};
enum { TAGS_ID3V2 = 1, TAGS_ID3V1 = 2, TAGS_VORBIS = 4, TAGS_RIFF = 8 };

/* read n bytes at byte offset off of the file into dst; returns the bytes read (fewer at the end), < 0 on error */
typedef int (*tags_read_fn)(void *ctx, uint32_t off, void *dst, uint32_t n);

/* the container is recognised from the content (ID3v2 / fLaC / RIFF WAVE; ID3v1 at the end of anything). Returns
   the TAGS_* bits found (0 = no tags; the fields are then empty). */
int tags_read(tags_read_fn rd, void *ctx, uint32_t size, struct tags *t);

#endif
