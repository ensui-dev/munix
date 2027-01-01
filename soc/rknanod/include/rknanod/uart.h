/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* UART (DesignWare 16550-style). Source: RKNanoD TRM V1.0 UART chapter. */
#ifndef MUNIX_RKNANOD_UART_H
#define MUNIX_RKNANOD_UART_H

#define UART_RBR            0x00u     /* receive buffer (LCR.DLAB = 0) */
#define UART_DLL            0x00u     /* divisor low (LCR.DLAB = 1) */
#define UART_DLH            0x04u     /* divisor high (LCR.DLAB = 1) */
#define UART_IER            0x04u
#define UART_IIR            0x08u     /* read: why it interrupts */
#define UART_FCR            0x08u     /* write: FIFO control */
#define UART_LCR            0x0Cu     /* bit 7 DLAB; bits 1:0 = 3 for 8 data bits */
#define UART_LSR_DR         (1u << 0) /* a received byte waits */
#define UART_LSR_ERRS       0x1Eu     /* overrun, parity, framing, break */
#define UART_THR            0x00u
#define UART_LSR            0x14u
#define UART_USR            0x7Cu
#define UART_USR_TFNF       (1u << 1) /* transmit FIFO not full */
#define UART_USR_TFE        (1u << 2) /* transmit FIFO empty */
#define UART_USR_RFNE       (1u << 3) /* receive FIFO not empty */

#endif
