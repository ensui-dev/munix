/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * RKNanoD USB OTG device driver (M13a). MUNIX specs peripherals.md § 2.7: power-up order, core reset and device
 * init, interrupt sources, endpoint control bits, FIFO windows. CPU FIFO copies only (no DMA).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/usbotg.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_usbd.h"

#define PRIO_USB   0xA0u                         /* kernel-aware band, below the timer */
#define POLLS      10000u                        /* reset / flush polls (§ 2.7) */
#define EP0_MPS    64u
#define MAX_EP     4u                            /* EP0 + 3 (§ 2.1 hardware) */

static const struct usbd_ops *ops;
static void *octx;
static struct k_task *owner;
static uint32_t owner_bit;
static struct rk_usbd_info st;
static uint8_t timing;
static volatile uint8_t pull_on;
#define TIMER1_LOW (*(volatile uint32_t *)0x400E0028u)   /* TIMER ch1 current value, low word (TRM ch18) */
void rk_usbd_pull_watch(int on)
{
    uint32_t k = port_crit_enter();
    st.pull_sof = st.pull_susp = st.pull_sesend = 0;
    pull_on = on ? 1u : 0u;
    uint32_t m = USB_REG(USB_GINTMSK);
    USB_REG(USB_GINTMSK) = on ? (m | GINT_SOF | GINT_OTGINT) : (m & ~(GINT_SOF | GINT_OTGINT));
    port_crit_exit(k);
}
static uint32_t t_last;                         /* the last store of the IN transfer in flight (low 32 bits), 0 = none */
void rk_usbd_timing(int on)
{
    uint32_t k = port_crit_enter();
    st.st_n = st.done_n = 0;
    st.st_sum = st.done_sum = 0;
    st.st_min = st.done_min = 0xFFFFFFFFu;
    st.st_max = st.done_max = 0;
    t_last = 0;
    timing = on ? 1u : 0u;
    port_crit_exit(k);
}
static void time_store(uint32_t t0, uint32_t t1, int full)
{
    if (full) {
        uint32_t d = t1 - t0;
        st.st_n++; st.st_sum += d;
        if (d < st.st_min) st.st_min = d;
        if (d > st.st_max) st.st_max = d;
    }
    t_last = t1 ? t1 : 1u;
}
static void time_done(void)
{
    if (!timing || !t_last) return;
    uint32_t d = (uint32_t)port_now() - t_last;
    t_last = 0;
    st.done_n++; st.done_sum += d;
    if (d < st.done_min) st.done_min = d;
    if (d > st.done_max) st.done_max = d;
}
static unsigned skip;
void rk_usbd_set_skip(unsigned bits) { skip = bits; }

/* EP0 control IN in progress */
static const uint8_t *ep0_data;
static unsigned ep0_left;
static uint8_t ep0_zlp;                          /* end with a zero-length packet (length a multiple of 64) */
static uint8_t setup_buf[8];
static uint8_t setup_req[8];                      /* the request being answered */
static uint8_t setup_have;
static uint32_t rx_buf[512 / 4];
static uint8_t rx_ep;                            /* rx_buf holds a packet of this endpoint (0 = none) */
static uint16_t rx_len;
static uint16_t ep_mps[MAX_EP];

/* A multi-packet bulk IN transfer (design_review U10): DIEPTSIZ holds the whole transfer, and the interrupt handler
   pushes each packet into the TX FIFO as soon as the FIFO is empty, without waking the task. On the AP30 the
   controller runs in shared-FIFO mode with a 128-word non-periodic FIFO (one 512-byte packet) [AP30 M13a], so with a
   packet per transfer and a task wake-up per packet the host found the FIFO empty and retried a microframe later
   (3.8 MB/s measured). The empty signal is GINTSTS.NPTxFEmp in shared mode, DIEPINTn.TxFEmp in dedicated mode
   (GHWCFG4 bit 25) [TRM RK3128 ch26].
   The transfer and packet counters are as wide as GHWCFG3 bits 3:0 / 6:4 say (11 + n and 4 + n bits): on the AP30
   both are the narrowest (0x01340480: at most 2047 bytes and 15 packets per transfer) [AP30 M13a R1; TRM RK3128 ch26
   GHWCFG3], so a 64 KiB write programmed as one transfer wrapped the size and hung (M13a R2). A write is therefore
   cut into chunks of whole packets that fit both counters (3 packets on the AP30); each chunk's XferCompl starts the
   next one, in the handler or in the task, and only the last one reaches ops->in_done. */
static struct {
    const uint32_t *p;                           /* next word to push (word-aligned buffer) */
    uint32_t left;                               /* bytes of the current chunk not yet pushed */
    uint32_t rest;                               /* bytes after the current chunk */
    uint32_t chunk;                              /* bytes per chunk (whole packets) */
    uint8_t ep, active, dedicated, waiting;      /* waiting: chunk pushed, more to come after its XferCompl */
} tx;
static void tx_push(void);
static int tx_next_chunk(void);
static void tx_cancel(void);

static void delay_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}

static void grf_bits(uint32_t off, uint32_t mask, uint32_t val)   /* write-enable upper half (TRM ch4) */
{
    GRF_REG(off) = mask << 16 | (val & mask);
}

static void usb_reset(unsigned id, int assert)
{
    cru_reset(id, assert);
    delay_us(5);
}

int rk_usbd_vbus(void)
{
    return (GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u;
}

static int poll_clear(uint32_t bit)
{
    for (uint32_t i = 0; i < POLLS; i++)
        if (!(USB_REG(USB_GRSTCTL) & bit))
            return 0;
    return -1;
}

/* § 2.7 core-reset steps 5-14 (also the USB-reset response) */
static void device_init(void)
{
    if (!(skip & USBD_SKIP_GAHBCFG7))
        USB_REG(USB_GAHBCFG) |= GAHBCFG_BIT7;
    USB_REG(USB_DCFG) = (USB_REG(USB_DCFG) & ~(DCFG_SPEED_MASK | DCFG_ADDR_MASK));
    USB_REG(USB_GRSTCTL) |= GRSTCTL_TXFNUM_ALL | GRSTCTL_TXFFLSH;
    (void)poll_clear(GRSTCTL_TXFFLSH);
    USB_REG(USB_GRSTCTL) |= GRSTCTL_RXFFLSH;
    (void)poll_clear(GRSTCTL_RXFFLSH);
    if (!(skip & USBD_SKIP_GRSTCTL3))
        USB_REG(USB_GRSTCTL) |= GRSTCTL_BIT3;
    USB_REG(USB_DIEPCTL(0)) = EPCTL_EPDIS | EPCTL_SNAK;
    USB_REG(USB_DIEPTSIZ(0)) = 0;
    USB_REG(USB_DIEPINT(0)) = 0xFFu;
    USB_REG(USB_DOEPCTL(0)) = EPCTL_EPDIS | EPCTL_SNAK;
    USB_REG(USB_DOEPTSIZ(0)) = 0;
    USB_REG(USB_DOEPINT(0)) = 0xFFu;
    USB_REG(USB_DIEPMSK) = 0x2Fu;
    USB_REG(USB_DOEPMSK) = 0x0Fu;
    USB_REG(USB_DAINT) = 0xFFFFFFFFu;
    USB_REG(USB_DAINTMSK) = 0x00010001u;
    USB_REG(USB_GINTSTS) = 0xFFFFFFFFu;
    USB_REG(USB_GOTGINT) = 0xFFFFFFFFu;
    USB_REG(USB_GINTMSK) = GINTMSK_DEVICE;
    USB_REG(USB_GAHBCFG) |= GAHBCFG_GLBL_INTR;
    ep0_left = 0;
    ep0_data = 0;
    setup_have = 0;
    rx_ep = 0;
    for (unsigned n = 1; n < MAX_EP; n++)
        ep_mps[n] = 0;
}

static void phy(int on)                          /* § 2.7 steps 4-7, or the power-down order */
{
    if (on) {
        grf_bits(GRF_UOC_CON(2), 1u | GRF_UOC2_ID_SENSE, GRF_UOC2_ID_SENSE);   /* usbphy_commonon = 0; whoever ran before may have left the ID line unread */
        grf_bits(GRF_UOC_CON(1), 0xEu, 0x2u);                /* SUSPEND_N = 1, OPMODE = 00 */
        grf_bits(GRF_USBPHY_CON(6), 1u << 2, 1u << 2);       /* differential receiver on */
        grf_bits(GRF_UOC_CON(1), 1u, 0u);                    /* UTMI from the PHY */
    } else {
        grf_bits(GRF_UOC_CON(1), 1u, 1u);                    /* UTMI from the GRF */
        grf_bits(GRF_UOC_CON(1), 0xEu, 0x4u);                /* suspend, OPMODE = 01 */
        grf_bits(GRF_UOC_CON(2), 1u, 1u);
        grf_bits(GRF_USBPHY_CON(6), 1u << 2, 0u);
    }
    delay_us(100);
}

static void phy_tuning(void)                     /* § 2.7 step 9: documented fields only */
{
    grf_bits(GRF_USBPHY_CON(2), 3u << 10, 3u << 10);         /* auto_compensation_bypass = 11 */
    grf_bits(GRF_USBPHY_CON(1), 7u << 13 | 1u, 1u);          /* hs_eye_height[2:0] = 0, squel_trigger_con[3] = 1 */
    grf_bits(GRF_USBPHY_CON(3), 7u << 2, 5u << 2);           /* bias_current_ref = 101 */
    grf_bits(GRF_USBPHY_CON(0), 7u, 4u);                     /* pre-emphasis in the non-chirp state */
}

void rk_usbd_start(const struct usbd_ops *o, void *ctx, struct k_task *t, uint32_t bit)
{
    ops = o;
    octx = ctx;
    owner = t;
    owner_bit = bit;
    uint32_t keep_resets = st.resets, keep_enums = st.enums;
    st = (struct rk_usbd_info){ 0 };
    st.resets = keep_resets;
    st.enums = keep_enums;

    cru_gate(CLK_USBPHY, 0);
    cru_gate(CLK_HCLK_USBC, 0);
    usb_reset(RST_USBPHY, 0);
    usb_reset(RST_USBGLB, 0);
    usb_reset(RST_USBOTG, 0);
    phy(1);
    k_sleep(10u * K_TICKS_PER_US * 1000u);
    phy_tuning();

    USB_REG(USB_DCTL) |= DCTL_SFTDISCON;                      /* core reset (§ 2.7 steps 1-4) */
    for (uint32_t i = 0; i < POLLS && !(USB_REG(USB_GRSTCTL) & GRSTCTL_AHBIDLE); i++) { }
    USB_REG(USB_GRSTCTL) |= GRSTCTL_CSFTRST;
    (void)poll_clear(GRSTCTL_CSFTRST);
    if (!(skip & USBD_SKIP_PCGCCTL)) {
        USB_REG(USB_PCGCCTL) = PCGCCTL_LOW4;
        k_sleep(10u * K_TICKS_PER_US * 1000u);
        USB_REG(USB_PCGCCTL) = 0;
    }

    st.snpsid = USB_REG(USB_GSNPSID);
    for (unsigned n = 1; n <= 4u; n++)
        st.hwcfg[n - 1u] = USB_REG(USB_GHWCFG(n));
    st.grxfsiz = USB_REG(USB_GRXFSIZ);
    st.gnptxfsiz = USB_REG(USB_GNPTXFSIZ);
    st.gnptxsts = USB_REG(USB_GNPTXSTS);         /* free words and request-queue places after reset */
    for (unsigned n = 1; n <= 3u; n++)
        st.dieptxf[n - 1u] = USB_REG(USB_DIEPTXF(n));

    device_init();
    REG8(NVIC_IPR_BYTE(RK_USB_IRQ)) = PRIO_USB;
    REG32(NVIC_ICPR(0)) = 1u << RK_USB_IRQ;
    REG32(NVIC_ISER(0)) = 1u << RK_USB_IRQ;
    USB_REG(USB_DCTL) &= ~DCTL_SFTDISCON;                     /* connect */
}

void rk_usbd_stop(void)
{
    REG32(NVIC_ICER(0)) = 1u << RK_USB_IRQ;
    tx_cancel();
    USB_REG(USB_DCTL) |= DCTL_SFTDISCON;
    phy(0);
    usb_reset(RST_USBPHY, 1);
    usb_reset(RST_USBGLB, 1);
    usb_reset(RST_USBOTG, 1);
    cru_gate(CLK_USBPHY, 1);
    cru_gate(CLK_HCLK_USBC, 1);
    st.connected = 0;
    st.suspended = 0;
}

void rk_irq5_handler(void)
{
    if (pull_on) {                               /* T22 part 4: stamped here, the task not woken for them */
        uint32_t s = USB_REG(USB_GINTSTS), now = TIMER1_LOW;
        if (s & GINT_SOF) {
            USB_REG(USB_GINTSTS) = GINT_SOF;
            st.pull_sof = now ? now : 1u;
            st.pull_susp = st.pull_sesend = 0;   /* the events after the last SOF */
        }
        if ((s & GINT_USBSUSP) && !st.pull_susp) st.pull_susp = now ? now : 1u;
        if (s & GINT_OTGINT) {
            uint32_t o = USB_REG(USB_GOTGINT);
            USB_REG(USB_GOTGINT) = o;            /* write 1 to clear */
            if ((o & GOTGINT_SESENDDET) && !st.pull_sesend) st.pull_sesend = now ? now : 1u;
        }
    }
    if (tx.active && tx.waiting)
        tx_next_chunk();
    if (tx.active)
        tx_push();                               /* the FIFO-empty interrupt: refill here, no task wake-up */
    uint32_t g = USB_REG(USB_GINTSTS) & USB_REG(USB_GINTMSK) & ~(GINT_NPTXFEMP | GINT_SOF | GINT_OTGINT);
    if (g == GINT_IEP && tx.dedicated) {         /* dedicated mode: an IEP that is only the TxFEmp level is ours */
        uint32_t d = USB_REG(USB_DAINT) & USB_REG(USB_DAINTMSK) & 0xFFFFu;
        uint32_t own = tx.active ? 1u << tx.ep : 0u;
        if (!(d & ~own) && !(own && (USB_REG(USB_DIEPINT(tx.ep)) & USB_REG(USB_DIEPMSK))))
            g = 0;
    }
    cpu_dsb();                                   /* (r2p0, erratum 838469: no store on its way at the return) */
    if (!g)
        return;
    REG32(NVIC_ICER(0)) = 1u << RK_USB_IRQ;      /* level interrupt: masked until the task has served it */
    if (owner)
        k_signal(owner, owner_bit);
}

void rk_usbd_info(struct rk_usbd_info *i) { *i = st; }

/* ---- packets ------------------------------------------------------------------------------------------- */
static void tx_empty_irq(int on)                 /* the FIFO-empty interrupt for the transfer in tx */
{
    if (tx.dedicated) {
        uint32_t m = USB_REG(USB_DIEPEMPMSK);
        USB_REG(USB_DIEPEMPMSK) = on ? (m | 1u << tx.ep) : (m & ~(1u << tx.ep));
    } else {
        uint32_t m = USB_REG(USB_GINTMSK);
        USB_REG(USB_GINTMSK) = on ? (m | GINT_NPTXFEMP) : (m & ~GINT_NPTXFEMP);
    }
}

/* push every whole packet of the transfer that fits now; ends the empty interrupt when all are in.
   Interrupt context, or the task with the USB line masked. */
static void tx_push(void)
{
    unsigned mps = ep_mps[tx.ep];
    while (tx.left) {
        uint32_t n = tx.left < mps ? tx.left : mps, words = (n + 3u) / 4u;
        uint32_t s = USB_REG(USB_GNPTXSTS);
        if (GNPTXSTS_FREE_WORDS(s) < words || !GNPTXSTS_FREE_QUEUE(s))
            break;
        volatile uint32_t *fifo = &USB_FIFO(tx.ep);
        uint32_t t0 = timing ? (uint32_t)port_now() : 0u;
        for (uint32_t i = 0; i < words; i++)
            *fifo = tx.p[i];
        if (timing) time_store(t0, (uint32_t)port_now(), n == mps);
        tx.p += words;
        tx.left -= n;
    }
    if (!tx.left) {
        tx_empty_irq(0);
        if (tx.rest)
            tx.waiting = 1;                      /* the next chunk after this one's XferCompl */
        else
            tx.active = 0;
    }
}

static void tx_program(uint32_t n)               /* the endpoint armed for the next n bytes (whole packets) */
{
    uint32_t mps = ep_mps[tx.ep];
    USB_REG(USB_DIEPTSIZ(tx.ep)) = n | ((n + mps - 1u) / mps) << EPTSIZ_PKTS_SHIFT;
    uint32_t c = USB_REG(USB_DIEPCTL(tx.ep));
    uint32_t v = (c & (EPCTL_MPS_MASK | EPCTL_TYPE_MASK)) | EPCTL_ACTIVE |
                 ((c & EPCTL_DPID) ? EPCTL_SETD1PID : EPCTL_SETD0PID);   /* the data toggle carries on */
    USB_REG(USB_DIEPCTL(tx.ep)) = v;
    USB_REG(USB_DIEPCTL(tx.ep)) = v | EPCTL_EPENA | EPCTL_CNAK;
    tx.left = n;
    tx.rest -= n;
}

/* the current chunk has been pushed: when its XferCompl is in, clear it and start the next chunk. Returns 1 when a
   chunk was started. Handler, or the task with the USB line masked. */
static int tx_next_chunk(void)
{
    if (!(USB_REG(USB_DIEPINT(tx.ep)) & EPINT_XFERCOMPL))
        return 0;
    USB_REG(USB_DIEPINT(tx.ep)) = EPINT_XFERCOMPL;
    time_done();
    tx.waiting = 0;
    tx_program(tx.rest < tx.chunk ? tx.rest : tx.chunk);
    tx_empty_irq(1);
    tx_push();
    return 1;
}

static void tx_cancel(void)
{
    if (tx.active)
        tx_empty_irq(0);
    tx.active = 0;
    tx.waiting = 0;
    tx.left = 0;
    tx.rest = 0;
}

static int usb_line_masked(void) { return !(REG32(NVIC_ISER(0)) & (1u << RK_USB_IRQ)); }
static int write_packet_locked(unsigned ep, const uint8_t *p, unsigned len);
static int write_packet(unsigned ep, const uint8_t *p, unsigned len)
{
    if (tx.active && tx.ep == ep)                /* the endpoint's multi-packet transfer is still going */
        return -1;
    int was_masked = usb_line_masked();
    REG32(NVIC_ICER(0)) = 1u << RK_USB_IRQ;      /* one FIFO for EP0 and bulk IN: no handler push in between */
    int r = write_packet_locked(ep, p, len);
    if (!was_masked)
        REG32(NVIC_ISER(0)) = 1u << RK_USB_IRQ;
    return r;
}

static int write_packet_locked(unsigned ep, const uint8_t *p, unsigned len)
{
    uint32_t words = (len + 3u) / 4u;
    for (unsigned tries = 0;; tries++) {
        uint32_t s = USB_REG(USB_GNPTXSTS);
        if (GNPTXSTS_FREE_WORDS(s) >= words && GNPTXSTS_FREE_QUEUE(s))
            break;
        if (tries >= 11u) {                      /* § 2.7: 11 tries 1 µs apart */
            st.in_fail++;
            return -1;
        }
        delay_us(1);
    }
    USB_REG(USB_DIEPTSIZ(ep)) = len | EPTSIZ_PKT1;
    if (ep == 0) {
        USB_REG(USB_DIEPCTL(0)) = (USB_REG(USB_DIEPCTL(0)) & 3u) | EPCTL_EPENA | EPCTL_CNAK;
    } else {
        uint32_t c = USB_REG(USB_DIEPCTL(ep));
        uint32_t v = (c & (EPCTL_MPS_MASK | EPCTL_TYPE_MASK)) | EPCTL_ACTIVE |
                     ((c & EPCTL_DPID) ? EPCTL_SETD1PID : EPCTL_SETD0PID);
        USB_REG(USB_DIEPCTL(ep)) = v;
        USB_REG(USB_DIEPCTL(ep)) = v | EPCTL_EPENA | EPCTL_CNAK;
    }
    volatile uint32_t *fifo = &USB_FIFO(ep);
    if (!((uintptr_t)p & 3u)) {                  /* aligned (every bulk buffer): one load per word */
        const uint32_t *w = (const uint32_t *)(const void *)p;
        uint32_t t0 = timing && ep ? (uint32_t)port_now() : 0u;
        for (uint32_t i = 0; i < words; i++)
            *fifo = w[i];                        /* bytes past len in the last word are not sent */
        if (timing && ep) time_store(t0, (uint32_t)port_now(), len == ep_mps[ep]);
        return 0;
    }
    for (unsigned i = 0; i < len; i += 4u) {     /* little-endian words, first byte in bits 7:0 */
        uint32_t w = p[i];
        if (i + 1u < len) w |= (uint32_t)p[i + 1u] << 8;
        if (i + 2u < len) w |= (uint32_t)p[i + 2u] << 16;
        if (i + 3u < len) w |= (uint32_t)p[i + 3u] << 24;
        *fifo = w;
    }
    return 0;
}

static void ep0_next(void)
{
    if (!ep0_left && !ep0_zlp) {
        ep0_data = 0;
        return;
    }
    unsigned n = ep0_left > EP0_MPS ? EP0_MPS : ep0_left;
    if (write_packet(0, ep0_data, n) == 0) {
        ep0_data += n;
        ep0_left -= n;
        if (!n)
            ep0_zlp = 0;                         /* the closing zero-length packet has gone */
    }
}

void rk_usbd_ep0_in(const void *data, unsigned len)
{
    /* USB 2.0 § 5.5.3: a reply shorter than the request's wLength that ends with a full packet needs a
       zero-length packet after it, so the host sees the end; one of exactly wLength must not get one */
    unsigned wlength = setup_req[6] | (unsigned)setup_req[7] << 8;
    ep0_data = (const uint8_t *)data;
    ep0_left = len;
    ep0_zlp = len && len < wlength && len % EP0_MPS == 0u;
    if (!len) {
        (void)write_packet(0, 0, 0);
        ep0_data = 0;
        return;
    }
    ep0_next();
}

void rk_usbd_ep0_status(void) { (void)write_packet(0, 0, 0); }

void rk_usbd_ep0_stall(void)
{
    USB_REG(USB_DIEPCTL(0)) |= EPCTL_STALL;
    USB_REG(USB_DOEPCTL(0)) |= EPCTL_STALL;
    st.stalls++;
}

void rk_usbd_set_address(unsigned addr)
{
    USB_REG(USB_DCFG) = (USB_REG(USB_DCFG) & ~DCFG_ADDR_MASK) | (addr & 0x7Fu) << DCFG_ADDR_SHIFT;
    st.address = (uint8_t)addr;
}

void rk_usbd_ep_open(unsigned ep_addr, unsigned type, unsigned mps)
{
    unsigned n = ep_addr & 0x7Fu;
    if (!n || n >= MAX_EP)
        return;
    ep_mps[n] = (uint16_t)mps;
    if (ep_addr & 0x80u) {
        USB_REG(USB_DAINTMSK) |= 1u << n;
        USB_REG(USB_DIEPINT(n)) = 0xFFu;
        USB_REG(USB_DIEPCTL(n)) = EPCTL_SETD0PID | EPCTL_SNAK | EPCTL_ACTIVE | type << EPCTL_TYPE_SHIFT | mps;
        USB_REG(USB_DCTL) |= DCTL_BIT8;
    } else {
        USB_REG(USB_DAINTMSK) |= 1u << (16u + n);
        USB_REG(USB_DOEPINT(n)) = 0xFFu;
        /* active and DATA0, NAKed until rk_usbd_ep_arm() */
        USB_REG(USB_DOEPCTL(n)) = EPCTL_SETD0PID | EPCTL_SNAK | EPCTL_ACTIVE | type << EPCTL_TYPE_SHIFT | mps;
    }
}

void rk_usbd_ep_close_all(void)
{
    for (unsigned n = 1; n < MAX_EP; n++)
        ep_mps[n] = 0;
    USB_REG(USB_DAINTMSK) = 0x00010001u;
}

int rk_usbd_ep_write(unsigned ep, const void *data, unsigned len)
{
    if (!ep || ep >= MAX_EP || !ep_mps[ep])
        return -1;
    if (len <= ep_mps[ep])
        return write_packet(ep, (const uint8_t *)data, len);
    if (((uintptr_t)data & 3u) || tx.active)
        return -1;
    uint32_t h3 = USB_REG(USB_GHWCFG(3));
    uint32_t xmax = (1u << (11u + (h3 & 0xFu))) - 1u, pmax = (1u << (4u + ((h3 >> 4) & 7u))) - 1u;
    uint32_t k = xmax / ep_mps[ep];
    if (k > pmax)
        k = pmax;
    if (!k)
        return -1;
    int was_masked = usb_line_masked();
    REG32(NVIC_ICER(0)) = 1u << RK_USB_IRQ;      /* the handler pushes too: none until the transfer is set up */
    tx.p = (const uint32_t *)data;
    tx.ep = (uint8_t)ep;
    tx.chunk = k * ep_mps[ep];
    tx.rest = len;
    tx.waiting = 0;
    tx_program(len < tx.chunk ? len : tx.chunk);
    tx.dedicated = (USB_REG(USB_GHWCFG(4)) & GHWCFG4_DEDFIFO) ? 1u : 0u;
    tx.active = 1;
    tx_empty_irq(1);
    tx_push();                                   /* the first packet(s) now */
    st.multi++;
    if (!was_masked)
        REG32(NVIC_ISER(0)) = 1u << RK_USB_IRQ;
    return 0;
}

void rk_usbd_ep_arm(unsigned ep)
{
    if (!ep || ep >= MAX_EP)
        return;
    USB_REG(USB_DOEPTSIZ(ep)) = ep_mps[ep] | EPTSIZ_PKT1;
    USB_REG(USB_DOEPCTL(ep)) |= EPCTL_EPENA | EPCTL_CNAK;
}

void rk_usbd_ep_stall(unsigned ep_addr, int on)
{
    unsigned n = ep_addr & 0x7Fu;
    if (ep_addr & 0x80u) {
        uint32_t c = USB_REG(USB_DIEPCTL(n));
        if (!on)
            USB_REG(USB_DIEPCTL(n)) = (c & ~EPCTL_STALL) | EPCTL_SETD0PID;      /* a cleared halt restarts at DATA0 */
        else
            USB_REG(USB_DIEPCTL(n)) = c | EPCTL_STALL | ((c & EPCTL_EPENA) ? EPCTL_EPDIS : 0u);
    } else {
        uint32_t c = USB_REG(USB_DOEPCTL(n));
        USB_REG(USB_DOEPCTL(n)) = on ? (c | EPCTL_STALL) : ((c & ~EPCTL_STALL) | EPCTL_SETD0PID);
    }
    if (on)
        st.stalls++;
}

int rk_usbd_ep_stalled(unsigned ep_addr)
{
    unsigned n = ep_addr & 0x7Fu;
    return ((ep_addr & 0x80u) ? USB_REG(USB_DIEPCTL(n)) : USB_REG(USB_DOEPCTL(n))) & EPCTL_STALL ? 1 : 0;
}

void rk_usbd_ep_flush(unsigned ep_addr)
{
    unsigned n = ep_addr & 0x7Fu;
    if (!(ep_addr & 0x80u) || n >= MAX_EP)
        return;
    uint32_t c = USB_REG(USB_DIEPCTL(n));
    if (c & EPCTL_EPENA) {
        USB_REG(USB_DIEPCTL(n)) = c | EPCTL_SNAK;
        delay_us(10);
        USB_REG(USB_DIEPCTL(n)) = USB_REG(USB_DIEPCTL(n)) | EPCTL_EPDIS | EPCTL_SNAK;
        delay_us(10);
    }
    if (tx.active && tx.ep == n)
        tx_cancel();
    USB_REG(USB_GRSTCTL) |= GRSTCTL_TXFFLSH;     /* TxFNum 0: the shared FIFO 0 */
    (void)poll_clear(GRSTCTL_TXFFLSH);
    USB_REG(USB_DIEPINT(n)) = 0xFFu;
}

/* ---- events -------------------------------------------------------------------------------------------- */
static void ep0_arm_setup(void)
{
    USB_REG(USB_DOEPTSIZ(0)) = DOEPTSIZ0_SETUP;
    USB_REG(USB_DOEPCTL(0)) = EPCTL_EPENA | EPCTL_CNAK | EPCTL_ACTIVE;
}

static void rx_status(void)
{
    uint32_t s = USB_REG(USB_GRXSTSP);
    unsigned ep = GRXSTS_EP(s), len = GRXSTS_BCNT(s), pk = GRXSTS_PKTSTS(s);
    uint32_t words = (len + 3u) / 4u;
    if (pk == PKTSTS_SETUP_DATA) {
        uint32_t w[2] = { 0, 0 };
        for (uint32_t i = 0; i < words; i++) {
            uint32_t v = USB_FIFO(0);
            if (i < 2u) w[i] = v;
        }
        for (unsigned i = 0; i < 8u; i++)
            setup_buf[i] = (uint8_t)(w[i / 4u] >> (8u * (i % 4u)));
        setup_have = 1;
        USB_REG(USB_DOEPTSIZ(0)) = DOEPTSIZ0_SETUP;
    } else if (pk == PKTSTS_OUT_DATA) {
        if (words > sizeof rx_buf / 4u) {        /* larger than any packet we arm for: drop it */
            for (uint32_t i = 0; i < words; i++) (void)USB_FIFO(0);
            return;
        }
        for (uint32_t i = 0; i < words; i++)
            rx_buf[i] = USB_FIFO(ep);
        if (ep == 0) {                           /* status stage of a control IN, or data we do not take */
            USB_REG(USB_DOEPTSIZ(0)) = DOEPTSIZ0_SETUP;
        } else {
            rx_ep = (uint8_t)ep;                 /* handed over at the endpoint's transfer-complete interrupt, */
            rx_len = (uint16_t)len;              /* as the stock driver re-arms there: earlier, an arming is lost */
        }
    } else if (pk == PKTSTS_SETUP_DONE) {
        ep0_arm_setup();
        if (setup_have) {
            setup_have = 0;
            st.setups++;
            ep0_left = 0;
            ep0_zlp = 0;
            USB_REG(USB_DIEPCTL(0)) &= ~EPCTL_STALL;
            for (unsigned i = 0; i < 8u; i++)
                setup_req[i] = setup_buf[i];
            if (ops && ops->setup)
                ops->setup(octx, setup_req);
        }
    } else if (pk == PKTSTS_OUT_DONE && ep == 0) {
        ep0_arm_setup();
    }
}

void rk_usbd_service(void)
{
    for (unsigned guard = 0; guard < 64u; guard++) {
        uint32_t g = USB_REG(USB_GINTSTS) & USB_REG(USB_GINTMSK) & ~(GINT_NPTXFEMP | GINT_SOF | GINT_OTGINT);
        if (!g)
            break;
        if (g & GINT_ERLYSUSP)
            USB_REG(USB_GINTSTS) = GINT_ERLYSUSP;
        if (g & GINT_USBSUSP) {
            USB_REG(USB_GINTSTS) = GINT_USBSUSP;
            if (st.connected) {
                st.suspended = 1;
                if (ops && ops->suspend) ops->suspend(octx, 1);
            }
        }
        if (g & GINT_USBRST) {
            tx_cancel();
            device_init();
            st.resets++;
            st.address = 0;
            st.connected = 0;
            st.suspended = 0;
            if (ops && ops->reset) ops->reset(octx);
            USB_REG(USB_GINTSTS) = GINT_USBRST;
        }
        if (g & GINT_ENUMDONE) {
            unsigned sp = DSTS_SPEED(USB_REG(USB_DSTS));
            st.speed = (uint8_t)(sp == 0 ? USBD_SPEED_HIGH : sp == 2u ? USBD_SPEED_LOW : USBD_SPEED_FULL);
            uint32_t c = USB_REG(USB_DIEPCTL(0)) & ~3u;
            USB_REG(USB_DIEPCTL(0)) = st.speed == USBD_SPEED_LOW ? (c | 3u) : c;   /* EP0: 64 or 8 bytes */
            ep0_arm_setup();
            USB_REG(USB_DCTL) |= DCTL_BIT8;
            st.enums++;
            st.connected = 1;
            if (ops && ops->enum_done) ops->enum_done(octx, st.speed);
            USB_REG(USB_GINTSTS) = GINT_ENUMDONE;
        }
        if (g & GINT_RXFLVL) {
            USB_REG(USB_GINTMSK) &= ~GINT_RXFLVL;
            for (unsigned k = 0; k < 16u && (USB_REG(USB_GINTSTS) & GINT_RXFLVL); k++)
                rx_status();
            USB_REG(USB_GINTMSK) |= GINT_RXFLVL;
        }
        if (g & GINT_IEP) {
            uint32_t d = USB_REG(USB_DAINT) & USB_REG(USB_DAINTMSK) & 0xFFFFu;
            for (unsigned n = 0; n < MAX_EP; n++) {
                if (!(d & (1u << n)))
                    continue;
                uint32_t i = USB_REG(USB_DIEPINT(n)) & USB_REG(USB_DIEPMSK);
                USB_REG(USB_DIEPINT(n)) = i;
                if ((i & EPINT_XFERCOMPL) && n)
                    time_done();
                if ((i & EPINT_XFERCOMPL) && tx.active && tx.waiting && n == tx.ep) {
                    tx.waiting = 0;                  /* a chunk, not the whole write (cleared above): carry on */
                    tx_program(tx.rest < tx.chunk ? tx.rest : tx.chunk);
                    tx_empty_irq(1);
                    tx_push();
                    i &= ~EPINT_XFERCOMPL;
                }
                if (i & EPINT_XFERCOMPL) {
                    if (n == 0)
                        ep0_next();
                    else if (ops && ops->in_done)
                        ops->in_done(octx, n);
                }
            }
        }
        if (g & GINT_OEP) {
            uint32_t d = (USB_REG(USB_DAINT) & USB_REG(USB_DAINTMSK)) >> 16;
            for (unsigned n = 0; n < MAX_EP; n++) {
                if (!(d & (1u << n)))
                    continue;
                uint32_t i = USB_REG(USB_DOEPINT(n)) & USB_REG(USB_DOEPMSK);
                USB_REG(USB_DOEPINT(n)) = i;
                if ((i & EPINT_XFERCOMPL) && n && rx_ep == n && ops && ops->out) {
                    rx_ep = 0;
                    ops->out(octx, n, (const uint8_t *)rx_buf, rx_len);
                }
            }
        }
        if (g & GINT_BIT30)
            USB_REG(USB_GINTSTS) = GINT_BIT30;
        if (g & GINT_WKUP) {
            USB_REG(USB_GINTSTS) = GINT_WKUP;
            st.suspended = 0;
            if (ops && ops->suspend) ops->suspend(octx, 0);
        }
    }
    REG32(NVIC_ISER(0)) = 1u << RK_USB_IRQ;
}
