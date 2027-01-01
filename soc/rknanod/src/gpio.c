/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The one place that changes a GPIO bank's data and direction registers (rknanod/gpio.h). */
#include "rknanod/gpio.h"

void gpio_reg_bits(uintptr_t reg, uint32_t clear, uint32_t set)
{
    uint32_t pm = cpu_get_primask();
    cpu_irq_disable();
    REG32(reg) = (REG32(reg) & ~clear) | set;
    __asm volatile("msr primask, %0" :: "r"(pm) : "memory");
}
