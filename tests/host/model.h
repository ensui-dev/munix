/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* For test_mshc_write.c: mshc.c on the host, its registers a model's (tools/tests/test_mshc_write_host.py rewrites each
   register access of a copy into one of these calls). */
#ifndef TEST_MODEL_H
#define TEST_MODEL_H
#include <stdint.h>
#include "munix/port.h"
#include "munix/kernel.h"
#include "munix/rk_mshc.h"
#include "munix/rk_dmac.h"
uint32_t model_read(unsigned id, uint32_t off);
void model_write(unsigned id, uint32_t off, uint32_t v);
static uint32_t model_other;                     /* the clock and pin registers: not looked at */
#define CRU_REG(x)               model_other
#define GRF_REG(x)               model_other
#define RK_MASKED(m, v)          (v)
enum { CLK_HCLK_EMMC, CLK_HCLK_SDMMC };
#define cru_gated(x)             0
#define cru_gate(...)            ((void)0)
#define cru_reset(...)           ((void)0)
#define rk_clk_pll_now_hz()      200000000u
#endif
