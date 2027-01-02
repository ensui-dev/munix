<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Who owns what

MUNIX is worked on in four areas. Each area changes only its own paths; a change in another area's path is asked
of that area. Since 2026-12-24. This is how the regular work is divided; **a pull request from outside may touch any path.**

| Area | Paths |
|---|---|
| **Base** | `kernel/`, `arch/`, `soc/`, `boards/`, `drivers/`, `coreb/exec/`, `coreb/include/` (the core-B runtime), `sdk/` (the app and module ABI headers), `products/` (except the player's own interface, `products/ap30-player/ui/`), `tools/` (except the UI's generators below), `Makefile`, `.github/`, `services/storage/`, `services/usb/`, `services/usbdisk/`, `services/lend/`, `services/light/`, `services/hooks/`, `services/power/`, `services/powerloop/`, `services/input/`, `services/display/`, `services/appsrv/` (except the media services below), `services/apps/`, `services/apprun/`, `services/cardslot/`, `services/inflash/`, `services/cfgstore/`, `services/settings/`, `services/svcmod/`, `services/bt/`, `services/btsound/`, `apps/`; docs `releases.md`, `device_queue.md`, `design_review.md`, `building.md`, `new-firmware.md`, `ap30-player.md`, `bugs.md` (the file; each area writes its own entries), `owners.md`, `README.md`, `CONTRIBUTING.md` |
| **UI** | `ui/` (core, scene, pages, glyphs, theme, fonts, console), `products/ap30-player/ui/`, `services/res/`, the generators `tools/strokefont.py`, `tools/uitheme.py`, `tools/fontfile.py`, `tools/themefile.py`, `docs/ui_backlog.md`; text drawing and the font files (feature F-006) |
| **Media** | `services/player/`, `services/library/` (the tag readers, the folder pager, the library index), `services/favs/`, `services/appsrv/favs/`, `services/appsrv/library*/`, `services/browser/`, `services/image/`, `services/eq/`, `coreb/dsp/`, `coreb/modules/` (decoders and DSP stages); large folders and the library index (F-005), the Opus decoder (F-007), the picture decoder |
| **Builder** | `builder/`, `docs/builder.md` |

**Interfaces stay with the base:** `sdk/include/` (the app ABI and the service requests), the service structs
other areas link against (`services/*/include/` of base paths), the core-B module ABI. A change there is asked of
the base. The UTF-8 file names (`services/storage/fs.c`) are the base's: names are UTF-8, NUL-terminated, at most
255 bytes, whole characters (`fs_utf8_fit` cuts a copy at a character boundary).

**Shared files** (more than one area writes them; read them again just before writing, change only your own rows or
sections, keep the edit small):
* `docs/bugs.md`: each area appends its own bugs (numbers `M-NNN`: the highest + 1, taken just before appending);
* `docs/device_queue.md`: each area adds and updates its own tests' rows; the base orders the queue;
* test pages `docs/m*.md`, `docs/t*.md` and `tests/images/<name>/`: the area whose feature the test checks; for an
  existing page, the area that last ran it unless the base hands it over;
* `README.md`, `CONTRIBUTING.md`: the base; the other areas send it text.

Test images by area today: the base keeps the M and T test images it built (kernel, drivers, storage, USB, power,
input, display, apps, app loader); `t16` (pictures), `m8a`, `m8b`, `m12a` (playback, EQ) go to media; `t17`-`t19`, `t21`, `t23`
(fonts, screens, shell, scene, the UI as an app) go to UI; `t20` (the Bluetooth module, listen only), `t22` (emulator
calibration) and `t24` (USB power) are the base's. The products (`products/ap30-player/`, `products/stopwatch/`) are the
base's; the player's UI app and its player configuration are asked of UI and media. Its optional
parts (`products/ap30-player/<part>/`) are the base's too, except `library/`, which is media's, and `ui/`, which is the UI's.
