/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/settings on the host (tools/tests/test_settings_host.py): defaults on a fresh store, a round trip of every
 * field, invalid values fixed one field at a time, the write policy (quiet time, minimum gap, the play position on
 * events and every minute, nothing during a transition, flush), test keys kept, a read-only store.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "munix/settings.h"
#include "munix/svc_player.h"
#include "munix/svc_settings.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

#define NSECT 64u
static uint8_t disk[NSECT * 512u];
static uint32_t nwrites;
static int rd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; memcpy(b, disk + lba * 512u, n * 512u); return 0; }
static int wr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; nwrites++; memcpy(disk + lba * 512u, b, n * 512u); return 0; }
static const struct cfg_io io = { 0, rd, wr };
static struct cfg_store st;
static struct settings s;

static void reopen(void)
{
    CHECK(cfg_open(&st, &io, 0, 8, 2) >= 0);
    settings_load(&s, &st);
}

int main(void)
{
    /* fresh: defaults, nothing written by loading */
    CHECK(cfg_open(&st, &io, 0, 8, 2) == CFG_FRESH);
    settings_load(&s, &st);
    CHECK(s.v.vol_level == 41 && s.v.vol_limit == 81 && s.v.vol_show == 0 && s.v.theme == 0 && s.v.wheel == 1 &&
          s.v.screen_off_s == 30 && s.fixed == 0);
    CHECK(s.v.np_layout == 0 && s.v.density == 1 && s.v.accent == 0);
    CHECK(settings_poll(&s, 100000, 0) == 0 && nwrites == 0);
    CHECK(settings_flush(&s, 100000) == CFG_OK && nwrites == 0);

    /* every field round trip */
    s.v.vol_level = 55; s.v.vol_limit = 90; s.v.vol_show = 1; s.v.theme = 1; s.v.wheel = 0; s.v.backlight = 80; s.v.screen_off_s = 0;
    s.v.np_layout = 1; s.v.density = 2; s.v.accent = 5; s.v.font = 1; s.v.batt_pct = 1; s.v.text_size = 1; s.v.cover ^= 1u; s.v.repeat = 2;
    uint8_t cover = s.v.cover;
    memcpy(s.v.theme_file, "Amber", 6);
    s.v.nkeymap = 1; s.v.keymap[0][0] = 8; s.v.keymap[0][1] = 6;
    s.v.eq_on = 1; s.v.eq_n = 2; s.v.eq_preamp_db10 = -35;
    s.v.eq[0] = (struct set_band){ 1, 80, 40, 71 };
    s.v.eq[1] = (struct set_band){ 0, 3000, -25, 140 };
    settings_changed(&s, 1000);
    settings_resume(&s, 1000, 1, 0x1111, 0x2222, 44100, 1, 0);
    CHECK(settings_flush(&s, 1000) == CFG_OK && nwrites == 1);
    reopen();
    CHECK(s.v.vol_level == 55 && s.v.vol_limit == 90 && s.v.vol_show == 1 && s.v.theme == 1 && s.v.wheel == 0 && s.v.backlight == 80 && s.v.screen_off_s == 0);
    CHECK(s.v.nkeymap == 1 && s.v.keymap[0][0] == 8 && s.v.keymap[0][1] == 6);
    CHECK(s.v.np_layout == 1 && s.v.density == 2 && s.v.accent == 5 && s.v.font == 1 && s.v.batt_pct == 1 &&
          s.v.text_size == 1 && s.v.cover == cover && s.v.repeat == 2 && !strcmp(s.v.theme_file, "Amber"));
    for (unsigned id = 0; id < 256; id += 5) {   /* any theme's id is kept, a product's own too */
        uint8_t v = (uint8_t)id;
        CHECK(settings_put_key(&s, SET_K_THEME, &v, 1, 0) == 0 && s.v.theme == id);
    }
    s.v.theme = 1;
    /* a theme file's name by key: 15 characters at most, printable; empty is stored as absent */
    {
        char b[SET_VALUE_BYTES];
        CHECK(settings_get_key(&s, SET_K_THEME_FILE, b, sizeof b) == 5 && !memcmp(b, "Amber", 5));
        CHECK(settings_put_key(&s, SET_K_THEME_FILE, "sixteen letters!", 16, 0) == SET_EINVAL &&
              settings_put_key(&s, SET_K_THEME_FILE, "a\nb", 3, 0) == SET_EINVAL && !strcmp(s.v.theme_file, "Amber"));
        CHECK(settings_put_key(&s, SET_K_THEME_FILE, "fifteen letters", 15, 0) == 0 &&
              settings_get_key(&s, SET_K_THEME_FILE, b, sizeof b) == 15);
        CHECK(settings_put_key(&s, SET_K_THEME_FILE, "Zi", 2, 0) == 0 && !strcmp(s.v.theme_file, "Zi"));
        CHECK(settings_put_key(&s, SET_K_THEME_FILE, "", 0, 0) == 0 && settings_get_key(&s, SET_K_THEME_FILE, b, sizeof b) == 0);
        CHECK(settings_flush(&s, 1000) == CFG_OK && cfg_get(&st, SET_K_THEME_FILE, b, sizeof b) == CFG_ENOENT);
    }
    CHECK(s.v.eq_on == 1 && s.v.eq_n == 2 && s.v.eq_preamp_db10 == -35 && s.v.eq[0].f0 == 80 && s.v.eq[1].gain_db10 == -25 &&
          s.v.eq[1].q100 == 140 && s.v.eq[0].type == 1);
    CHECK(s.v.res_volume == 1 && s.v.res_folder == 0x1111 && s.v.res_name == 0x2222 && s.v.res_frame == 44100 &&
          s.v.res_flags == SET_RESUME_PLAYING && s.fixed == 0);

    /* invalid values: only those fields fall back; test keys below 0x0100 are kept */
    uint8_t bad = 101;
    CHECK(cfg_set(&st, SET_K_VOL_LEVEL, &bad, 1) == CFG_OK);         /* > 100 */
    CHECK(cfg_set(&st, SET_K_THEME, "xy", 2) == CFG_OK);             /* wrong length */
    uint8_t eqbad[13] = { 1, 1, 0, 0, 0, 10, 0, 0, 0, 0, 0, 100, 0 }; /* f0 = 10 Hz: out of range */
    CHECK(cfg_set(&st, SET_K_EQ, eqbad, sizeof eqbad) == CFG_OK);
    uint8_t acc = SET_ACCENTS;                                       /* one past the last accent */
    CHECK(cfg_set(&st, SET_K_ACCENT, &acc, 1) == CFG_OK);
    uint8_t km[2] = { 3, 3 };                                        /* a key mapped to itself */
    CHECK(cfg_set(&st, SET_K_KEYMAP, km, 2) == CFG_OK);
    CHECK(cfg_set_u32(&st, 0x0003, 1234) == CFG_OK);                 /* an M12b test key */
    CHECK(cfg_commit(&st) == CFG_OK);
    reopen();
    CHECK(s.fixed == 5 && s.v.vol_level == 41 && s.v.vol_limit == 90 && s.v.theme == 0 && s.v.eq_on == 0 && s.v.eq_n == 0 && s.v.nkeymap == 0);
    CHECK(s.v.accent == 0 && s.v.density == 2);
    CHECK(s.v.wheel == 0 && s.v.backlight == 80 && s.v.res_name == 0x2222);  /* the valid ones kept */
    {                                                                /* a brightness of 0 is never kept, nor taken up */
        uint8_t dark = 0, low = 1;
        CHECK(settings_put_key(&s, SET_K_BACKLIGHT, &dark, 1, 0) == SET_EINVAL && s.v.backlight == 80);
        CHECK(settings_put_key(&s, SET_K_BACKLIGHT, &low, 1, 0) == 0 && s.v.backlight == 1);
        low = 80;
        CHECK(settings_put_key(&s, SET_K_BACKLIGHT, &low, 1, 0) == 0);
        CHECK(settings_flush(&s, 0) == CFG_OK && cfg_set(&st, SET_K_BACKLIGHT, &dark, 1) == CFG_OK && cfg_commit(&st) == CFG_OK);
        reopen();                                                    /* a 0 an older version kept: the default */
        CHECK(s.v.backlight == 70 && s.fixed >= 1);
        CHECK(settings_put_key(&s, SET_K_BACKLIGHT, &low, 1, 0) == 0);
    }
    settings_changed(&s, 0);
    CHECK(settings_flush(&s, 0) == CFG_OK);
    reopen();
    CHECK(s.fixed == 0 && cfg_get_u32(&st, 0x0003, 0) == 1234);

    /* key actions: 16 pairs are kept through the store, 17 are refused; a long press may have its own number as action */
    uint8_t kk[34];
    for (int i = 0; i < 17; i++) { kk[2 * i] = (uint8_t)(i < 8 ? i + 1 : i + 11); kk[2 * i + 1] = 16; }
    CHECK(cfg_set(&st, SET_K_KEYMAP, kk, 34) == CFG_OK && cfg_commit(&st) == CFG_OK);
    reopen();
    CHECK(s.fixed == 1 && s.v.nkeymap == 0);
    kk[17] = 19; kk[19] = 20; kk[21] = 21;                           /* 19 to 19, 20 to 20, 21 to 21 */
    CHECK(cfg_set(&st, SET_K_KEYMAP, kk, 32) == CFG_OK && cfg_commit(&st) == CFG_OK);
    reopen();
    CHECK(s.fixed == 0 && s.v.nkeymap == 16 && __builtin_memcmp(s.v.keymap, kk, 32) == 0);
    s.v.nkeymap = 0;
    settings_changed(&s, 0);
    CHECK(settings_flush(&s, 0) == CFG_OK);

    /* quiet time: twenty wheel steps 200 ms apart are one write, 3 s after the last */
    uint32_t w0 = nwrites, t = 10000;
    for (int i = 0; i < 20; i++, t += 200) {
        s.v.vol_level = (uint8_t)(30 + i);
        settings_changed(&s, t);
        CHECK(settings_poll(&s, t, 0) == 0);
    }
    uint32_t last = t - 200;
    CHECK(settings_poll(&s, last + 2999, 0) == 0 && nwrites == w0);
    CHECK(settings_poll(&s, last + 3000, 0) == 1 && nwrites == w0 + 1);
    CHECK(settings_poll(&s, last + 9000, 0) == 0 && nwrites == w0 + 1);
    /* a change that leaves the bytes as they were writes nothing to the card */
    settings_changed(&s, 20000);
    CHECK(settings_poll(&s, 23000, 0) == 1 && nwrites == w0 + 1);

    /* minimum gap: two due writes 1 s apart wait for 2 s */
    s.v.theme = 0; settings_changed(&s, 30000);
    CHECK(settings_poll(&s, 33000, 0) == 1);
    s.v.theme = 1; settings_changed(&s, 30500);                     /* already quiet when the first one wrote */
    CHECK(settings_poll(&s, 34000, 0) == 0 && settings_poll(&s, 35000, 0) == 1);

    /* a lower volume or limit is written 0.5 s after the last change, a higher one after the 3 s */
    uint8_t lv = s.v.vol_level, lm = s.v.vol_limit;
    s.v.vol_level = (uint8_t)(lv - 1u); settings_changed(&s, 36000);
    s.v.vol_level = (uint8_t)(lv - 9u); settings_changed(&s, 36400);
    CHECK(settings_poll(&s, 36899, 0) == 0 && settings_poll(&s, 36900, 0) == 1 && s.stored_level == lv - 9u);
    s.v.vol_limit = (uint8_t)(lm - 1u); settings_changed(&s, 37000);        /* no 2 s gap for these */
    CHECK(settings_poll(&s, 37499, 0) == 0 && settings_poll(&s, 37500, 0) == 1);
    reopen();
    CHECK(s.v.vol_level == lv - 9u && s.v.vol_limit == lm - 1u && s.stored_limit == lm - 1u);
    s.v.vol_level = lv; s.v.vol_limit = lm; settings_changed(&s, 39200);
    CHECK(settings_poll(&s, 42199, 0) == 0 && settings_poll(&s, 42200, 0) == 1);
    s.v.vol_level = (uint8_t)(lv - 1u); settings_changed(&s, 42300);        /* down and back up: nothing is lower */
    s.v.vol_level = lv; settings_changed(&s, 42400);
    CHECK(settings_poll(&s, 45399, 0) == 0 && settings_poll(&s, 45400, 0) == 1);

    /* nothing during a transition; it waits and goes after */
    s.v.wheel = 1; settings_changed(&s, 46000);
    CHECK(settings_poll(&s, 50000, 1) == 0 && settings_poll(&s, 50100, 0) == 1);

    /* the play position: ticking alone writes once a minute; a pause writes at the next poll */
    w0 = nwrites;
    t = 100000;
    for (uint32_t f = 0; f < 59; f++, t += 1000) {
        settings_resume(&s, t, 1, 1, 2, f * 44100u, 1, 0);
        CHECK(settings_poll(&s, t, 0) == 0);
    }
    settings_resume(&s, t, 1, 1, 2, 59u * 44100u, 1, 0);
    CHECK(settings_poll(&s, t, 0) == 0);                            /* 59 s since the first unsaved tick */
    t += 1000;
    settings_resume(&s, t, 1, 1, 2, 60u * 44100u, 1, 0);
    CHECK(settings_poll(&s, t, 0) == 1 && nwrites == w0 + 1);
    t += 2500;
    settings_resume(&s, t, 1, 1, 2, 62u * 44100u, 0, 1);              /* pause */
    CHECK(settings_poll(&s, t, 1) == 0 && settings_poll(&s, t + 100, 0) == 1 && nwrites == w0 + 2);
    reopen();
    CHECK(s.v.res_frame == 62u * 44100u && s.v.res_flags == 0);
    /* a pause at the saved position writes nothing */
    settings_resume(&s, t + 5000, 1, 1, 2, 62u * 44100u, 0, 1);
    CHECK(settings_poll(&s, t + 5000, 0) == 0);

    /* flush at power-off: during a transition too, whatever is pending */
    s.v.vol_level = 33; settings_changed(&s, 500000);
    settings_resume(&s, 500000, 1, 1, 3, 7, 1, 0);
    CHECK(settings_flush(&s, 500001) == CFG_OK);
    reopen();
    CHECK(s.v.vol_level == 33 && s.v.res_name == 3 && s.v.res_frame == 7);

    /* the list the song plays from: the same again changes nothing, another is due at once, none is an empty value */
    {
        const uint32_t src[SET_SRC_WORDS] = { 8u | 77u << 16, 1, 2, 3, 4, 0xDDDD0005u, 0xEEEE0006u };
        uint32_t other[SET_SRC_WORDS];
        settings_resume_src(&s, 550000, 0);
        CHECK(!s.resume_dirty);
        settings_resume_src(&s, 550000, src);
        CHECK(s.resume_dirty && s.resume_due && settings_poll(&s, 550000, 0) == 1);
        reopen();
        CHECK(memcmp(s.v.res_src, src, sizeof src) == 0 && s.v.res_name == 3 && s.fixed == 0);
        uint32_t w = nwrites;
        settings_resume_src(&s, 560000, src);
        CHECK(!s.resume_dirty && settings_poll(&s, 560000, 0) == 0 && nwrites == w);
        memcpy(other, src, sizeof other);
        other[0] += 1u << 16;                    /* the next song of the list */
        settings_resume_src(&s, 570000, other);
        CHECK(s.resume_dirty && s.resume_due && settings_flush(&s, 570000) == CFG_OK);
        uint8_t raw[29] = { 8 };                 /* a wrong length, or no kind of list: none, and the other keys stay */
        for (int i = 0; i < 3; i++) {
            if (i == 2) raw[0] = 0;
            CHECK(cfg_set(&st, SET_K_RES_SRC, raw, i == 0 ? 27 : i == 1 ? 29 : 28) == CFG_OK && cfg_commit(&st) == CFG_OK);
            reopen();
            CHECK(!s.v.res_src[0] && !s.v.res_src[6] && s.v.res_name == 3 && s.v.vol_level == 33);
        }
        settings_resume_src(&s, 580000, src);
        CHECK(settings_flush(&s, 580000) == CFG_OK);
        settings_resume_src(&s, 580100, 0);
        CHECK(s.resume_dirty && settings_flush(&s, 580100) == CFG_OK);
        reopen();
        CHECK(!s.v.res_src[0] && !s.v.res_src[6] && s.v.res_name == 3);
    }

    /* the resume folder's path: written with the resume point, read back; the same path again changes nothing */
    {
        const uint32_t path[3] = { 0xAAAA0001u, 0xBBBB0002u, 0xCCCC0003u };
        settings_resume_path(&s, 600000, path, 3);
        CHECK(s.resume_dirty && s.resume_due && s.v.res_depth == 3);
        CHECK(settings_poll(&s, 600000, 0) == 1);
        reopen();
        CHECK(s.v.res_depth == 3 && s.v.res_path[0] == 0xAAAA0001u && s.v.res_path[2] == 0xCCCC0003u);
        settings_resume_path(&s, 600100, path, 3);
        CHECK(!s.resume_dirty);
        const uint32_t deep[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        settings_resume_path(&s, 600200, deep, 12);  /* cut at SET_RES_DEPTH */
        CHECK(s.v.res_depth == SET_RES_DEPTH && s.v.res_path[7] == 8u);
        settings_resume_path(&s, 600300, path, 0);   /* the root */
        CHECK(s.v.res_depth == 0);
        CHECK(settings_flush(&s, 600400) == CFG_OK);
        reopen();
        CHECK(s.v.res_depth == 0);
    }

    /* by key, for apps (munix/svc_settings.h): the stored bytes, checked as at load */
    st.rdonly = 0;
    uint8_t kb[SET_VALUE_BYTES];
    CHECK(settings_get_key(&s, SET_K_VOL_LEVEL, kb, sizeof kb) == 1 && kb[0] == 33);
    CHECK(settings_get_key(&s, SET_K_SCREEN_OFF, kb, 1) == SET_ESIZE);
    CHECK(settings_get_key(&s, 0x0999, kb, sizeof kb) == SET_EKEY);
    uint8_t v8 = 55;
    CHECK(settings_put_key(&s, SET_K_VOL_LEVEL, &v8, 1, 800000) == SET_EKEY && s.v.vol_level == 33);   /* the player's */
    CHECK(settings_put_key(&s, SET_K_VOL_LIMIT, &v8, 1, 800000) == 0 && s.v.vol_limit == 55 && s.v.vol_level == 33 &&
          s.user_dirty);
    v8 = 20;                                     /* below the volume: the volume follows */
    CHECK(settings_put_key(&s, SET_K_VOL_LIMIT, &v8, 1, 800000) == 0 && s.v.vol_limit == 20 && s.v.vol_level == 20);
    v8 = 55;                                     /* raised again: the volume stays */
    CHECK(settings_put_key(&s, SET_K_VOL_LIMIT, &v8, 1, 800000) == 0 && s.v.vol_limit == 55 && s.v.vol_level == 20);
    v8 = 101;                                    /* out of range: refused, unchanged */
    CHECK(settings_put_key(&s, SET_K_VOL_LIMIT, &v8, 1, 800000) == SET_EINVAL && s.v.vol_limit == 55);
    v8 = 0;
    CHECK(settings_put_key(&s, SET_K_VOL_LIMIT, &v8, 1, 800000) == SET_EINVAL && s.v.vol_limit == 55);
    CHECK(settings_put_key(&s, SET_K_VOL_LIMIT, kb, 2, 800000) == SET_EINVAL);
    CHECK(settings_put_key(&s, SET_K_VOLUME_DB, &v8, 1, 800000) == SET_EKEY);
    v8 = 2;                                      /* shown as: a level, dB, a level with a % sign */
    CHECK(settings_put_key(&s, SET_K_VOL_SHOW, &v8, 1, 800000) == 0 && s.v.vol_show == 2);
    v8 = 3;
    CHECK(settings_put_key(&s, SET_K_VOL_SHOW, &v8, 1, 800000) == SET_EINVAL && s.v.vol_show == 2);
    v8 = 1;                                      /* the UI's on / off keys: 0-1 */
    CHECK(settings_put_key(&s, SET_K_BATT_PCT, &v8, 1, 800000) == 0 && s.v.batt_pct == 1);
    CHECK(settings_put_key(&s, SET_K_TEXT_SIZE, &v8, 1, 800000) == 0 && s.v.text_size == 1);
    v8 = 2;
    CHECK(settings_put_key(&s, SET_K_BATT_PCT, &v8, 1, 800000) == SET_EINVAL && s.v.batt_pct == 1);
    CHECK(settings_put_key(&s, SET_K_TEXT_SIZE, &v8, 1, 800000) == SET_EINVAL && s.v.text_size == 1);
    CHECK(settings_get_key(&s, SET_K_TEXT_SIZE, kb, sizeof kb) == 1 && kb[0] == 1);
    CHECK(settings_put_key(&s, SET_K_RESUME, kb, 14, 800000) == SET_EKEY);   /* the player's */
    CHECK(settings_put_key(&s, SET_K_RES_PATH, kb, 1, 800000) == SET_EKEY);
    CHECK(settings_put_key(&s, SET_K_RES_SRC, kb, 28, 800000) == SET_EKEY);
    uint8_t eq[4 + 9] = { 1, 1, 0xF6, 0xFF, 0, 0xE8, 0x03, 0, 0, 0x1E, 0, 0x46, 0 };   /* on, 1 band, -1.0 dB */
    CHECK(settings_put_key(&s, SET_K_EQ, eq, sizeof eq, 800000) == 0 && s.v.eq_n == 1 && s.v.eq[0].f0 == 1000u &&
          s.v.eq[0].gain_db10 == 30 && s.v.eq_preamp_db10 == -10);
    CHECK(settings_get_key(&s, SET_K_EQ, kb, sizeof kb) == (int)sizeof eq && memcmp(kb, eq, sizeof eq) == 0);
    eq[9] = 0xFF; eq[10] = 0x7F;                 /* +3276.7 dB: refused */
    CHECK(settings_put_key(&s, SET_K_EQ, eq, sizeof eq, 800000) == SET_EINVAL && s.v.eq[0].gain_db10 == 30);
    CHECK(settings_poll(&s, 900000, 0) == 1);
    reopen();
    CHECK(s.v.vol_level == 20 && s.v.vol_limit == 55 && s.v.eq_n == 1 && s.v.eq[0].gain_db10 == 30 && s.v.batt_pct == 1 && s.v.text_size == 1);

    /* the volume from before the levels: the same loudness, for every value it could have */
    for (uint32_t db = 20; db <= 80; db++) {
        uint8_t d = (uint8_t)db;
        CHECK(cfg_del(&st, SET_K_VOL_LEVEL) == CFG_OK && cfg_del(&st, SET_K_VOL_LIMIT) == CFG_OK);
        CHECK(cfg_set(&st, SET_K_VOLUME_DB, &d, 1) == CFG_OK);
        settings_load(&s, &st);
        CHECK(s.fixed == 0 && s.v.vol_limit == 81 && s.v.vol_level >= 1 && pl_vol_hdb(s.v.vol_level) == 2 * db);
        settings_changed(&s, 0);
        CHECK(settings_flush(&s, 0) == CFG_OK && cfg_get(&st, SET_K_VOLUME_DB, kb, sizeof kb) == CFG_ENOENT &&
              cfg_get(&st, SET_K_VOL_LEVEL, kb, sizeof kb) == 1 && kb[0] == s.v.vol_level);
    }
    {
        uint8_t lv = 90, db = 30, no = 99;
        CHECK(cfg_set(&st, SET_K_VOL_LEVEL, &lv, 1) == CFG_OK && cfg_set(&st, SET_K_VOLUME_DB, &db, 1) == CFG_OK);
        settings_load(&s, &st);                  /* a level is stored: the old value is not looked at; above the limit */
        CHECK(s.fixed == 0 && s.v.vol_level == 81 && s.v.vol_limit == 81);
        CHECK(cfg_set(&st, SET_K_VOL_LIMIT, &no, 1) == CFG_OK);
        settings_load(&s, &st);
        CHECK(s.v.vol_level == 90 && s.v.vol_limit == 99);
        no = 0;                                  /* an invalid limit: the default one, not the loudest */
        CHECK(cfg_set(&st, SET_K_VOL_LIMIT, &no, 1) == CFG_OK);
        settings_load(&s, &st);
        CHECK(s.fixed == 1 && s.v.vol_level == 81 && s.v.vol_limit == 81);
        no = 99;                                 /* neither the level nor the old value is valid */
        CHECK(cfg_del(&st, SET_K_VOL_LEVEL) == CFG_OK && cfg_set(&st, SET_K_VOLUME_DB, &no, 1) == CFG_OK &&
              cfg_del(&st, SET_K_VOL_LIMIT) == CFG_OK);
        settings_load(&s, &st);
        CHECK(s.fixed == 1 && s.v.vol_level == 41);
        settings_changed(&s, 0);
        CHECK(settings_flush(&s, 0) == CFG_OK);
        reopen();
        CHECK(s.fixed == 0);
    }
    /* the levels: louder with each step, by 0.5 or 1 dB; the ends and the default limit */
    for (uint32_t l = 1; l < PL_VOL_MAX; l++) {
        uint32_t d = pl_vol_hdb(l) - pl_vol_hdb(l + 1);
        CHECK(d == 1 || d == 2);
    }
    CHECK(pl_vol_hdb(0) == PL_VOL_SILENT && pl_vol_hdb(1) == 160 && pl_vol_hdb(41) == 80 && pl_vol_hdb(100) == 2 &&
          pl_vol_hdb(255) == 2 && pl_vol_hdb(SET_VOL_LIMIT_DEF) == 40);
    CHECK(SET_VOL_MAX == PL_VOL_MAX && SET_VOL_LIMIT_DEF == PL_VOL_LIMIT_DEF && SETK_VOL_LEVEL == SET_K_VOL_LEVEL &&
          SETK_VOL_LIMIT == SET_K_VOL_LIMIT && SETK_VOL_SHOW == SET_K_VOL_SHOW &&
          SETK_COVER == SET_K_COVER && SETK_REPEAT == SET_K_REPEAT &&
          SETK_BT_AUTO == SET_K_BT_AUTO);
    {                                            /* Bluetooth by itself: on unless it was switched off */
        struct set_values d;
        uint8_t off = 0, two = 2;
        settings_defaults(&d);
        CHECK(d.bt_auto == 1 && s.v.bt_auto == 1);
        CHECK(settings_put_key(&s, SET_K_BT_AUTO, &two, 1, 1000) == SET_EINVAL && s.v.bt_auto == 1);
        CHECK(!settings_put_key(&s, SET_K_BT_AUTO, &off, 1, 1000) && s.v.bt_auto == 0);
        s.v.bt_auto = 1;
    }
    /* Repeat: apps read it, only the player moves it; one that isn't known counts as the list */
    uint8_t rk = 1, none = 3;
    CHECK(settings_get_key(&s, SET_K_REPEAT, kb, sizeof kb) == 1 && kb[0] == s.v.repeat);
    CHECK(settings_put_key(&s, SET_K_REPEAT, &rk, 1, 900000) == SET_EKEY);
    CHECK(cfg_set(&st, SET_K_REPEAT, &rk, 1) == CFG_OK);
    settings_load(&s, &st);
    CHECK(s.v.repeat == PL_REPEAT_SONG);
    CHECK(cfg_set(&st, SET_K_REPEAT, &none, 1) == CFG_OK);
    settings_load(&s, &st);
    CHECK(s.v.repeat == PL_REPEAT_LIST && s.fixed >= 1u);
    CHECK(PL_REPEAT_LIST == 0 && PL_REPEAT_SONG == 1 && PL_REPEAT_OFF == 2);

    /* key actions with the screen off */
    {
        struct set_values v = { 0 };
        uint8_t d = 0;
        CHECK(settings_key_off(&v, &d, 4, 1) == 4 && settings_key_off(&v, &d, 4, 2) == 0 &&     /* no map: at once */
              settings_key_off(&v, &d, 4, 5) == 0 && d == 0);
        static const uint8_t m[4][2] = { { 8, 17 }, { 4, 16 }, { 19, 20 }, { 24, 21 } };
        v.nkeymap = 4;
        for (int i = 0; i < 4; i++) { v.keymap[i][0] = m[i][0]; v.keymap[i][1] = m[i][1]; }
        CHECK(settings_key_off(&v, &d, 4, 1) == 0 && settings_key_off(&v, &d, 4, 4) == 0);      /* "nothing" */
        CHECK(settings_key_off(&v, &d, 3, 1) == 0 && settings_key_off(&v, &d, 3, 4) == 3);      /* short: on release */
        CHECK(settings_key_off(&v, &d, 3, 1) == 0 && settings_key_off(&v, &d, 3, 2) == 20 &&    /* long: once */
              settings_key_off(&v, &d, 3, 3) == 0 && settings_key_off(&v, &d, 3, 5) == 0);
        CHECK(settings_key_off(&v, &d, 8, 1) == 0 && settings_key_off(&v, &d, 8, 4) == 17);     /* both changed */
        CHECK(settings_key_off(&v, &d, 8, 1) == 0 && settings_key_off(&v, &d, 8, 2) == 21 &&
              settings_key_off(&v, &d, 8, 5) == 0);
        CHECK(settings_key_off(&v, &d, 3, 2) == 0 && settings_key_off(&v, &d, 3, 4) == 0);      /* down with the screen on */
        CHECK(settings_key_off(&v, &d, 0, 1) == 0 && settings_key_off(&v, &d, 9, 1) == 0);
        CHECK(settings_keys_set(&v) == ((1u << 8) | (1u << 3)));       /* (4 has "nothing") */
        v.keymap[0][0] = 5; v.keymap[0][1] = 3;                         /* a menu's action: nothing, and no pass */
        v.keymap[1][0] = 7; v.keymap[1][1] = 8;
        CHECK(settings_key_off(&v, &d, 5, 1) == 0 && settings_key_off(&v, &d, 7, 1) == 8 &&
              settings_keys_set(&v) == ((1u << 8) | (1u << 3) | (1u << 7)));
    }
    {
        struct set_values v = { 0 };
        CHECK(settings_keys_set(&v) == 0);
    }

    /* a read-only store: nothing tried */
    st.rdonly = 1;
    w0 = nwrites;
    s.v.vol_level = 34; settings_changed(&s, 600000);
    CHECK(settings_poll(&s, 700000, 0) == 0 && settings_flush(&s, 700000) == CFG_ERDONLY && nwrites == w0);

    printf("%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
