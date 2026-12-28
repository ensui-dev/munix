/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Partition maps and the write guard. See munix/part.h. */
#include <stdint.h>
#include "munix/part.h"

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

int part_map_int0(struct part_int0 *m, const uint8_t idb0[512], const uint8_t idb1[512], uint32_t card_sectors)
{
    *m = (struct part_int0){ 0 };
    if (le32(idb0) != PART_IDB_MAGIC) {
        m->why = "IDB MAGIC";
        return 0;
    }
    if (idb1[0x0A] != 'N' || idb1[0x0B] != 'A' || idb1[0x0C] != 'N' || idb1[0x0D] != 'O') {
        m->why = "IDB NANO";
        return 0;
    }
    m->zone_mib = le16(idb1 + 2);
    if (m->zone_mib != PART_ZONE_MIB) {          /* brick rule 5: never trust an unexpected zone */
        m->why = "ZONE SIZE";
        return 0;
    }
    m->fw1 = PART_BOOT_END;
    m->sys_end = PART_BOOT_END + m->zone_mib * 2048u;
    m->fw2 = PART_BOOT_END + m->zone_mib * 1024u;
    m->cfg = m->sys_end;
    m->cfg_end = m->cfg + PART_CFG_MIB * 2048u;
    m->user = m->cfg_end;
    m->user_end = card_sectors;
    if (card_sectors <= m->user + 2048u) {
        m->why = "CARD SIZE";
        return 0;
    }
    m->valid = 1;
    m->why = "OK";
    return 1;
}

int part_write_allowed(const struct part_int0 *m, uint32_t lba, uint32_t n, int update)
{
    if (!m->valid || !n)
        return PART_DENY;
    uint32_t end = lba + n;                      /* exclusive */
    if (end < lba || end > m->user_end)          /* wrap or beyond the card */
        return PART_DENY;
    if (lba < PART_BOOT_END)                     /* any overlap with the boot area */
        return PART_DENY;
    if (lba < m->sys_end && !update)             /* firmware slots: updater only */
        return PART_DENY;
    return PART_ALLOW;
}

int part_write_allowed_munix(const struct part_int0 *m, uint32_t lba, uint32_t n)
{
    if (part_write_allowed(m, lba, n, 0) != PART_ALLOW)
        return PART_DENY;
    uint32_t base = part_munix_base(m);
    if (lba < base || lba + n > m->cfg_end)
        return PART_DENY;
    return PART_ALLOW;
}

int part_write_allowed_files(const struct part_int0 *m, const struct part_sd0 *um, uint32_t lba, uint32_t n)
{
    if (part_write_allowed_munix(m, lba, n) == PART_ALLOW)
        return PART_ALLOW;
    if (part_write_allowed(m, lba, n, 0) != PART_ALLOW || !um->valid || m->user_end <= m->user ||
        um->start >= m->user_end - m->user || um->sectors > m->user_end - m->user - um->start)
        return PART_DENY;
    uint32_t first = m->user + um->start;        /* (the boot sector, which nothing here ever changes) */
    return lba > first && lba + n <= first + um->sectors ? PART_ALLOW : PART_DENY;
}

int part_map_sd0(struct part_sd0 *m, const uint8_t s0[512], uint32_t card_sectors)
{
    *m = (struct part_sd0){ 0 };
    if (s0[510] != 0x55u || s0[511] != 0xAAu)
        return 0;
    /* a volume boot record at sector 0 (superfloppy): "EXFAT   " or a FAT32 BPB with its "FAT32   " string */
    int vbr = (s0[3] == 'E' && s0[4] == 'X' && s0[5] == 'F' && s0[6] == 'A' && s0[7] == 'T') ||
              (s0[82] == 'F' && s0[83] == 'A' && s0[84] == 'T' && s0[85] == '3' && s0[86] == '2');
    if (vbr) {
        m->valid = 1;
        m->start = 0;
        m->sectors = card_sectors;
        return 1;
    }
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = s0 + 446 + 16 * i;
        uint8_t t = e[4];
        if (t != 0x07u && t != 0x0Bu && t != 0x0Cu && t != 0x0Eu && t != 0x06u)
            continue;
        uint32_t st = le32(e + 8), n = le32(e + 12);
        if (!st || !n || st >= card_sectors || n > card_sectors - st)
            continue;
        m->valid = 1;
        m->type = t;
        m->start = st;
        m->sectors = n;
        return 1;
    }
    return 0;
}
