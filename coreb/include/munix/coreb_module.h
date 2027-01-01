/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B module ABI 1.6 (MUNIX specs architecture.md § 3.4, § 5.1; services.md § 10): codec modules
 * (MMOD_TYPE_DECODER, struct coreb_module) and DSP stages (MMOD_TYPE_DSP, struct coreb_dsp).
 *
 * A module is built from an ELF linked with its code at 0 and its data at
 * MMOD_DATA_LINK (tools/mkmod.py). The container is
 *     struct mmod_header | code image | data image | relocation words
 * Core A copies the code into a HIGHRAM0 code slot and the data into the
 * matching HIGHRAM1 data slot, applies the relocations, zeroes the bss and
 * tells the executive (COREB_R_MODULE) where the module's entry table is. A
 * container read into its code slot is not moved: its code runs where it
 * lies, behind the 64-byte header (so code is linked for any 8-byte-aligned
 * address).
 * A DSP stage is placed the same way, packed with the other stages into the
 * DSP code area (HIGHRAM0) and the DSP data area (HIGHRAM1), and registered
 * with COREB_R_DSP.
 *
 * Calls are made by the executive on its own stack, one at a time. A module
 * touches nothing but its own data slot and the buffers the executive passes;
 * it reaches the outside only through struct coreb_svc. No CRU, GRF, PMU,
 * DMAC1 or SYSRAM access (a coding rule: core B has no MPU).
 *
 * Included by core A, the executive, the modules and the host tests.
 */
#ifndef MUNIX_COREB_MODULE_H
#define MUNIX_COREB_MODULE_H

#include <stdint.h>

#define MMOD_MAGIC        0x444F4D4Du   /* "MMOD" */
#define MMOD_VERSION      1u
#define MMOD_TYPE_DECODER 1u
#define MMOD_TYPE_DSP     2u            /* 1.4: a DSP stage; formats[0] = its id */
#define MMOD_DATA_LINK    0x40000000u   /* link address of the data image (code links at 0) */
#define HIFI_REFUSED      (-1)
#define HIFI_LOST         (-2)
#define COREB_MOD_ABI     0x00010006u   /* module ABI major.minor = 1.6 (1.6: HIFI_REFUSED / HIFI_LOST; 1.5: svc->read_at; 1.4: DSP stages; 1.3: svc->continues; 1.2: svc->hifi_lpc /
                                           accel; 1.1: svc->size) */
#define COREB_MOD_MAGIC   0x4D42444Du   /* "MDBM": start of struct coreb_module */
#define COREB_DSP_MAGIC   0x5053444Du   /* "MDSP": start of struct coreb_dsp */

/* relocation word: bit 31 = the word lives in the data image (else code image), bit 30 = it points into the
 * data image (else into the code image), bits 0..29 = byte offset of the word in its image (multiple of 4) */
#define MMOD_REL_IN_DATA  0x80000000u
#define MMOD_REL_TO_DATA  0x40000000u
#define MMOD_REL_OFF      0x3FFFFFFFu

struct mmod_header {                    /* 64 bytes, little-endian, at the start of the file */
    uint32_t magic;
    uint16_t version, type;
    uint32_t abi;                       /* COREB_MOD_ABI the module was built for */
    char name[12];                      /* NUL-padded */
    uint32_t formats[2];                /* four-character codes the module decodes, 0 = unused; a DSP stage: its id, 0 */
    uint32_t code_size;                 /* code + rodata image, follows the header */
    uint32_t data_size;                 /* initialised data image, follows the code */
    uint32_t bss_size;
    uint32_t stack_need;                /* executive stack bytes a call may use (from the build) */
    uint32_t entry;                     /* offset of struct coreb_module in the code image */
    uint32_t nrel;                      /* relocation words, follow the data image */
    uint32_t crc;                       /* CRC-32 (IEEE 802.3) of everything after the header */
    uint32_t reserved;
};
_Static_assert(sizeof(struct mmod_header) == 64u, "mmod header");

#define FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define FMT_WAV  FOURCC('W', 'A', 'V', 'E')
#define FMT_FLAC FOURCC('f', 'L', 'a', 'C')
#define FMT_MP3  FOURCC('M', 'P', 'G', '3')
#define FMT_DSF  FOURCC('D', 'S', 'D', 'F')     /* DSD in a DSF file */
#define FMT_DFF  FOURCC('D', 'S', 'D', 'I')     /* DSD in a DSDIFF file */
#define FMT_OPUS FOURCC('O', 'p', 'u', 's')     /* Opus in Ogg (RFC 7845) */

/* What open() found. Samples come out of decode() as int32, MSB-aligned (full scale = the int32 range),
 * `channels` per frame, interleaved. */
struct coreb_stream_info {
    uint32_t rate;                      /* 1 .. COREB_RATE_MAX Hz (a module refuses anything else) */
    uint8_t channels, bits, pad[2];
    uint32_t frames_lo, frames_hi;      /* total frames, 0 = unknown */
};

/* executive services (versioned with the module ABI) */
struct coreb_svc {
    uint32_t abi;
    /* Next n bytes of the stream. Waits for core A's input; returns fewer than n only at the end of the stream or
     * when the executive aborts the call (flush, seek): the module then returns from decode() at once. */
    uint32_t (*read)(void *dst, uint32_t n);
    uint32_t (*skip)(uint32_t n);
    /* stream byte position of the next read */
    uint32_t (*pos)(void);
    void (*log)(const char *s);
    uint32_t (*time_us)(void);          /* core-B microseconds (SysTick based), wraps */
    /* 1.1: size of the whole stream in bytes (stream offsets 0 .. size), for seeking without an index */
    uint32_t (*size)(void);
    /* 1.2: HIFIACC FLAC filter in place (specs dualcore.md § HIFIACC): s[0 .. order) warm-up, s[order .. n)
     * residuals in, samples out; orders 3-32. 0 = done. HIFI_REFUSED: nothing ran, s is as it was, compute it yourself. HIFI_LOST: it failed
     * underway, s is worth nothing (before 1.6 both were -1: then count the block as corrupt). */
    int (*hifi_lpc)(int32_t *s, uint32_t n, const int32_t *qlp, unsigned order, unsigned shift);
    /* 1.2: accelerator experiment control (docs/design_review.md A3): COREB_ACC_MODE returns the mode core A chose;
     * COREB_ACC_VERIFIED / COREB_ACC_MISMATCH / COREB_ACC_CPU_US count (arg = how many / microseconds) */
    uint32_t (*accel)(uint32_t what, uint32_t arg);
    /* 1.3, valid during open(): 1 when this stream continues the previous one with no gap: the previous stream was
     * decoded by this same module to its end (decode() returned COREB_DEC_END), and nothing came between (no flush,
     * no seek, no silence written, no error). A module whose filters span samples (DSD) may then keep its state, so
     * the join is sample-exact; any module may ignore it. */
    uint32_t (*continues)(void);
    /* 1.5, valid only during open() and seek(): n bytes at stream offset off into dst, waiting for core A; fewer
     * only at the end of the stream, 0 when core A cannot answer (no support, an error, a flush) or the call is
     * invalid (outside open() / seek(), dst not in the module's data slot, n above COREB_DATA_SIZE). The sequential
     * stream does not move: after open() read() goes on where it was, after seek() at *byte_pos as before. For
     * lengths and exact seeks without an index (Ogg: the last page's granule, a bisection over pages). */
    uint32_t (*read_at)(uint32_t off, void *dst, uint32_t n);
};
#define COREB_ACC_MODE      0u
#define COREB_ACC_VERIFIED  1u
#define COREB_ACC_MISMATCH  2u
#define COREB_ACC_CPU_US    3u                  /* the modes (COREB_ACC_CPU / _HIFI / _VERIFY): coreb_proto.h */

/* decode() results besides a positive frame count */
#define COREB_RATE_MAX    1048575u      /* the largest rate a module reports (FLAC's 20-bit field) */
#define COREB_DEC_END     0             /* end of the stream */
#define COREB_DEC_EFORMAT (-1)          /* not this format / unsupported variant */
#define COREB_DEC_ECORRUPT (-2)         /* the data is broken */
#define COREB_DEC_ESHORT  (-3)          /* the input ended inside a frame or header */

struct coreb_module {
    uint32_t magic;                     /* COREB_MOD_MAGIC */
    uint32_t abi;                       /* COREB_MOD_ABI */
    /* 0..100: how sure the module is that these first bytes are its format */
    int (*probe)(const uint8_t *head, uint32_t len);
    /* start a stream (also the reset for the next stream with the same codec): parse the headers through svc.
     * Time: in a gapless change open() runs while the previous stream's last output plays out, about 150 ms of it at
     * 44.1 kHz (less at higher rates); an open() that takes longer leaves a silent gap (never older audio: the
     * executive keeps the played part of the ring silent, M-014). Keep it short: tables built at load, not here. */
    int (*open)(const struct coreb_svc *svc, struct coreb_stream_info *info);
    /* up to max_frames frames into out (max_frames * channels int32 words); frames, COREB_DEC_END or an error */
    int (*decode)(int32_t *out, uint32_t max_frames);
    /* reposition to `frame` (or the closest earlier point it can reach): sets *byte_pos to the stream byte offset
     * where core A must restart the input and *actual to the frame decode() will return next */
    int (*seek)(uint32_t frame, uint32_t *byte_pos, uint32_t *actual);
    void (*close)(void);
};

/* A DSP stage (1.4; services.md § 10): runs in place on each decoded block, after the codec and before the PCM ring,
 * in the executive's 32-bit samples (MSB-aligned, interleaved). Stages run in the order of their stage numbers. Like a
 * codec module it touches only its data and the block it is given; it may not call svc->read and friends (it gets no
 * svc). All calls come from the executive's main loop, between two decode calls. */
#define COREB_DSP_IDENTITY 1            /* configure(): the parameters make the stage a no-op: the executive skips it */
struct coreb_dsp {
    uint32_t magic;                     /* COREB_DSP_MAGIC */
    uint32_t abi;                       /* COREB_MOD_ABI */
    uint32_t id;                        /* four-character code, = the container's formats[0] */
    /* New parameters (len bytes at params, copied by the stage: the area is reused) made by the stage's core-A half
     * for output rate `rate` and `channels` (1-2). 0 = run, COREB_DSP_IDENTITY = skip run() (the samples pass
     * untouched), < 0 = refused (the stage keeps its previous parameters). The filter state is kept. */
    int (*configure)(const void *params, uint32_t len, uint32_t rate, unsigned channels);
    /* frames frames of `channels` interleaved samples, in place */
    void (*run)(int32_t *pcm, uint32_t frames, unsigned channels);
    /* forget the past samples (a flush or a seek: no tail rings into what follows) */
    void (*reset)(void);
};

#endif /* MUNIX_COREB_MODULE_H */
