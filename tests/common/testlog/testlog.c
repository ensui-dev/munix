/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include "config.h"
#include "armv7m.h"
#include "rknanod/cru.h"
#include "munix/port.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/testlog.h"

#define MAGIC 0x314C5854u                        /* "TXL1" */
#define HALF  (TL_LINES / 2u)
#define BLACK RGB565(0, 0, 0)
static struct tl_log *const L = (struct tl_log *)CFG_BUF_TESTLOG_BASE;
_Static_assert(sizeof(struct tl_log) <= CFG_BUF_TESTLOG_SIZE, "the log fits its buffer");
extern const uint8_t __text_start[], __text_end[];
int tl_saved;
uint32_t tl_run;

static char cur[TL_TEXT];
static unsigned len;

static uint32_t now_ms(void) { return (uint32_t)(port_now() / (K_TICKS_PER_US * 1000u)); }
static int same(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void copy(char *d, const char *s, unsigned n) { while (--n && *s) *d++ = *s++; *d = 0; }

static uint32_t crc(const uint8_t *p, const uint8_t *end)
{
    uint32_t c = 0xFFFFFFFFu;
    for (; p < end; p++) { c ^= *p; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & -(c & 1u)); }
    return ~c;
}

void tl_memory(void)
{
    cru_gate(CLK_PMU_RAM_IF, 0);
    cru_gate(CLK_PMU_RAM0, 0);
    cpu_dsb();
}
int tl_open(const char *image)
{
    tl_memory();
    uint32_t c = crc(__text_start, __text_end);
    if (L->magic == MAGIC && L->check == ~MAGIC && same(L->image, image) && L->code_crc == c && !L->finished) {
        L->boots++;
        return 1;
    }
    for (uint32_t *w = (uint32_t *)L; w < (uint32_t *)(L + 1); w++) *w = 0;
    copy(L->image, image, sizeof L->image);
    L->code_crc = c;
    L->boots = 1;
    L->check = ~MAGIC;
    L->magic = MAGIC;
    return 0;
}
void tl_clear(void) { L->magic = 0; cpu_dsb(); }
void tl_unfinish(void) { L->finished = 0; cpu_dsb(); }
const struct tl_log *tl_get(void) { return L; }

void tl_str(const char *s) { while (*s && len < TL_TEXT - 1u) cur[len++] = *s++; }
void tl_line(const char *s) { len = 0; tl_str(s); }
void tl_dec(uint32_t v) { char b[12]; tl_str(con_dec(b, v, 1)); }
void tl_hex(uint32_t v, unsigned digits) { char b[12]; tl_str(con_hex(b, v, (int)digits)); }
void tl_num(uint32_t v, unsigned width)
{
    char b[12];
    unsigned n = 0;
    con_dec(b, v, 1);
    while (b[n]) n++;
    for (; n < width; n++) tl_str(" ");
    tl_str(b);
}
void tl_end(void)
{
    k_time_t t0 = port_now();
    cur[len] = 0;
    uint32_t i = L->n < TL_LINES ? L->n : HALF + (L->n - HALF) % HALF;
    L->e[i].ms = now_ms();
    copy(L->e[i].text, cur, TL_TEXT);
    L->n++;
    cpu_dsb();
    uint32_t ns = (uint32_t)(port_now() - t0) * 1000u / K_TICKS_PER_US;
    if (ns > L->cost_ns) L->cost_ns = ns;
}
void tl_note(const char *s) { tl_line(s); tl_end(); }

void tl_metric(unsigned id, const char *name) { if (id < TL_METRICS) copy(L->m[id].name, name, sizeof L->m[id].name); }
void tl_sample(unsigned id, uint32_t v)
{
    if (id >= TL_METRICS) return;
    struct tl_metric *m = &L->m[id];
    uint32_t t = now_ms();
    if (!m->n || v < m->min) { m->min = v; m->t_min = t; }
    if (!m->n || v > m->max) { m->max = v; m->t_max = t; }
    m->last = v;
    m->sum += v;
    m->n++;
}
void tl_result(int ok, const char *s) { copy(L->result, s, TL_TEXT); L->ok = (uint32_t)ok; L->finished = 1; cpu_dsb(); }

/* ---- what the pages and the saved copy show ------------------------------------------------------------------------- */
static char *o, *o_end;
static void os(const char *s) { while (*s && o < o_end) *o++ = *s++; *o = 0; }
static void on(uint32_t v, unsigned w) { char b[12]; unsigned n = 0; con_dec(b, v, 1); while (b[n]) n++; for (; n < w; n++) os(" "); os(b); }
static void oh(uint32_t v) { char b[12]; os(con_hex(b, v, 8)); }

static unsigned metrics(void) { unsigned n = 0; for (unsigned i = 0; i < TL_METRICS; i++) n += L->m[i].n != 0; return n; }
static unsigned shown(void) { return L->n < TL_LINES ? L->n : TL_LINES; }
#define HEAD 6u
/* metrics take two lines each, under a line with the columns' names */
static unsigned total(void) { return HEAD + (metrics() ? 1u + 2u * metrics() : 0u) + shown(); }

int tl_text(unsigned i, char out[52])
{
    o = out;
    o_end = out + 48;
    *o = 0;
    if (i >= total()) return 0;
    if (i < HEAD) {
        switch (i) {
        case 0: os(L->image); os(L->finished ? "  DONE: " : "  NOT FINISHED"); os(L->finished ? L->ok ? "PASS" : "LOOK AT IT" : ""); break;
        case 1: os(L->result); break;
        case 2: os("CODE "); oh(L->code_crc); os("  STARTS "); on(L->boots, 1); break;
        case 3: os("ENTRIES "); on(L->n, 1); os("  LEFT OUT "); on(L->n - shown(), 1); os("  METRICS "); on(metrics(), 1); break;
        case 4: os("ONE ENTRY TAKES "); on((L->cost_ns + 999u) / 1000u, 1); os(" US AT MOST"); break;
        default: break;
        }
        return 1;
    }
    i -= HEAD;
    if (metrics()) {
        if (!i) { os("METRIC        LAST     MIN     AVG     MAX     N"); return 1; }
        if (--i < 2u * metrics()) {
            const struct tl_metric *m = L->m;
            for (unsigned k = i / 2u;; m++) if (m->n && !k--) break;
            if (i & 1u) { os("   LOWEST AT "); on(m->t_min, 1); os(" MS, HIGHEST AT "); on(m->t_max, 1); os(" MS"); return 1; }
            os(m->name);
            while (o < out + 11) os(" ");
            on(m->last, 7); on(m->min, 8); on((uint32_t)(m->sum / m->n), 8); on(m->max, 8); on(m->n, 6);
            return 1;
        }
        i -= 2u * metrics();
    }
    if (L->n > TL_LINES && i >= HALF) i = HALF + (L->n - HALF + (i - HALF)) % HALF;
    on(L->e[i].ms, 6);
    os(" ");
    os(L->e[i].text);
    return 1;
}

int tl_pages(void) { return 1 + (int)((total() - HEAD + TL_ROWS - 1u) / TL_ROWS); }

static int y;
static void put(const char *s, uint16_t c)
{
    char b[49];
    unsigned n = 0;
    while (s[n] && n < 48u) { b[n] = s[n]; n++; }
    while (n < 48u) b[n++] = ' ';
    b[n] = 0;
    con_text(6, y, b, c, BLACK, 1);
    y += 9;
}
void tl_busy(const char *what)
{
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    y = 90;
    put("   RUNNING. NOTHING TO DO, PLEASE WAIT.", RGB565(255, 255, 0));
    y += 9;
    put(what, RGB565(150, 150, 150));
}
void tl_draw(int page)
{
    char b[52];
    const uint16_t white = RGB565(255, 255, 255), grey = RGB565(150, 150, 150), green = RGB565(0, 255, 0), yellow = RGB565(255, 255, 0);
    int pages = tl_pages();
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    y = 18;
    o = b;
    o_end = b + 48;
    os("      "); os(L->image); os("  PAGE "); on((uint32_t)page + 1u, 1); os(" OF "); on((uint32_t)pages, 1);
    put(b, grey);
    y += 5;
    if (!page) {
        for (unsigned i = 0; i < HEAD; i++) { (void)tl_text(i, b); put(b, i < 2u ? L->ok ? green : yellow : white); y += 4; }
        o = b;
        os(tl_saved == TL_SAVED ? "SAVED ON THE PLAYER, RUN " : tl_saved == TL_SAVE_FAILED ? "NOT SAVED (FAILED)" : "NOT SAVED");
        if (tl_saved == TL_SAVED) on(tl_run, 1);
        put(b, tl_saved == TL_SAVED ? green : yellow);
        y += 4;
        o = b;
        *o = 0;
        if (tl_saved == TL_SAVED) os("ONE PHOTO OF THIS PAGE IS ENOUGH");
        else { os("PHOTOGRAPH ALL "); on((uint32_t)pages, 1); os(" PAGES"); }
        put(b, white);
        y += 4;
        put("LEFT / RIGHT: PAGES   A: ONCE MORE", grey);
        return;
    }
    for (unsigned k = 0; k < TL_ROWS && tl_text(HEAD + ((unsigned)page - 1u) * TL_ROWS + k, b); k++) put(b, white);
}
