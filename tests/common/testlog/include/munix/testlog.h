/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The test images' shared log (docs/testlog.md): nothing has to be read off the screen while it runs.
 *   tl_open("T38");                          at the start: 1 = goes on after a reset, 0 = a new log
 *   tl_line("CARD"); tl_dec(12); tl_end();   an entry; it gets its time by itself
 *   tl_sample(M_FREE, v);                    a metric: last, lowest, average, highest, how often, when
 *   tl_result(1, "ALL AS EXPECTED");         the line on page 1
 *   tl_draw(0 .. tl_pages() - 1);
 * An entry is a few dozen stores to RAM (TL_COST on page 1: its time in microseconds). Nothing is drawn or saved unless the test
 * asks for it, so keep both out of timed parts. One task only.
 */
#ifndef MUNIX_TESTLOG_H
#define MUNIX_TESTLOG_H
#include <stdint.h>

#define TL_TEXT    41u                           /* an entry's text with its end: 40 characters */
#define TL_LINES   200u                          /* when full: the first half stays, the rest are the newest */
#define TL_METRICS 16u
#define TL_ROWS    20u                           /* entries on a page */

struct tl_entry { uint32_t ms; char text[TL_TEXT + 3u]; };
struct tl_metric { char name[12]; uint32_t n, last, min, max, t_min, t_max; uint64_t sum; };
struct tl_log {
    uint32_t magic, check;
    char image[12];
    uint32_t code_crc, boots, n, cost_ns;        /* n: entries ever made */
    uint32_t finished, ok;
    char result[TL_TEXT + 3u];
    struct tl_metric m[TL_METRICS];
    struct tl_entry e[TL_LINES];
};
enum { TL_NOT_SAVED, TL_SAVED, TL_SAVE_FAILED };
extern int tl_saved;                             /* set by tl_save() (tests/common/testlog_store) */
extern uint32_t tl_run;

int tl_open(const char *image);
void tl_memory(void);                            /* switches the log's memory on (tl_open does it too) */
void tl_clear(void);                             /* the next tl_open starts a new log */
void tl_unfinish(void);                          /* the next tl_open goes on with a log that had its result but wasn't saved */
void tl_line(const char *s);
void tl_str(const char *s);
void tl_dec(uint32_t v);
void tl_num(uint32_t v, unsigned width);         /* to the right of a column */
void tl_hex(uint32_t v, unsigned digits);
void tl_end(void);
void tl_note(const char *s);
void tl_metric(unsigned id, const char *name);
void tl_sample(unsigned id, uint32_t v);
void tl_result(int ok, const char *s);
const struct tl_log *tl_get(void);

int tl_pages(void);
void tl_draw(int page);
void tl_busy(const char *what);                  /* a screen for while it runs */
/* line i of everything the pages show, as text without its end; 0 = there is none */
int tl_text(unsigned i, char out[52]);

int tl_save(void);                               /* testlog_store: 1 = on the internal flash and read back the same */
#endif
