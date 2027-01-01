/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/cfgstore on the host (tools/tests/test_cfgstore_host.py): first boot, commit and reopen, ring wrap,
 * a power cut at every byte of a commit (the rest of the slot left old or filled with junk), unknown keys kept,
 * a newer format left alone, a slot that reads back wrong, read errors at open, full images, unchanged values.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/cfgstore.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

#define DISK_SECT 256u
#define BASE      100u
struct disk {
    uint8_t d[DISK_SECT * 512u];
    long cut_at;            /* bytes of the next write that land before the power goes (-1 = no cut) */
    int junk;               /* after a cut: the rest of the written range is junk instead of old data */
    int ecc;                /* after a cut: the sector in progress reads as an error until written again */
    int dead;               /* power gone: every call fails */
    uint32_t bad_lba;       /* writes to this sector land with one bit flipped (0 = none) */
    uint32_t read_err_lba;  /* reads of this sector fail (0 = none) */
    uint32_t writes, write_lba[64];
};

static int d_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    struct disk *k = ctx;
    if (k->dead || lba + n > DISK_SECT)
        return -1;
    if (k->read_err_lba && k->read_err_lba >= lba && k->read_err_lba < lba + n)
        return -1;
    memcpy(buf, k->d + lba * 512u, n * 512u);
    return 0;
}

static int d_write(void *ctx, uint32_t lba, uint32_t n, const void *buf)
{
    struct disk *k = ctx;
    if (k->dead || lba + n > DISK_SECT)
        return -1;
    if (k->writes < 64)
        k->write_lba[k->writes] = lba;
    k->writes++;
    uint32_t len = n * 512u;
    if (k->read_err_lba >= lba && k->read_err_lba < lba + n && k->cut_at < 0)
        k->read_err_lba = 0;                     /* a completed write makes an unreadable sector readable again */
    if (k->cut_at >= 0) {
        uint32_t c = (uint32_t)k->cut_at < len ? (uint32_t)k->cut_at : len;
        memcpy(k->d + lba * 512u, buf, c);
        if (k->junk)
            for (uint32_t i = c; i < len; i++)
                k->d[lba * 512u + i] = (uint8_t)rand();
        if (k->ecc)                              /* the FTL reports the torn sector as uncorrectable */
            k->read_err_lba = lba + c / 512u < lba + n ? lba + c / 512u : lba + n - 1u;
        k->dead = 1;
        return -1;
    }
    memcpy(k->d + lba * 512u, buf, len);
    if (k->bad_lba >= lba && k->bad_lba < lba + n)
        k->d[k->bad_lba * 512u + 20] ^= 0x10;
    return 0;
}

static struct cfg_store st;
static struct disk dk;
static const struct cfg_io io = { &dk, d_read, d_write };

static void disk_reset(void)
{
    memset(&dk, 0, sizeof dk);
    dk.cut_at = -1;
}

int main(void)
{
    srand(1);
    /* first boot on an erased (0xFF) and a zeroed region */
    disk_reset();
    memset(dk.d, 0xFF, sizeof dk.d);
    CHECK(cfg_open(&st, &io, BASE, 8, 2) == CFG_FRESH && st.len == 0 && !st.rdonly);
    disk_reset();
    CHECK(cfg_open(&st, &io, BASE, 8, 2) == CFG_FRESH);
    CHECK(cfg_get(&st, 1, NULL, 0) == CFG_ENOENT && cfg_get_u32(&st, 1, 77) == 77);
    CHECK(cfg_commit(&st) == CFG_OK && dk.writes == 0);           /* nothing to write */

    /* set, commit, reopen */
    CHECK(cfg_set_u32(&st, 1, 42) == CFG_OK && st.dirty);
    CHECK(cfg_set(&st, 2, "dark", 4) == CFG_OK);
    CHECK(cfg_commit(&st) == CFG_OK && !st.dirty && st.seq == 1 && dk.writes == 1 && dk.write_lba[0] == BASE);
    CHECK(cfg_open(&st, &io, BASE, 8, 2) == CFG_OK && st.seq == 1 && st.next == 1);
    char v[8] = { 0 };
    CHECK(cfg_get_u32(&st, 1, 0) == 42 && cfg_get(&st, 2, v, sizeof v) == 4 && memcmp(v, "dark", 4) == 0);
    /* an unchanged value doesn't dirty the store; a changed length replaces it */
    CHECK(cfg_set_u32(&st, 1, 42) == CFG_OK && !st.dirty);
    CHECK(cfg_set(&st, 2, "light", 5) == CFG_OK && st.dirty && cfg_get(&st, 2, v, sizeof v) == 5);
    CHECK(cfg_get_u32(&st, 2, 9) == 9);                            /* wrong size: the default */
    CHECK(cfg_del(&st, 2) == CFG_OK && cfg_get(&st, 2, NULL, 0) == CFG_ENOENT && cfg_del(&st, 2) == CFG_ENOENT);
    CHECK(cfg_set(&st, 0, "x", 1) == CFG_EPARAM);

    /* ring wrap: 50 commits over 8 slots, the last wins at every reopen */
    for (uint32_t i = 0; i < 50; i++) {
        CHECK(cfg_set_u32(&st, 1, 1000 + i) == CFG_OK && cfg_commit(&st) == CFG_OK);
        CHECK(cfg_open(&st, &io, BASE, 8, 2) == CFG_OK && cfg_get_u32(&st, 1, 0) == 1000 + i);
    }
    /* writes stay inside the 16 sectors of the ring */
    for (uint32_t i = 0; i < DISK_SECT; i++)
        if (i < BASE || i >= BASE + 16)
            for (uint32_t j = 0; j < 512; j++)
                if (dk.d[i * 512 + j]) { CHECK(!"write outside the ring"); i = DISK_SECT; break; }

    /* unknown keys survive: an image from a "newer firmware" with key 0x7001 */
    CHECK(cfg_set(&st, 0x7001, "future", 6) == CFG_OK && cfg_commit(&st) == CFG_OK);
    CHECK(cfg_open(&st, &io, BASE, 8, 2) == CFG_OK);
    CHECK(cfg_set_u32(&st, 1, 5) == CFG_OK && cfg_commit(&st) == CFG_OK);
    CHECK(cfg_open(&st, &io, BASE, 8, 2) == CFG_OK && cfg_get(&st, 0x7001, v, sizeof v) == 6 &&
          memcmp(v, "future", 6) == 0 && cfg_get_u32(&st, 1, 0) == 5);

    /* a power cut at every byte of a two-sector commit, the rest old or junk: reopen gives the old or the new
       image, never anything else, and the next commit works */
    for (int junk = 0; junk < 2; junk++)
        for (long cut = 0; cut <= 1024; cut++) {
            disk_reset();
            CHECK(cfg_open(&st, &io, BASE, 4, 2) == CFG_FRESH);
            for (uint32_t i = 0; i < 5; i++)                       /* fill the ring once and a bit */
                CHECK(cfg_set_u32(&st, 1, i) == CFG_OK && cfg_set(&st, 3, "abcdefgh", (uint16_t)(1 + i)) == 0 &&
                      cfg_commit(&st) == CFG_OK);
            CHECK(cfg_set_u32(&st, 1, 99) == CFG_OK);
            long need = CFG_HDR + st.len;                         /* header + entries: the CRC's span */
            dk.cut_at = cut;
            dk.junk = junk;
            int r = cfg_commit(&st);
            dk.cut_at = -1;
            dk.dead = 0;                                           /* power back: reboot */
            CHECK(r != CFG_OK);
            int o = cfg_open(&st, &io, BASE, 4, 2);
            uint32_t got = cfg_get_u32(&st, 1, 12345);
            CHECK(o == CFG_OK && (got == 4 || got == 99));
            if (got == 4)
                CHECK(cfg_get(&st, 3, v, sizeof v) == 5);
            /* cut inside the CRC's span with junk after it: must be refused (with old bytes after the cut, the
               slot may already equal the new one, which is then correct) */
            if (got == 99 && cut < need && junk)
                CHECK(!"torn slot accepted");
            if (got == 4 && cut >= need)                           /* complete before the cut: must count */
                CHECK(!"complete slot lost");
            CHECK(cfg_set_u32(&st, 1, 7) == CFG_OK && cfg_commit(&st) == CFG_OK);
            CHECK(cfg_open(&st, &io, BASE, 4, 2) == CFG_OK && cfg_get_u32(&st, 1, 0) == 7);
        }

    /* a newer format version is kept and never overwritten */
    disk_reset();
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_FRESH);
    CHECK(cfg_set_u32(&st, 1, 1) == CFG_OK && cfg_commit(&st) == CFG_OK);
    {
        uint8_t *b = dk.d + (BASE + 1) * 512u;                     /* slot 1: version 2, seq 9 */
        memset(b, 0, 512);
        memcpy(b, "MXST", 4);
        b[4] = 2; b[6] = 3; b[8] = 9;
        b[16] = 1; b[17] = 2; b[18] = 3;
        uint32_t crc = cfg_crc32(b, 12, 0);
        crc = cfg_crc32(b + 16, 3, crc);
        b[12] = (uint8_t)crc; b[13] = (uint8_t)(crc >> 8); b[14] = (uint8_t)(crc >> 16); b[15] = (uint8_t)(crc >> 24);
    }
    uint32_t w0 = dk.writes;
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_ERDONLY && st.rdonly && st.len == 0);
    CHECK(cfg_set_u32(&st, 1, 2) == CFG_OK && cfg_commit(&st) == CFG_ERDONLY && dk.writes == w0);

    /* a sequence no store reaches: the slot doesn't count, whatever its CRC says, and saving goes on */
    static const uint32_t far[3] = { 0x80000000u, 0xFFFFFFFFu, 0x7FFFFFFFu };
    for (unsigned i = 0; i < 3u; i++) {
        disk_reset();
        CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_FRESH);
        CHECK(cfg_set_u32(&st, 1, 5) == CFG_OK && cfg_commit(&st) == CFG_OK);
        uint8_t *b = dk.d + (BASE + 1) * 512u;
        memset(b, 0, 512);
        memcpy(b, "MXST", 4);
        b[4] = 1;
        for (unsigned k = 0; k < 4u; k++) b[8 + k] = (uint8_t)(far[i] >> 8 * k);
        uint32_t crc = cfg_crc32(b + 16, 0, cfg_crc32(b, 12, 0));
        for (unsigned k = 0; k < 4u; k++) b[12 + k] = (uint8_t)(crc >> 8 * k);
        CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_OK);
        if (i == 2u) { CHECK(st.seq == far[2] && st.len == 0); continue; }      /* the last one that counts */
        CHECK(st.seq == 1 && cfg_get_u32(&st, 1, 0) == 5);
        CHECK(cfg_set_u32(&st, 1, 6) == CFG_OK && cfg_commit(&st) == CFG_OK);
        CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_OK && cfg_get_u32(&st, 1, 0) == 6);
    }

    /* a slot that reads back wrong is skipped; the last good slot is never the target (two slots) */
    disk_reset();
    CHECK(cfg_open(&st, &io, BASE, 2, 1) == CFG_FRESH);
    CHECK(cfg_set_u32(&st, 1, 10) == CFG_OK && cfg_commit(&st) == CFG_OK && st.good == 0);
    dk.bad_lba = BASE + 1;
    CHECK(cfg_set_u32(&st, 1, 11) == CFG_OK && cfg_commit(&st) == CFG_EVERIFY && st.verify_retries == 1);
    CHECK(cfg_set_u32(&st, 1, 12) == CFG_OK && cfg_commit(&st) == CFG_EVERIFY);
    for (uint32_t i = 0; i < dk.writes && i < 64; i++)
        CHECK(i == 0 || dk.write_lba[i] == BASE + 1);
    CHECK(cfg_open(&st, &io, BASE, 2, 1) == CFG_OK && cfg_get_u32(&st, 1, 0) == 10);
    /* with more slots the commit moves on and succeeds */
    disk_reset();
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_FRESH);
    CHECK(cfg_set_u32(&st, 1, 20) == CFG_OK && cfg_commit(&st) == CFG_OK);
    dk.bad_lba = BASE + 1;
    CHECK(cfg_set_u32(&st, 1, 21) == CFG_OK && cfg_commit(&st) == CFG_OK && st.good == 2 && st.verify_retries == 1);
    dk.bad_lba = 0;
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_OK && cfg_get_u32(&st, 1, 0) == 21 && st.skipped_bad == 1);

    /* an unreadable slot is skipped like a torn one; the sequence jumps past anything it could hold */
    disk_reset();
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_FRESH);
    CHECK(cfg_set_u32(&st, 1, 30) == CFG_OK && cfg_commit(&st) == CFG_OK);
    dk.read_err_lba = BASE + 2;
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_OK && !st.rdonly && st.unreadable == 1 && cfg_get_u32(&st, 1, 0) == 30);
    CHECK(st.seq == 1 + CFG_SEQ_JUMP(4));
    CHECK(cfg_set_u32(&st, 1, 31) == CFG_OK && cfg_commit(&st) == CFG_OK);
    CHECK(cfg_set_u32(&st, 1, 32) == CFG_OK && cfg_commit(&st) == CFG_OK && dk.read_err_lba == 0);  /* rewritten */
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_OK && st.unreadable == 0 && cfg_get_u32(&st, 1, 0) == 32);
    /* the first slot unreadable on an otherwise empty store: fresh, writable */
    disk_reset();
    dk.read_err_lba = BASE;
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_FRESH && !st.rdonly && st.seq == CFG_SEQ_JUMP(4));
    CHECK(cfg_set_u32(&st, 1, 33) == CFG_OK && cfg_commit(&st) == CFG_OK && dk.read_err_lba == 0);
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_OK && cfg_get_u32(&st, 1, 0) == 33);
    /* nothing readable at all (a driver or card failure): read-only */
    disk_reset();
    dk.dead = 1;
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_EIO && st.rdonly && st.len == 0);
    CHECK(cfg_set_u32(&st, 1, 34) == CFG_OK && cfg_commit(&st) == CFG_ERDONLY);
    dk.dead = 0;
    CHECK(cfg_open(&st, &io, BASE, 1, 1) == CFG_EPARAM);

    /* a power cut at every byte with the torn sector unreadable afterwards (ap30emu --power-cut-torn ecc):
       reopen gives the old or the new image, the store stays writable, and the sector is rewritten in time */
    for (long cut = 0; cut <= 1024; cut++) {
        disk_reset();
        CHECK(cfg_open(&st, &io, BASE, 4, 2) == CFG_FRESH);
        for (uint32_t i = 0; i < 5; i++)
            CHECK(cfg_set_u32(&st, 1, i) == CFG_OK && cfg_commit(&st) == CFG_OK);
        CHECK(cfg_set_u32(&st, 1, 99) == CFG_OK);
        dk.cut_at = cut;
        dk.ecc = 1;
        (void)cfg_commit(&st);
        dk.cut_at = -1;
        dk.dead = 0;
        int o = cfg_open(&st, &io, BASE, 4, 2);
        uint32_t got = cfg_get_u32(&st, 1, 12345);
        CHECK(o == CFG_OK && !st.rdonly && (got == 4 || got == 99));
        for (uint32_t i = 0; i < 4; i++)                       /* a full lap rewrites every slot */
            CHECK(cfg_set_u32(&st, 1, 200 + i) == CFG_OK && cfg_commit(&st) == CFG_OK);
        CHECK(dk.read_err_lba == 0);
        CHECK(cfg_open(&st, &io, BASE, 4, 2) == CFG_OK && st.unreadable == 0 && cfg_get_u32(&st, 1, 0) == 203);
    }

    /* full image: one sector holds 496 bytes of entries */
    disk_reset();
    CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_FRESH);
    static uint8_t big[600];
    CHECK(cfg_set(&st, 5, big, 492) == CFG_OK && st.len == 496);
    CHECK(cfg_set(&st, 6, NULL, 0) == CFG_ENOSPC);
    CHECK(cfg_set(&st, 5, big, 493) == CFG_ENOSPC && cfg_get(&st, 5, NULL, 0) == 492);
    CHECK(cfg_commit(&st) == CFG_OK && cfg_open(&st, &io, BASE, 4, 1) == CFG_OK && cfg_get(&st, 5, NULL, 0) == 492);
    CHECK(cfg_open(&st, &io, BASE, 4, 5) == CFG_EPARAM && cfg_open(&st, &io, BASE, 4, 0) == CFG_EPARAM);

    /* a stored image that holds a key twice (the store writes none): a change and a removal take out both */
    for (int del = 0; del < 2; del++) {
        disk_reset();
        CHECK(cfg_open(&st, &io, BASE, 4, 1) == CFG_FRESH);
        CHECK(cfg_set_u32(&st, 1, 10) == CFG_OK && cfg_set_u32(&st, 8, 80) == CFG_OK && cfg_set_u32(&st, 9, 11) == CFG_OK);
        for (uint32_t o = 0; o < st.len; o += 8) if (st.image[o] == 9) st.image[o] = 1;      /* key 9 becomes a second 1 */
        CHECK(cfg_commit(&st) == CFG_OK && cfg_open(&st, &io, BASE, 4, 1) == CFG_OK && st.len == 24);
        CHECK(cfg_get_u32(&st, 1, 0) == 10);
        CHECK((del ? cfg_del(&st, 1) : cfg_set_u32(&st, 1, 12)) == CFG_OK);
        CHECK(cfg_commit(&st) == CFG_OK && cfg_open(&st, &io, BASE, 4, 1) == CFG_OK);
        CHECK(cfg_get_u32(&st, 1, 0) == (del ? 0u : 12u) && cfg_get_u32(&st, 8, 0) == 80 && st.len == (del ? 8 : 16));
    }

    /* CRC-32 check value */
    CHECK(cfg_crc32("123456789", 9, 0) == 0xCBF43926u);

    printf("%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
