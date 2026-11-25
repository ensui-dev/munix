/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* GPIO banks (DesignWare APB GPIO layout). Source: RKNanoD TRM V1.0 ch19.
 * No write mask: DR and DDR are read-modify-write. Pin n of a bank = 8*port + bit. */
#ifndef MUNIX_RKNANOD_GPIO_H
#define MUNIX_RKNANOD_GPIO_H

#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"

#define GPIO_DR             0x00u
#define GPIO_DDR            0x04u /* 1 = output */
#define GPIO_INTEN          0x30u
#define GPIO_INTMASK        0x34u
#define GPIO_INTTYPE_LEVEL  0x38u
#define GPIO_INT_POLARITY   0x3Cu
#define GPIO_INT_STATUS     0x40u
#define GPIO_RAW_INT_STATUS 0x44u
#define GPIO_DEBOUNCE       0x48u
#define GPIO_EOI            0x4Cu
#define GPIO_EXT_PORT       0x50u
#define GPIO_LS_SYNC        0x60u

static inline uintptr_t gpio_bank_base(unsigned bank)
{
    return bank == 0 ? RK_GPIO0_BASE : bank == 1 ? RK_GPIO1_BASE : RK_GPIO2_BASE;
}

/* Pin encoding used by the generated board config: bank << 5 | pin */
#define GPIO_PIN(bank, n)   (((bank) << 5) | (n))
#define GPIO_PIN_BANK(p)    ((unsigned)(p) >> 5)
#define GPIO_PIN_NUM(p)     ((unsigned)(p) & 31u)

static inline void gpio_set_output(unsigned pin, int level)
{
    uintptr_t b = gpio_bank_base(GPIO_PIN_BANK(pin));
    uint32_t m = 1u << GPIO_PIN_NUM(pin);
    if (level)
        REG32(b + GPIO_DR) |= m;
    else
        REG32(b + GPIO_DR) &= ~m;
    REG32(b + GPIO_DDR) |= m;
}
static inline void gpio_write(unsigned pin, int level)
{
    uintptr_t b = gpio_bank_base(GPIO_PIN_BANK(pin));
    uint32_t m = 1u << GPIO_PIN_NUM(pin);
    if (level)
        REG32(b + GPIO_DR) |= m;
    else
        REG32(b + GPIO_DR) &= ~m;
}
static inline void gpio_set_input(unsigned pin)
{
    uintptr_t b = gpio_bank_base(GPIO_PIN_BANK(pin));
    REG32(b + GPIO_DDR) &= ~(1u << GPIO_PIN_NUM(pin));
}
static inline int gpio_read(unsigned pin)
{
    uintptr_t b = gpio_bank_base(GPIO_PIN_BANK(pin));
    return (REG32(b + GPIO_EXT_PORT) >> GPIO_PIN_NUM(pin)) & 1u;
}

#endif
