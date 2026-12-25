/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Integrity monitor: munix/kguard.h. */
#include "munix/kguard.h"
#include "munix/port.h"

struct kg_stats kg_stats;

struct chunk { const uint8_t *p; uint32_t n, crc; };
static struct chunk chunks[KG_MAX_CHUNKS];
static unsigned nchunks, nregions, next_chunk;
static k_time_t pass_t0;

/* CRC-32 (IEEE 802.3, reflected 0xEDB88320), four bits at a time: a 64-byte table */
uint32_t kg_crc32(const void *data, uint32_t n)
{
    static const uint32_t t[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        c = (c >> 4) ^ t[c & 15u];
        c = (c >> 4) ^ t[c & 15u];
    }
    return ~c;
}

int kg_add(const void *base, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)base;
    if (!p || !size || ((uintptr_t)p & 3u) || nregions >= KG_MAX_REGIONS ||
        nchunks + (size + KG_CHUNK - 1u) / KG_CHUNK > KG_MAX_CHUNKS)
        return -1;
    for (uint32_t off = 0; off < size; off += KG_CHUNK) {
        uint32_t n = size - off < KG_CHUNK ? size - off : KG_CHUNK;
        chunks[nchunks++] = (struct chunk){ p + off, n, kg_crc32(p + off, n) };
    }
    nregions++;
    kg_stats.bytes += size;
    return 0;
}

int kg_step(void)
{
    /* the task structs: every seal (the context switch checks only the task it switches in, and a user task leaving) */
    for (unsigned i = 0; i < K_MAX_TASKS; i++) {
        uint32_t c = port_crit_enter();
        struct k_task *t = k_task_at(i);
        int ok = !t || k_task_seal_ok(t);
        port_crit_exit(c);
        if (!ok)
            k_corrupt(K_CORRUPT_SEAL, (uintptr_t)t);
        kg_stats.seal_checks += t != 0;
    }
    if (!nchunks)
        return 0;
    if (next_chunk == 0)
        pass_t0 = k_now();
    const struct chunk *ch = &chunks[next_chunk];
    if (kg_crc32(ch->p, ch->n) != ch->crc)
        k_corrupt(K_CORRUPT_REGION, (uintptr_t)ch->p);
    kg_stats.chunks++;
    if (++next_chunk < nchunks)
        return 0;
    next_chunk = 0;
    kg_stats.passes++;
    kg_stats.pass_ms = (uint32_t)((k_now() - pass_t0) / K_TICKS_PER_MS);
    return 1;
}

static struct k_task kg_task;
static uint32_t kg_stack[256] __attribute__((aligned(8)));
static uint32_t kg_period;

static void kg_entry(void *arg)
{
    (void)arg;
    for (;;) {
        (void)kg_step();
        k_sleep(kg_period);
    }
}

int kg_start(uint8_t prio, uint32_t period_ms)
{
    kg_period = (period_ms ? period_ms : 20u) * K_TICKS_PER_MS;
    struct k_task_def d = { .name = "guard", .entry = kg_entry, .stack = kg_stack,
                            .stack_words = sizeof kg_stack / sizeof kg_stack[0], .prio = prio };
    return k_task_create(&kg_task, &d) ? 0 : -1;
}
