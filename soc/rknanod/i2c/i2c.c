/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * I2C masters. See munix/rk_i2c.h. The short phases (START, STOP) are polled; the data phase, tens of us at 400 kHz,
 * sleeps on the controller's interrupt when called from a task (design review I4). Register map and programming model: RKNanoD TRM V1.0 ch22.4 / 22.3.2;
 * route pins: ch22.5; route select GRF_IOMUX_CON bits 1:0 / 3:2 / 5:4 (ch4).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/gpio.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_clk.h"
#include "munix/rk_i2c.h"

#define R_CON      0x00u
#define R_CLKDIV   0x04u
#define R_MRXADDR  0x08u
#define R_MRXRADDR 0x0Cu
#define R_MTXCNT   0x10u
#define R_MRXCNT   0x14u
#define R_IEN      0x18u
#define R_IPD      0x1Cu
#define R_FCNT     0x20u
#define R_TXDATA   0x100u
#define R_RXDATA   0x200u

#define CON_EN      (1u << 0)
#define CON_MODE(m) ((uint32_t)(m) << 1)        /* 0 TX, 1 TRX, 2 RX, 3 TRX with R in the first address */
#define CON_START   (1u << 3)
#define CON_STOP    (1u << 4)
#define CON_LASTNAK (1u << 5)
#define CON_ACT2NAK (1u << 6)

#define IPD_MBTF  (1u << 2)
#define IPD_MBRF  (1u << 3)
#define IPD_START (1u << 4)
#define IPD_STOP  (1u << 5)
#define IPD_NAK   (1u << 6)
#define IPD_ALL   0x7Fu

#define ADDR_VLD_L (1u << 24)

static struct rk_i2c_stats st[3];
static uint32_t phase_us[3] = { 2000u, 2000u, 2000u };
static uint32_t clkdiv[3];
static int8_t cur_route[3] = { -1, -1, -1 };
#define I2C_PRIO 0xB8u                           /* the stock value (I4) */
static unsigned i2c_irq_line(unsigned bus) { return 31u - bus; }   /* I2C0 31, I2C1 30, I2C2 29 */

static inline uintptr_t i2c_base(unsigned bus)
{
    return bus == 0 ? RK_I2C0_BASE : bus == 1 ? RK_I2C1_BASE : RK_I2C2_BASE;
}
#define R(bus, off) REG32(i2c_base(bus) + (off))

/* pin mux per bus and route (TRM 22.5): GRF IOMUX register offset, field mask, value */
/* bank / port of the IOMUX register, field mask and value, and the two pins (GPIO_PIN encoding) */
struct route { uint8_t bank, port; uint16_t mask, val; uint8_t scl, sda; };
#define P(b, n) (uint8_t)GPIO_PIN(b, n)
static const struct route routes[3][3] = {
    { { 2, 1, 0x00F0u, 0x0050u, P(2, 10), P(2, 11) },   /* I2C0A: GPIO2B2 scl / GPIO2B3 sda = 01 */
      { 2, 2, 0x000Fu, 0x000Au, P(2, 17), P(2, 16) },   /* I2C0B: GPIO2C1 scl / GPIO2C0 sda = 10 */
      { 0, 0, 0x3C00u, 0x3C00u, P(0, 6), P(0, 5) } },   /* I2C0C: GPIO0A6 scl / GPIO0A5 sda = 11 */
    { { 2, 1, 0x000Fu, 0x0005u, P(2, 9), P(2, 8) },     /* I2C1A: GPIO2B1 scl / GPIO2B0 sda = 01 */
      { 1, 1, 0x003Cu, 0x0028u, P(1, 9), P(1, 10) },    /* I2C1B: GPIO1B1 scl / GPIO1B2 sda = 10 */
      { 2, 1, 0x0F00u, 0x0F00u, P(2, 13), P(2, 12) } }, /* I2C1C: GPIO2B5 scl / GPIO2B4 sda = 11 */
    { { 2, 0, 0x000Fu, 0x000Au, P(2, 1), P(2, 0) },     /* I2C2A: GPIO2A1 scl / GPIO2A0 sda = 10 */
      { 0, 3, 0x000Fu, 0x000Au, P(0, 24), P(0, 25) },   /* I2C2B: GPIO0D0 scl / GPIO0D1 sda = 10 */
      { 0, 0, 0, 0, 0, 0 } },                           /* I2C2C: not supported (its SCL is PLAYON, GPIO2_5) */
};

static void i2c_block_reset(unsigned bus)
{
    cru_gate(CLK_PCLK_I2C(bus), 0);
    cru_reset(RST_I2C(bus), 1);
    k_time_t end = port_now() + 20u * K_TICKS_PER_US;
    while (port_now() < end) { }
    cru_reset(RST_I2C(bus), 0);
    R(bus, R_CON) = 0;
    R(bus, R_IEN) = 0;
    R(bus, R_IPD) = IPD_ALL;
    if (clkdiv[bus])
        R(bus, R_CLKDIV) = clkdiv[bus];
}

static void i2c_delay_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}

/* pad levels of SCL (bit 1) and SDA (bit 0), read through the GPIO input path whatever the mux [?: assumed to
   work while the pad is muxed to I2C] */
unsigned rk_i2c_lines(unsigned bus)
{
    if (bus > 2u || cur_route[bus] < 0)
        return 3u;
    const struct route *r = &routes[bus][cur_route[bus]];
    return (unsigned)gpio_read(r->scl) << 1 | (unsigned)gpio_read(r->sda);
}

/* bus recovery: pads to GPIO, up to 9 SCL pulses (open drain by direction: output low or input) until SDA is
   released, then a STOP, pads back to I2C. Returns the line levels afterwards. */
unsigned rk_i2c_recover(unsigned bus)
{
    if (bus > 2u || cur_route[bus] < 0)
        return 3u;
    const struct route *r = &routes[bus][cur_route[bus]];
    gpio_write(r->scl, 0);
    gpio_write(r->sda, 0);
    gpio_set_input(r->scl);
    gpio_set_input(r->sda);
    GRF_REG(GRF_IOMUX(r->bank, r->port)) = RK_MASKED(r->mask, 0);
    for (int i = 0; i < 9 && !gpio_read(r->sda); i++) {
        gpio_drive(r->scl);                      /* SCL low */
        i2c_delay_us(10);
        gpio_set_input(r->scl);                  /* release */
        i2c_delay_us(10);
    }
    /* STOP: SDA low while SCL is high, then release SDA */
    gpio_drive(r->sda);
    i2c_delay_us(10);
    gpio_set_input(r->sda);
    i2c_delay_us(10);
    unsigned lv = (unsigned)gpio_read(r->scl) << 1 | (unsigned)gpio_read(r->sda);
    GRF_REG(GRF_IOMUX(r->bank, r->port)) = RK_MASKED(r->mask, r->val);
    i2c_block_reset(bus);
    st[bus].recoveries++;
    return lv;
}

uint32_t rk_i2c_init(unsigned bus, unsigned route, uint32_t scl_hz)
{
    if (bus > 2u || route > 2u || scl_hz == 0 || scl_hz > 400000u || (bus == 2u && route == 2u))
        return 0;
    clkdiv[bus] = 0;
    i2c_block_reset(bus);

    /* SCL = pclk / (8 * ((L + 1) + (H + 1))) (TRM 22.3.2 item 1); round the divider up (never faster) */
    uint32_t pclk = rk_clk_pclk_hz();
    uint32_t div = (pclk + 8u * scl_hz - 1u) / (8u * scl_hz);   /* = (L + 1) + (H + 1) */
    if (div < 2u)
        div = 2u;
    uint32_t h1 = div / 2u, l1 = div - h1;                       /* low phase gets the extra count */
    if (l1 > 0x10000u) { l1 = 0x10000u; h1 = 0x10000u; }
    clkdiv[bus] = ((h1 - 1u) << 16) | (l1 - 1u);
    R(bus, R_CLKDIV) = clkdiv[bus];
    uint32_t real = pclk / (8u * (h1 + l1));
    /* phase timeout: 40 bit times (a full 32-byte phase is ~290) + margin, at least 2 ms */
    uint32_t us = (uint32_t)(330u * 1000000u / (real ? real : 1u));
    phase_us[bus] = us < 2000u ? 2000u : us;

    const struct route *r = &routes[bus][route];
    GRF_REG(GRF_IOMUX(r->bank, r->port)) = RK_MASKED(r->mask, r->val);
    GRF_REG(GRF_IOMUX_CON) = RK_MASKED(3u << (2u * bus), route << (2u * bus));
    cur_route[bus] = (int8_t)route;
    st[bus] = (struct rk_i2c_stats){ 0 };
    unsigned irq = i2c_irq_line(bus);            /* for the parked data phase (I4); quiet while IEN is 0 */
    REG8(NVIC_IPR_BYTE(irq)) = I2C_PRIO;
    REG32(NVIC_ICPR(0)) = 1u << irq;
    REG32(NVIC_ISER(0)) = 1u << irq;
    return real;
}

void rk_i2c_off(unsigned bus)
{
    if (bus > 2u)
        return;
    R(bus, R_CON) = 0;
    R(bus, R_IPD) = IPD_ALL;
}

const struct rk_i2c_stats *rk_i2c_stats(unsigned bus)
{
    return &st[bus > 2u ? 0u : bus];
}

/* wait for any of the pending bits in `want`; returns the IPD value, 0 on timeout */
/* design review I4: the data phase of a transfer (address and bytes: ~70 us for a register read at 400 kHz, more
 * at a slower clock) was polled, reading the timer at every pass: the player's DAC status reads, twice a second,
 * were a few % of core A's busy time while music played. A caller in a task, outside an interrupt and outside a
 * critical section, now parks on the controller's interrupt; anyone else polls as before. The line is enabled by
 * rk_i2c_init and fires only while a parked wait has unmasked IEN; the handler masks it again and wakes the task. */
static struct k_task *volatile waiter[3];

static void i2c_irq(unsigned bus)
{
    R(bus, R_IEN) = 0;                           /* level interrupt: masked until the next parked wait */
    struct k_task *t = waiter[bus];
    if (t)
        k_unpark(t);
    cpu_dsb();                                   /* (r2p0, erratum 838469: no store on its way at the return) */
}
void rk_irq29_handler(void) { i2c_irq(2); }
void rk_irq30_handler(void) { i2c_irq(1); }
void rk_irq31_handler(void) { i2c_irq(0); }

static int may_park(void)
{
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    return (ipsr & 0x1FFu) == 0 && cpu_get_basepri() == 0 && cpu_get_primask() == 0 && k_self() != 0;
}

static uint32_t i2c_wait(unsigned bus, uint32_t want);

static uint32_t i2c_wait_data(unsigned bus, uint32_t want)
{
    if (!may_park())
        return i2c_wait(bus, want);
    k_time_t end = port_now() + (k_time_t)phase_us[bus] * K_TICKS_PER_US;
    uint32_t ipd;
    waiter[bus] = k_self();
    for (;;) {
        ipd = R(bus, R_IPD);
        if (ipd & want)
            break;
        k_time_t now = port_now();
        if (now > end) {
            ipd = 0;
            break;
        }
        R(bus, R_IEN) = want;                    /* raise the line for these bits (the handler masks it again) */
        if (R(bus, R_IPD) & want)                /* (already there: no park) */
            continue;
        (void)k_park((uint32_t)(end - now));     /* a wake that came first is kept: the loop looks again */
    }
    R(bus, R_IEN) = 0;
    waiter[bus] = 0;
    return ipd;
}

static uint32_t i2c_wait(unsigned bus, uint32_t want)
{
    k_time_t end = port_now() + (k_time_t)phase_us[bus] * K_TICKS_PER_US;
    for (;;) {
        uint32_t ipd = R(bus, R_IPD);
        if (ipd & want)
            return ipd;
        if (port_now() > end)
            return 0;
    }
}

static int i2c_start(unsigned bus, uint32_t con)
{
    st[bus].lines_before = (uint8_t)rk_i2c_lines(bus);
    st[bus].phase = 1;
    R(bus, R_IPD) = IPD_ALL;
    R(bus, R_CON) = con | CON_START;
    uint32_t ipd = i2c_wait(bus, IPD_START);
    R(bus, R_IPD) = IPD_START;
    return ipd ? 0 : RK_I2C_ETIMEOUT;
}

static int i2c_stop(unsigned bus, uint32_t con)
{
    R(bus, R_IPD) = IPD_ALL;
    R(bus, R_CON) = (con & ~CON_START) | CON_STOP;
    uint32_t ipd = i2c_wait(bus, IPD_STOP);
    R(bus, R_IPD) = IPD_ALL;
    R(bus, R_CON) = 0;
    return ipd != 0;
}

/* after any error: controller reset; and bus recovery if SDA is held low */
static int i2c_end(unsigned bus, uint32_t con, int e, uint32_t ipd)
{
    st[bus].xfers++;
    if (e) {
        st[bus].err_phase = st[bus].phase;
        st[bus].err_ipd = ipd;
        st[bus].err_con = R(bus, R_CON);
        st[bus].err_fcnt = (uint8_t)R(bus, R_FCNT);
        st[bus].err_lines = (uint8_t)rk_i2c_lines(bus);
        st[bus].err_lines_before = st[bus].lines_before;
    }
    st[bus].last_ipd = ipd;
    if (e == RK_I2C_ENAK)
        st[bus].naks++;
    else if (e == RK_I2C_ETIMEOUT)
        st[bus].timeouts++;
    st[bus].phase = 3;
    int stopped = i2c_stop(bus, con);
    if (e || !stopped) {
        if (!stopped)
            st[bus].stop_timeouts++;
        if ((rk_i2c_lines(bus) & 1u) == 0)
            (void)rk_i2c_recover(bus);
        else
            i2c_block_reset(bus);
    }
    return e;
}

int rk_i2c_write(unsigned bus, unsigned addr7, const uint8_t *data, unsigned n)
{
    if (bus > 2u || addr7 > 0x7Fu || !data || n == 0 || n > RK_I2C_TX_MAX)
        return RK_I2C_EINVAL;
    uint32_t con = CON_EN | CON_MODE(0) | CON_ACT2NAK;
    int e = i2c_start(bus, con);
    if (e)
        return i2c_end(bus, con, e, 0);
    /* TX bytes, lowest byte first: address with W, then the data */
    uint32_t w = (addr7 << 1) & 0xFEu;
    unsigned k = 1;
    for (unsigned i = 0; i < n; i++, k++) {
        w |= (uint32_t)data[i] << (8u * (k & 3u));
        if ((k & 3u) == 3u) {
            R(bus, R_TXDATA + 4u * (k >> 2)) = w;
            w = 0;
        }
    }
    if (k & 3u)
        R(bus, R_TXDATA + 4u * (k >> 2)) = w;
    R(bus, R_CON) = con;                         /* START is self-clearing; keep the mode */
    st[bus].phase = 2;
    R(bus, R_MTXCNT) = k;                        /* starts the transmission */
    uint32_t ipd = i2c_wait_data(bus, IPD_MBTF | IPD_NAK);
    e = !ipd ? RK_I2C_ETIMEOUT : (ipd & IPD_NAK) ? RK_I2C_ENAK : 0;
    return i2c_end(bus, con, e, ipd);
}

int rk_i2c_read(unsigned bus, unsigned addr7, uint8_t *data, unsigned n, int mode)
{
    if (bus > 2u || addr7 > 0x7Fu || !data || n == 0 || n > RK_I2C_RX_MAX)
        return RK_I2C_EINVAL;
    uint32_t con = CON_EN | CON_MODE(mode == RK_I2C_READ_RX ? 2 : 1) | CON_LASTNAK | CON_ACT2NAK;
    int e = i2c_start(bus, con);
    if (e)
        return i2c_end(bus, con, e, 0);
    R(bus, R_CON) = con;
    /* TRX without a register byte: the controller sends the address once, with R, whatever bit 0 says; with one: the address
       with W, the byte, START again, the address with R. RX: no address at all (T43 [AP30]) */
    R(bus, R_MRXADDR) = ((addr7 << 1) | (mode == RK_I2C_READ_RX ? 1u : 0u)) | ADDR_VLD_L;
    R(bus, R_MRXRADDR) = 0;
    st[bus].phase = 2;
    R(bus, R_MRXCNT) = n;                        /* starts the transfer */
    uint32_t ipd = i2c_wait_data(bus, IPD_MBRF | IPD_NAK);
    e = !ipd ? RK_I2C_ETIMEOUT : (ipd & IPD_NAK) ? RK_I2C_ENAK : 0;
    if (!e)
        for (unsigned i = 0; i < n; i++)
            data[i] = (uint8_t)(R(bus, R_RXDATA + 4u * (i >> 2)) >> (8u * (i & 3u)));
    return i2c_end(bus, con, e, ipd);
}
