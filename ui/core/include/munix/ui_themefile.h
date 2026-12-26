/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Theme files (UI backlog S-1; specs ui.md): a theme that is not in the image, as a .mthm file made by
 * tools/themefile.py for one board's frame-buffer order. A file names one of the built-in smooth themes as its base
 * (its fonts, icons and type), brings every colour role, and up to five marks: masks in the smooth fonts' own format,
 * so they are drawn from the file's bytes as they are (ui_glyph_bg over ui_thm.marks).
 *
 * The file has two parts. The app part (header, colours, the mark table, the three marks the running UI draws) comes
 * first and is read alone: app_len bytes. The screen part (the boot and charging screens' numbers) follows. Each part
 * has its own CRC-32, and the reader checks every mark against its part before anything is drawn from it: a file
 * comes from a card.
 *
 * Layout, little-endian (struct ui_thm_file, then the marks' lines):
 *     0  "MXTH", u16 version 1, u8 columns (1: lines are columns), u8 flags (UI_THMF_*)
 *     8  name[16]: the theme's short name, 1-15 printable ASCII characters, zero-filled (the settings value)
 *    24  base[16]: the built-in theme's name, the same way
 *    40  u32 len: the file; u32 app_len: the app part (a multiple of 4)
 *    48  u32 crc_app: bytes 0-47 and 56 to app_len; u32 crc_screens: app_len to len
 *    56  u16 col[24]: RGB565, by enum ui_thm_col; the rest zero
 *   104  5 x struct ui_glyph (8 bytes), by enum ui_thm_mark: w = 0: none; off counts from byte 144
 *   144  the lines
 */
#ifndef MUNIX_UI_THEMEFILE_H
#define MUNIX_UI_THEMEFILE_H

#include "munix/ui.h"

#define UI_THM_MAGIC   0x4854584Du               /* "MXTH" */
#define UI_THM_VERSION 1u
#define UI_THM_NAME    16                        /* with its end */
#define UI_THM_APP_MAX 2048u                     /* the largest app part a reader need hold */
#define UI_THM_MAX     8192u                     /* the largest file */

enum { UI_THMF_BARS = 1, UI_THMF_SEL = 2, UI_THMF_CUT = 4, UI_THMF_SEG = 8, UI_THMF_NOWBAR = 16, UI_THMF_ALL = 31 };

enum ui_thm_col {
    UI_THC_BG, UI_THC_SURFACE, UI_THC_SELECT, UI_THC_TEXT, UI_THC_TEXT_DIM, UI_THC_ACCENT, UI_THC_ON_ACCENT,
    UI_THC_DIVIDER, UI_THC_SHADOW, UI_THC_ON_SURFACE, UI_THC_ON_SELECT, UI_THC_NOWBAR, UI_THC_PANEL,
    UI_THC_ON_NOWBAR,                            /* the ink on the now bar's own colour */
    UI_THC_QUIET,                                /* the number on Now playing */
    UI_THC_BOOT_FIELD, UI_THC_BOOT_PANEL, UI_THC_BOOT_MARK, UI_THC_BOOT_INK, UI_THC_BOOT_TRACK,   /* the screens */
    UI_THC_COUNT, UI_THC_SLOTS = 24
};

enum ui_thm_mark {
    /* the app part: the playing row's glyph (the list icon's size), the number on Now playing, and the glyph at twice
       the size (the menu's tile, and the boot screen: it reads the whole file) */
    UI_THM_LIST, UI_THM_QUIET, UI_THM_BIG,
    UI_THM_BOOT_NUM, UI_THM_CHARGE_NUM,          /* the screen part */
    UI_THM_MARKS, UI_THM_APP_MARKS = UI_THM_BOOT_NUM
};

struct ui_thm_file {
    uint32_t magic;
    uint16_t version;
    uint8_t columns, flags;
    char name[UI_THM_NAME], base[UI_THM_NAME];
    uint32_t len, app_len, crc_app, crc_screens;
    uint16_t col[UI_THC_SLOTS];
    struct ui_glyph mark[UI_THM_MARKS];
};

struct ui_thm {                                  /* an opened file: points into the caller's buffer */
    const struct ui_thm_file *f;
    struct ui_font marks;                        /* ui_glyph_bg(c, x, y, &marks, enum ui_thm_mark, ink, ground) */
};

typedef uint32_t (*ui_thm_crc)(uint32_t crc, const void *p, uint32_t n);   /* CRC-32, continued from crc (0 first) */

/* the app part in buf (4-aligned, n >= its app_len bytes read), for frame buffers of this order: 0, or -1 when it is
   not a whole, sound file of this version and order (then nothing in *t may be used) */
int ui_thm_open(struct ui_thm *t, const void *buf, uint32_t n, int columns, ui_thm_crc crc);
/* after ui_thm_open over a buffer that holds the whole file: 0 when the screen part is sound too */
int ui_thm_screens(const struct ui_thm *t, uint32_t n, ui_thm_crc crc);
/* 1 when the file brings this mark */
static inline int ui_thm_has(const struct ui_thm *t, enum ui_thm_mark m) { return t->f->mark[m].w != 0; }
/* the index of the file's base in themes[n], -1: there is none, or it is not a smooth one */
int ui_thm_base(const struct ui_thm *t, const struct ui_theme *themes, int n);
/* the theme: its base (looked up in themes[n]) with the file's colours and parts. -1 when there is no such base, or
   it is not a smooth one. out keeps no pointer into the file */
int ui_thm_theme(const struct ui_thm *t, const struct ui_theme *themes, int n, struct ui_theme *out);

#endif
