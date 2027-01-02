/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The UI shell. See munix/ui_shell.h; specs ui.md § Screen template. */
#include <stdint.h>
#include "munix/ui_shell.h"
#include "munix/ui_shell_view.h"
#include "munix/ui_nodes.h"

#define ONE_LOOK (ui_shell_fixed() & 1u)         /* (one font style, row size and place for the cover, its own shades) */
#define EXT(sh) (ONE_LOOK ? (const struct ui_theme *)0 : (sh)->ext)      /* the theme from a file */

/* a built-in theme's name as the settings show it: as in its tokens, with a capital */
static const char *theme_label(const struct ui_theme *t, char b[UI_VAL_MAX])
{
    unsigned n = 0;
    if (t->id == 3u) return "Retro LCD";
    for (; t->name[n] && n + 1u < UI_VAL_MAX; n++) b[n] = t->name[n];
    b[n] = 0;
    if (b[0] >= 'a' && b[0] <= 'z') b[0] = (char)(b[0] - 32);
    return b;
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int theme_index(unsigned v) { return (int)(ui_theme_by_id(v) - ui_themes); }

/* the theme shown: the file's, else the built-in one */
static const struct ui_theme *theme_of(const struct ui_shell *sh)
{
    return EXT(sh) ? EXT(sh) : &ui_themes[theme_index(sh->p.theme)];
}

void ui_prefs_defaults(struct ui_prefs *p)
{
    *p = (struct ui_prefs){ .eq = 0, .theme = 0, .font = 0, .density = 1, .np_layout = 0, .wheel = 1, .backlight = 70,
                            .screen_off_s = 30, .batt_pct = ui_m.status_percent,
                            .vol_limit = UI_VOL_LIMIT_ASK };
}

static const struct ui_prefs *vals(const struct ui_shell *sh) { return &sh->p; }

static void setup(struct ui_shell *sh)
{
    const struct ui_prefs *v = vals(sh);
    const struct ui_theme *t = theme_of(sh);
    ui_init(&sh->u, sh->c, t, v->font ? 1 : 0, sh->inset, sh->inset_rows);
    if (v->text_size && sh->large_ok)            /* Large text (F-5): the roles one step up the type scale */
        sh->u.ty = &t->type_large[sh->u.ty == &t->type[1]];
    else if (!sh->large_ok && ui_is_stored(sh->u.ty->heading, &sh->u.ty->heading->glyph['a' - 0x20])) {
        sh->plain = *sh->u.ty;
        sh->plain.heading = sh->plain.title;
        sh->u.ty = &sh->plain;
    }
    sh->u.batt_pct = v->batt_pct;
    sh->u.library = sh->ops && sh->ops->lib;
    sh->u.thm = EXT(sh) ? sh->thm : 0;
}

void ui_shell_theme_file(struct ui_shell *sh, const struct ui_theme *t, const struct ui_thm *thm)
{
    if (ONE_LOOK || (!t && !sh->ext)) return;
    sh->ext = t;
    sh->thm = t ? thm : 0;
    sh->ext_gen++;
    setup(sh);
    sh->dirty = UI_DIRTY_ALL;
}

void ui_shell_large_ok(struct ui_shell *sh, int ok)
{
    if (!!ok == sh->large_ok) return;
    sh->large_ok = !!ok;
    setup(sh);
    sh->dirty = UI_DIRTY_ALL;
}

void ui_shell_init(struct ui_shell *sh, struct ui_canvas *c, const uint8_t *inset, int inset_rows,
                   const struct ui_prefs *p, const struct ui_shell_ops *ops, struct ui_now *now)
{
    *sh = (struct ui_shell){ 0 };
    sh->c = c;
    sh->inset = inset;
    sh->inset_rows = inset_rows;
    if (p)
        sh->p = *p;
    else
        ui_prefs_defaults(&sh->p);
    sh->ops = ops;
    sh->now = now;
    setup(sh);
    if (ops && ops->lib) sh->scr = sh->prev = UI_SCR_LIB;    /* (its first screen is the home) */
    sh->dirty = UI_DIRTY_ALL;
}

void ui_shell_set_prefs(struct ui_shell *sh, const struct ui_prefs *p)
{
    sh->dim = 0;
    sh->p = *p;
    setup(sh);
    sh->dirty = UI_DIRTY_ALL;
}

/* ---- EQ presets ---- */
const struct ui_eq_preset ui_eq_presets[UI_EQ_PRESETS] = {
    { "Off", 0, 0, { { 0 } } },
    { "Bass", 1, -60, { { 1, 105, 60, 70 } } },                                /* low shelf +6 dB at 105 Hz */
    { "Treble", 1, -40, { { 2, 6000, 40, 70 } } },                             /* high shelf +4 dB from 6 kHz */
    { "Vocal", 2, -30, { { 1, 150, -20, 70 }, { 0, 2500, 30, 100 } } },        /* less low end, +3 dB at 2.5 kHz */
    { "Loudness", 2, -50, { { 1, 100, 50, 70 }, { 2, 10000, 30, 70 } } },      /* both ends up, for low volumes */
};

static void le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
unsigned ui_eq_block(unsigned i, uint8_t *out, unsigned max)
{
    if (i >= UI_EQ_PRESETS) return 0;
    const struct ui_eq_preset *e = &ui_eq_presets[i];
    unsigned len = 4u + 9u * e->n;
    if (len > max) return 0;
    out[0] = e->n ? 1u : 0u;
    out[1] = e->n;
    le16(out + 2, (uint16_t)e->preamp_db10);
    for (unsigned k = 0; k < e->n; k++) {
        uint8_t *b = out + 4 + 9u * k;
        b[0] = e->b[k].type;
        le16(b + 1, e->b[k].f0); le16(b + 3, 0);                               /* u32 f0 */
        le16(b + 5, (uint16_t)e->b[k].gain_db10);
        le16(b + 7, e->b[k].q100);
    }
    return len;
}
const struct ui_eq_band ui_eq_bands[UI_EQ_NB] = {    /* (gain_db10 unused: the editor's) */
    { 1, 60, 0, 70 }, { 0, 250, 0, 100 }, { 0, 1000, 0, 100 }, { 0, 4000, 0, 100 }, { 2, 12000, 0, 70 },
};
const char *const ui_eq_labels[UI_EQ_NB] = { "60 Hz", "250 Hz", "1 kHz", "4 kHz", "12 kHz" };

unsigned ui_eq_bands_block(const int8_t g[UI_EQ_NB], uint8_t *out, unsigned max)
{
    unsigned n = 0;
    int top = 0;
    for (unsigned k = 0; k < UI_EQ_NB; k++) {
        if (g[k]) n++;
        if (g[k] > top) top = g[k];
    }
    unsigned len = 4u + 9u * n;
    if (len > max) return 0;
    out[0] = n ? 1u : 0u;
    out[1] = (uint8_t)n;
    le16(out + 2, (uint16_t)(int16_t)(-10 * top));
    uint8_t *b = out + 4;
    for (unsigned k = 0; k < UI_EQ_NB; k++) {
        if (!g[k]) continue;
        b[0] = ui_eq_bands[k].type;
        le16(b + 1, ui_eq_bands[k].f0); le16(b + 3, 0);
        le16(b + 5, (uint16_t)(int16_t)(10 * g[k]));
        le16(b + 7, ui_eq_bands[k].q100);
        b += 9;
    }
    return len;
}

static unsigned rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
void ui_eq_from_block(const uint8_t *blk, unsigned len, struct ui_prefs *p)
{
    for (unsigned k = 0; k < UI_EQ_NB; k++) p->eq_g[k] = 0;
    p->eq = ui_eq_match(blk, len);
    if (p->eq != UI_EQ_CUSTOM || len < 4u || len != 4u + 9u * blk[1]) return;
    /* the band editor's form: every band one of its five, at a whole dB, the preamp minus the largest boost */
    int top = 0;
    int8_t g[UI_EQ_NB] = { 0 };
    for (unsigned i = 0; i < blk[1]; i++) {
        const uint8_t *b = blk + 4 + 9u * i;
        int gain = (int16_t)rd16(b + 5), k = 0;
        while (k < UI_EQ_NB && !(ui_eq_bands[k].type == b[0] && ui_eq_bands[k].f0 == rd16(b + 1) && !rd16(b + 3) &&
                                 ui_eq_bands[k].q100 == rd16(b + 7)))
            k++;
        if (k == UI_EQ_NB || g[k] || !gain || gain % 10 || gain / 10 > UI_EQ_GAIN_MAX || gain / 10 < -UI_EQ_GAIN_MAX) return;
        g[k] = (int8_t)(gain / 10);
        if (g[k] > top) top = g[k];
    }
    if ((int16_t)rd16(blk + 2) != -10 * top) return;
    for (unsigned k = 0; k < UI_EQ_NB; k++) p->eq_g[k] = g[k];
    p->eq = UI_EQ_BANDS;
}

uint8_t ui_eq_match(const uint8_t *blk, unsigned len)
{
    if (len < 2u || !blk[0]) return 0;
    uint8_t mine[UI_EQ_BLOCK_MAX];
    for (unsigned i = 1; i < UI_EQ_PRESETS; i++) {
        unsigned n = ui_eq_block(i, mine, sizeof mine), k = 0;
        if (n != len) continue;
        while (k < n && mine[k] == blk[k]) k++;
        if (k == n) return (uint8_t)i;
    }
    return UI_EQ_CUSTOM;
}

/* ---- settings screen ---- */
#define NSET UI_SET_ROWS
/* Settings' sub-lists: UI_SUB_* (ui_shell.h) */
#define ROW_ABOUT UI_SET_ABOUT
#define ABOUT_MAX 12
#define ROW_EQB UI_SET_EQB
#define ROW_KEYS UI_SET_KEYS
#define UI_THEME_FILES 32                        /* theme files listed at most (the system's THM_MAX) */
static const uint16_t screen_off[5] = { 15, 30, 60, 120, 0 };

int ui_shell_settings_rows(void) { return NSET; }

/* a row with something to choose: a product may have one theme, one font style or no Large text (its [ui] section) */
static int grouped(void) { return (ui_shell_fixed() & 4u) != 0; }
static int set_has(const struct ui_shell *sh, int id)
{
    const struct ui_shell_ops *o = sh->ops;
    switch (id) {
    case UI_SET_THEME: return ui_tab->nthemes > 1 || (o && o->theme_item);
    case UI_SET_FONT: return !ONE_LOOK && !(ui_tab->lacks & (UI_LACKS_SMOOTH | UI_LACKS_PIXEL));
    case UI_SET_TEXT: return !(ui_tab->lacks & UI_LACKS_LARGE) && !(sh->lacks & UI_SHELL_NO_LARGE);
    case UI_SET_EQB: if (ui_shell_fixed() & 1) return 0;        /* (the equaliser's one screen) */
    /* fall through */
    case UI_SET_EQ: return !(sh->lacks & UI_SHELL_NO_EQ);
    case UI_SET_POWER: return o && o->power_off;
    case UI_SET_LOADER: return grouped() && o && o->loader;
    case UI_SET_READ: return o && o->lib;
    case UI_SET_COVERS: return ui_shell_fixed() & 1;
    case UI_SET_DENSITY: case UI_SET_NOW: return !(ui_shell_fixed() & 1);
    case UI_SET_BT: return (ui_shell_fixed() & 4u) && o && o->bt;
    default: return 1;
    }
}
/* the player's look has Settings in groups: ids + 1, the last 0 */
static const struct { const char *name; uint8_t id[8]; } groups[] = {
    { "Sound", { UI_SET_EQ + 1, UI_SET_EQB + 1, UI_SET_VLIMIT + 1, UI_SET_VSHOW + 1 } },
    { "Bluetooth", { UI_SET_BT + 1 } },          /* (its page opens at once: bt_open) */
    { "Screen", { UI_SET_THEME + 1, UI_SET_COVERS + 1, UI_SET_FONT + 1, UI_SET_TEXT + 1, UI_SET_BACKLIGHT + 1, UI_SET_SCREEN_OFF + 1, UI_SET_BATT + 1 } },
    { "Buttons", { UI_SET_WHEEL + 1, UI_SET_KEYS + 1, UI_SET_LONG + 1 } },
    { "Music", { UI_SET_READ + 1 } },
    { "System", { UI_SET_ABOUT + 1, UI_SET_LOADER + 1, UI_SET_POWER + 1 } } };
#define NGROUPS ((int)(sizeof groups / sizeof groups[0]))
static int group_top(const struct ui_shell *sh) { return grouped() && !sh->grp && !sh->sub; }
static int group_at(const struct ui_shell *sh, int row)  /* the row-th group with something in it, -1 past the last */
{
    for (int g = 0; g < NGROUPS; g++)
        for (const uint8_t *p = groups[g].id; *p; p++)
            if (set_has(sh, *p - 1)) { if (row-- == 0) return g; break; }
    return -1;
}
static int set_id(const struct ui_shell *sh, int row)    /* the row-th that is there: UI_SET_*, -1 past the last */
{
    if (grouped()) {
        for (const uint8_t *p = sh->grp ? groups[sh->grp - 1].id : 0; p && *p; p++)
            if (set_has(sh, *p - 1) && row-- == 0) return *p - 1;
        return -1;
    }
    for (int id = 0; id < NSET; id++) if (set_has(sh, id) && row-- == 0) return id;
    return -1;
}
int ui_shell_setting_at(const struct ui_shell *sh, int row) { return set_id(sh, row); }
static int set_rows(const struct ui_shell *sh) { int n = 0; while (set_id(sh, n) >= 0) n++; return n; }
static int group_rows(const struct ui_shell *sh) { int n = 0; while (group_at(sh, n) >= 0) n++; return n; }
static int set_sel(const struct ui_shell *sh) { return set_id(sh, sh->sel[UI_SCR_SETTINGS]); }

void ui_shell_setting_value(const struct ui_shell *sh, int i, char *b, unsigned n)
{
    const struct ui_prefs *v = vals(sh);
    const char *s = "";
    char num[8], name[UI_VAL_MAX];
    switch (i) {
    case UI_SET_THEME: s = EXT(sh) ? v->theme_file : theme_label(theme_of(sh), name); break;
    case UI_SET_FONT: if (!ONE_LOOK) s = theme_of(sh)->retro ? "Pixel" : v->font ? "Pixel" : "Smooth"; break;
    case UI_SET_TEXT: s = v->text_size && sh->large_ok ? "Large" : "Normal"; break;
    case UI_SET_DENSITY: if (!ONE_LOOK) s = v->density == 0 ? "Compact" : v->density == 2 ? "Large" : "Normal"; break;
    case UI_SET_COVERS: s = v->cover_full ? "Full colour" : "Four shades"; break;
    case UI_SET_NOW: if (!ONE_LOOK) s = v->np_layout ? "On top" : "On the left"; break;
    case UI_SET_BATT: s = v->batt_pct ? "On" : "Off"; break;
    case UI_SET_WHEEL: s = v->wheel ? "Volume + lists" : "Volume only"; break;
    case UI_SET_SCREEN_OFF:
        if (!v->screen_off_s) { s = "Never"; break; }
        if (v->screen_off_s < 60u) {
            num[0] = (char)('0' + v->screen_off_s / 10u); num[1] = (char)('0' + v->screen_off_s % 10u);
            num[2] = ' '; num[3] = 's'; num[4] = 0;
        } else {
            num[0] = (char)('0' + v->screen_off_s / 60u); num[1] = ' '; num[2] = 'm'; num[3] = 'i'; num[4] = 'n';
            num[5] = 0;
        }
        s = num;
        break;
    case UI_SET_BACKLIGHT: {
        unsigned p = v->backlight, k = 0;
        if (p >= 100u) num[k++] = '1';
        if (p >= 10u) num[k++] = (char)('0' + p / 10u % 10u);
        num[k++] = (char)('0' + p % 10u);
        num[k++] = ' '; num[k++] = '%'; num[k] = 0;
        s = num;
        break;
    }
    case UI_SET_EQ: s = v->eq < UI_EQ_PRESETS ? ui_eq_presets[v->eq].name : v->eq == UI_EQ_BANDS ? (ui_shell_fixed() & 1) ? "Your own" : "Bands" : "Custom"; break;
    case UI_SET_EQB: s = "Edit"; break;
    case UI_SET_KEYS: {
        int changed = 0;
        for (int k = 0; k < UI_KEYS; k++) changed |= v->keymap[k];
        s = changed ? "Remapped" : "Default";
        break;
    }
    case UI_SET_LONG: {
        int set = 0;
        for (int k = 0; k < UI_KEYS; k++) set |= v->keylong[k];
        s = set ? "Remapped" : "Default";
        break;
    }
    case UI_SET_POWER: case UI_SET_LOADER: s = sh->asked == i ? "Press again" : ""; break;
    case UI_SET_READ:
        name[0] = 0;
        if (sh->ops && sh->ops->lib) (void)sh->ops->lib->again(sh->ops->lib->ctx, 0, name, sizeof name);
        s = name;
        break;
    case UI_SET_VSHOW: s = v->vol_show == 1 ? "dB" : v->vol_show ? "%" : "Level"; break;
    case UI_SET_VLIMIT:
        if (sh->asked == UI_SET_VLIMIT && !sh->adj) { s = "OK?"; break; }
        (void)ui_vol_text(num, v->vol_limit | (v->vol_show == 1 && sh->ops && sh->ops->vol_hdb
                                               ? UI_VOL_DB(sh->ops->vol_hdb(v->vol_limit)) : 0u) |
                          (v->vol_show == 2 ? UI_VOL_PCT : 0u));
        s = num;
        break;
    default:
        s = ui_tab->name;
        if (!(ui_shell_fixed() & 1u)) break;
        s = name;                                /* About: the firmware's own name, if it has one */
        if (!sh->ops || !sh->ops->about || !sh->ops->about(sh->ops->ctx, UI_ABOUT_NAME, 0, 0, name, sizeof name)) name[0] = 0;
        break;
    }
    unsigned k = 0;
    while (s[k] && k + 1 < n) { b[k] = s[k]; k++; }
    /* the EQ row: why the file playing runs fewer bands than chosen, or none (UI backlog L-13), after the preset:
       "Bass \u00b7 off (DSD)" */
    if (i == UI_SET_EQ && v->eq && sh->eq_note && sh->eq_note[0]) {
        static const char sep[] = " \xc2\xb7 ";
        for (const char *t = sep; *t && k + 1 < n; t++) b[k++] = *t;
        for (const char *t = sh->eq_note; *t && k + 1 < n; t++) b[k++] = *t;
    }
    b[k] = 0;
}

const char *const ui_set_labels[UI_SET_ROWS] = {
    [UI_SET_THEME] = "Theme", [UI_SET_FONT] = "Font", [UI_SET_TEXT] = "Text size", [UI_SET_DENSITY] = "Row size", [UI_SET_NOW] = "Cover", [UI_SET_COVERS] = "Covers",
    [UI_SET_BATT] = "Battery %", [UI_SET_VSHOW] = "Volume unit",
    [UI_SET_VLIMIT] = "Highest volume", [UI_SET_WHEEL] = "Wheel", [UI_SET_SCREEN_OFF] = "Screen off",
    [UI_SET_BACKLIGHT] = "Brightness", [UI_SET_EQ] = "Equaliser", [UI_SET_EQB] = "Own bands", [UI_SET_KEYS] = "Keys",
    [UI_SET_LONG] = "Long press", [UI_SET_READ] = "Read card again",
    [UI_SET_ABOUT] = "About", [UI_SET_POWER] = "Switch off", [UI_SET_BT] = "Bluetooth",
    [UI_SET_LOADER] = "Loader mode",
};

/* the band editor's rows: a band's gain, "+3 dB" */
static void eqb_text(int g, char *b, unsigned n)
{
    unsigned i = 0, a = (unsigned)(g < 0 ? -g : g);
    if (n < 8u) { if (n) b[0] = 0; return; }
    if (g) b[i++] = g > 0 ? '+' : '-';
    if (a >= 10u) b[i++] = (char)('0' + a / 10u);
    b[i++] = (char)('0' + a % 10u);
    b[i++] = ' '; b[i++] = 'd'; b[i++] = 'B'; b[i] = 0;
}
static void eqb_value(const struct ui_shell *sh, int k, char *b, unsigned n) { eqb_text(vals(sh)->eq_g[k], b, n); }
/* what each preset does at the five bands, dB: its filters' own curves, rounded */
static const int8_t preset_g[UI_EQ_PRESETS][UI_EQ_NB] = { { 0 }, { 5, 0, 0, 0, 0 }, { 0, 0, 0, 1, 4 }, { -2, 0, 1, 2, 0 }, { 4, 0, 0, 0, 2 } };
static int eq_gain(const struct ui_prefs *v, int k)
{
    return v->eq < UI_EQ_PRESETS ? preset_g[v->eq][k] : v->eq == UI_EQ_BANDS ? v->eq_g[k] : 0;
}
/* the equaliser is open as one screen: the bands side by side */
static int eq_open(const struct ui_shell *sh)
{
    return (ui_shell_fixed() & 1u) && sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_EQB;
}
/* the next preset, and after the last the listener's own bands (kept meanwhile) */
static void eq_next(struct ui_shell *sh)
{
    struct ui_prefs *v = &sh->p;
    int own = v->eq == UI_EQ_PRESETS - 1;
    for (int i = 0; i < UI_EQ_NB; i++) {
        if (v->eq == UI_EQ_BANDS) sh->own_g[i] = v->eq_g[i];
        if (own) v->eq_g[i] = sh->own_g[i];
    }
    v->eq = own ? UI_EQ_BANDS : v->eq < UI_EQ_PRESETS ? (uint8_t)(v->eq + 1u) : 0;
    if (sh->ops && sh->ops->apply) sh->ops->apply(sh->ops->ctx, v);
}
static void eqb_step(struct ui_shell *sh, int k, int dir)
{
    struct ui_prefs *v = &sh->p;
    if (v->eq != UI_EQ_BANDS)                    /* from a preset: from what it does (as rows: flat) */
        for (int i = 0; i < UI_EQ_NB; i++) v->eq_g[i] = (int8_t)(eq_open(sh) ? eq_gain(v, i) : 0);
    int g = v->eq_g[k] + dir;
    if (g > UI_EQ_GAIN_MAX) g = UI_EQ_GAIN_MAX;
    if (g < -UI_EQ_GAIN_MAX) g = -UI_EQ_GAIN_MAX;
    v->eq_g[k] = (int8_t)g;
    v->eq = UI_EQ_BANDS;
    if (sh->ops && sh->ops->apply)
        sh->ops->apply(sh->ops->ctx, v);
}

/* the keys' sub-lists, Keys and Long press (B-7): a row per key, then the reset; a row's value is its action. Up and
   Down have no long press */
const char *ui_key_label(int lng, int k)
{
    k += lng ? 2 : 0;
    return k < UI_KEYS ? ui_key_name((unsigned)k + 1u) : "Reset to default";
}
#define LONG_KEY0 ((unsigned)UI_KEY_LEFT)        /* the first key with a long press */
/* the actions in the order a row steps through them; a long press takes those from OK on (a held key does not move) */
static const struct { uint8_t act; const char *name; } key_acts[] = {
    { UI_KEY_UP, "Up" }, { UI_KEY_DOWN, "Down" }, { UI_KEY_LEFT, "Left" }, { UI_KEY_RIGHT, "Right" },
    { UI_KEY_A, "OK" }, { UI_KEY_B, "Back" }, { UI_KEY_FN, "Now playing" }, { UI_KEY_PLAY, "Play / pause" },
    { UI_ACT_NEXT, "Next" }, { UI_ACT_PREV, "Previous" }, { UI_ACT_FWD, "Forward 10 s" },
    { UI_ACT_BACK, "Back 10 s" }, { UI_ACT_MUTE, "Mute" }, { UI_ACT_TRACK, "Options" }, { UI_ACT_NONE, "Nothing" }
};
#define KEY_ACTS ((int)(sizeof key_acts / sizeof key_acts[0]))
#define LONG_ACT0 4                              /* key_acts: the first for a long press */
static int act_index(unsigned a, int from)       /* -1: no such action */
{
    for (int i = from; i < KEY_ACTS; i++) if (key_acts[i].act == a) return i;
    return -1;
}
/* the map keeps a way to every action a UI cannot do without: Up, Down, OK and Back each on some key */
int ui_keymap_ok(const uint8_t m[UI_KEYS])
{
    static const uint8_t need[4] = { UI_KEY_UP, UI_KEY_DOWN, UI_KEY_A, UI_KEY_B };
    for (int i = 0; i < 4; i++) {
        int found = 0;
        for (unsigned k = 1; k <= UI_KEYS && !found; k++) found = (m[k - 1] ? m[k - 1] : k) == need[i];
        if (!found) return 0;
    }
    return 1;
}
unsigned ui_keymap_pairs(const struct ui_prefs *p, uint8_t out[UI_KEYMAP_BYTES])
{
    unsigned n = 0;
    for (unsigned k = 1; k <= UI_KEYS; k++)
        if (p->keymap[k - 1] && p->keymap[k - 1] != k) { out[n++] = (uint8_t)k; out[n++] = p->keymap[k - 1]; }
    for (unsigned k = LONG_KEY0; k <= UI_KEYS; k++)
        if (p->keylong[k - 1]) { out[n++] = (uint8_t)(k + UI_KEY_LONG); out[n++] = p->keylong[k - 1]; }
    return n;
}

void ui_keymap_from_pairs(const uint8_t *b, unsigned n, struct ui_prefs *p)
{
    for (unsigned k = 0; k < UI_KEYS; k++) p->keymap[k] = p->keylong[k] = 0;
    for (unsigned i = 0; i + 1 < n; i += 2) {
        unsigned from = b[i], to = b[i + 1];
        if (from >= 1u && from <= UI_KEYS) {
            if (from != to && act_index(to, 0) >= 0) p->keymap[from - 1] = (uint8_t)to;
        } else if (from >= LONG_KEY0 + UI_KEY_LONG && from <= UI_KEYS + UI_KEY_LONG) {
            unsigned k = from - UI_KEY_LONG;
            p->keylong[k - 1] = 0;
            if (to != (ui_key_long(p, k) ? ui_key_long(p, k) : UI_ACT_NONE) && act_index(to, LONG_ACT0) >= 0)
                p->keylong[k - 1] = (uint8_t)to;     /* (what the key does at first is kept as 0) */
        }
    }
    if (!ui_keymap_ok(p->keymap))
        for (unsigned k = 0; k < UI_KEYS; k++) p->keymap[k] = 0;
}

/* row k's key, 0: the reset */
static unsigned key_of_row(int lng, int k)
{
    unsigned key = (unsigned)k + (lng ? LONG_KEY0 : 1u);
    return key <= UI_KEYS ? key : 0u;
}
static unsigned row_action(const struct ui_prefs *v, unsigned key, int lng)
{
    return !lng ? ui_key_action(v, key) : ui_key_long(v, key) ? ui_key_long(v, key) : UI_ACT_NONE;
}

void ui_shell_key_value(const struct ui_shell *sh, int lng, int k, char *b, unsigned n)
{
    unsigned key = key_of_row(lng, k), i = 0;
    int a = key ? act_index(row_action(vals(sh), key, lng), 0) : -1;
    const char *s = a >= 0 ? key_acts[a].name : "";
    if (a >= 0 && key_acts[a].act == UI_KEY_FN && sh->ops && sh->ops->lib) s = "Home / song";
    while (s[i] && i + 1 < n) { b[i] = s[i]; i++; }
    if (n) b[i] = 0;
}
/* row k's next action that leaves the map usable (dir +1 / -1); the last row resets the list */
static void keys_step(struct ui_shell *sh, int lng, int k, int dir)
{
    struct ui_prefs *v = &sh->p;
    unsigned key = key_of_row(lng, k);
    if (!key) {
        for (int i = 0; i < UI_KEYS; i++) (lng ? v->keylong : v->keymap)[i] = 0;
    } else {
        uint8_t *f = lng ? &v->keylong[key - 1u] : &v->keymap[key - 1u];
        int from = lng ? LONG_ACT0 : 0, n = KEY_ACTS - from, a = act_index(row_action(v, key, lng), from) - from;
        do {                                     /* (ends: the action it has leaves the map usable) */
            a = (a + n + dir) % n;
            unsigned act = key_acts[from + a].act;
            *f = 0;                              /* (what it does at first is kept as 0) */
            if (act != row_action(v, key, lng)) *f = (uint8_t)act;
        } while (!ui_keymap_ok(v->keymap));
    }
    if (sh->ops && sh->ops->apply)
        sh->ops->apply(sh->ops->ctx, v);
}

/* ---- the themes (S-6): the built-in ones the product has, then the files ---- */
static int theme_builtin(int i)                  /* row i's settings value; -1: past the built-in ones */
{
    return i >= 0 && i < (int)ui_tab->nthemes ? ui_themes[i].id : -1;
}
static int theme_builtins(void) { return (int)ui_tab->nthemes; }
static int theme_file_item(const struct ui_shell *sh, int i, char *lab, unsigned ls, uint16_t sw[2])
{
    return !(ui_shell_fixed() & 1u) &&             /* (a look of its own: a file can't change it) */
           sh->ops && sh->ops->theme_item && sh->ops->theme_item(sh->ops->ctx, i, lab, ls, sw);
}
static int theme_rows(const struct ui_shell *sh)
{
    int nb = theme_builtins(), n = 0;
    while (n < UI_THEME_FILES && theme_file_item(sh, n, 0, 0, 0)) n++;
    return nb + n;
}
static int theme_in_use(const struct ui_shell *sh, int i, const char *file)   /* file: row i's name, a file's */
{
    int c = theme_builtin(i);
    return c >= 0 ? !EXT(sh) && theme_index(sh->p.theme) == i : EXT(sh) && streq(file, sh->p.theme_file);
}
static void theme_row(struct ui_shell *sh, int i, struct ui_item *it, char *lab, char *val)
{
    int c = theme_builtin(i);
    unsigned k = 0;
    *it = (struct ui_item){ UI_ICON_SWATCH, 1, lab, 0, { 0, 0 } };
    lab[0] = 0;
    if (c >= 0) {
        const struct ui_theme *t = &ui_themes[theme_index((unsigned)c)];
        it->label = theme_label(t, lab);
        it->swatch[0] = t->bg;
        it->swatch[1] = t->accent;
    } else if (!theme_file_item(sh, i - theme_builtins(), lab, 64, it->swatch)) {
        it->icon = UI_ICON_NONE;
    }
    if (theme_in_use(sh, i, lab) || (!ONE_LOOK && i == sh->theme_bad)) {
        for (const char *s = !ONE_LOOK && i == sh->theme_bad ? "Damaged" : "In use"; *s; s++) val[k++] = *s;
        val[k] = 0;
        it->value = val;
    }
}
static int theme_current(const struct ui_shell *sh)      /* the row in use, 0 if none is */
{
    int n = theme_rows(sh), nb = theme_builtins();
    for (int i = 0; i < n; i++) {
        char lab[64] = "";
        uint16_t sw[2];
        if (i >= nb) (void)theme_file_item(sh, i - nb, lab, sizeof lab, sw);
        if (theme_in_use(sh, i, lab)) return i;
    }
    return 0;
}
static int theme_pick(struct ui_shell *sh, int i)        /* use row i; 0: it cannot be (a file gone or damaged) */
{
    struct ui_prefs *v = &sh->p;
    int c = theme_builtin(i), nb = theme_builtins();
    if (c >= 0) {
        v->theme = (uint8_t)c;
        v->theme_file[0] = 0;
        ui_shell_theme_file(sh, 0, 0);
        setup(sh);
    } else if (ONE_LOOK) {
        return 0;
    } else {
        char lab[64] = "";
        uint16_t sw[2];
        unsigned k = 0;
        if (!theme_file_item(sh, i - nb, lab, sizeof lab, sw) || !sh->ops->theme_load ||
            !sh->ops->theme_load(sh->ops->ctx, i - nb))
            return 0;
        for (; lab[k] && k + 1 < UI_THEME_NAMEC; k++) v->theme_file[k] = lab[k];
        for (; k < UI_THEME_NAMEC; k++) v->theme_file[k] = 0;
    }
    if (sh->ops && sh->ops->apply) sh->ops->apply(sh->ops->ctx, v);
    return 1;
}
static int theme_step(struct ui_shell *sh, int dir)      /* the next one that can be used */
{
    int n = theme_rows(sh), i = theme_current(sh);
    for (int k = 1; k < n; k++)
        if (theme_pick(sh, ((i + dir * k) % n + n) % n)) return 1;
    return 0;
}

/* the next value of setting i (dir +1 / -1); returns 1 when the whole screen must be redrawn */
/* Brightness, too dark for some eyes: tried, then asked about; only "Keep" keeps it (ui_shell.light) */
static void prefs_apply(struct ui_shell *sh)
{
    if (sh->ops && sh->ops->apply)               /* the owner keeps it (the settings service writes after a quiet time) */
        sh->ops->apply(sh->ops->ctx, &sh->p);
}
static void dim_end(struct ui_shell *sh, int keep)
{
    if (!sh->dim) return;
    if (!keep) sh->p.backlight = sh->adj_from;
    sh->dim = 0;
    sh->asked = 0;
    sh->adj = 0;
    prefs_apply(sh);
    sh->light(0, 0, -1);
    sh->dirty = UI_DIRTY_ALL;
}
void ui_shell_dim_end(struct ui_shell *sh) { dim_end(sh, 0); }
static void dim_ask(struct ui_shell *sh, uint32_t now_ms)
{
    sh->asked = UI_SET_BACKLIGHT;
    sh->dim = 1;
    sh->dim_t = now_ms + UI_DIM_ASK_MS;
    sh->dim_s = UI_DIM_ASK_MS / 1000u;
    /* in its own light: who can read the question can read the screen */
    sh->light(sh->p.backlight, UI_DIM_ASK_MS + 2000u, -1);
    sh->dirty = UI_DIRTY_ALL;
}
static void dim_try(struct ui_shell *sh, uint32_t now_ms)
{
    /* the steps on the way down were kept: with the first one that is tried the old one is again, for a cut meanwhile */
    sh->light(sh->p.backlight, UI_DIM_LOOK_MS + UI_DIM_ASK_MS + 2000u, sh->dim ? -1 : sh->adj_from);
    sh->dim = 1;
    sh->dim_t = now_ms + UI_DIM_LOOK_MS;
}

static int setting_step(struct ui_shell *sh, int i, int dir, uint32_t now_ms)
{
    struct ui_prefs *v = &sh->p;
    int all = 0;
    switch (i) {
    case UI_SET_THEME:                           /* the next theme of the list (Left / Right; OK opens it) */
        return theme_step(sh, dir);
    case UI_SET_FONT:
        if (ONE_LOOK || theme_of(sh)->retro) return 0;
        v->font ^= 1u;
        all = 1;
        break;
    case UI_SET_TEXT:                            /* (no Large strikes: it stays Normal, as Font does in retro) */
        if (!sh->large_ok) return 0;
        v->text_size ^= 1u;
        all = 1;
        break;
    case UI_SET_DENSITY: if (ONE_LOOK) return 0; v->density = (uint8_t)((v->density + 3u + (unsigned)dir) % 3u); all = 1; break;
    case UI_SET_NOW: if (ONE_LOOK) return 0; v->np_layout ^= 1u; break;
    case UI_SET_COVERS: v->cover_full ^= 1u; break;
    case UI_SET_BATT: v->batt_pct ^= 1u; all = 1; break;   /* (the status bar on every screen) */
    case UI_SET_VSHOW:                           /* level, percent, dB (the values 0, 2, 1: one step back in the ring);
                                                    the owner's now->volume follows in apply */
        v->vol_show = (uint8_t)((v->vol_show + 3u - (unsigned)dir) % 3u);
        break;
    case UI_SET_VLIMIT: {                        /* past UI_VOL_LIMIT_ASK only after the question (ui_shell_event) */
        int l = v->vol_limit + dir;
        if (l < 1 || l > 100) return 0;
        v->vol_limit = (uint8_t)l;
        break;
    }
    case UI_SET_WHEEL: v->wheel ^= 1u; break;
    case UI_SET_SCREEN_OFF: {
        int k = 0;
        while (k < 5 && screen_off[k] != v->screen_off_s) k++;
        v->screen_off_s = screen_off[((k < 5 ? k : 1) + 5 + dir) % 5];
        break;
    }
    case UI_SET_BACKLIGHT: {
        int b = v->backlight, k = sh->adj ? b - (dir < 0) >= 10 ? 5 : 1 : 20;     /* (on the sheet; finer where it is dark) */
        b += dir * k;
        if (sh->adj) b = b > 100 ? 100 : b < (int)UI_BL_MIN ? (int)UI_BL_MIN : b;
        v->backlight = (uint8_t)(b > 100 ? 20 : b < (int)UI_BL_MIN ? 100 : b);
        if (sh->adj && sh->light && b < UI_BL_ASK && b < sh->adj_from) {
            dim_try(sh, now_ms);
            return 0;
        }
        if (sh->dim) {                           /* bright enough again: kept, and nothing is tried any more */
            sh->dim = 0;
            prefs_apply(sh);
            sh->light(0, 0, -1);
        }
        break;
    }
    case UI_SET_EQ: {                            /* Bands or Custom step to the first or the last preset */
        int e = v->eq < UI_EQ_PRESETS ? (int)v->eq : dir > 0 ? -1 : 0;
        v->eq = (uint8_t)((e + UI_EQ_PRESETS + dir) % UI_EQ_PRESETS);
        break;
    }
    default: return 0;
    }
    prefs_apply(sh);
    if (all)
        setup(sh);
    return all;
}

/* ---- list screens: folders and settings ---- */
static int is_list(int s) { return s == UI_SCR_FOLDERS || s == UI_SCR_LIB || s == UI_SCR_SETTINGS || s == UI_SCR_TRACK; }
static int track_op(const struct ui_shell *sh, int row, int go)
{
    return sh->ops && sh->ops->track ? sh->ops->track(sh->ops->ctx, row, go) : 0;
}
static int has_fav(const struct ui_shell *sh) { return sh->ops && sh->ops->track && track_op(sh, UI_TRK_FAV, 0) >= 0; }
/* the menu's row k: the first is Favourite, where there are favourites; no EQ where there is none */
static int track_id(const struct ui_shell *sh, int k)
{
    k += !has_fav(sh);
    k += k >= UI_TRK_EQ && sh->lacks & UI_SHELL_NO_EQ;
    return k + (k >= UI_TRK_OUT && !sh->ops->bt);
}
static void track_row(struct ui_shell *sh, int k, struct ui_item *it, char *val)
{
    const char *const labs[UI_TRK_ROWS] = { "Favourite", "Repeat", ONE_LOOK ? "EQ" : "Equaliser", "Play on", "Show folder" };
    static const char *const reps[UI_REP_N] = { "Off", "List", "Song" };
    static const char *const why[5] = { 0, "List full", "Busy", "Can't read", "Yes, unsaved" };
    k = track_id(sh, k);
    int on = track_op(sh, k, 0), i = 0;
    val[0] = 0;
    if (k == UI_TRK_OUT) {
        (void)ui_put(val, UI_VAL_MAX, 0, sh->now->out ? "Bluetooth" : "Cable");
        on = UI_ITEM_OPENS;
    }
    if (k == UI_TRK_EQ) {
        ui_shell_setting_value(sh, UI_SET_EQ, val, UI_VAL_MAX);
        if (ONE_LOOK && vals(sh)->eq && sh->eq_note && sh->eq_note[0]) {     /* (beside the cover there is room for one of them: what this
                                                                                song makes of it; which one it is stands on its page) */
            (void)ui_put(val, UI_VAL_MAX, 0, sh->eq_note);
            val[0] -= 'a' - 'A';
        }
    }
    if (k == UI_TRK_REPEAT) for (const char *s = reps[(unsigned)on < UI_REP_N ? on : UI_REP_OFF]; (val[i] = s[i]) != 0; i++) { }
    if (k == UI_TRK_FAV && !(on & UI_FAV_NONE)) {
        int w = on >> 2;
        const char *s = w > 0 && w < 5 && (w < 4 || (on & UI_FAV_YES)) ? why[w] : on & UI_FAV_YES ? "Yes" : "No";
        for (; (val[i] = s[i]) != 0; i++) { }
    }
    int can = k == UI_TRK_FAV ? !(on & UI_FAV_NONE) : k == UI_TRK_EQ || (sh->ops && sh->ops->track && (k == UI_TRK_REPEAT || on));
    if (k == UI_TRK_OUT) can |= UI_ITEM_OPENS;
    *it = (struct ui_item){ UI_ICON_NONE, (uint8_t)can, labs[k], val[0] ? val : 0, { 0, 0 } };
}
static const struct ui_page_ops *page_of(const struct ui_shell *sh)      /* the one that is open */
{
    return sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_BT ? sh->ops->bt : 0;
}
static int at_home(const struct ui_shell *sh);
static int has_song(const struct ui_shell *sh);
/* the home: the playing song's line under the rows can be chosen as they can, and opens the song */
static int home_song(const struct ui_shell *sh)
{
    return (ui_shell_fixed() & 2u) && sh->scr == UI_SCR_LIB && at_home(sh) && has_song(sh);
}
static int list_total(struct ui_shell *sh)
{
    if (sh->scr == UI_SCR_TRACK) return UI_TRK_ROWS - !has_fav(sh) - (sh->lacks & UI_SHELL_NO_EQ ? 1 : 0) - !(sh->ops && sh->ops->bt);
    if (sh->scr == UI_SCR_LIB) return sh->ops && sh->ops->lib ? sh->ops->lib->count(sh->ops->lib->ctx) + home_song(sh) : 0;
    if (sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_ABOUT) {   /* the owner's rows, as many as it has */
        int n = 0;
        while (n < ABOUT_MAX && sh->ops && sh->ops->about && sh->ops->about(sh->ops->ctx, n, 0, 0, 0, 0)) n++;
        return n;
    }
    if (sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_THEME) return theme_rows(sh);
    if (page_of(sh)) return page_of(sh)->count(page_of(sh)->ctx);
    if (sh->scr == UI_SCR_SETTINGS)
        return sh->sub == UI_SUB_EQB ? UI_EQ_NB : sh->sub == UI_SUB_KEYS || sh->sub == UI_SUB_LONG ? UI_KEY_ROWS(sh->sub == UI_SUB_LONG)
               : group_top(sh) ? group_rows(sh) : set_rows(sh);
    return sh->ops && sh->ops->folder_count ? sh->ops->folder_count(sh->ops->ctx) : 0;
}

static void list_items(struct ui_shell *sh, struct ui_item *it, char lab[][64], char val[][UI_VAL_MAX], int first, int n)
{
    for (int i = 0; i < n; i++) {
        int k = first + i;
        if (sh->scr == UI_SCR_TRACK) {
            track_row(sh, k, &it[i], val[i]);
        } else if (page_of(sh)) {
            const char *t[2];
            (void)page_of(sh)->item(page_of(sh)->ctx, k, &it[i], val[i], sizeof val[i], t);
        } else if (!(ui_shell_fixed() & 1u) && sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_EQB) {
            eqb_value(sh, k, val[i], sizeof val[i]);
            it[i] = (struct ui_item){ UI_ICON_NONE, 1, ui_eq_labels[k], val[i], { 0, 0 } };
        } else if (sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_THEME) {
            theme_row(sh, k, &it[i], lab[i], val[i]);
        } else if (sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_ABOUT) {
            lab[i][0] = val[i][0] = 0;
            (void)sh->ops->about(sh->ops->ctx, k, lab[i], sizeof lab[i], val[i], sizeof val[i]);
            it[i] = (struct ui_item){ UI_ICON_NONE, 1, lab[i], val[i][0] ? val[i] : 0, { 0, 0 } };
        } else if (sh->scr == UI_SCR_SETTINGS && (sh->sub == UI_SUB_KEYS || sh->sub == UI_SUB_LONG)) {
            int lng = sh->sub == UI_SUB_LONG;
            ui_shell_key_value(sh, lng, k, val[i], sizeof val[i]);
            it[i] = (struct ui_item){ UI_ICON_NONE, 1, ui_key_label(lng, k), val[i][0] ? val[i] : 0, { 0, 0 } };
        } else if (sh->scr == UI_SCR_SETTINGS && group_top(sh)) {
            it[i] = (struct ui_item){ UI_ICON_NONE, 1, groups[group_at(sh, k)].name, 0, { 0, 0 } };
        } else if (sh->scr == UI_SCR_SETTINGS) {
            k = set_id(sh, k);
            ui_shell_setting_value(sh, k, val[i], sizeof val[i]);
            uint8_t can = (uint8_t)!((k == UI_SET_FONT && sh->u.t->retro) || (k == UI_SET_LOADER && !sh->ops->loader(sh->ops->ctx, 0)));
            if (k == UI_SET_READ && sh->ops->lib->again(sh->ops->lib->ctx, 0, 0, 0)) can |= UI_ITEM_DOES;
            it[i] = (struct ui_item){ UI_ICON_NONE, can,
                                      k == UI_SET_VLIMIT && sh->asked == k && !sh->adj ? "Hearing risk" :
                                      k == UI_SET_THEME && (ui_shell_fixed() & 1u) ? "Colours" : ui_set_labels[k],
                                      val[i][0] ? val[i] : 0, { 0, 0 } };
        } else {
            lab[i][0] = 0;
            val[i][0] = 0;
            it[i] = (struct ui_item){ UI_ICON_NONE, 1, lab[i], 0, { 0, 0 } };
            if (sh->scr == UI_SCR_LIB)
                sh->ops->lib->item(sh->ops->lib->ctx, k, &it[i], lab[i], sizeof lab[i], val[i], sizeof val[i]);
            else
                sh->ops->folder_item(sh->ops->ctx, k, &it[i], lab[i], sizeof lab[i], val[i], sizeof val[i]);
            it[i].label = lab[i];
            it[i].value = val[i][0] ? val[i] : 0;
        }
    }
}

/* a folder without music, or no volume to read: one dimmed row that says so, not an empty box (L-17). It is no item:
   nothing selects or opens it */
static int empty_row(const struct ui_shell *sh, struct ui_item *it)
{
    int lib = sh->scr == UI_SCR_LIB && sh->ops && sh->ops->lib;
    if (sh->scr != UI_SCR_FOLDERS && !lib) return 0;
    it[0] = (struct ui_item){ UI_ICON_NONE, 0, lib ? sh->ops->lib->empty(sh->ops->lib->ctx) :
                             sh->folder_empty ? sh->folder_empty : "No music here", 0, { 0, 0 } };
    return 1;
}

/* move the selection of a list screen (scrolling it when the selection leaves the visible rows); a row at a time
   wraps around, a jump (clamp: a page, an accelerated wheel) stops at the ends */
static void list_move(struct ui_shell *sh, int d, int clamp)
{
    int total = list_total(sh), s = sh->scr;
    if (total <= 0) return;
    ui_nav_move(&sh->sel[s], &sh->first[s], total, ui_shell_rows(sh), d, clamp);
    sh->dirty = UI_DIRTY_ALL;
}

/* the menu as one column (in tiles the wheel has no one way through) */
static int menu_list(const struct ui_shell *sh) { return sh->scr == UI_SCR_MENU && sh->u.t->retro; }
int ui_shell_scrolls(struct ui_shell *sh)
{
    return sh->adj || menu_list(sh) || (is_list(sh->scr) && !eq_open(sh) && list_total(sh) > !sh->find);
}

#define UI_NOTE_ROWS 2                           /* rows of a list that a note covers */
/* the note in the foot: what and why, the list moved up where it would cover the row */
static void note(struct ui_shell *sh, const char *what, const char *why)
{
    int s = sh->scr, up = sh->sel[s] - sh->first[s] - (ui_shell_rows(sh) - 1 - UI_NOTE_ROWS);
    sh->say = what;
    sh->say_why = why;
    sh->say_up = up > 0 ? up : 0;
    sh->first[s] += sh->say_up;
    sh->dirty = UI_DIRTY_ALL;
}
/* why the selected row is off, for the note; 0: it isn't */
int ui_shell_why(struct ui_shell *sh, const char *w[2])
{
    int s = sh->scr, k = sh->sel[s];
    w[0] = w[1] = 0;
    if (s == UI_SCR_LIB) return sh->ops && sh->ops->lib && sh->ops->lib->why && list_total(sh) && sh->ops->lib->why(sh->ops->lib->ctx, k, w);
    if (s != UI_SCR_TRACK) return 0;
    k = track_id(sh, k);
    if (k == UI_TRK_EQ || k == UI_TRK_OUT || track_op(sh, k, 0) > 0) { if (k != UI_TRK_FAV || !(track_op(sh, k, 0) & UI_FAV_NONE)) return 0; }
    else if (k != UI_TRK_SHOW && sh->ops && sh->ops->track) return 0;
    w[0] = k == UI_TRK_SHOW ? "Can't show its folder" : "Not for this song";
    w[1] = k == UI_TRK_SHOW ? "Its place isn't known." : "It can't be found any more.";
    return 1;
}
/* more about a row is open beside the list (ui_lib_ops side) */
static int side_open(const struct ui_lib_ops *l)
{
    const char *n;
    return l->side && l->side(l->ctx, 0, 0, &n) != 0;
}
int ui_shell_help(struct ui_shell *sh, const char *t[2])
{
    static const char *const help[UI_SET_ROWS][2] = {
        [UI_SET_THEME] = { "Light on dark, or dark on light.", "" },
        [UI_SET_COVERS] = { "In the screen's own shades,", "or in their real colours." },
        [UI_SET_TEXT] = { "How large titles and lists are.", "" },
        [UI_SET_BATT] = { "The number beside the battery.", "" },
        [UI_SET_VSHOW] = { "How the volume is written.", "" },
        [UI_SET_VLIMIT] = { "The volume stops here, so it", "can't get too loud by accident." },
        [UI_SET_WHEEL] = { "In a list the wheel moves the", "bar. Elsewhere it's the volume." },
        [UI_SET_SCREEN_OFF] = { "The music goes on with", "the screen off." },
        [UI_SET_BACKLIGHT] = { "A darker screen saves battery.", "" },
        [UI_SET_EQ] = { "Make bass or treble stronger,", "or set five bands yourself." },
        [UI_SET_KEYS] = { "What each key does.", "" },
        [UI_SET_LONG] = { "What a key does when you hold it.", "" },
        [UI_SET_READ] = { "If songs are missing. Your", "favourites stay." },
        [UI_SET_ABOUT] = { "This player and its firmware.", "" },
        [UI_SET_POWER] = { "Your place in the song is kept.", "" },
        [UI_SET_LOADER] = { "Lets a computer install firmware.", "The music stops." },
    };
    const struct ui_lib_ops *l = sh->scr == UI_SCR_LIB && sh->ops ? sh->ops->lib : 0;
    if (l && l->help) return l->help(l->ctx, sh->sel[UI_SCR_LIB], t);
    int k = grouped() && sh->scr == UI_SCR_SETTINGS && !sh->sub && !group_top(sh) ? set_sel(sh) : -1;
    if (k < 0) return 0;
    t[0] = help[k][0];
    t[1] = help[k][1];
    if (k == UI_SET_LOADER) {
        if (!sh->ops->loader(sh->ops->ctx, 0)) { t[0] = "Connect a computer first."; t[1] = "A charger isn't enough."; }
        else if (sh->asked == k) { t[0] = "To get out of it, hold Power"; t[1] = "for about 8 seconds."; }
    }
    if (k == UI_SET_WHEEL && !vals(sh)->wheel) { t[0] = "The wheel is always the volume,"; t[1] = "in lists too."; }
    return 1;
}
static void sel_mid(struct ui_shell *sh, int r);
/* ---- letters (L-7) ---- */
struct letters { const uint32_t *before; int names, off; const char *unit; };
static int letters_of(const struct ui_shell *sh, struct letters *t)
{
    const struct ui_lib_ops *l = sh->scr == UI_SCR_LIB && sh->ops ? sh->ops->lib : 0;
    t->before = l && l->letters ? l->letters(l->ctx, &t->names, &t->off, &t->unit) : 0;
    return t->before && t->names > 0;
}
static int names_at(const struct letters *t, int k)
{
    return (k + 1 < UI_LETTERS ? (int)t->before[k + 1] : t->names) - (int)t->before[k];
}
static int letter_at(const struct letters *t, int name)
{
    int k = 0;
    for (int j = 1; j < UI_LETTERS; j++) if ((int)t->before[j] <= name) k = j;
    return k;
}
/* the next letter with names in a direction; k when there is none */
static int letter_next(const struct letters *t, int k, int d)
{
    for (int j = k + d; j >= 0 && j < UI_LETTERS; j += d) if (names_at(t, j) > 0) return j;
    return k;
}
static int kana(const struct letters *t) { return t->before[37] > t->before[27]; }

int ui_az_at(int row, int col)
{
    if (row < 2) return 1 + row * UI_AZ_COLS + col;
    if (row == 3) return 27 + col;
    return col < 6 ? 21 + col : col == 8 ? 0 : col == 9 ? 37 : -1;
}
static unsigned letter_char(int k)
{
    static const uint8_t row[10] = { 0x42, 0x4B, 0x55, 0x5F, 0x6A, 0x6F, 0x7E, 0x84, 0x89, 0x8F };   /* U+3042.. */
    return k == 0 ? '#' : k <= 26 ? (unsigned)('A' + k - 1) : k <= 36 ? 0x3000u + row[k - 27] : 0x2026u;
}
const char *ui_az_text(int k, char b[4])
{
    unsigned c = letter_char(k);
    int n = 0;
    if (c >= 0x80u) { b[n++] = (char)(0xE0u | c >> 12); b[n++] = (char)(0x80u | (c >> 6 & 63u)); c = 0x80u | (c & 63u); }
    b[n++] = (char)c;
    b[n] = 0;
    return b;
}

/* the arrows in A-Z, round the ends, over the places without a letter */
static void az_move(struct ui_shell *sh, int dr, int dc)
{
    struct letters t;
    if (!letters_of(sh, &t)) { sh->az = 0; return; }
    int rows = UI_AZ_ROWS - !kana(&t), r = 0, c = 0;
    for (int i = 0; i < UI_AZ_ROWS * UI_AZ_COLS; i++)
        if (ui_az_at(i / UI_AZ_COLS, i % UI_AZ_COLS) == sh->az - 1) { r = i / UI_AZ_COLS; c = i % UI_AZ_COLS; }
    do {
        r = (r + dr + rows) % rows;
        c = (c + dc + UI_AZ_COLS) % UI_AZ_COLS;
    } while (ui_az_at(r, c) < 0);
    sh->az = 1 + ui_az_at(r, c);
}
/* where A-Z can be opened, and worth it: the list doesn't fit the screen */
static int can_az(struct ui_shell *sh, struct letters *t)
{
    return ui_shell_has_az() && sh->scr == UI_SCR_LIB && list_total(sh) > ui_shell_rows(sh) && letters_of(sh, t);
}
/* ---- the search's letters ---- */
unsigned ui_find_key(int at, int *wide)
{
    static const uint8_t kana[50] = {            /* U+3000 + this; the long mark is U+30FC */
        0x42, 0x4B, 0x55, 0x5F, 0x6A, 0x6F, 0x7E, 0x84, 0x89, 0x8F,  0x44, 0x4D, 0x57, 0x61, 0x6B, 0x72, 0x7F, 0, 0x8A, 0x92,
        0x46, 0x4F, 0x59, 0x64, 0x6C, 0x75, 0x80, 0x86, 0x8B, 0x93,  0x48, 0x51, 0x5B, 0x66, 0x6D, 0x78, 0x81, 0, 0x8C, 0xFC,
        0x4A, 0x53, 0x5D, 0x68, 0x6E, 0x7B, 0x82, 0x88, 0x8D, UI_FIND_OTHER };
    *wide = 0;
    if (at >= UI_FIND_KANA) {
        unsigned c = kana[at - UI_FIND_KANA];
        return c > UI_FIND_OTHER ? 0x3000u + c : c;
    }
    if (at < 26) return (unsigned)('A' + at);
    if (at >= 30) return (unsigned)('0' + at - 30);
    *wide = !(at & 1);
    return at == 26 ? ' ' : at == 28 ? UI_FIND_OTHER : 0;
}
/* a font with them is there: else there is no key to them */
static int find_kana(const struct ui_shell *sh)
{
    return ui_glyph_lookup(sh->u.ty->label, 0x304Bu).g && ui_glyph_lookup(sh->u.ty->label, 0x306Au).g;
}
static int find_op(const struct ui_shell *sh, unsigned op, const char **text)
{
    const struct ui_lib_ops *l = sh->scr == UI_SCR_LIB && sh->ops ? sh->ops->lib : 0;
    return l && l->find ? l->find(l->ctx, op, sh->sel[UI_SCR_LIB], text) : 0;
}
/* an arrow among them: round the ends at the sides and above; below the last row come the finds. 0: to those */
static int find_move(struct ui_shell *sh, int dr, int dc, int finds)
{
    int at = sh->find - 1, base = at < UI_FIND_KANA ? 0 : UI_FIND_KANA, rows = base ? 5 : 4, r = (at - base) / UI_FIND_COLS, c = (at - base) % UI_FIND_COLS, wide;
    do {
        r += dr;
        c = (c + dc + UI_FIND_COLS) % UI_FIND_COLS;
        if (r == rows && finds) return 0;
        r = (r + rows) % rows;
        at = base + r * UI_FIND_COLS + c;
        if (!base && r == 2 && c > 6 && c & 1 && dc <= 0) at--;      /* (the second half of a wide one) */
    } while (!ui_find_key(at, &wide));
    sh->find = (uint8_t)(1 + at);
    return 1;
}
/* a key while they show, or that brings them; 0: not theirs */
static int find_key(struct ui_shell *sh, enum ui_ev ev)
{
    const char *t;
    int wide, finds;
    if (!sh->find) {
        if (ev == UI_EV_LEFT && find_op(sh, UI_FIND_CAN, &t)) { (void)find_op(sh, UI_FIND_OPEN, &t); sh->find = 1; }
        else if (ev == UI_EV_BACK && find_op(sh, UI_FIND_SHOWS, &t)) sh->find = (uint8_t)(sh->find_at + 1);      /* (from the finds) */
        else return 0;
        sh->sel[sh->scr] = sh->first[sh->scr] = 0;
        sh->dirty = UI_DIRTY_ALL;
        return 1;
    }
    finds = list_total(sh) > 0;
    sh->dirty = UI_DIRTY_ALL;
    if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
        if (!find_move(sh, ev == UI_EV_UP ? -1 : 1, 0, finds)) { sh->find_at = (uint8_t)(sh->find - 1); sh->find = 0; }
    } else if (ev == UI_EV_LEFT || ev == UI_EV_RIGHT) {
        (void)find_move(sh, 0, ev == UI_EV_LEFT ? -1 : 1, 0);
    } else if (ev == UI_EV_OK) {
        unsigned k = ui_find_key(sh->find - 1, &wide);
        if (k == UI_FIND_OTHER) {
            if (sh->find > UI_FIND_KANA) sh->find = 1;
            else if (find_kana(sh)) sh->find = 1 + UI_FIND_KANA;
        } else (void)find_op(sh, k, &t);
    } else if (ev == UI_EV_BACK && !find_op(sh, UI_FIND_ERASE, &t)) {
        sh->find = 0;
        return 0;                                /* (nothing left to erase: the home, as from every list) */
    }
    return 1;
}

/* a key while A-Z is open or that opens it; 0: not A-Z's */
static int az_key(struct ui_shell *sh, enum ui_ev ev)
{
    struct letters t;
    if (!sh->az) {
        if (ev != UI_EV_LEFT || !can_az(sh, &t)) return 0;
        int name = sh->sel[sh->scr] - t.off;
        sh->az = 1 + letter_at(&t, name > 0 ? name : 0);
        sh->letter = 0;
    } else if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
        az_move(sh, ev == UI_EV_UP ? -1 : 1, 0);
    } else if (ev == UI_EV_LEFT || ev == UI_EV_RIGHT) {
        az_move(sh, 0, ev == UI_EV_LEFT ? -1 : 1);
    } else if (ev == UI_EV_BACK) {
        sh->az = 0;
    } else if (ev == UI_EV_OK) {
        if (letters_of(sh, &t)) {
            if (names_at(&t, sh->az - 1) <= 0) return 1;     /* (no name there: the screen says so) */
            sel_mid(sh, 1 + t.off + (int)t.before[sh->az - 1]);
        }
        sh->az = 0;
    } else {
        return 0;
    }
    sh->dirty = UI_DIRTY_ALL;
    return 1;
}

/* what A-Z and the letters of a held key show */
static void letters_view(struct ui_shell *sh, struct ui_shell_view *w)
{
    struct letters t;
    w->az = w->near_n = 0;
    w->can_az = !w->msg && can_az(sh, &t);
    w->find = 0;
    w->can_find = ui_shell_has_az() && w->home && !w->msg && find_op(sh, UI_FIND_CAN, &w->find_text);
    if (sh->find) {
        int over = find_op(sh, UI_FIND_SHOWS, &w->find_text);
        if (!over) sh->find = 0;                 /* (its list went, with the card) */
        else {
            w->find_kana = find_kana(sh);
            if (sh->find > UI_FIND_KANA && !w->find_kana) sh->find = 1;     /* (its font went, with the card) */
            w->find = sh->find;
            int seen = UI_FIND_SEEN(sh->find - 1);
            w->n = list_total(sh) < seen ? list_total(sh) : seen;
            w->find_none = over == 2 && !w->n;
            if (w->n) list_items(sh, w->it, w->lab, w->val, 0, w->n);
            return;
        }
    }
    if (w->msg || !(sh->az || sh->letter) || !letters_of(sh, &t)) { sh->az = 0; return; }
    if (!sh->az) {                               /* the letter in the middle, or nearer to an end of the alphabet */
        int name = sh->sel[sh->scr] - t.off, at = letter_at(&t, name > 0 ? name : 0), k = at, n;
        for (n = 0; n < UI_NEAR / 2 && letter_next(&t, k, 1) != k; n++) k = letter_next(&t, k, 1);
        k = at;
        for (n = UI_NEAR - 1 - n; n > 0 && letter_next(&t, k, -1) != k; n--) k = letter_next(&t, k, -1);
        for (;; k = letter_next(&t, k, 1)) {
            if (k == at) w->near_at = w->near_n;
            w->near[w->near_n++] = k;
            if (w->near_n == UI_NEAR || letter_next(&t, k, 1) == k) return;
        }
    }
    int k = sh->az - 1, n = names_at(&t, k);
    unsigned p;
    w->az = sh->az;
    w->az_kana = kana(&t);
    w->az_has[0] = w->az_has[1] = 0;
    for (int j = 0; j < UI_LETTERS; j++) if (names_at(&t, j) > 0) w->az_has[j >> 5] |= 1u << (j & 31);
    w->n = n > 0;
    if (!w->n) return;
    list_items(sh, w->it, w->lab, w->val, t.off + (int)t.before[k], 1);
    p = ui_put_num(w->az_count, sizeof w->az_count, 0, (unsigned)n, 1);
    p = ui_put(w->az_count, sizeof w->az_count, p, " ");
    p = ui_put(w->az_count, sizeof w->az_count, p, t.unit);
    if (n != 1) (void)ui_put(w->az_count, sizeof w->az_count, p, "s");
}

/* a held key in a list sorted by name: 1 when it goes by letters. Up: first to the first name of its own letter */
static int letter_move(struct ui_shell *sh, int d, uint32_t now_ms)
{
    struct letters t;
    if (sh->scr != UI_SCR_LIB) return 0;
    if (sh->letter && now_ms - sh->letter_t < UI_LETTER_MS) return 1;
    if (!letters_of(sh, &t)) return 0;
    int name = sh->sel[sh->scr] - t.off, k, to;
    if (name < 0) name = 0;
    k = letter_at(&t, name);
    to = d < 0 && name > (int)t.before[k] ? k : letter_next(&t, k, d);
    if (to != k || d < 0) name = (int)t.before[to];
    sh->letter = letter_char(to);
    sh->letter_t = now_ms;
    sh->letter_until = now_ms + UI_LETTER_SHOW_MS;
    sel_mid(sh, 1 + t.off + name);
    return 1;
}

/* Up / Down in a list: a row, or once the key has been held UI_HOLD_PAGE_MS a page (UI backlog B-2) or a letter (L-7) */
static void key_move(struct ui_shell *sh, enum ui_ev ev, int repeat, uint32_t now_ms)
{
    int d = ev == UI_EV_UP ? -1 : 1;
    if (!repeat) sh->hold_t0 = now_ms;
    if (repeat && now_ms - sh->hold_t0 >= UI_HOLD_PAGE_MS) {
        if (!letter_move(sh, d, now_ms)) list_move(sh, d * ui_shell_rows(sh), 1);
    } else {
        sh->letter = 0;
        list_move(sh, d, 0);
    }
}

void ui_shell_lacks(struct ui_shell *sh, unsigned lacks)
{
    int *sel = &sh->sel[UI_SCR_SETTINGS], id;
    if (sh->lacks == lacks) return;
    if (sh->sub) sel = &sh->sub_sel;             /* (the row Settings goes back to) */
    id = set_id(sh, *sel);
    sh->lacks = (uint8_t)lacks;
    for (int i = 0; i < set_rows(sh); i++) if (set_id(sh, i) == id) *sel = i;    /* the same setting stays selected */
    if (is_list(sh->scr)) list_move(sh, 0, 1);
    sh->dirty = UI_DIRTY_ALL;
}

static void go(struct ui_shell *sh, int scr)
{
    dim_end(sh, 0);
    if (scr != sh->scr) sh->prev = sh->scr;
    sh->scr = scr;
    sh->adj = 0;
    sh->ret = 0;                                 /* (left on another way: ui_shell_event sets it) */
    sh->letter = 0;
    sh->az = 0;
    sh->find = 0;
    sh->dirty = UI_DIRTY_ALL;
}

/* the home: the library's first screen (L-7), in an image without a library the menu */
static const struct ui_lib_ops *lib_of(const struct ui_shell *sh) { return sh->ops ? sh->ops->lib : 0; }
static int at_home(const struct ui_shell *sh)
{
    const struct ui_lib_ops *l = lib_of(sh);
    return l ? sh->scr == UI_SCR_LIB && !l->home(l->ctx, 0) : sh->scr == UI_SCR_MENU;
}
static void go_home(struct ui_shell *sh)
{
    const struct ui_lib_ops *l = lib_of(sh);
    int r = l ? l->home(l->ctx, 1) : 0;
    go(sh, l ? UI_SCR_LIB : UI_SCR_MENU);
    if (r) sel_mid(sh, r);
}
/* Function goes home, and from there to the song; else to the song and back (the kit's looks without a library) */
static int fn_home(const struct ui_shell *sh) { return lib_of(sh) || (ui_shell_fixed() & 2u); }
static int has_song(const struct ui_shell *sh)   /* one is loaded, or what is wrong with it is to be read there */
{
    return sh->now->playing >= 0 || (sh->now->problem && !sh->now->idle);
}

/* the key that means Back (Settings > Keys can move it): the first one, B if none does */
static unsigned back_key(const struct ui_shell *sh)
{
    for (unsigned k = 1; k <= UI_KEYS; k++) if (ui_key_action(vals(sh), k) == UI_KEY_B) return k;
    return UI_KEY_B;
}

/* the overlay to draw: the volume while it changes, else the countdown of a pause at a plug-in; 0 none */
static unsigned overlay(const struct ui_shell *sh)
{
    if (sh->vol_shown && (sh->now->volume & UI_VOL_ON)) return sh->now->volume;
    if (!sh->resume_s || sh->resume_hid) return 0u;
    return UI_VOL_RESUME(sh->resume_s, back_key(sh));
}
int ui_shell_popup(const struct ui_shell *sh) { return overlay(sh) != 0u; }
/* the countdown's seconds in the status bar while no popup has them */
static void resume_draw(struct ui_shell *sh)
{
    int show = sh->resume_s && sh->resume_hid != 2u && !(overlay(sh) & UI_VOL_RESUME(0, 0));
    static const char sec[] = " s";
    sh->u.bar_note[0] = show ? (char)('0' + sh->resume_s % 10u) : 0;
    for (unsigned i = 0; i < sizeof sec; i++) sh->u.bar_note[1u + i] = show ? sec[i] : 0;
}

/* the volume overlay (L-9): the level large while it turns */
static void volume_show(struct ui_shell *sh, uint32_t now_ms)
{
    sh->vol_until = now_ms + UI_VOL_OVERLAY_MS;
    sh->vol_shown = 1;
    sh->dirty = UI_DIRTY_ALL;
}

/* the key for home, away from it and back: at home it returns to the screen it was pressed on, with its list and row as
   they were; to the song when home was reached another way */
static void fn_leave(struct ui_shell *sh)
{
    const struct ui_lib_ops *l = lib_of(sh);
    int s = sh->scr, prev = sh->prev, lists = l && l->home(l->ctx, 0);
    int at = l && (s == UI_SCR_LIB || prev == UI_SCR_LIB) ? UI_SCR_LIB : s;
    sh->ret_sel = sh->sel[at];
    sh->ret_first = sh->first[at];
    uint8_t letters = sh->find;                  /* (the search's were open) */
    go_home(sh);
    sh->ret = (uint8_t)(s + 1);
    sh->ret_prev = (uint8_t)prev;
    sh->ret_lib = (uint8_t)(lists ? 1 : 0);
    sh->ret_find = letters;
}
static void fn_back(struct ui_shell *sh)
{
    const struct ui_lib_ops *l = lib_of(sh);
    int to = sh->ret - 1, prev = sh->ret_prev, in_lib = l && (to == UI_SCR_LIB || prev == UI_SCR_LIB);
    int lists = in_lib && sh->ret_lib ? l->home(l->ctx, 2) : 0;      /* (0: they are others now) */
    if (to < 0 || (to == UI_SCR_LIB && !lists) || to == UI_SCR_NOW) {
        if (!has_song(sh)) return;
        to = UI_SCR_NOW;
    }
    int back = sh->ret;
    go(sh, to);
    if (back) sh->prev = prev;
    if (lists) {
        sh->sel[UI_SCR_LIB] = sh->ret_sel;
        sh->first[UI_SCR_LIB] = sh->ret_first;
        sh->find = sh->ret_find;
    }
    if (is_list(to)) list_move(sh, 0, 1);        /* (in view: it may be shorter now) */
}

/* from Now playing back to the screen it was opened from, at its row (in view: an open list of themes can be shorter
   now, a card pulled meanwhile) */
static void now_leave(struct ui_shell *sh)
{
    if (sh->prev == UI_SCR_NOW || (sh->prev == UI_SCR_MENU && lib_of(sh))) { go_home(sh); return; }
    go(sh, sh->prev);
    if (sh->scr == UI_SCR_SETTINGS) list_move(sh, 0, 1);
    if ((sh->scr == UI_SCR_FOLDERS || sh->scr == UI_SCR_LIB) && sh->ops && sh->ops->song_row) {
        int r = sh->ops->song_row(sh->ops->ctx, sh->scr == UI_SCR_LIB);
        if (r > 0 && r - 1 != sh->sel[sh->scr]) sel_mid(sh, r);     /* (another song since: back at that one) */
    }
}

/* the track menu (B-8): opened over any screen, and closed back to it with everything as it was */
static void track_open(struct ui_shell *sh)
{
    dim_end(sh, 0);
    sh->trk_from = sh->scr;
    sh->trk_prev = sh->prev;
    sh->adj = 0;
    sh->scr = UI_SCR_TRACK;
    sh->sel[UI_SCR_TRACK] = sh->first[UI_SCR_TRACK] = 0;
    sh->dirty = UI_DIRTY_ALL;
}
static void track_close(struct ui_shell *sh)
{
    sh->scr = sh->trk_from;
    sh->prev = sh->trk_prev;
    if (is_list(sh->scr)) list_move(sh, 0, 1);   /* (in view: the list may be shorter now) */
    sh->dirty = UI_DIRTY_ALL;
}
/* row r - 1 of the list selected, in the middle of the page (M-032) */
static void sel_mid(struct ui_shell *sh, int r)
{
    int s = sh->scr, total = list_total(sh), rows = ui_shell_rows(sh);
    int sel = r <= total ? r - 1 : 0, f = sel - rows / 2;
    if (f > total - rows) f = total - rows;
    sh->sel[s] = sel;
    sh->first[s] = f > 0 ? f : 0;
    sh->dirty = UI_DIRTY_ALL;
}

static void note_end(struct ui_shell *sh)
{
    if (!sh->say) return;
    sh->say = 0;
    sh->first[UI_SCR_LIB] -= sh->say_up;
    sh->dirty = UI_DIRTY_ALL;
}

void ui_shell_lib_row(struct ui_shell *sh, int row)
{
    int s = sh->scr;
    sh->scr = UI_SCR_LIB;                        /* (its place is kept while another screen shows) */
    int old = sh->sel[UI_SCR_LIB];
    sh->letter = 0;
    sh->az = 0;
    note_end(sh);                                /* (the row it was about can be another one now) */
    if (row == old) list_move(sh, 0, 1);         /* the same place: nothing jumps */
    else sel_mid(sh, 1 + row);
    sh->scr = s;
    sh->dirty = UI_DIRTY_ALL;
}

void ui_shell_page_row(struct ui_shell *sh, int row)
{
    sh->sel[UI_SCR_SETTINGS] = row;
    if (sh->scr == UI_SCR_SETTINGS) list_move(sh, 0, 1);
    sh->dirty = UI_DIRTY_ALL;
}
/* the Bluetooth page, from Settings or (trk) from the song's options: Back goes to where it was opened */
static void bt_open(struct ui_shell *sh, int trk)
{
    int s = UI_SCR_SETTINGS;
    if (sh->sub != UI_SUB_BT) {                  /* (left by the key for home it is still open there) */
        if (!sh->sub) { sh->sub_sel = sh->sel[s]; sh->sub_first = sh->first[s]; }
        sh->sub = UI_SUB_BT;
    }
    while (sh->ops->bt->up(sh->ops->bt->ctx)) { }
    sh->sub_trk = (uint8_t)trk;
    sh->sel[s] = sh->first[s] = 0;
    sh->scr = s;
    sh->dirty = UI_DIRTY_ALL;
}

void ui_shell_themes_changed(struct ui_shell *sh)
{
    sh->theme_bad = -1;
    if (sh->scr != UI_SCR_SETTINGS || sh->sub != UI_SUB_THEME) return;
    sh->sel[sh->scr] = theme_current(sh);
    sh->first[sh->scr] = 0;
    list_move(sh, 0, 1);
    sh->dirty = UI_DIRTY_ALL;
}

void ui_shell_event(struct ui_shell *sh, enum ui_ev ev, int arg, uint32_t now_ms)
{
    const struct ui_shell_ops *o = sh->ops;
    int s = sh->scr, ask = sh->asked;
    if (sh->dim && ev <= UI_EV_WHEEL && ev != UI_EV_PLAY && ev != UI_EV_NOW) {
        if (!ask) {
            if (ev == UI_EV_OK) dim_ask(sh, now_ms);
            else if (ev == UI_EV_BACK) dim_end(sh, 0);
            if (ev == UI_EV_OK || ev == UI_EV_BACK) return;
        } else if (ev == UI_EV_OK || ev == UI_EV_BACK) {
            if (ev == UI_EV_BACK || UI_DIM_ASK_MS - (sh->dim_t - now_ms) >= UI_DIM_EARLY_MS) dim_end(sh, ev == UI_EV_OK && sh->dim == 2);
            return;
        } else if (ev == UI_EV_LEFT || ev == UI_EV_RIGHT) {     /* Right, brighter, is where the old one is */
            sh->dim = ev == UI_EV_LEFT ? 2 : 1;
            sh->dirty = UI_DIRTY_ALL;
            return;
        }                                        /* Up, Down and the wheel go on setting it */
    }
    if (ev <= UI_EV_WHEEL && ask && !(sh->dim && ev == UI_EV_PLAY)) {        /* any key answers the question: only OK with yes */
        sh->asked = 0;
        sh->dirty = UI_DIRTY_ALL;
    }
    if (sh->adj && ev <= UI_EV_WHEEL) {          /* the sheet: every arrow and the wheel set the level, OK and Back are done */
        if (ev == UI_EV_WHEEL) {
            for (int n = arg < 0 ? -arg : arg; n > 0 && sh->adj && !sh->asked; n--)
                ui_shell_event(sh, arg < 0 ? UI_EV_LEFT : UI_EV_RIGHT, 0, now_ms);
            return;
        }
        if (ev == UI_EV_UP) ev = UI_EV_RIGHT;
        if (ev == UI_EV_DOWN) ev = UI_EV_LEFT;
        if (ev == UI_EV_BACK || (ev == UI_EV_OK && !ask)) {
            if (!ask) sh->adj = 0;
            sh->dirty = UI_DIRTY_ALL;
            return;
        }
    }
    if (arg && (ev == UI_EV_LEFT || ev == UI_EV_RIGHT) && !sh->adj &&
        !(s == UI_SCR_SETTINGS && !sh->sub && set_sel(sh) == UI_SET_VLIMIT) && !sh->az && !sh->find)
        return;                                  /* held: only Max volume's hundred levels and A-Z's letters repeat */
    if (ev == UI_EV_BACK && (overlay(sh) & UI_VOL_RESUME(0, 0))) {
        /* the music stays paused (L-15); nothing else goes back. A system that can't: the countdown goes on */
        sh->resume_hid = o && o->stay_paused && o->stay_paused(o->ctx) ? 2 : 1;
        sh->dirty = UI_DIRTY_ALL;
        return;
    }
    if (sh->say && ev <= UI_EV_WHEEL) {          /* the note goes with any key; these do nothing else */
        note_end(sh);
        if (ev == UI_EV_OK || ev == UI_EV_BACK || ev == UI_EV_LEFT || ev == UI_EV_RIGHT) return;
    }
    switch (ev) {
    case UI_EV_PLAY:
        if (o && o->play_pause) o->play_pause(o->ctx);
        return;
    case UI_EV_NOW:
        if (s == UI_SCR_TRACK) {                 /* (from the menu: Now playing, also when it was opened there) */
            track_close(sh);
            if (fn_home(sh) ? at_home(sh) : sh->scr == UI_SCR_NOW) return;
        }
        if (fn_home(sh)) {                       /* home, and from there back to the song */
            if (at_home(sh)) fn_back(sh);
            else fn_leave(sh);
            return;
        }
        if (s == UI_SCR_NOW) now_leave(sh);
        else go(sh, UI_SCR_NOW);
        return;
    case UI_EV_STATE:
        if (!sh->resume_s) sh->resume_hid = 0;
        else if (!sh->resume_was && sh->resume_s < 2u) sh->resume_hid = 1;   /* (gone before it is read) */
        sh->resume_was = sh->resume_s;
        sh->dirty = UI_DIRTY_ALL;
        return;                                  /* (the next draw finds what changed: ui_shell_draw_scene) */
    case UI_EV_TICK:
    case UI_EV_TRACK:
    case UI_EV_BATTERY:
        sh->dirty = UI_DIRTY_ALL;
        return;
    case UI_EV_VOLUME:                           /* the overlay (L-9), whoever turned it: with the wheel on "Volume only" the
                                                    system does, and no wheel event comes (M-040) */
        volume_show(sh, now_ms);
        return;
    case UI_EV_WHEEL:
        if (vals(sh)->wheel && is_list(s) && !eq_open(sh)) {
            uint32_t dt = now_ms - sh->wheel_t;  /* turned fast: 2 or 3 rows a detent (B-2) */
            int k = dt < 50u ? 3 : dt < 100u ? 2 : 1;
            sh->wheel_t = now_ms;
            if (sh->find) { if (arg < 0 && list_total(sh) > 0) { sh->find_at = (uint8_t)(sh->find - 1); sh->find = 0; sh->dirty = UI_DIRTY_ALL; } return; }
            if (sh->az) { az_move(sh, 0, arg > 0 ? -1 : 1); sh->dirty = UI_DIRTY_ALL; return; }
            list_move(sh, -arg * k, k > 1);      /* up = towards the top */
        } else if (vals(sh)->wheel && menu_list(sh)) {
            sh->sel[s] = (((sh->sel[s] - arg) % 4) + 4) % 4;
            sh->dirty = UI_DIRTY_ALL;
        } else if (o && o->volume) {
            o->volume(o->ctx, arg);
            volume_show(sh, now_ms);
        }
        return;
    default:
        break;
    }
    if (s == UI_SCR_MENU) {
        int tiles = !(ui_shell_fixed() & 1u) && !sh->u.t->retro;             /* modern: a 2 x 2 grid of tiles (UI backlog L-4); retro: a list */
        if (tiles && (ev == UI_EV_UP || ev == UI_EV_DOWN)) {
            sh->sel[s] ^= 2;                     /* the other row */
            sh->dirty = UI_DIRTY_ALL;
        } else if (tiles && (ev == UI_EV_LEFT || ev == UI_EV_RIGHT)) {
            sh->sel[s] ^= 1;                     /* the other column */
            sh->dirty = UI_DIRTY_ALL;
        } else if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
            sh->sel[s] = (sh->sel[s] + (ev == UI_EV_UP ? 3 : 1)) % 4;
            sh->dirty = UI_DIRTY_ALL;
        } else if (ev == UI_EV_OK || (!tiles && ev == UI_EV_RIGHT)) {
            static const int to[4] = { UI_SCR_NOW, UI_SCR_FOLDERS, UI_SCR_LIB, UI_SCR_SETTINGS };
            if (to[sh->sel[s]] != UI_SCR_LIB || (o && o->lib)) go(sh, to[sh->sel[s]]);
        }
    } else if (s == UI_SCR_NOW) {
        if (ev == UI_EV_LEFT || ev == UI_EV_RIGHT) {
            if (o && o->skip) o->skip(o->ctx, ev == UI_EV_RIGHT ? 1 : -1);
        } else if (ev == UI_EV_OK && ui_shell_fixed() & 2u) {
            if (sh->now->playing >= 0) track_open(sh);
        } else if (ev == UI_EV_OK) {
            if (o && o->play_pause) o->play_pause(o->ctx);
        } else if (ev == UI_EV_BACK) {
            now_leave(sh);
        }
    } else if (s == UI_SCR_TRACK) {              /* the track menu */
        const char *w[2];
        int k = track_id(sh, sh->sel[s]);
        if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
            key_move(sh, ev, arg, now_ms);
        } else if (ev == UI_EV_BACK) {
            track_close(sh);
        } else if (ui_shell_why(sh, w)) {
            if (ev == UI_EV_OK) note(sh, w[0], w[1]);
        } else if (k == UI_TRK_OUT) {
            if (ev != UI_EV_LEFT) bt_open(sh, 1);
        } else if (k == UI_TRK_EQ) {
            (void)setting_step(sh, UI_SET_EQ, ev == UI_EV_LEFT ? -1 : 1, now_ms);
            sh->dirty = UI_DIRTY_ALL;
        } else if (k == UI_TRK_REPEAT || k == UI_TRK_FAV) {
            (void)track_op(sh, k, k == UI_TRK_REPEAT && ev == UI_EV_LEFT ? -1 : 1);
            sh->dirty = UI_DIRTY_ALL;            /* (an owner that learns it later sends UI_EV_STATE then) */
        } else if (ev != UI_EV_LEFT && track_op(sh, k, 0)) {
            int r = track_op(sh, k, 1);
            sh->scr = sh->trk_from;
            go(sh, UI_SCR_FOLDERS);
            sel_mid(sh, r > 0 ? r : 1);
        }
    } else if (eq_open(sh) && ev != UI_EV_BACK) {   /* the bands side by side: Left / Right to one, Up / Down its level */
        if (ev == UI_EV_LEFT || ev == UI_EV_RIGHT) sh->sel[s] = (sh->sel[s] + (ev == UI_EV_LEFT ? UI_EQ_NB - 1 : 1)) % UI_EQ_NB;
        else if (ev == UI_EV_OK) eq_next(sh);
        else eqb_step(sh, sh->sel[s], ev == UI_EV_UP ? 1 : -1);
        sh->dirty = UI_DIRTY_ALL;
    } else if (s == UI_SCR_SETTINGS && sh->sub) {   /* a sub-list: Left / Right (OK: forward) change the row */
        if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
            key_move(sh, ev, arg, now_ms);
        } else if (ev == UI_EV_OK || ev == UI_EV_RIGHT || ev == UI_EV_LEFT) {
            if (sh->sub == UI_SUB_ABOUT) {
                /* nothing to change */
            } else if (page_of(sh)) {
                int r = ev == UI_EV_OK ? page_of(sh)->ok(page_of(sh)->ctx, sh->sel[s]) : 0;
                ui_shell_page_row(sh, r ? r - 1 : sh->sel[s]);
            } else if (sh->sub == UI_SUB_THEME) {        /* use it at once; the rows can have another height now */
                if (ev != UI_EV_LEFT) {
                    sh->theme_bad = theme_pick(sh, sh->sel[s]) ? -1 : sh->sel[s];
                    list_move(sh, 0, 1);
                }
                sh->dirty = UI_DIRTY_ALL;
            } else if (!(ui_shell_fixed() & 1u) && sh->sub == UI_SUB_EQB) {
                eqb_step(sh, sh->sel[s], ev == UI_EV_LEFT ? -1 : 1);
                sh->dirty = UI_DIRTY_ALL;
            } else {
                keys_step(sh, sh->sub == UI_SUB_LONG, sh->sel[s], ev == UI_EV_LEFT ? -1 : 1);
                sh->dirty = UI_DIRTY_ALL;
            }
        } else if (ev == UI_EV_BACK) {
            int r = page_of(sh) ? page_of(sh)->up(page_of(sh)->ctx) : 0;
            if (r) { ui_shell_page_row(sh, r - 1); return; }
            r = sh->sub == UI_SUB_BT && sh->sub_trk;
            sh->sub = 0;
            sh->sel[s] = sh->sub_sel;
            sh->first[s] = sh->sub_first;
            list_move(sh, 0, 1);                 /* (in view: a theme chosen here can have other rows) */
            if (r) { sh->scr = UI_SCR_TRACK; sh->dirty = UI_DIRTY_ALL; }
        }
    } else if (s == UI_SCR_SETTINGS) {
        if (group_top(sh)) {
            if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
                key_move(sh, ev, arg, now_ms);
            } else if (ev == UI_EV_OK || ev == UI_EV_RIGHT) {
                if (groups[group_at(sh, sh->sel[s])].id[0] == UI_SET_BT + 1) { bt_open(sh, 0); return; }
                sh->grp_sel = (uint8_t)sh->sel[s];
                sh->grp = (uint8_t)(group_at(sh, sh->sel[s]) + 1);
                sh->sel[s] = sh->first[s] = 0;
                sh->dirty = UI_DIRTY_ALL;
            } else if (ev == UI_EV_BACK) {
                go_home(sh);
            }
        } else if (ev == UI_EV_BACK && sh->grp) {
            sh->grp = 0;
            sh->sel[s] = sh->grp_sel;
            sh->first[s] = 0;
            list_move(sh, 0, 1);
        } else if (ev == UI_EV_OK && set_sel(sh) == UI_SET_THEME) {      /* the list of themes, at the one in use (S-6) */
            sh->sub = UI_SUB_THEME;
            sh->theme_bad = -1;
            sh->sub_sel = sh->sel[s];
            sh->sub_first = sh->first[s];
            sh->first[s] = 0;
            sh->sel[s] = theme_current(sh);
            list_move(sh, 0, 1);
        } else if ((set_sel(sh) == UI_SET_POWER || set_sel(sh) == UI_SET_LOADER) && (ev == UI_EV_OK || ev == UI_EV_LEFT || ev == UI_EV_RIGHT)) {
            int ld = set_sel(sh) == UI_SET_LOADER;
            if (ld && !o->loader(o->ctx, 0)) ;   /* (no computer: the lines below say so) */
            else if (ev == UI_EV_OK && ask) { if (ld) (void)o->loader(o->ctx, 1); else o->power_off(o->ctx); }
            else sh->asked = (uint8_t)(ev == UI_EV_OK ? set_sel(sh) : 0);   /* (Up from the first row lands here: one press is not enough) */
            sh->dirty = UI_DIRTY_ALL;
        } else if ((ev == UI_EV_OK || ev == UI_EV_RIGHT) &&
            (set_sel(sh) == ROW_EQB || (set_sel(sh) == UI_SET_EQ && ui_shell_fixed() & 1u) || set_sel(sh) == ROW_KEYS || set_sel(sh) == UI_SET_LONG ||
             (set_sel(sh) == ROW_ABOUT && sh->ops && sh->ops->about))) {
            sh->sub = set_sel(sh) == ROW_EQB || set_sel(sh) == UI_SET_EQ ? UI_SUB_EQB : set_sel(sh) == ROW_KEYS ? UI_SUB_KEYS :
                      set_sel(sh) == UI_SET_LONG ? UI_SUB_LONG : UI_SUB_ABOUT;
            sh->sub_sel = sh->sel[s];
            sh->sub_first = sh->first[s];
            sh->sel[s] = sh->first[s] = 0;
            sh->dirty = UI_DIRTY_ALL;
        } else if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
            key_move(sh, ev, arg, now_ms);
        } else if (set_sel(sh) == UI_SET_READ && ev != UI_EV_BACK) {
            if (ev == UI_EV_OK) (void)o->lib->again(o->lib->ctx, 1, 0, 0);
            sh->dirty = UI_DIRTY_ALL;
        } else if (set_sel(sh) == UI_SET_VLIMIT && (ev == UI_EV_RIGHT || ev == UI_EV_OK) &&
                   sh->p.vol_limit == UI_VOL_LIMIT_ASK && !(ev == UI_EV_OK && ask) &&
                   !(ev == UI_EV_OK && !sh->adj && ui_shell_fixed() & 1u)) {
            if (ui_shell_fixed() & 1u) sh->adj = UI_SET_VLIMIT + 1;
            sh->asked = UI_SET_VLIMIT;           /* louder than the player starts with: only OK answers, so a held Right
                                                    stops here (L-14) */
            sh->dirty = UI_DIRTY_ALL;
        } else if (ev == UI_EV_OK && !sh->adj && ui_shell_fixed() & 1u &&
                   (set_sel(sh) == UI_SET_BACKLIGHT || set_sel(sh) == UI_SET_VLIMIT)) {
            sh->adj = (uint8_t)(set_sel(sh) + 1);
            sh->adj_from = sh->p.backlight;
            sh->dirty = UI_DIRTY_ALL;
        } else if (ev == UI_EV_OK || ev == UI_EV_RIGHT || ev == UI_EV_LEFT) {
            if (ui_shell_fixed() & 1u && (set_sel(sh) == UI_SET_BACKLIGHT || set_sel(sh) == UI_SET_VLIMIT)) {
                if (!sh->adj) sh->adj_from = sh->p.backlight;
                sh->adj = (uint8_t)(set_sel(sh) + 1);
            }
            if (setting_step(sh, set_sel(sh), ev == UI_EV_LEFT ? -1 : 1, now_ms)) {
                sh->first[s] = 0;
                if (sh->sel[s] >= ui_shell_rows(sh))
                    sh->first[s] = sh->sel[s] - ui_shell_rows(sh) + 1;
                sh->dirty = UI_DIRTY_ALL;
            } else {
                sh->dirty = UI_DIRTY_ALL;
            }
        } else if (ev == UI_EV_BACK) {
            go_home(sh);
        }
    } else if (s == UI_SCR_LIB) {                /* the library's lists (L-7) */
        const struct ui_lib_ops *l = o ? o->lib : 0;
        if (!l || find_key(sh, ev) || az_key(sh, ev)) return;
        if (ev == UI_EV_BACK) {
            int beside = side_open(l), r = l->up(l->ctx);
            sh->letter = 0;
            if (r > 0 && beside) {               /* (the list as it stood beside it) */
                sh->sel[s] = r - 1;
                sh->first[s] = sh->side;
                sh->dirty = UI_DIRTY_ALL;
            } else if (r > 0) sel_mid(sh, r);           /* (0: at home, there is nothing behind it) */
        } else if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
            key_move(sh, ev, arg, now_ms);
        } else if (ev == UI_EV_LEFT) {
            if (l->side && !side_open(l) && l->side(l->ctx, sh->sel[s], 2, 0)) {
                sh->side = (uint8_t)sh->first[s];
                sh->sel[s] = sh->first[s] = 0;
                sh->dirty = UI_DIRTY_ALL;
            }
        } else if (ev == UI_EV_OK && home_song(sh) && sh->sel[s] == list_total(sh) - 1) {
            go(sh, UI_SCR_NOW);
        } else if ((ev == UI_EV_OK || ev == UI_EV_RIGHT) && list_total(sh) > home_song(sh)) {
            const char *w[2] = { 0, 0 };
            int no = l->why && l->why(l->ctx, sh->sel[s], w);
            int r = no ? 0 : l->open(l->ctx, sh->sel[s]);
            sh->letter = 0;
            if (no) {
                note(sh, w[0], w[1]);
            }
            if (r == 1) sh->sel[s] = sh->first[s] = sh->ret = 0;
            if (r == 2) go(sh, UI_SCR_NOW);
            if (r == 4) go(sh, UI_SCR_FOLDERS);
            if (r == 5) { sh->sub = sh->grp = 0; sh->sel[UI_SCR_SETTINGS] = sh->first[UI_SCR_SETTINGS] = 0; go(sh, UI_SCR_SETTINGS); }
            sh->dirty = UI_DIRTY_ALL;
        }
    } else if (s == UI_SCR_FOLDERS) {
        if (ev == UI_EV_UP || ev == UI_EV_DOWN) {
            key_move(sh, ev, arg, now_ms);
        } else if (ev == UI_EV_OK || ev == UI_EV_RIGHT) {
            int r = o && o->folder_open && list_total(sh) > 0 ? o->folder_open(o->ctx, sh->sel[s]) : 0;
            if (r == 1) {
                sh->sel[s] = sh->first[s] = 0;
                sh->dirty = UI_DIRTY_ALL;
            } else if (r == 2) {
                go(sh, UI_SCR_NOW);
            }
        } else if (ev == UI_EV_BACK) {
            int r = o && o->folder_up ? o->folder_up(o->ctx) : 0;
            if (r > 0) {                         /* the folder just left */
                sel_mid(sh, r);
            } else {
                go_home(sh);
            }
        }
    }
}

/* the action a of a key: its event, or the player's (B-7) */
static void key_act(struct ui_shell *sh, unsigned a, int repeat, uint32_t now_ms)
{
    static const uint8_t evs[UI_KEYS] = { UI_EV_UP, UI_EV_DOWN, UI_EV_LEFT, UI_EV_RIGHT, UI_EV_OK, UI_EV_BACK, UI_EV_NOW,
                                          UI_EV_PLAY };
    const struct ui_shell_ops *o = sh->ops;
    if (a >= 1u && a <= UI_KEYS) {
        ui_shell_event(sh, (enum ui_ev)evs[a - 1u], repeat, now_ms);
        return;
    }
    if (sh->asked && !sh->dim) {                 /* any key answers the question: this one says no */
        sh->asked = 0;
        sh->dirty = UI_DIRTY_ALL;
    }
    note_end(sh);
    if (a == UI_ACT_TRACK) {
        if (sh->scr == UI_SCR_TRACK) track_close(sh);
        else track_open(sh);
    } else if ((a == UI_ACT_NEXT || a == UI_ACT_PREV) && o && o->skip) o->skip(o->ctx, a == UI_ACT_NEXT ? 1 : -1);
    else if (a >= UI_ACT_FWD && a <= UI_ACT_MUTE && o && o->player) o->player(o->ctx, a);
}

void ui_shell_key(struct ui_shell *sh, unsigned key, unsigned type, uint32_t now_ms)
{
    if (key < 1u || key > UI_KEYS) return;
    const struct ui_prefs *v = vals(sh);
    unsigned a = ui_key_action(v, key), l = ui_key_long(v, key);
    int side = a == UI_KEY_LEFT || a == UI_KEY_RIGHT, updown = a == UI_KEY_UP || a == UI_KEY_DOWN;
    if (updown || (side && (sh->adj || (sh->scr == UI_SCR_SETTINGS && !sh->sub && set_sel(sh) == UI_SET_VLIMIT)))) l = 0;
    int waited = sh->key_wait == key;
    if (type != 3u) sh->key_wait = 0;
    if (type == 1u && l) sh->key_wait = (uint8_t)key;
    else if (type == 1u) key_act(sh, a, 0, now_ms);
    else if (type == 2u && waited) key_act(sh, l, 0, now_ms);
    else if (type == 4u && waited) key_act(sh, a, 0, now_ms);
    else if (type == 3u && !l && (updown || side)) key_act(sh, a, 1, now_ms);
}

static const char *title_of(struct ui_shell *sh)
{
    switch (sh->scr) {
    case UI_SCR_FOLDERS: return sh->ops && sh->ops->folder_title ? sh->ops->folder_title(sh->ops->ctx) : "Folders";
    case UI_SCR_SETTINGS: return page_of(sh) ? page_of(sh)->title(page_of(sh)->ctx) : sh->sub == UI_SUB_EQB ? eq_open(sh) ? "Equaliser" : ONE_LOOK ? "" : "Own bands" : sh->sub == UI_SUB_KEYS ? "Keys" :
                                 sh->sub == UI_SUB_LONG ? "Long press" :
                                 sh->sub == UI_SUB_ABOUT ? "About" : sh->sub == UI_SUB_THEME ? (ui_shell_fixed() & 1u ? "Colours" : "Theme") :
                                 sh->grp ? groups[sh->grp - 1].name : "Settings";
    case UI_SCR_LIB: return sh->ops && sh->ops->lib ? sh->ops->lib->title(sh->ops->lib->ctx) : "Home";
    case UI_SCR_NOW: return "Now playing";
    case UI_SCR_TRACK: return ui_shell_fixed() & 2u ? "Options" : "Track menu";       /* (the now-playing bar names the track) */
    default: return ui_tab->name;
    }
}

/* the library has no lists (L-7): what it says instead, drawn as Now playing's message; returns ui_lib_ops.msg's */
static int lib_msg(const struct ui_shell *sh, struct ui_now *m)
{
    const struct ui_lib_ops *l = sh->scr == UI_SCR_LIB && sh->ops ? sh->ops->lib : 0;
    const char *t[3];
    int k = l ? l->msg(l->ctx, t) : 0;
    if (!k) return 0;
    *m = *sh->now;
    m->msg_title = l->title(l->ctx);
    m->msg_head = t[0];
    m->problem = t[1];
    m->fix = t[2];
    return k;
}

/* what the screen shows now, for a look to draw (munix/ui_shell_view.h) */
int ui_shell_view(struct ui_shell *sh, struct ui_shell_view *w)
{
    sh->ndrawn = 0;
    if (!sh->dirty) return 0;
    sh->dirty = 0;
    resume_draw(sh);
    int s = sh->scr, rows = ui_shell_rows(sh);
    if (rows > UI_VIEW_ROWS) rows = UI_VIEW_ROWS;
    w->total = is_list(s) ? list_total(sh) : 0;
    w->on_song = 0;
    if (home_song(sh)) {                         /* (its last row isn't in the list: it is the line under it) */
        w->total--;
        if (sh->sel[s] >= w->total) { sh->sel[s] = w->total; w->on_song = 1; }
        if (sh->first[s] > w->total - rows) sh->first[s] = w->total > rows ? w->total - rows : 0;
    } else if (is_list(s) && w->total && sh->sel[s] >= w->total) sh->sel[s] = w->total - 1;     /* (the song ended there) */
    w->first = sh->first[s];
    w->sel = w->on_song ? w->first - 1 : sh->sel[s];
    w->n = w->total - w->first < rows ? w->total - w->first : rows;
    if (w->n > 0 && !eq_open(sh)) list_items(sh, w->it, w->lab, w->val, w->first, w->n);     /* (the equaliser has no rows) */
    else w->n = 0;
    w->msg = lib_msg(sh, &w->m);
    if (!w->n && !w->total && !w->msg && empty_row(sh, w->it)) { w->n = w->total = 1; w->sel = w->first - 1; }
    w->done = w->msg ? sh->ops->lib->done(sh->ops->lib->ctx) : -1;
    w->wait = w->msg && sh->ops->lib->waits && sh->ops->lib->waits(sh->ops->lib->ctx) ? 1 + sh->wait_at : 0;
    w->home = at_home(sh);
    w->song = has_song(sh);
    w->fn = !w->home ? 0 : sh->ret && sh->ret != UI_SCR_NOW + 1 ? "BACK" : w->song ? "SONG" : 0;
    w->dim = sh->asked ? sh->dim : 0;
    w->adj = sh->adj && s == UI_SCR_SETTINGS && !sh->sub ? sh->asked && !w->dim ? "Risk to hearing. Louder?" : ui_set_labels[sh->adj - 1] : 0;
    if (w->adj) {
        w->adj_text[0] = 0;                      /* (the question takes the line; the row above has the number) */
        if (!sh->asked || w->dim) ui_shell_setting_value(sh, sh->adj - 1, w->adj_text, sizeof w->adj_text);
        w->adj_level = sh->adj == UI_SET_VLIMIT + 1 ? vals(sh)->vol_limit : vals(sh)->backlight;
    }
    w->page = page_of(sh) != 0;
    if (w->page) {
        struct ui_item it;
        char v[UI_VAL_MAX];
        w->page_act = page_of(sh)->item(page_of(sh)->ctx, sh->sel[s], &it, v, sizeof v, w->page_help);
    }
    w->eq = eq_open(sh) ? 1 + sh->sel[s] : 0;
    if (w->eq) {
        w->n = 1;
        for (int i = 0; i < UI_EQ_NB; i++) w->eq_g[i] = (int8_t)eq_gain(vals(sh), i);
        ui_shell_setting_value(sh, UI_SET_EQ, w->val[0], sizeof w->val[0]);
        eqb_text(eq_gain(vals(sh), sh->sel[s]), w->val[1], sizeof w->val[1]);
    }
    w->title = title_of(sh);
    w->can_side = w->side_n = 0;
    if (s == UI_SCR_LIB && !w->msg && sh->ops->lib && sh->ops->lib->side) {
        const struct ui_lib_ops *l = sh->ops->lib;
        for (int k; w->side_n < 6 && (k = l->side(l->ctx, sh->side + w->side_n, 0, &w->side[w->side_n])) != 0; w->side_n++)
            if (k == 2) w->side_at = w->side_n;
        w->can_side = !w->side_n && l->side(l->ctx, sh->sel[s], 1, 0);
    }
    letters_view(sh, w);
    w->popup = overlay(sh);
    /* what changes the whole look: the theme, the font, the text size as drawn (F-5: every role's size and the rows),
       the row size (lists), the layout (Now playing), the screen, and the font set (the same text can draw other glyphs
       at the same places: the scene's text diff compares code points) */
    const struct ui_prefs *v = vals(sh);
    int under = s == UI_SCR_TRACK && (ui_shell_fixed() & 2u) ? UI_SCR_NOW : s;     /* (the song's options stand beside the song: its
                                                                                       cover stays as it is drawn) */
    w->epoch = (uint32_t)theme_index(v->theme) | (uint32_t)v->font << 4 |
               (uint32_t)(v->text_size && sh->large_ok) << 5 | (uint32_t)under << 8 |
               (under == UI_SCR_NOW ? (uint32_t)v->np_layout << 12 : (uint32_t)v->density << 12) |
               (uint32_t)ui_font_gen() << 16;
    if (w->msg) w->epoch = ui_hash_u32(w->epoch, 1u);    /* (another layout on the same screen) */
    if (w->az) w->epoch = ui_hash_u32(w->epoch, 3u);
    if (w->side_n) w->epoch = ui_hash_u32(w->epoch, 6u);
    if (w->find) w->epoch = ui_hash_u32(w->epoch, w->find > UI_FIND_KANA ? 5u : 4u);
    if (EXT(sh)) w->epoch = ui_hash_u32(w->epoch, 0x100u + sh->ext_gen);   /* (a theme file: each one loaded its own) */
    return 1;
}

uint32_t ui_shell_waits(struct ui_shell *sh, uint32_t now_ms)
{
    struct ui_now m;
    const struct ui_lib_ops *l = sh->ops ? sh->ops->lib : 0;
    if (sh->scr != UI_SCR_LIB || !l || !l->waits || !lib_msg(sh, &m) || !l->waits(l->ctx)) return 0xFFFFFFFFu;
    unsigned at = now_ms / UI_WAIT_MS % UI_WAIT_STEPS;
    if (at != sh->wait_at) {
        sh->wait_at = (uint8_t)at;
        sh->dirty = UI_DIRTY_ALL;
    }
    return UI_WAIT_MS - now_ms % UI_WAIT_MS;
}

void ui_shell_drawn(struct ui_shell *sh, struct ui_box b)
{
    if (sh->ndrawn < 6)
        sh->drawn[sh->ndrawn++] = b;
    else                                         /* no room: the whole screen */
        sh->drawn[5] = (struct ui_box){ 0, 0, sh->c->w - 1, sh->c->h - 1 };
}

/* the scene's commit into sh->drawn; returns as ui_shell_draw_scene */
int ui_shell_commit(struct ui_shell *sh, struct ui_scene *sc)
{
    int nr = ui_scene_commit(sc, &sh->u);
    for (int r = 0; r < nr; r++)
        ui_shell_drawn(sh, sc->rect[r]);
    if (nr == 1 && sc->rect[0].x0 == 0 && sc->rect[0].y0 == 0 && sc->rect[0].x1 == sh->c->w - 1 &&
        sc->rect[0].y1 == sh->c->h - 1) {
        sh->full++;
        return 2;
    }
    if (nr) sh->partial++;
    return nr ? 1 : 0;
}

uint32_t ui_shell_time(struct ui_shell *sh, uint32_t now_ms)
{
    uint32_t next = UI_WAKE_NEVER;
    if (sh->vol_shown) {
        int32_t left = (int32_t)(sh->vol_until - now_ms);
        if (left > 0) next = (uint32_t)left;
        else { sh->vol_shown = 0; sh->dirty = UI_DIRTY_ALL; }   /* its time is up: the screen without it */
    }
    if (sh->letter) {                            /* the letter's the same (L-7) */
        int32_t left = (int32_t)(sh->letter_until - now_ms);
        if (left <= 0) { sh->letter = 0; sh->dirty = UI_DIRTY_ALL; }
        else if ((uint32_t)left < next) next = (uint32_t)left;
    }
    if (sh->dim) {
        int32_t left = (int32_t)(sh->dim_t - now_ms);
        if (left <= 0 && sh->asked) { dim_end(sh, 0); return next; }
        if (left <= 0) { dim_ask(sh, now_ms); left = UI_DIM_ASK_MS; }
        if (sh->asked) {                         /* its seconds, one after the other */
            unsigned s = ((unsigned)left + 999u) / 1000u;
            if (s != sh->dim_s) { sh->dim_s = (uint8_t)s; sh->dirty = UI_DIRTY_ALL; }
            left -= (int32_t)(s - 1u) * 1000;
        }
        if ((uint32_t)left < next) next = (uint32_t)left;
    }
    return next;
}
