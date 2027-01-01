/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* rk_dma_writes (soc/rknanod/dmac): what a transfer that is on may still write, with memory in the registers' place */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#define MUNIX_ARCH_ARMV7M_H
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
static void cpu_dsb(void) { }
#define REG8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define NVIC_IPR_BYTE(n) (0x60000F00u + (n))    /* (not used here) */
#define NVIC_ISER(n) (0x60000FF0u + 4u * (n))
#include "../../soc/rknanod/dmac/dmac.c"
uint32_t port_crit_enter(void) { return 0; }
void port_crit_exit(uint32_t s) { (void)s; }
k_time_t port_now(void) { static k_time_t t; return t += 1000; }

#define LO 0x03020000u
#define HI 0x03024000u
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define P2M (DMAC_CTL_TT_P2M | DMAC_CTL_SINC_FIXED | DMAC_CTL_DST_WIDTH(2) | DMAC_CTL_SRC_WIDTH(2))

static void on(unsigned ch, uint32_t dar, uint32_t ctl, uint32_t llp)
{
    memset((void *)(uintptr_t)B, 0, 4096);
    CH(ch, DMAC_DAR) = dar; CH(ch, DMAC_CTL_LO) = ctl; CH(ch, DMAC_LLP) = llp;
    DMAC_REG(B, DMAC_CHEN_REG) = 1u << ch;
}
static struct rk_dma_lli *lli(uint32_t at, uint32_t dar, uint32_t ctl, uint32_t items, uint32_t next)
{
    struct rk_dma_lli *l = (void *)(uintptr_t)at;
    *l = (struct rk_dma_lli){ .dar = dar, .ctl_lo = ctl, .ctl_hi = items, .llp = next };
    return l;
}

int main(void)
{
    if (mmap((void *)(uintptr_t)B, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED ||
        mmap((void *)(uintptr_t)RK_CRU_BASE, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED ||
        mmap((void *)(uintptr_t)RK_SYSRAM0_BASE, 0xA0000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) {
        printf("DMAC SKIPPED\n");
        return 0;
    }
    const uint32_t far = RK_DMA_BLOCK_MAX * 4u, L = 0x03040000u;
    static const uint8_t other[3] = { RST_DMA2, RST_SFC, RST_EBC };
    for (unsigned i = 0; i < 3u; i++) CRU_REG(CRU_SOFTRST_CON(other[i] >> 4)) |= 1u << (other[i] & 15u);   /* (memory knows no write mask) */
    CHECK(!rk_dma_writes(LO, HI));
    for (unsigned i = 0; i < 3u; i++) {          /* another engine that may run: nobody knows what it writes */
        CRU_REG(CRU_SOFTRST_CON(other[i] >> 4)) &= ~(1u << (other[i] & 15u));
        CHECK(rk_dma_writes(LO, HI));
        CRU_REG(CRU_SOFTRST_CON(other[i] >> 4)) |= 1u << (other[i] & 15u);
        CHECK(!rk_dma_writes(LO, HI));
    }
    for (unsigned ch = 0; ch < RK_DMA_CHANNELS; ch++) {
        on(ch, LO, P2M, 0); CHECK(rk_dma_writes(LO, HI));
        DMAC_REG(B, DMAC_CHEN_REG) = 0; CHECK(!rk_dma_writes(LO, HI));      /* off */
        on(ch, HI - 4u, P2M, 0); CHECK(rk_dma_writes(LO, HI));
        on(ch, HI, P2M, 0); CHECK(!rk_dma_writes(LO, HI));
        on(ch, LO - far, P2M, 0); CHECK(!rk_dma_writes(LO, HI));
        on(ch, LO - far + 4u, P2M, 0); CHECK(rk_dma_writes(LO, HI));        /* its last word */
        on(ch, LO - 4u, P2M | DMAC_CTL_DINC_FIXED, 0); CHECK(!rk_dma_writes(LO, HI));
        on(ch, LO, P2M | DMAC_CTL_DINC_FIXED, 0); CHECK(rk_dma_writes(LO, HI));
        /* the length is in items of the source: words into bytes and bytes into words */
        on(ch, LO - far + 4u, DMAC_CTL_TT_P2M | DMAC_CTL_SRC_WIDTH(2), 0); CHECK(rk_dma_writes(LO, HI));
        on(ch, LO - far + 4u, DMAC_CTL_TT_P2M | DMAC_CTL_DST_WIDTH(2), 0); CHECK(rk_dma_writes(LO, HI));
        on(ch, LO - RK_DMA_BLOCK_MAX, DMAC_CTL_TT_P2M, 0); CHECK(!rk_dma_writes(LO, HI));
        /* far away, but nobody knows where it ends */
        on(ch, L, P2M, 0); CHECK(!rk_dma_writes(LO, HI));
        on(ch, L, P2M | 1u << 7, 0); CHECK(rk_dma_writes(LO, HI));
        on(ch, L, P2M | DMAC_CTL_SCATTER, 0); CHECK(rk_dma_writes(LO, HI));
        on(ch, L, (P2M & ~(7u << 20)) | 4u << 20, 0); CHECK(rk_dma_writes(LO, HI));
        on(ch, L, P2M, 0); CH(ch, DMAC_CFG_LO) |= DMAC_CFG_RELOAD_DST; CHECK(rk_dma_writes(LO, HI));
        on(ch, L, P2M, 0); CH(ch, DMAC_CFG_LO) |= DMAC_CFG_CH_SUSP; CHECK(!rk_dma_writes(LO, HI));
        on(ch, LO, P2M, 0); CH(ch, DMAC_CFG_LO) |= DMAC_CFG_CH_SUSP; CHECK(rk_dma_writes(LO, HI));         /* held, not over */
        /* what it goes on with */
        lli(L, L + 0x1000u, P2M, 128, L + 32u); lli(L + 32u, LO - 512u, P2M, 128, 0);
        on(ch, L + 0x1000u, P2M, L); CHECK(!rk_dma_writes(LO, HI));
        lli(L + 32u, LO - 508u, P2M, 128, 0); CHECK(rk_dma_writes(LO, HI));
        lli(L + 32u, L, P2M | DMAC_CTL_SCATTER, 128, 0); CHECK(rk_dma_writes(LO, HI));
        lli(L + 32u, L + 0x2000u, P2M, 128, L); CHECK(!rk_dma_writes(LO, HI));                             /* a ring */
        on(ch, L + 0x1000u, P2M, 0x20000000u); CHECK(rk_dma_writes(LO, HI));                               /* a list nobody can read */
        /* an entry the app could rewrite, also one that only reaches in */
        const uint32_t in[3] = { LO, HI - 4u, LO - (uint32_t)sizeof(struct rk_dma_lli) + 4u };
        for (unsigned i = 0; i < 3u; i++) { lli(in[i], L, P2M, 128, 0); on(ch, L + 0x1000u, P2M, in[i]); CHECK(rk_dma_writes(LO, HI)); }
        lli(LO - 32u, L, P2M, 128, 0); on(ch, L + 0x1000u, P2M, LO - 32u); CHECK(!rk_dma_writes(LO, HI));
        for (unsigned n = 255; n <= 256u; n++) {                                                             /* longer than it follows */
            for (unsigned i = 0; i < n; i++) lli(L + i * 32u, L + 0x4000u, P2M, 1, i + 1u < n ? L + (i + 1u) * 32u : 0);
            on(ch, L + 0x4000u, P2M, L); CHECK(rk_dma_writes(LO, HI) == (n == 256u));
        }
    }
    printf("DMAC OK\n");
    return 0;
}
