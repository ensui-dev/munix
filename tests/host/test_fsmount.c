/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* fs_mount() over made boot sectors: a volume whose tables or files would lie outside it isn't one, however the numbers
   are chosen (sums that wrap too). Every read a mount makes stays within the volume. */
#include <stdio.h>
#include <string.h>
#include "munix/fs.h"

#define START 2048u
#define SECTORS 4000000u
static uint8_t boot[512];
static int bad, checks, out;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static int rd(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    if (lba < START || lba - START >= SECTORS || n > SECTORS - (lba - START)) { out++; return -1; }
    memset(b, 0, n * 512u);
    if (lba == START) memcpy(b, boot, 512);
    return 0;
}
static void p16(unsigned at, uint32_t v) { boot[at] = (uint8_t)v; boot[at + 1] = (uint8_t)(v >> 8); }
static void p32(unsigned at, uint32_t v) { p16(at, v); p16(at + 2, v >> 16); }
static void fat32(void)
{
    memset(boot, 0, sizeof boot);
    p16(11, 512); boot[13] = 8; p16(14, 32); boot[16] = 2;
    p32(32, SECTORS); p32(36, 3900); p32(44, 2);
    p16(510, 0xAA55);
}
static void exfat(void)
{
    memset(boot, 0, sizeof boot);
    memcpy(boot + 3, "EXFAT   ", 8);
    p32(80, 2048); p32(84, 4096); p32(88, 8192); p32(92, 60000); p32(96, 5);
    boot[108] = 9; boot[109] = 6; boot[110] = 1;
    p16(510, 0xAA55);
}
static int mount(void)
{
    static struct fs_vol v;
    memset(&v, 0, sizeof v);
    out = 0;
    int e = fs_mount(&v, rd, 0, START, SECTORS);
    CHECK(!out);
    if (!e) {
        CHECK(v.fat_lba >= START && v.fat_lba - START < SECTORS && v.fat_sectors <= SECTORS - (v.fat_lba - START));
        CHECK(v.data_lba >= START && (uint64_t)(v.data_lba - START) + (uint64_t)v.clusters * v.spc <= SECTORS);
    }
    return e;
}

int main(void)
{
    static const uint32_t odd[] = { 0, 1, 2, 511, 4095, 65535, 65536, SECTORS - 1, SECTORS, SECTORS + 1, 0x7FFFFFFFu, 0x80000000u, 0x80000010u,
                                    0u - START - 1u, 0u - START, 0u - START + 1u, 0xFFFFFFFEu, 0xFFFFFFFFu };
    const unsigned n = sizeof odd / sizeof *odd;
    fat32(); CHECK(mount() == FS_OK);
    exfat(); CHECK(mount() == FS_OK);
    /* a FAT that starts or ends outside, files outside, a product that wraps to little */
    exfat(); p32(80, SECTORS); CHECK(mount() == FS_EFORMAT);
    exfat(); p32(80, 0u - 1024u); CHECK(mount() == FS_EFORMAT);
    exfat(); p32(84, SECTORS); CHECK(mount() == FS_EFORMAT);
    exfat(); p32(88, 0u - 1024u); CHECK(mount() == FS_EFORMAT);
    fat32(); p32(36, 0x80000000u); CHECK(mount() == FS_EFORMAT);
    fat32(); p32(36, SECTORS); CHECK(mount() == FS_EFORMAT);
    /* and any two of the odd numbers together */
    for (unsigned i = 0; i < n; i++)
        for (unsigned j = 0; j < n; j++) {
            static const unsigned x[] = { 80, 84, 88, 92 };
            for (unsigned a = 0; a < 4; a++)
                for (unsigned b = a + 1; b < 4; b++) { exfat(); p32(x[a], odd[i]); p32(x[b], odd[j]); mount(); }
            fat32(); p32(36, odd[i]); p32(32, odd[j]); mount();
            fat32(); p32(36, odd[i]); p16(14, odd[j]); boot[16] = (uint8_t)(odd[j] >> 8); mount();
        }
    printf("%d checks, %d failures\n", checks, bad);
    return bad != 0;
}
