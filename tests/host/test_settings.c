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
    CHECK(s.v.volume == 40 && s.v.theme == 0 && s.v.wheel == 0 && s.v.screen_off_s == 30 && s.fixed == 0);
    CHECK(s.v.np_layout == 0 && s.v.density == 1 && s.v.accent == 0);
    CHECK(settings_poll(&s, 100000, 0) == 0 && nwrites == 0);
    CHECK(settings_flush(&s, 100000) == CFG_OK && nwrites == 0);

    /* every field round trip */
    s.v.volume = 55; s.v.theme = 1; s.v.wheel = 1; s.v.backlight = 80; s.v.screen_off_s = 0;
    s.v.np_layout = 1; s.v.density = 2; s.v.accent = 5; s.v.font = 1; s.v.batt_pct = 1; s.v.text_size = 1;
    memcpy(s.v.theme_file, "Amber", 6);
    s.v.nkeymap = 1; s.v.keymap[0][0] = 8; s.v.keymap[0][1] = 6;
    s.v.eq_on = 1; s.v.eq_n = 2; s.v.eq_preamp_db10 = -35;
    s.v.eq[0] = (struct set_band){ 1, 80, 40, 71 };
    s.v.eq[1] = (struct set_band){ 0, 3000, -25, 140 };
    settings_changed(&s, 1000);
    settings_resume(&s, 1000, 1, 0x1111, 0x2222, 44100, 1, 0);
    CHECK(settings_flush(&s, 1000) == CFG_OK && nwrites == 1);
    reopen();
    CHECK(s.v.volume == 55 && s.v.theme == 1 && s.v.wheel == 1 && s.v.backlight == 80 && s.v.screen_off_s == 0);
    CHECK(s.v.nkeymap == 1 && s.v.keymap[0][0] == 8 && s.v.keymap[0][1] == 6);
    CHECK(s.v.np_layout == 1 && s.v.density == 2 && s.v.accent == 5 && s.v.font == 1 && s.v.batt_pct == 1 &&
          s.v.text_size == 1 && !strcmp(s.v.theme_file, "Amber"));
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
    uint8_t bad = 99;
    CHECK(cfg_set(&st, SET_K_VOLUME, &bad, 1) == CFG_OK);            /* > 80 */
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
    CHECK(s.fixed == 5 && s.v.volume == 40 && s.v.theme == 0 && s.v.eq_on == 0 && s.v.eq_n == 0 && s.v.nkeymap == 0);
    CHECK(s.v.accent == 0 && s.v.density == 2);
    CHECK(s.v.wheel == 1 && s.v.backlight == 80 && s.v.res_name == 0x2222);  /* the valid ones kept */
    settings_changed(&s, 0);
    CHECK(settings_flush(&s, 0) == CFG_OK);
    reopen();
    CHECK(s.fixed == 0 && cfg_get_u32(&st, 0x0003, 0) == 1234);

    /* quiet time: twenty wheel steps 200 ms apart are one write, 3 s after the last */
    uint32_t w0 = nwrites, t = 10000;
    for (int i = 0; i < 20; i++, t += 200) {
        s.v.volume = (uint8_t)(30 + i);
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

    /* nothing during a transition; it waits and goes after */
    s.v.wheel = 0; settings_changed(&s, 40000);
    CHECK(settings_poll(&s, 44000, 1) == 0 && settings_poll(&s, 44100, 0) == 1);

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
    s.v.volume = 33; settings_changed(&s, 500000);
    settings_resume(&s, 500000, 1, 1, 3, 7, 1, 0);
    CHECK(settings_flush(&s, 500001) == CFG_OK);
    reopen();
    CHECK(s.v.volume == 33 && s.v.res_name == 3 && s.v.res_frame == 7);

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
    CHECK(settings_get_key(&s, SET_K_VOLUME, kb, sizeof kb) == 1 && kb[0] == 33);
    CHECK(settings_get_key(&s, SET_K_SCREEN_OFF, kb, 1) == SET_ESIZE);
    CHECK(settings_get_key(&s, 0x0999, kb, sizeof kb) == SET_EKEY);
    uint8_t v8 = 55;
    CHECK(settings_put_key(&s, SET_K_VOLUME, &v8, 1, 800000) == 0 && s.v.volume == 55 && s.user_dirty);
    v8 = 200;                                    /* out of range: refused, unchanged */
    CHECK(settings_put_key(&s, SET_K_VOLUME, &v8, 1, 800000) == SET_EINVAL && s.v.volume == 55);
    CHECK(settings_put_key(&s, SET_K_VOLUME, kb, 2, 800000) == SET_EINVAL);
    v8 = 1;                                      /* the UI's on / off keys: 0-1 */
    CHECK(settings_put_key(&s, SET_K_BATT_PCT, &v8, 1, 800000) == 0 && s.v.batt_pct == 1);
    CHECK(settings_put_key(&s, SET_K_TEXT_SIZE, &v8, 1, 800000) == 0 && s.v.text_size == 1);
    v8 = 2;
    CHECK(settings_put_key(&s, SET_K_BATT_PCT, &v8, 1, 800000) == SET_EINVAL && s.v.batt_pct == 1);
    CHECK(settings_put_key(&s, SET_K_TEXT_SIZE, &v8, 1, 800000) == SET_EINVAL && s.v.text_size == 1);
    CHECK(settings_get_key(&s, SET_K_TEXT_SIZE, kb, sizeof kb) == 1 && kb[0] == 1);
    CHECK(settings_put_key(&s, SET_K_RESUME, kb, 14, 800000) == SET_EKEY);   /* the player's */
    CHECK(settings_put_key(&s, SET_K_RES_PATH, kb, 1, 800000) == SET_EKEY);
    uint8_t eq[4 + 9] = { 1, 1, 0xF6, 0xFF, 0, 0xE8, 0x03, 0, 0, 0x1E, 0, 0x46, 0 };   /* on, 1 band, -1.0 dB */
    CHECK(settings_put_key(&s, SET_K_EQ, eq, sizeof eq, 800000) == 0 && s.v.eq_n == 1 && s.v.eq[0].f0 == 1000u &&
          s.v.eq[0].gain_db10 == 30 && s.v.eq_preamp_db10 == -10);
    CHECK(settings_get_key(&s, SET_K_EQ, kb, sizeof kb) == (int)sizeof eq && memcmp(kb, eq, sizeof eq) == 0);
    eq[9] = 0xFF; eq[10] = 0x7F;                 /* +3276.7 dB: refused */
    CHECK(settings_put_key(&s, SET_K_EQ, eq, sizeof eq, 800000) == SET_EINVAL && s.v.eq[0].gain_db10 == 30);
    CHECK(settings_poll(&s, 900000, 0) == 1);
    reopen();
    CHECK(s.v.volume == 55 && s.v.eq_n == 1 && s.v.eq[0].gain_db10 == 30 && s.v.batt_pct == 1 && s.v.text_size == 1);

    /* a read-only store: nothing tried */
    st.rdonly = 1;
    w0 = nwrites;
    s.v.volume = 34; settings_changed(&s, 600000);
    CHECK(settings_poll(&s, 700000, 0) == 0 && settings_flush(&s, 700000) == CFG_ERDONLY && nwrites == w0);

    printf("%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
