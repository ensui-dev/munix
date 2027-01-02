/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The MUNIX app container (.mapp, container version 1; specs architecture.md § 5.1), built on the host by
 * sdk/tools/mkapp.py from an app ELF linked by sdk/app.ld:
 *
 *     struct mapp_header (128 bytes) | code image | data image | relocation words
 *
 * The code image (code + read-only data) is linked at 0, the data image at MAPP_DATA_LINK, the bss follows the
 * data. Each relocation word names a 32-bit word that holds an absolute address: bit 31 set = the word lies in the
 * data image (else in the code image), bit 30 set = it points into the data image (else into the code image); the
 * loader adds that image's load address. sha256 covers everything after the header. All fields little-endian.
 */
#ifndef MUNIX_MAPP_H
#define MUNIX_MAPP_H

#include <stdint.h>

#define MAPP_MAGIC        0x5050414Du   /* "MAPP" */
#define MAPP_VERSION      2u
#define MAPP_TYPE_APP     1u
#define MAPP_TYPE_WASM    2u            /* a WebAssembly module for the VM (M11b): the code image is the module padded
                                           to 4 bytes, `entry` its exact length; bss_size: the bytes of its
                                           memory it uses (0: whole pages), what lies behind them is out of bounds;
                                           no data image, relocations */
#define MAPP_VM_FAILED    0x564D0000u   /* the VM's exit code when it ended the module, with why in the lower half (apps/wasmvm):
                                           no code of a module's own can be told apart from it by accident */
#define MAPP_TYPE_SERVICE 3u            /* a service of the system, loaded on demand (services/svcmod): laid out as an
                                           app; only from the firmware slot's resource store, never from a card. perms
                                           is 0: its capability slots are the ones its host grants, slot 0 = the host */
#define MAPP_SVC_EV_STOP  0x80000000u   /* sys_wait() bit of a service: end soon (return from app_main), or be ended */
#define MAPP_TYPE_CONFINED 4u           /* native code that can't leave its own memory, which the system checks at every start
                                           (sdk/tools/confine.py makes it). The data image is linked MAPP_CONFINED_LOW behind
                                           MAPP_DATA_LINK and relocations are in the data only; stack_size is the app's own
                                           stack; flags bits 8-12 and 16-20: the windows, 2^n bytes for code and data */
#define MAPP_CONFINED_LOW  256u
#define MAPP_CONFINED_SLOP 256u
#define MAPP_DATA_LINK    0x40000000u
#define MAPP_REL_IN_DATA  0x80000000u
#define MAPP_REL_TO_DATA  0x40000000u
#define MAPP_REL_OFF      0x3FFFFFFFu

#define MAPP_F_FULLSCREEN 0x1u          /* the whole panel, no status bar */
#define MAPP_F_POOL       0x2u          /* ABI 1.4: the app gets what it declares and no more; the rest of its arena is a pool
                                           for SYS_MEM_GET. Without it the rest is its heap, as before 1.4 */

/* permissions (§ 5.4); each grants the capability slot of the same number (munix/app.h) */
#define MAPP_P_DISPLAY    0x1u          /* draw into the app's window (or the panel, fullscreen) */
#define MAPP_P_INPUT      0x2u          /* key and wheel events while in the foreground */
/* ABI 1.3 (services.md § 2); PLAYER, SETTINGS and SYSTEM are granted to system apps only (bundled or signed) */
#define MAPP_P_PLAYER     0x4u          /* audio.control: the player's commands, DSP chain and status page */
#define MAPP_P_MUSIC      0x8u          /* fs.music.read: the folder browser over the music volumes */
#define MAPP_P_SETTINGS   0x10u         /* settings.system: the system's settings keys */
#define MAPP_P_SYSTEM     0x20u         /* power.control: battery, USB, power-off, screen policy, kept state */
#define MAPP_P_FONT       0x40u         /* fonts.read: glyphs from the system's font files (any app; F-006) */

#define MAPP_P_DATA       0x80u         /* data.own: one record of its own on the card (any app; munix/svc_data.h) */

#define MAPP_STACK_MIN    1024u
#define MAPP_ID_LEN       32u
#define MAPP_NAME_LEN     16u
#define MAPP_APPVER_LEN   32u             /* an app's version as text, its NUL included */

struct mapp_header {
    uint32_t magic;
    uint16_t version, type;
    uint32_t abi;                       /* app ABI the app was built for (SYS_ABI_VERSION, major.minor) */
    uint32_t flags;                     /* MAPP_F_* */
    uint32_t perms;                     /* MAPP_P_* it asks for */
    uint32_t reserved;                  /* 0 */
    uint32_t code_size, data_size;      /* bytes in the file, multiples of 4 */
    uint32_t bss_size;
    uint32_t stack_size;                /* bytes, multiple of 8, at least MAPP_STACK_MIN */
    uint32_t entry;                     /* offset of _start in the code image, Thumb bit set */
    uint32_t nrel;                      /* relocation words */
    char id[MAPP_ID_LEN];               /* reverse-DNS id, NUL-padded */
    char name[MAPP_NAME_LEN];           /* shown in the launcher, NUL-padded */
    uint8_t sha256[32];                 /* of code image | data image | relocation words */
    char app_version[MAPP_APPVER_LEN];  /* the app's own version as it is shown ("1.2.0", "2027.1.2-beta"), NUL-padded */
};
_Static_assert(sizeof(struct mapp_header) == 160, "mapp header size");

#endif
