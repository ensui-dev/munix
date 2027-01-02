/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for services/res (driven by tools/tests/test_res_host.py): a disk file holding a firmware slot at a
 * sector offset, as on the internal flash.
 *   test_res DISK SLOT_LBA NAME...    per name: "NAME SIZE CRC32" of the loaded bytes, or "NAME ERR"; first line
 *                                     "open RESULT COUNT"
 *   NAME = "piece:N:NAME"             piece_load with N entries wanted: "NAME SIZE ENTRY..." or "NAME none"; also with too little
 *                                     room, and where it may not lie: "WRONG" if that gives one
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/piece.h"

static FILE *disk;
static unsigned reads, sectors;
static int rd(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    reads++;
    sectors += n;
    if (fseek(disk, (long)lba * 512L, SEEK_SET)) return -1;
    return fread(dst, 512, n, disk) == n ? 0 : -1;
}

static uint32_t crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & -(c & 1u));
    }
    return ~c;
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    disk = fopen(argv[1], "rb");
    if (!disk) return 2;
    static uint8_t sect[512];
    struct res_store s;
    int r = res_open(&s, rd, 0, (uint32_t)strtoul(argv[2], 0, 0), sect);
    printf("open %d %u\n", r, r ? 0u : s.count);
    for (int i = 3; i < argc; i++) {
        if (!strncmp(argv[i], "piece:", 6)) {
            static _Alignas(8) uint8_t room[4096];
            const char *name = strchr(argv[i] + 6, ':') + 1;
            uint32_t n = (uint32_t)atoi(argv[i] + 6);
            const struct piece *p = piece_load(&s, name, room + 4, sizeof room - 8u, n);
            if (p || piece_load(&s, name, room, 504, n)) { printf("WRONG\n"); continue; }
            p = piece_load(&s, name, room, sizeof room, n);
            if (!p) { printf("%s none\n", name); continue; }
            printf("%s %u", name, p->bytes);
            for (uint32_t k = 0; k < n; k++) printf(" %u", (unsigned)(PIECE_FN(p, k, uintptr_t) - (uintptr_t)p));
            if (piece_load(&s, name, room, ((p->bytes + 511u) & ~511u) - 8u, n)) printf(" WRONG");
            printf("\n");
            continue;
        }
        struct res_blob b;
        int e = r ? r : res_find(&s, argv[i], &b, sect);
        if (e) { printf("%s %d\n", argv[i], e); continue; }
        uint32_t max = (b.size + 511u) & ~511u;
        uint8_t *buf = malloc(max ? max : 1u);
        int32_t got = res_load(&s, &b, buf, max);
        int32_t small = b.size ? res_load(&s, &b, buf, max - 1u) : 0;
        if (got < 0) { printf("%s %d\n", argv[i], got); free(buf); continue; }
        uint32_t c = crc32(buf, (uint32_t)got);
        int v = res_verify(&b, buf), bad = 0;    /* the blob's own CRC-32: right, then with one bit changed */
        if (b.size) { buf[b.size / 2u] ^= 0x10u; bad = res_verify(&b, buf); }
        printf("%s %d %08x %d %d %d\n", argv[i], got, c, small, v, bad);
        free(buf);
    }
    printf("reads %u sectors %u\n", reads, sectors);
    return 0;
}
