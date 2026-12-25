/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * CRC-32 (IEEE 802.3, reflected 0xEDB88320, as zlib's crc32()): one routine for the module placer, the settings
 * store and the resource store. Plain C, no state: host tests add soc/rknanod/src/crc32.c to their sources.
 */
#ifndef MUNIX_CRC32_H
#define MUNIX_CRC32_H

#include <stdint.h>

/* The CRC of n bytes at p, continuing crc (0 to start; pass the last result to go on with more bytes). */
uint32_t munix_crc32(uint32_t crc, const void *p, uint32_t n);

#endif
