/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * USB 2.0 OTG controller, device mode. MUNIX specs peripherals.md § 2.7 (the register use of the stock driver and
 * the TRM's CRU / GRF fields): only the bits described there are named here, and only those are written.
 * Register names follow the DesignWare OTG naming the specs use.
 */
#ifndef MUNIX_RKNANOD_USBOTG_H
#define MUNIX_RKNANOD_USBOTG_H

#include "armv7m.h"

#define RK_USB_BASE        0x60080000u
#define RK_USB_IRQ         5u
#define USB_REG(off)       REG32(RK_USB_BASE + (off))
#define USB_FIFO(ep)       REG32(RK_USB_BASE + 0x1000u + 0x1000u * (ep))   /* write: TX FIFO of ep; read: RX FIFO */

#define USB_GOTGINT        0x004u
#define USB_GAHBCFG        0x008u
#define   GAHBCFG_GLBL_INTR      (1u << 0)
#define   GAHBCFG_BIT7           (1u << 7)       /* NPTxFEmpLvl: 1 = NPTxFEmp when the shared TX FIFO is completely
                                                    empty, 0 = half empty [TRM RK3128 ch26 GAHBCFG]; stock sets it */
#define   GAHBCFG_NPTXFEMPLVL    GAHBCFG_BIT7
#define USB_GRSTCTL        0x010u
#define   GRSTCTL_CSFTRST        (1u << 0)
#define   GRSTCTL_BIT3           (1u << 3)       /* set after the flushes (§ 2.7, meaning open) */
#define   GRSTCTL_RXFFLSH        (1u << 4)
#define   GRSTCTL_TXFFLSH        (1u << 5)
#define   GRSTCTL_TXFNUM_ALL     (0x10u << 6)
#define   GRSTCTL_AHBIDLE        (1u << 31)
#define USB_GINTSTS        0x014u
#define USB_GINTMSK        0x018u
#define   GINT_RXFLVL            (1u << 4)
#define   GINT_NPTXFEMP          (1u << 5)       /* shared-FIFO mode: the non-periodic TX FIFO empty (level per
                                                    GAHBCFG.NPTxFEmpLvl) and a request-queue slot free [TRM RK3128 ch26] */
#define   GINT_OTGINT            (1u << 2)       /* GOTGINT has an event */
#define   GINT_SOF               (1u << 3)       /* start of (micro)frame */
#define   GOTGINT_SESENDDET      (1u << 2)       /* session end: VBUS fell below the session-valid level */
#define   GINT_ERLYSUSP          (1u << 10)
#define   GINT_USBSUSP           (1u << 11)
#define   GINT_USBRST            (1u << 12)
#define   GINT_ENUMDONE          (1u << 13)
#define   GINT_IEP               (1u << 18)
#define   GINT_OEP               (1u << 19)
#define   GINT_BIT30             (1u << 30)
#define   GINT_WKUP              (1u << 31)
#define   GINTMSK_DEVICE         0xC00C3C10u     /* the stock mask: the bits above */
#define USB_GRXSTSP        0x020u
#define   GRXSTS_EP(v)           ((v) & 0xFu)
#define   GRXSTS_BCNT(v)         (((v) >> 4) & 0x7FFu)
#define   GRXSTS_PKTSTS(v)       (((v) >> 17) & 0xFu)
#define   PKTSTS_OUT_DATA        2u
#define   PKTSTS_OUT_DONE        3u
#define   PKTSTS_SETUP_DONE      4u
#define   PKTSTS_SETUP_DATA      6u
#define USB_GRXFSIZ        0x024u                /* read only by MUNIX (reported) */
#define USB_GNPTXFSIZ      0x028u                /* read only */
#define USB_GNPTXSTS       0x02Cu
#define   GNPTXSTS_FREE_WORDS(v) ((v) & 0xFFFFu)
#define   GNPTXSTS_FREE_QUEUE(v) (((v) >> 16) & 0xFFu)
#define USB_GSNPSID        0x040u                /* read only */
#define USB_GHWCFG(n)      (0x044u + 4u * ((n) - 1u))   /* 1..4, read only */
#define   GHWCFG4_DEDFIFO        (1u << 25)      /* 1 = a TX FIFO per IN endpoint; the AP30 reads 0 (shared) [AP30 M13a] */
#define USB_DIEPTXF(n)     (0x100u + 4u * (n))   /* 1..3, read only */

#define USB_DCFG           0x800u
#define   DCFG_SPEED_MASK        3u              /* 00 = high speed */
#define   DCFG_ADDR_SHIFT        4u
#define   DCFG_ADDR_MASK         (0x7Fu << 4)
#define USB_DCTL           0x804u
#define   DCTL_SFTDISCON         (1u << 1)
#define   DCTL_BIT8              (1u << 8)       /* set when an IN endpoint is activated and at enumeration done */
#define USB_DSTS           0x808u
#define   DSTS_SPEED(v)          (((v) >> 1) & 3u)   /* 0 high, 1 / 3 full, 2 low */
#define USB_DIEPMSK        0x810u
#define USB_DOEPMSK        0x814u
#define USB_DAINT          0x818u
#define USB_DAINTMSK       0x81Cu
#define USB_DIEPEMPMSK     0x834u                /* dedicated-FIFO mode: bit n enables DIEPINTn.TxFEmp [TRM RK3128 ch26] */

#define USB_DIEPCTL(n)     (0x900u + 0x20u * (n))
#define USB_DIEPINT(n)     (0x908u + 0x20u * (n))
#define USB_DIEPTSIZ(n)    (0x910u + 0x20u * (n))
#define USB_DOEPCTL(n)     (0xB00u + 0x20u * (n))
#define USB_DOEPINT(n)     (0xB08u + 0x20u * (n))
#define USB_DOEPTSIZ(n)    (0xB10u + 0x20u * (n))
#define   EPCTL_MPS_MASK         0x7FFu
#define   EPCTL_ACTIVE           (1u << 15)
#define   EPCTL_DPID             (1u << 16)
#define   EPCTL_TYPE_SHIFT       18u
#define   EPCTL_TYPE_MASK        (3u << 18)
#define   EPCTL_STALL            (1u << 21)
#define   EPCTL_CNAK             (1u << 26)
#define   EPCTL_SNAK             (1u << 27)
#define   EPCTL_SETD0PID         (1u << 28)
#define   EPCTL_SETD1PID         (1u << 29)
#define   EPCTL_EPDIS            (1u << 30)
#define   EPCTL_EPENA            (1u << 31)
#define   EPINT_XFERCOMPL        (1u << 0)
#define   EPINT_TXFEMP           (1u << 7)       /* IN, dedicated-FIFO mode, read-only level */
#define   EPTSIZ_PKTS_SHIFT      19u
#define   EPTSIZ_PKTS_MAX        0x3FFu
#define   EPTSIZ_PKT1            (1u << 19)      /* packet count 1 */
#define   DOEPTSIZ0_SETUP        0x20080040u     /* SETUP count 1, packet count 1, 64 bytes */
#define USB_PCGCCTL        0xE00u
#define   PCGCCTL_LOW4           0xFu            /* set for 10 ms around the reset (§ 2.7, meaning open) */

#endif
