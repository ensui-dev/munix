/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * I2C masters I2C0..I2C2 (Rockchip I2C controller), polled. Source: RKNanoD TRM V1.0 ch22 (registers, master
 * programming, pin routes), ch4 (GRF_IOMUX_CON route select), ch3 (pclk_i2c gates, soft resets).
 *
 * A transfer is START, one phase (transmit up to 31 data bytes after the address byte, or receive up to 32 bytes),
 * STOP. Every call is a complete transaction; there is no repeated start across calls. Not thread-safe: one owner
 * per bus.
 */
#ifndef MUNIX_RK_I2C_H
#define MUNIX_RK_I2C_H

#include <stdint.h>

#define RK_I2C_OK        0
#define RK_I2C_ENAK     (-1)    /* the slave did not acknowledge (address or data) */
#define RK_I2C_ETIMEOUT (-2)    /* a phase did not complete */
#define RK_I2C_EINVAL   (-3)

#define RK_I2C_TX_MAX   31u     /* data bytes per write (the address takes the first of the 32 TX bytes) */
#define RK_I2C_RX_MAX   32u

/* read modes (TRM 22.3.2 item 6) */
#define RK_I2C_READ_TRX  0      /* device address (R), then receive: two bytes on the bus for one of data (T43 [AP30]) */
#define RK_I2C_READ_RX   1      /* receive only: NO address is sent, so no device answers and 0xFF is read (T43 [AP30]). Not for a
                                   whole transfer; kept for the test images */

/* bus 0..2, route 0..2 = A..C (pins: TRM 22.5), SCL in Hz (<= 400 kHz). Ungates and releases the block, muxes the
   route's two pins and selects the route in GRF_IOMUX_CON. Returns the SCL actually set (Hz), 0 on bad arguments. */
uint32_t rk_i2c_init(unsigned bus, unsigned route, uint32_t scl_hz);
/* write n (1..31) bytes to the 7-bit address addr7 */
int rk_i2c_write(unsigned bus, unsigned addr7, const uint8_t *data, unsigned n);
/* read n (1..32) bytes from addr7; the last byte is NAKed */
int rk_i2c_read(unsigned bus, unsigned addr7, uint8_t *data, unsigned n, int mode);
/* bus idle: disable the controller (pins stay muxed) */
void rk_i2c_off(unsigned bus);
/* pad levels: bit 1 SCL, bit 0 SDA */
unsigned rk_i2c_lines(unsigned bus);
/* bus recovery (up to 9 SCL pulses until SDA is released, then STOP) and a controller reset; returns the levels */
unsigned rk_i2c_recover(unsigned bus);
/* counters since init, and the details of the last failed transaction (phase 1 start, 2 transfer, 3 stop) */
struct rk_i2c_stats {
    uint32_t xfers, naks, timeouts, stop_timeouts, recoveries;
    uint32_t last_ipd, err_ipd, err_con;
    uint8_t phase, err_phase, err_fcnt, err_lines, err_lines_before, lines_before;
};
const struct rk_i2c_stats *rk_i2c_stats(unsigned bus);

#endif
