/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* UART (DesignWare 16550-style). Source: RKNanoD TRM V1.0 UART chapter. */
#ifndef MUNIX_RKNANOD_UART_H
#define MUNIX_RKNANOD_UART_H

#define UART_THR            0x00u
#define UART_LSR            0x14u
#define UART_USR            0x7Cu
#define UART_USR_TFNF       (1u << 1) /* transmit FIFO not full */
#define UART_USR_TFE        (1u << 2) /* transmit FIFO empty */

#endif
