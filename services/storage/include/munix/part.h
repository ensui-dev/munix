/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Partition maps and the write guard (M6). MUNIX specs storage.md § Partition and flash map, § Brick rules,
 * § Interfaces (part).
 *
 * Internal flash ("int0", physical sectors): boot area 0..0x1FFF (never written), system zone from IDB sector 1
 * (FW1 + FW2), part 1 = 200 MiB config, part 2 = the user volume up to the end. The system-zone value is
 * validated first (brick rule 5): it must come from a valid IDB copy and be the measured 60 MiB; otherwise the
 * map is invalid and every write is refused.
 * microSD ("sd0"): MBR partition 1 (FAT32 / exFAT types) or a superfloppy volume at sector 0.
 * Pure functions: host-tested (tools/tests/test_storage_host.py).
 */
#ifndef MUNIX_PART_H
#define MUNIX_PART_H

#include <stdint.h>

#define PART_BOOT_END      0x2000u               /* physical 0..0x1FFF: IDB area, never written */
#define PART_ZONE_MIB      60u                   /* measured system zone (FW1 + FW2) */
#define PART_CFG_MIB       200u                  /* part 1, constant in the stock firmware */
#define PART_IDB_MAGIC     0xFCDC8C3Bu           /* IDB sector 0, word 0, as stored */

struct part_int0 {
    int valid;
    const char *why;                             /* reason when invalid */
    uint32_t zone_mib;
    uint32_t fw1, fw2, sys_end;                  /* physical: fw1 = 0x2000, fw2 = fw1 + zone / 2 */
    uint32_t cfg, cfg_end;                       /* part 1 */
    uint32_t user, user_end;                     /* part 2, end = card size */
};

/* idb0 / idb1: sectors 0 and 1 of an IDB copy (physical 64 + 1024 i), card_sectors from the CSD */
int part_map_int0(struct part_int0 *m, const uint8_t idb0[512], const uint8_t idb1[512], uint32_t card_sectors);

#define PART_DENY    0
#define PART_ALLOW   1
/* may physical sectors lba .. lba + n - 1 of int0 be written? update = the caller holds the update capability */
int part_write_allowed(const struct part_int0 *m, uint32_t lba, uint32_t n, int update);

/* MUNIX's own area: the last 1 MiB of part 1 (storage.md § Writes and the settings store). Empty in the factory
   backup; in ap30emu stock V1.8.3 / V1.7.8 write part 1 only up to 0x5441F with a 5,000-track library, and Aerogel D
   writes no internal sector [AP30, 2026-12-23]. */
#define PART_MUNIX_SECTORS   2048u
#define PART_CFG_SLOTS       32u                 /* settings ring at the area's start: 32 slots of 2 sectors */
#define PART_CFG_SLOT_SECT   2u
#define PART_THEME_SECTOR    64u                 /* after the ring: the copy of the chosen theme's file, 16 sectors */
static inline uint32_t part_munix_base(const struct part_int0 *m) { return m->cfg_end - PART_MUNIX_SECTORS; }
/* write stage 1 (D-017): only MUNIX's own area, and only through part_write_allowed */
int part_write_allowed_munix(const struct part_int0 *m, uint32_t lba, uint32_t n);

struct part_sd0 {
    int valid;
    uint8_t type;                                /* MBR type, or 0 for a superfloppy */
    uint32_t start, sectors;
};
/* write stage 1, MUNIX's own files: its area, or inside the volume um (part_map_sd0 of the user area's first sector) that lies
   in the user area, but never that volume's boot sector nor the partition table before it */
int part_write_allowed_files(const struct part_int0 *m, const struct part_sd0 *um, uint32_t lba, uint32_t n);

/* s0: sector 0 of the card (or of the user area) */
int part_map_sd0(struct part_sd0 *m, const uint8_t s0[512], uint32_t card_sectors);

#endif
