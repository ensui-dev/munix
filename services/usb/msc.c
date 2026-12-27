/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * USB mass-storage device, read-only (see munix/usbmsc.h). Sources: USB 2.0 specification ch 9 (descriptors,
 * standard requests), USB Mass Storage Class Bulk-Only Transport 1.0 (CBW / CSW, the thirteen cases, reset
 * recovery), SCSI Primary Commands and SCSI Block Commands (command and data formats), MUNIX specs peripherals.md
 * § 2.3 (the vendor command).
 */
#include <stdint.h>
#include "munix/usbmsc.h"

/* ---- identity (USB 2.0 § 9.6) ---------------------------------------------------------------------------- */
/* 1209:0001 is pid.codes' test PID, for development only; a released image needs its own PID (a decision of the
   project). */
#define VID 0x1209u
#define PID 0x0001u

static const uint8_t dev_desc[18] = {
    18, 1, 0x00, 0x02, 0, 0, 0, 64,              /* USB 2.00, class per interface, EP0 64 bytes */
    VID & 0xFF, VID >> 8, PID & 0xFF, PID >> 8,
    0x01, 0x00, 1, 2, 3, 1                       /* bcdDevice 0.01, strings 1-3, one configuration */
};
static const uint8_t qual_desc[10] = { 10, 6, 0x00, 0x02, 0, 0, 0, 64, 1, 0 };

#define CFG_LEN 32u
static void config_desc(uint8_t *d, unsigned type, unsigned mps)
{
    static const uint8_t t[CFG_LEN] = {
        9, 2, CFG_LEN, 0, 1, 1, 0, 0x80, 200,    /* bus-powered, 400 mA (as the stock firmware) */
        9, 4, 0, 0, 2, 0x08, 0x06, 0x50, 0,      /* mass storage, SCSI transparent, bulk-only */
        7, 5, USBMSC_EP_IN, 2, 0, 0, 0,
        7, 5, USBMSC_EP_OUT, 2, 0, 0, 0,
    };
    for (unsigned i = 0; i < CFG_LEN; i++)
        d[i] = t[i];
    d[1] = (uint8_t)type;
    d[22] = d[29] = (uint8_t)(mps & 0xFFu);
    d[23] = d[30] = (uint8_t)(mps >> 8);
}

static unsigned string_desc(uint8_t *d, const char *s)
{
    unsigned n = 0;
    while (s[n] && n < 30u) {
        d[2u + 2u * n] = (uint8_t)s[n];
        d[3u + 2u * n] = 0;
        n++;
    }
    d[0] = (uint8_t)(2u + 2u * n);
    d[1] = 3;
    return d[0];
}

/* ---- helpers ---------------------------------------------------------------------------------------------- */
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void zero(void *d, unsigned n) { uint8_t *p = d; while (n--) *p++ = 0; }
static void pad(uint8_t *d, const char *s, unsigned n)   /* SCSI ASCII field, space padded */
{
    unsigned i = 0;
    for (; i < n && s && s[i]; i++) d[i] = (uint8_t)s[i];
    for (; i < n; i++) d[i] = ' ';
}

/* SCSI sense: key, additional sense code and qualifier (SPC) */
#define SK_NOT_READY      2u
#define SK_MEDIUM_ERROR   3u
#define SK_ILLEGAL        5u
#define SK_UNIT_ATTENTION 6u
#define SK_DATA_PROTECT   7u

static void set_sense(struct usbmsc *m, uint8_t key, uint8_t asc, uint8_t ascq)
{
    if (m->cur_lun < USBMSC_MAX_LUN) {
        m->sense[m->cur_lun][0] = key;
        m->sense[m->cur_lun][1] = asc;
        m->sense[m->cur_lun][2] = ascq;
    }
}

/* ---- the transport ------------------------------------------------------------------------------------------ */
static void arm_cbw(struct usbmsc *m)
{
    m->state = MSC_IDLE;
    m->io->ep_arm(USBMSC_EP_OUT);
}

static void send_csw(struct usbmsc *m)
{
    put_le32(m->csw, 0x53425355u);               /* "USBS" */
    put_le32(m->csw + 4, m->tag);
    put_le32(m->csw + 8, m->host_len - m->done);
    m->csw[12] = m->status;
    m->state = MSC_CSW;
    m->retry = m->io->ep_write(USBMSC_EP_IN & 0x7Fu, m->csw, 13) != 0;   /* no FIFO space: usbmsc_retry() */
}

static void fail(struct usbmsc *m, uint8_t key, uint8_t asc, uint8_t ascq)
{
    set_sense(m, key, asc, ascq);
    m->status = 1;
}

/* ---- the IN data phase: two buffers -----------------------------------------------------------------------
   A READ alternates between two buffers of USBMSC_CHUNK blocks: while one is sent, the other is filled. With
   io->read_start the fill runs in another task (the storage DMA overlaps the USB packets; design_review U3) and
   ends in usbmsc_read_done(); without it, the LUN's read callback fills it on the spot. One fill at a time. */
enum { B_EMPTY, B_FILLING, B_FULL };
static void cbw(struct usbmsc *m, const uint8_t *p, unsigned len);

static void end_data_in(struct usbmsc *m)
{
    if (m->stall_after) {
        m->io->ep_stall(USBMSC_EP_IN, 1);
        m->state = MSC_WAIT_CLEAR;
    } else {
        send_csw(m);
    }
}

static void fill_end(struct usbmsc *m, int err)
{
    unsigned i = m->fill_buf;
    if (err) {
        m->stats.read_errors++;
        m->bst[i] = B_EMPTY;
        m->rd_err = 1;
    } else {
        m->stats.read_blocks += m->blen[i] / 512u;
        m->bst[i] = B_FULL;
    }
}

/* start filling buffer i with the next blocks of the READ */
static void start_fill(struct usbmsc *m, unsigned i)
{
    uint32_t n = m->rd_left < USBMSC_CHUNK ? m->rd_left : USBMSC_CHUNK;
    uint32_t lba = m->rd_lba;
    m->rd_lba += n;
    m->rd_left -= n;
    m->fill_buf = (uint8_t)i;
    m->blen[i] = n * 512u;
    m->bst[i] = B_FILLING;
    if (m->io->read_start) {
        m->reading = 1;
        if (m->io->read_start(m->cur_lun, lba, n, m->buf[i])) {
            m->reading = 0;
            fill_end(m, -1);
        }
        return;
    }
    struct usbmsc_lun *l = &m->lun[m->cur_lun];
    fill_end(m, l->read(l->ctx, lba, n, m->buf[i]));
}

/* keep the other buffer filling while this one is sent */
static void prefetch(struct usbmsc *m)
{
    unsigned o = m->cur ^ 1u;
    if (!m->no_prefetch && !m->reading && m->rd_left && !m->rd_err && m->bst[o] == B_EMPTY)
        start_fill(m, o);
}

/* next packet of the IN data phase, or its end */
static void data_in_next(struct usbmsc *m)
{
    m->state = MSC_DATA_IN;
    m->wait_fill = 0;
    for (;;) {
        if (!m->data_left) {
            end_data_in(m);
            return;
        }
        unsigned c = m->cur, o = c ^ 1u;
        if (m->bst[c] == B_FULL && m->buf_pos < m->blen[c])
            break;
        if (m->bst[c] == B_FULL)
            m->bst[c] = B_EMPTY;                 /* sent: free for the next fill */
        if (m->bst[o] == B_FULL) {
            m->cur = (uint8_t)o;
            m->buf_pos = 0;
            prefetch(m);
            continue;
        }
        if (m->reading) {                        /* a fill is still running (ours, or an abandoned one) */
            m->wait_fill = 1;
            return;
        }
        if (m->rd_err || !m->rd_left) {          /* a read error (or nothing more to read): end with a STALL */
            if (m->rd_err) fail(m, SK_MEDIUM_ERROR, 0x11, 0x00);
            m->stall_after = 1;
            m->data_left = 0;
            end_data_in(m);
            return;
        }
        start_fill(m, o);                        /* o is empty here: not full, and no fill runs */
        /* a synchronous fill has ended (full, or the error ends the phase); an asynchronous one makes the next
           round wait */
    }
    unsigned c = m->cur;
    uint32_t n = m->blen[c] - m->buf_pos, most = m->io->max_in > m->mps ? m->io->max_in : m->mps;
    if (n > most) n = most;                      /* the rest of the buffer in one transfer, if the driver can */
    if (n > m->data_left) n = m->data_left;
    if (m->io->ep_write(USBMSC_EP_IN & 0x7Fu, (const uint8_t *)m->buf[c] + m->buf_pos, n) == 0) {
        m->buf_pos += n;
        m->data_left -= n;
        m->done += n;
        m->retry = 0;
        prefetch(m);
    } else {
        m->retry = 1;                            /* no FIFO space: usbmsc_retry() sends it */
    }
}

void usbmsc_read_done(struct usbmsc *m, int err)
{
    if (!m->reading)
        return;
    m->reading = 0;
    if (m->abandoned) {                          /* its command is gone: drop the data */
        m->abandoned = 0;
        m->bst[m->fill_buf] = B_EMPTY;
        if (m->have_pending && m->state == MSC_IDLE) {
            m->have_pending = 0;
            cbw(m, m->pending, m->pending_len);
        }
        return;
    }
    fill_end(m, err);
    if (m->wait_fill && m->state == MSC_DATA_IN)
        data_in_next(m);
}

/* a reply from buf[0] (INQUIRY, MODE SENSE, ...): `have` bytes ready */
static void reply_buf0(struct usbmsc *m, uint32_t have)
{
    m->cur = 0;
    m->buf_pos = 0;
    m->blen[0] = have;
    m->bst[0] = B_FULL;
    m->bst[1] = B_EMPTY;
    m->rd_left = 0;
}

/* start an IN data phase of `have` bytes from buf (the command's intended data Di), the host asking for host_len:
   BOT 6.7.2 / 6.7.3 cases 4-8 and 2-3 */
static void reply_in(struct usbmsc *m, uint32_t have, uint32_t total)
{
    /* total: the command's whole intended data (for a READ, have = 0: the buffers fill as it goes) */
    if (!m->host_len) {                          /* Hn < Di (case 2) */
        if (total) m->status = 2;
        send_csw(m);
        return;
    }
    if (!m->host_in) {                           /* Ho <> Di (case 10): phase error, stall the OUT pipe */
        m->status = 2;
        m->io->ep_stall(USBMSC_EP_OUT, 1);
        m->state = MSC_WAIT_CLEAR;
        return;
    }
    uint32_t send = total < m->host_len ? total : m->host_len;
    if (total > m->host_len)
        m->status = 2;                           /* Hi < Di (case 7) */
    if (have)                                    /* a reply already in buf[0]; a READ fills as it goes */
        reply_buf0(m, have);
    m->data_left = send;
    /* Hi > Di: send the data, then a STALL unless the transfer already ended with a short packet (case 5) */
    m->stall_after = send < m->host_len && (send % m->mps == 0u);
    if (!send) {
        end_data_in(m);
        return;
    }
    data_in_next(m);
}

/* a command without data (or whose data we refuse) */
static void reply_none(struct usbmsc *m)
{
    if (!m->host_len) {
        send_csw(m);
    } else if (m->host_in) {                     /* Hi > Dn (case 4): stall IN, then CSW */
        m->io->ep_stall(USBMSC_EP_IN, 1);
        m->state = MSC_WAIT_CLEAR;
    } else {                                     /* Ho > Dn (case 9): take the data and drop it */
        m->state = MSC_DATA_OUT;
        m->buf_pos = 0;
        m->io->ep_arm(USBMSC_EP_OUT);
    }
}

/* ---- SCSI ---------------------------------------------------------------------------------------------------- */
static int lun_ready(struct usbmsc *m)
{
    struct usbmsc_lun *l = &m->lun[m->cur_lun];
    uint8_t *s = m->sense[m->cur_lun];
    if (s[0] == SK_UNIT_ATTENTION) {             /* report the change once */
        m->status = 1;
        return 0;
    }
    if (!l->present || !l->blocks) {
        fail(m, SK_NOT_READY, 0x3A, 0x00);       /* medium not present */
        return 0;
    }
    return 1;
}

static void scsi(struct usbmsc *m, const uint8_t *cb, unsigned cblen)
{
    uint8_t *b = (uint8_t *)m->buf[0];
    struct usbmsc_lun *l = &m->lun[m->cur_lun];
    uint8_t op = cb[0];
    m->stats.last_op = op;
    if (op != 0x03u && m->sense[m->cur_lun][0] != SK_UNIT_ATTENTION)   /* REQUEST SENSE reads the last one */
        set_sense(m, 0, 0, 0);
    switch (op) {
    case 0x00:                                   /* TEST UNIT READY */
        (void)lun_ready(m);
        reply_none(m);
        return;
    case 0x03: {                                 /* REQUEST SENSE, fixed format */
        zero(b, 18);
        b[0] = 0x70;
        b[2] = m->sense[m->cur_lun][0];
        b[7] = 10;
        b[12] = m->sense[m->cur_lun][1];
        b[13] = m->sense[m->cur_lun][2];
        set_sense(m, 0, 0, 0);
        uint32_t n = cb[4] < 18u ? cb[4] : 18u;
        reply_in(m, n, n);
        return;
    }
    case 0x12: {                                 /* INQUIRY */
        if (cb[1] & 1u) {                        /* vital product data: not provided */
            fail(m, SK_ILLEGAL, 0x24, 0x00);
            reply_none(m);
            return;
        }
        zero(b, 36);
        b[0] = 0x00;                             /* direct access block device */
        b[1] = 0x80;                             /* removable */
        b[2] = 0x04;                             /* SPC-2 */
        b[3] = 0x02;                             /* response data format 2 */
        b[4] = 31;
        pad(b + 8, "MUNIX", 8);
        pad(b + 16, l->product, 16);
        pad(b + 32, "0.01", 4);
        uint32_t n = be16(cb + 3) < 36u ? be16(cb + 3) : 36u;
        reply_in(m, n, n);
        return;
    }
    case 0x1A:                                   /* MODE SENSE(6): header only, write-protected */
    case 0x5A: {                                 /* MODE SENSE(10) */
        unsigned page = cb[2] & 0x3Fu;
        if (page != 0x3Fu && page != 0x00u && page != 0x08u && page != 0x1Cu) {
            fail(m, SK_ILLEGAL, 0x24, 0x00);
            reply_none(m);
            return;
        }
        uint32_t n, alloc;
        if (op == 0x1Au) {
            zero(b, 4);
            b[0] = 3;                            /* mode data length */
            b[2] = 0x80;                         /* WP */
            n = 4;
            alloc = cb[4];
        } else {
            zero(b, 8);
            b[1] = 6;
            b[3] = 0x80;
            n = 8;
            alloc = be16(cb + 7);
        }
        if (n > alloc) n = alloc;
        reply_in(m, n, n);
        return;
    }
    case 0x1B:                                   /* START STOP UNIT */
    case 0x1E:                                   /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x35:                                   /* SYNCHRONIZE CACHE(10): nothing cached for writing */
    case 0x2F:                                   /* VERIFY(10) */
        reply_none(m);
        return;
    case 0x23: {                                 /* READ FORMAT CAPACITIES */
        if (!lun_ready(m)) { reply_none(m); return; }
        zero(b, 12);
        b[3] = 8;
        put_be32(b + 4, l->blocks);
        b[8] = 0x02;                             /* formatted media */
        b[10] = 0x02;                            /* 512-byte blocks */
        uint32_t n = be16(cb + 7) < 12u ? be16(cb + 7) : 12u;
        reply_in(m, n, n);
        return;
    }
    case 0x25:                                   /* READ CAPACITY(10) */
        if (!lun_ready(m)) { reply_none(m); return; }
        put_be32(b, l->blocks - 1u);
        put_be32(b + 4, 512);
        reply_in(m, 8, 8);
        return;
    case 0x28: {                                 /* READ(10) */
        if (cblen < 10u) { fail(m, SK_ILLEGAL, 0x24, 0x00); reply_none(m); return; }
        if (!lun_ready(m)) { reply_none(m); return; }
        uint32_t lba = be32(cb + 2), n = be16(cb + 7);
        if (lba >= l->blocks || n > l->blocks - lba) {
            fail(m, SK_ILLEGAL, 0x21, 0x00);     /* logical block address out of range */
            reply_none(m);
            return;
        }
        m->stats.reads++;
        if (!n) { reply_none(m); return; }
        if (!m->host_in || m->host_len < 512u) { /* phase error or a host buffer too small for one block */
            m->rd_left = 0;
            reply_in(m, 0, n * 512u);
            return;
        }
        m->rd_lba = lba;
        m->rd_left = n;
        m->rd_err = 0;
        m->cur = 0;
        m->buf_pos = 0;
        m->bst[0] = m->bst[1] = B_EMPTY;
        reply_in(m, 0, n * 512u);                /* the buffers fill as the data goes out */
        return;
    }
    case 0x2A: case 0xAA: case 0x8A:             /* WRITE(10 / 12 / 16) */
    case 0x2E: case 0x41: case 0x93:             /* WRITE AND VERIFY(10), WRITE SAME(10 / 16) */
    case 0x04:                                   /* FORMAT UNIT */
        m->stats.writes_refused++;
        fail(m, SK_DATA_PROTECT, 0x27, 0x00);    /* write protected */
        reply_none(m);
        return;
    case 0xFF:                                   /* Rockchip vendor command (specs peripherals.md § 2.3) */
        if (cblen >= 8u && cb[1] == 0xE0u && be32(cb + 2) == 0xFFFFFFFEu && be16(cb + 6) != 0u) {
            m->reboot_loader = 1;                /* acted on by the caller once the CSW has gone */
            reply_none(m);
            return;
        }
        /* the other codes (MaskROM entry, information blocks) are not provided */
        __attribute__((fallthrough));
    default:
        m->stats.unknown++;
        fail(m, SK_ILLEGAL, 0x20, 0x00);         /* invalid command operation code */
        reply_none(m);
        return;
    }
}

static void cbw(struct usbmsc *m, const uint8_t *p, unsigned len)
{
    /* BOT 6.2: valid = 31 bytes with the signature; meaningful = LUN and CB length in range */
    if (len != 31u || le32(p) != 0x43425355u || (p[13] & 0x0Fu) >= m->nlun || !p[14] || p[14] > 16u ||
        (p[13] & 0xF0u)) {
        m->stats.bad_cbws++;
        m->state = MSC_NEED_RESET;               /* BOT 6.6.1: both pipes stall until reset recovery */
        m->io->ep_stall(USBMSC_EP_IN, 1);
        m->io->ep_stall(USBMSC_EP_OUT, 1);
        return;
    }
    m->stats.cbws++;
    m->tag = le32(p + 4);
    m->host_len = le32(p + 8);
    m->host_in = (p[12] & 0x80u) != 0;
    m->cur_lun = p[13] & 0x0Fu;
    m->done = 0;
    m->status = 0;
    m->rd_left = 0;
    m->stall_after = 0;
    uint8_t cb[16];
    zero(cb, 16);
    for (unsigned i = 0; i < p[14]; i++)
        cb[i] = p[15u + i];
    scsi(m, cb, p[14]);
}

/* ---- callbacks ---------------------------------------------------------------------------------------------- */
void usbmsc_init(struct usbmsc *m, const struct usbmsc_io *io, struct usbmsc_lun *luns, unsigned nlun,
                 const char *serial)
{
    zero(m, sizeof *m);
    m->io = io;
    m->lun = luns;
    m->nlun = nlun > USBMSC_MAX_LUN ? USBMSC_MAX_LUN : (nlun ? nlun : 1u);
    m->mps = 512;
    unsigned i = 0;
    for (; serial && serial[i] && i < 12u; i++)
        m->serial[i] = serial[i];
    for (; i < 12u; i++)
        m->serial[i] = '0';
    m->serial[12] = 0;
}

int usbmsc_buffers(struct usbmsc *m, void *buf)
{
    if (!buf && (m->reading || m->have_pending || (m->state != MSC_OFF && m->state != MSC_IDLE)))
        return -1;
    m->buf = buf;
    m->bst[0] = m->bst[1] = B_EMPTY;
    if (buf && m->have_pending && !m->reading && m->state == MSC_IDLE) {
        m->have_pending = 0;
        cbw(m, m->pending, m->pending_len);
    }
    return 0;
}

void usbmsc_reset(void *ctx)
{
    struct usbmsc *m = ctx;
    m->config = 0;
    m->state = MSC_OFF;
    if (m->reading) m->abandoned = 1;
    m->have_pending = 0;
    m->io->ep_close_all();
}

void usbmsc_enum_done(void *ctx, unsigned speed)
{
    struct usbmsc *m = ctx;
    m->speed = (uint8_t)speed;
    m->mps = speed == 0u ? 512u : 64u;
}

void usbmsc_suspend(void *ctx, int suspended) { (void)ctx; (void)suspended; }

void usbmsc_media_changed(struct usbmsc *m, unsigned lun)
{
    if (lun < m->nlun) {
        m->sense[lun][0] = SK_UNIT_ATTENTION;
        m->sense[lun][1] = 0x28;                 /* not ready to ready change, medium may have changed */
        m->sense[lun][2] = 0;
    }
}

static void in_reply(struct usbmsc *m, const void *d, unsigned len, unsigned wlength)
{
    m->io->ep0_in(d, len < wlength ? len : wlength);
}

static void configure(struct usbmsc *m, unsigned cfg)
{
    m->io->ep_close_all();
    m->config = (uint8_t)cfg;
    if (cfg) {
        m->stats.configs++;
        m->io->ep_open(USBMSC_EP_IN, 2, m->mps);
        m->io->ep_open(USBMSC_EP_OUT, 2, m->mps);
        arm_cbw(m);
    } else {
        m->state = MSC_OFF;
    }
}

void usbmsc_setup(void *ctx, const uint8_t r[8])
{
    struct usbmsc *m = ctx;
    unsigned type = r[0], req = r[1], value = r[2] | r[3] << 8, index = r[4] | r[5] << 8, len = r[6] | r[7] << 8;
    uint8_t *d = m->ep0;
    if ((type & 0x60u) == 0x20u) {               /* class requests, interface 0 */
        if (req == 0xFEu && type == 0xA1u && index == 0u && value == 0u && len >= 1u) {   /* GET MAX LUN */
            d[0] = (uint8_t)(m->nlun - 1u);
            in_reply(m, d, 1, len);
        } else if (req == 0xFFu && type == 0x21u && index == 0u && value == 0u && len == 0u) {   /* BOT reset */
            m->stats.resets++;
            if (m->reading) m->abandoned = 1;
            m->have_pending = 0;
            m->io->ep_flush(USBMSC_EP_IN);       /* a packet of the abandoned command must not reach the next */
            m->retry = 0;
            m->io->ep_stall(USBMSC_EP_IN, 0);
            m->io->ep_stall(USBMSC_EP_OUT, 0);
            if (m->config) arm_cbw(m);
            m->io->ep0_status();
        } else {
            m->io->ep0_stall();
        }
        return;
    }
    if ((type & 0x60u) != 0u) {
        m->io->ep0_stall();
        return;
    }
    switch (req) {
    case 6: {                                    /* GET_DESCRIPTOR */
        unsigned dt = value >> 8, di = value & 0xFFu;
        if (dt == 1u) {
            in_reply(m, dev_desc, 18, len);
        } else if (dt == 2u || dt == 7u) {       /* configuration / other-speed configuration */
            unsigned mps = (dt == 2u) == (m->speed == 0u) ? 512u : 64u;
            config_desc(d, dt, mps);
            in_reply(m, d, CFG_LEN, len);
        } else if (dt == 6u) {                   /* device qualifier */
            in_reply(m, qual_desc, 10, len);
        } else if (dt == 3u) {
            unsigned n;
            if (di == 0u) { d[0] = 4; d[1] = 3; d[2] = 0x09; d[3] = 0x04; n = 4; }
            else if (di == 1u) n = string_desc(d, "MUNIX");
            else if (di == 2u) n = string_desc(d, "MUNIX AP30");
            else if (di == 3u) n = string_desc(d, m->serial);
            else { m->io->ep0_stall(); return; }
            in_reply(m, d, n, len);
        } else {
            m->io->ep0_stall();
        }
        return;
    }
    case 5:                                      /* SET_ADDRESS */
        m->io->set_address(value & 0x7Fu);
        m->io->ep0_status();
        return;
    case 9:                                      /* SET_CONFIGURATION */
        if (value > 1u) { m->io->ep0_stall(); return; }
        configure(m, value);
        m->io->ep0_status();
        return;
    case 8:                                      /* GET_CONFIGURATION */
        d[0] = m->config;
        in_reply(m, d, 1, len);
        return;
    case 10:                                     /* GET_INTERFACE */
        d[0] = 0;
        in_reply(m, d, 1, len);
        return;
    case 11:                                     /* SET_INTERFACE: alternate setting 0 only */
        if (value) m->io->ep0_stall(); else m->io->ep0_status();
        return;
    case 0:                                      /* GET_STATUS */
        d[0] = d[1] = 0;
        if ((type & 0x1Fu) == 2u)
            d[0] = (uint8_t)m->io->ep_stalled(index & 0xFFu);
        in_reply(m, d, 2, len);
        return;
    case 1:                                      /* CLEAR_FEATURE */
    case 3:                                      /* SET_FEATURE */
        if ((type & 0x1Fu) == 2u && value == 0u) {   /* ENDPOINT_HALT */
            unsigned ep = index & 0xFFu;
            if (ep != USBMSC_EP_IN && ep != USBMSC_EP_OUT) { m->io->ep0_stall(); return; }
            if (req == 3u || m->state == MSC_NEED_RESET) {
                m->io->ep_stall(ep, 1);          /* BOT 6.6.1: halts stay until reset recovery */
                m->io->ep0_status();
            } else {
                m->io->ep_stall(ep, 0);
                m->io->ep0_status();             /* first: EP0 and bulk IN share one TX FIFO on the AP30 [AP30
                                                    M13a], and the host reads the CSW only after this status stage */
                if (m->state == MSC_WAIT_CLEAR)
                    send_csw(m);                 /* the data phase ended with a STALL: now the status */
            }
            return;
        }
        m->io->ep0_stall();
        return;
    default:
        m->io->ep0_stall();
        return;
    }
}

void usbmsc_out(void *ctx, unsigned ep, const uint8_t *data, unsigned len)
{
    struct usbmsc *m = ctx;
    if (ep != (USBMSC_EP_OUT & 0x7Fu))
        return;
    if (m->state == MSC_IDLE) {
        if (m->reading || !m->buf) {             /* an abandoned fill still owns a buffer, or both are lent: wait */
            unsigned k = len < sizeof m->pending ? len : (unsigned)sizeof m->pending;
            for (unsigned i = 0; i < k; i++) m->pending[i] = data[i];
            m->pending_len = (uint8_t)k;
            m->have_pending = 1;
            if (m->reading) m->abandoned = 1;
            else if (m->io->buf_want) m->io->buf_want();
            return;
        }
        cbw(m, data, len);
    } else if (m->state == MSC_DATA_OUT) {       /* refused write data: taken and dropped; none of it is */
        m->buf_pos += len;                       /* processed, so the residue stays the whole length */
        if (m->buf_pos >= m->host_len || len < m->mps) {
            send_csw(m);
        } else {
            m->io->ep_arm(USBMSC_EP_OUT);
        }
    }
}

void usbmsc_in_done(void *ctx, unsigned ep)
{
    struct usbmsc *m = ctx;
    if (ep != (USBMSC_EP_IN & 0x7Fu))
        return;
    if (m->state == MSC_DATA_IN)
        data_in_next(m);
    else if (m->state == MSC_CSW) {
        if (m->reading) m->abandoned = 1;        /* a prefetch past what the host took */
        arm_cbw(m);
    }
}

int usbmsc_retry(struct usbmsc *m)
{
    if (!m->retry)
        return 0;
    if (m->state == MSC_CSW)
        send_csw(m);
    else if (m->state == MSC_DATA_IN)
        data_in_next(m);
    else
        m->retry = 0;
    return 1;
}
