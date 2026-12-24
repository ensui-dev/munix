/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * RKNanoD USB OTG controller in device mode (M13a). MUNIX specs peripherals.md § 2.1 (attach), § 2.3 (FIFO use),
 * § 2.7 (registers). The interrupt only masks IRQ 5 and signals the owning task; everything else, the callbacks
 * included, runs in that task through rk_usbd_service(). One owner task, no other callers.
 *
 * FIFOs: the sizes the controller has after reset are kept (never written, as the stock driver does); every IN
 * endpoint shares the non-periodic TX FIFO 0. rk_usbd_info() reports the size registers for the device run.
 */
#ifndef MUNIX_RK_USBD_H
#define MUNIX_RK_USBD_H

#include <stdint.h>
#include "munix/kernel.h"

#define USBD_SPEED_HIGH 0u
#define USBD_SPEED_FULL 1u
#define USBD_SPEED_LOW  2u

#define USBD_EP_BULK    2u

struct usbd_ops {                                /* all called from rk_usbd_service(), in the owner task */
    void (*reset)(void *ctx);                    /* bus reset: address 0, not configured */
    void (*enum_done)(void *ctx, unsigned speed);
    void (*setup)(void *ctx, const uint8_t req[8]);   /* answer with rk_usbd_ep0_*() */
    void (*out)(void *ctx, unsigned ep, const uint8_t *data, unsigned len);   /* one OUT packet (ep >= 1) */
    void (*in_done)(void *ctx, unsigned ep);     /* the last IN packet of ep (>= 1) has gone */
    void (*suspend)(void *ctx, int suspended);   /* 1 suspend, 0 resume */
};

struct rk_usbd_info {                            /* register reads for the report */
    uint32_t snpsid, hwcfg[4], grxfsiz, gnptxfsiz, dieptxf[3], gnptxsts;   /* gnptxsts: right after the core reset */
    uint32_t resets, enums, setups, stalls, in_fail, multi;   /* counters (multi: multi-packet IN transfers) */
    uint8_t speed, address, connected, suspended;
    /* with rk_usbd_timing(1), in TIMER ch1 ticks (24 MHz): (a) storing one full bulk-IN packet into the FIFO, from
       before its first store to after its last; (b) from the last store of an IN transfer (one packet, or a
       multi-packet chunk) to its XferCompl being taken (the task's service, or the handler for a chunk) */
    uint32_t st_n, st_min, st_max, done_n, done_min, done_max;
    uint64_t st_sum, done_sum;
    /* with rk_usbd_pull_watch(1) (T22 part 4, in M13a): TIMER ch1 ticks (low word, 24 MHz, counting down) of the last
       SOF, and of the first USBSUSP and SESENDDET after it (or since the arming, without a SOF); 0 = not seen */
    uint32_t pull_sof, pull_susp, pull_sesend;
};

int rk_usbd_vbus(void);                          /* GRF_SOC_USB_STATUS bit 1 */
/* PHY + controller on, core reset, device init, connect; events go to task t as notification bit */
void rk_usbd_start(const struct usbd_ops *ops, void *ctx, struct k_task *t, uint32_t bit);
/* experiment (design_review U7): leave out the core-reset writes whose meaning is unknown; takes effect at the
   next rk_usbd_start(). Bits: 1 the PCGCCTL pulse, 2 GAHBCFG bit 7, 4 GRSTCTL bit 3. Default 0 (all written). */
#define USBD_SKIP_PCGCCTL   1u
#define USBD_SKIP_GAHBCFG7  2u
#define USBD_SKIP_GRSTCTL3  4u
void rk_usbd_set_skip(unsigned bits);
/* disconnect, controller and PHY off */
void rk_usbd_stop(void);
/* handle what the controller reported (call after the notification bit); unmasks IRQ 5 again */
void rk_usbd_service(void);
void rk_usbd_info(struct rk_usbd_info *i);
/* the packet timers in rk_usbd_info (M13a R3): on resets them; off (the default) reads no timer */
void rk_usbd_timing(int on);
/* a cable pull's events (T22 part 4): on enables the SOF and OTG interrupts (8000 a second at high speed, in the
   handler only) and clears the stamps; the caller times VBUS itself (no interrupt for it) */
void rk_usbd_pull_watch(int on);

/* EP0 (in the setup callback): a control IN transfer of len bytes (sent in 64-byte packets, cut to the request's
   wLength by the caller), the status stage of a request without data, or a STALL */
void rk_usbd_ep0_in(const void *data, unsigned len);
void rk_usbd_ep0_status(void);
void rk_usbd_ep0_stall(void);
void rk_usbd_set_address(unsigned addr);         /* before rk_usbd_ep0_status() (§ 2.7) */

/* other endpoints: ep_addr with bit 7 = IN */
void rk_usbd_ep_open(unsigned ep_addr, unsigned type, unsigned mps);
void rk_usbd_ep_close_all(void);
/* one IN packet of len <= mps bytes (len 0 = zero-length); 0 = queued, -1 = no FIFO space (try again) */
int rk_usbd_ep_write(unsigned ep, const void *data, unsigned len);
void rk_usbd_ep_arm(unsigned ep);                /* OUT: accept the next packet (until then: NAK) */
void rk_usbd_ep_stall(unsigned ep_addr, int on);
int rk_usbd_ep_stalled(unsigned ep_addr);
/* IN endpoint: NAK, disable, flush TX FIFO 0 (a queued packet is dropped) */
void rk_usbd_ep_flush(unsigned ep_addr);

#endif
