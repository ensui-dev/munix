<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# MUNIX

A free, modular nanokernel and firmware for the Rockchip **RKNanoD** (dual Cortex-M3,
1 MiB SRAM). First board: the **Hidizs AP30** music player. The SoC layer is kept apart
from board support, so other RKNanoD boards (next: Snowsky Echo Mini) can follow.
MUNIX is built for hardware devices in general, not for one product: the kernel, services and UI are generic;
what a board is (pins, panel size and shape) lives in its board file, and anything product-specific (a screen, a
theme, an app) is a separate component that a product's manifest chooses.

Status (2026-12-27): **every milestone up to M7 has passed on a device** (build tooling, kernel core, core B, display, input,
storage, audio out), and so have M10 (apps from the microSD), M11 (protection without an MPU) and M12b (the settings
store). [namix](https://namix.ensui.dev), the AP30 player ([how it is built](docs/ap30-player.md)), puts it together: folders, WAV, FLAC, MP3, DSD and Opus without gaps, covers, an EQ,
themes. It has been in daily use on a device since 2026-12-26. Still to run on the device in full:
M8a, M8b, M12a and the last part of M13a; [docs/device_queue.md](docs/device_queue.md) lists them in order, and the
records are in [tests/results/](tests/results/).
MUNIX is a developer project: there is no release for end users yet.
How far the alpha, beta and v1 releases are, and what each still waits for: [docs/releases.md](docs/releases.md).

## Documentation
**https://munix.ensui.dev** ([ensui-dev/munix-docs](https://github.com/ensui-dev/munix-docs)): architecture,
the subsystem specifications MUNIX is written from, and every milestone's test procedure and results.
The AP30 hardware itself is documented at **https://ap30.ensui.dev**.

**Before you flash anything:** test images replace the AP30's firmware in its FW1 slot. Have a working recovery
path first (loader USB mode, a backup of FW1: https://ap30.ensui.dev/guides/recovery). This software comes with
no warranty (GPL-2.0 § 11-12); you can brick or damage your device. MUNIX is not affiliated with Hidizs or Rockchip.

## Layout
```
arch/armv7m/        own ARMv7-M core-register header (no CMSIS); kernel CPU port (BASEPRI, PendSV switch)
soc/rknanod/        SoC layer: register headers (from the TRM), startup, vectors, linker fragment, soc.toml
boards/ap30/        board.toml: pin roles, never-touch pins, key ladder
boards/ap30/radio/  the Bluetooth module's supply and its UART, as one interface
kernel/             kernel core (M2): tasks, O(1) scheduler, notifications, endpoints with priority
                    inheritance, tickless timers, watchdog check-in (munix/kernel.h, munix/port.h); task seals and
                    guard zones (M11); kernel/user: syscalls (M10); kernel/guard: the integrity monitor (M11)
soc/rknanod/kport/  RKNanoD kernel port: monotonic clock (TIMER ch1), deadline (TIMER ch0), watchdog
soc/rknanod/coreb/  core-B control from core A (M3): PD_HIGH power, load, start, kill switch, mailbox doorbell; module loader (M8b)
soc/rknanod/vop/    VOP (i8080 LCD bus) driver (M4): modes, timing, FIFO drain before mode changes
soc/rknanod/pwm/    PWM driver (M4): backlight
soc/rknanod/dmac/   DMAC1 driver (M4, M6): memory-to-peripheral and peripheral-to-memory, linked-list chaining
soc/rknanod/clk/    system clock change (M4): PLL, core / APB dividers, SRAM response cycles
soc/rknanod/coreclk/  core A at a quarter of its speed while the screen is off, for every firmware's power manager
soc/rknanod/adc/    SAR-ADC driver (M5): polled single conversions
soc/rknanod/mshc/   SD/MMC hosts + card layer (M6): command allow-list, PIO or DMAC1 reads; guarded PIO block writes
                    only with the option `writes` (M12b, D-017)
services/bt/        the Bluetooth module's protocol, hardware-free (host-tested, T27)
services/btsound/   what plays where: a Bluetooth device or the cable, its keys, connecting by itself (host-tested)
services/storage/   storage service (M6): partition maps + write guard, FAT32 / exFAT reader (host-tested); block server (M10b);
                    pace.c: when work that can wait may use a device beside the music (D-050, T33)
services/cfgstore/  settings store (M12b): a ring of checksummed slots in MUNIX's area of part 1 (host-tested, power cuts)
services/powerloop/ the battery, Power held and the screen's idle time in one call of a firmware's main loop
products/ap30-player/{usb,themes,fonts,eq,favs,bluetooth}/  parts of the player that start themselves and can be left out
products/ap30-player/workram/  16 KiB that the USB drive and the library use in turns; comes with either
products/ap30-player/library_favs/  the favourites as a list of the library; comes with both
services/usbdisk/   USB storage mode: the tasks around services/usb, as a part that can be left out
services/apprun/    runs one app from the slot's store: read, checked, started, started again after a crash
services/appfiles/  the apps on a card or the internal volume (at the top, in any folder there): listed with the reason for those that can't run, and read
services/cardslot/  the memory card's slot as a block device: swaps, a card that stops answering, damaged places
services/inflash/   the storage inside the device: firmware files, the user's volume, MUNIX's own area; what may be written
services/hooks/     calls into a firmware's main loop for services that need them; services/lend/: a buffer with two users
services/svcmod/    services loaded on demand (D-041): start, stop, forced end, one RAM slot each (host-tested, T26)
services/settings/  settings service: typed settings checked at load, and when to write them (host-tested)
soc/rknanod/i2c/    I2C0-2 masters, polled, pin routes A/B/C (M7)
soc/rknanod/uart/   UART1, route A, 8N1: receive by interrupt, given out as bursts between pauses (T27)
soc/rknanod/i2s/    I2S1 transmitter, master mode, DMA fed, I2S1A pins; I2S0 receiver on the internal ACODEC (M7)
soc/rknanod/acodec/ ACODEC input side (M7c): reference, ADC, input mux, mic boost, its I2S transmitter to I2S0
soc/rknanod/usb/    USB OTG controller, device mode (M13a): PHY / clocks, core reset, events served in the owner task, EP0, bulk
drivers/cs43198/    CS43198 DAC: control port, identification, headphone detect, playback set-up and power (M7)
services/input/     input service (M5): ladder / Power key / wheel -> event queue, lossless wheel detents
boards/ap30/panel/  AP30 panel driver (M4): stock init sequence as data, windows, fills
ui/console/         text console with an original 5x7 font (M4; font source tools/font5x7.txt, tools/fontgen.py)
ui/core/            UI core: MUNIX Sans text and the design system's components (bars, lists, windows, progress, icons) on a canvas
                    in the board's memory order, inside the panel's shape; fonts and themes generated per product and board
ui/scene/           a screen as nodes: only what changed is drawn again (MIT)
ui/pages/           the screens of a small firmware: a stack with Back, lists, settings rows, key hints, popups (MIT)
ui/glyphs/          a cache for the letters an app reads from a font file (F-006)
ui/theme/           UI design-system tokens (draft): spacing, type roles, bars, lists, colour roles per theme (specs ui.md)
ui/fonts/           MUNIX Sans, our own UI font as strokes (D-027); tools/strokefont.py renders it smooth or pixel at any size
products/ap30-player/ui/  the player's own interface: the UI app and, in it,
  screens/          a music player's screens (main menu, lists, Now playing) and its own components (now-playing bar, volume, cover),
                    on ui/core
  scenes/           the same screens built from the scene's nodes
  shell/            the UI shell: navigation from input events, settings through the settings service, partial redraws
coreb/              core-B executive (runs on core B, own ELF) and the shared protocol (munix/coreb_proto.h:
                    control block, SPSC rings, audio engine); codec modules in coreb/modules/ (module ABI:
                    munix/coreb_module.h; wav/, dsd/ and our own flac/, mp3/ and opus/ decoders); coreb/dsp/peq/: the EQ stage
sdk/                MIT app SDK (M10): munix/sysno.h + sys.h (libsys), app.h (start block, display / input),
                    mapp.h (container), src/crt0.c + libc.c, app.ld, tools/mkapp.py (ELF -> .mapp)
apps/               sample apps on the SDK (MIT): hello, crash, snake (M10b), appmenu, a home screen (T29), corrupt (M11a); wasmvm, the WebAssembly
                    VM, our own interpreter (M11b); snake_vm and wasmtest: modules for the VM
services/apps/      app loader (M10b): .mapp checks (SHA-256, ABI, sizes), in-place relocation and layout
services/player/    player service (M10b): the M8b engine as a task (core B, modules, feed, output, seek / skip / pause);
                    EQ coefficients in fixed point (M12a)
services/library/   tag readers (M12a): ID3v2 / ID3v1, FLAC Vorbis comments, WAV RIFF INFO (host-tested, fuzzed)
services/library/index/  a card's music sorted by title, artist, album and genre, as a file (host-tested, power cuts; not on the device yet)
services/appsrv/    the app server: player, folder browser, settings, system, fonts, themes and apps from the card, one component each
services/browser/   folder browser: a volume's folders sorted, up to 4096 entries
services/eq/        the EQ's core-A half: bands and preamp into the core-B stage's coefficients
services/image/     JPEG decoder for cover art (host-tested, fuzzed)
services/power/     power manager: screen off, pocket control, idle timeout, the pause when USB power arrives
services/res/       the slot's resource store (UI app, codec modules, fonts), read from the internal flash
services/display/   display service: full frame buffer in the panel's native order, DMA flushes paced at the panel period
services/usb/       USB mass storage, read-only (M13a): descriptors, Bulk-Only Transport, SCSI, loader-reboot command
project.mk          what a firmware in a folder of its own includes (docs/new-firmware.md); tools/new_project.py makes an empty one
tools/host_test.py  tests on the PC that name the parts they use (tests/host/*.toml), also for a firmware of its own
tests/kit/          stand-ins for the SDK, for app code that a test runs on the PC
tools/datafile.py   finds a data file: in the project first, then in MUNIX
tools/gen.py        TOML manifests -> config.h, linker script, memory/licence reports, NOTICE (+ conflict and provenance checks)
tools/uidraft.py    UI drafts: every screen and component from a tokens file on a board's panel (size, shape), all themes
tools/strokefont.py MUNIX Sans: the stroke renderer (smooth / pixel), previews, and ui/core's font tables (per product and board)
tools/uitheme.py    ui/core's theme tables: sizes, colours in RGB565, text roles, icons and sprites (per product and board)
tools/mkmod.py      module ELF -> .mmod container for core B (relocations, CRC; coreb/include/munix/coreb_module.h)
tools/fuzz_modules.sh  libFuzzer + ASan / UBSan on the core-B codec modules (tests/host/fuzz_module.c; regressions
                    in tests/host/fuzz_regress/, replayed by make test)
tools/fuzz_apps.sh  libFuzzer + ASan / UBSan on the app loader, the WebAssembly interpreter, the tag readers and the
                    USB mass-storage class
tools/usbip_msc.py  USB/IP client: tests a mass-storage image exported by ap30emu (--usbip) against disk images
tools/usbreboot.py  sends the loader-reboot vendor command to a MUNIX player attached as a USB disk (Linux, SG_IO)
tools/m10b_card.py  the M10b card folder: the sample apps and three files the launcher must refuse
tools/linkcheck.py  post-link check: every linked input comes from a declared component
third_party/        vendored third-party trees; APPROVED.toml = registry of approved exceptions (one: the CELT
                    tables of RFC 6716, BSD-3-Clause, in the Opus module)
builder/            choose the parts of a firmware, see what each limit has left, build it: [docs/builder.md](docs/builder.md)
tools/mkimage.py    RKnanoFW image builder and checker (`build`, `info`)
tools/tests/        host unit tests (python unittest)
tests/images/t0/    T0 "hello" image: CPU probes, loader handoff, reset behaviour
tests/images/m2/    M2 self-test image: IPC / notification / timer timings, watchdog test
tests/images/m3/    M3 self-test image: core B start, probes, echo, exclusives, fault and restart, PD_HIGH
tests/images/m3b/   M3b: DMAC1 reach into HIGHRAM / PMU-SRAM, IRQ routing seen by core B, audio ring streamed from HIGHRAM1 (R2 / R3)
tests/images/m4/    M4 self-test image: panel bring-up, write modes, byte / half-word order, frame times
tests/images/m4d/   M4 part 2 image: DMA flushes, CPU time free, tearing, 200 MHz bus timing
tests/images/m4n/   native-orientation panel writes (DI-17): MADCTL sweep, tearing by write order, refresh beat
tests/images/m5/    live input and power monitor (T3): ladder timing, wheel poll vs edge IRQ, PLAYON, VBUS, battery, power-off
tests/images/m5b/   M5 part 2: input service monitor, power-off by the key, charge screen, 4.4 mm detect with pull-ups
tests/images/m6a/   storage read-only (T4): SD vs MMC, registers, ST-5 reads, PIO throughput, FW2 CRC
tests/images/m6b/   storage part 2: partition map + guard, FAT32 / exFAT listings, file CRC, DMA vs PIO
tests/images/m7a/   DAC bring-up, silent (T5): ID over I2C, audio-line test, live headphone detect
tests/images/m7b/   first sound (T5): sine at six rates, measured rate, reclock times, line test, power-down
tests/images/m7c/   M7 finish (T5): 10-minute soak, power-down / power-up, ACODEC ADC microphone probe
tests/images/m7d/   M7c with the ACODEC input power switches (LICFG4) on and raw RX words: microphone probe, second try
tests/images/m8a/   M8 first half: WAV files from the microSD through the M7 audio path, gapless same-rate joins, 30-minute soak
tests/images/m8b/   M8 second half: the audio engine on both cores, WAV, FLAC and MP3 modules on core B, gapless, pause / skip / seek
tests/images/m10a/  M10 first half: user tasks (unprivileged app, syscalls, crashes end only the app)
tests/images/m10b/  M10 second half: apps from the microSD while music plays (launcher, display / input services, kill chord, player)
tests/images/m11a/  M11 first half: corruption detected and recovered (guard zones, task seals, integrity monitor, reboot to music)
tests/images/m11b/  M11 second half: the interpreted tier (the WebAssembly VM as a system app, hostile modules trapped)
tests/images/m12a/  M12 part 1: the parametric EQ on core B (fixed-point coefficients on core A, presets, time budget); tags
tests/images/m13a/  M13 part 1: USB mass storage, read-only (internal user volume + microSD), loader-reboot vendor command
tests/images/m12b/  M12b: the settings store, MUNIX's first flash writes (its own area only, through the write guard)
tests/images/t17/   T17: MUNIX Sans on the device: every generated font in the frame buffer, with its draw time
tests/images/t18/   T18: the UI screens on the device: every screen, theme and font style, with the draw times
tests/images/t19/   T19: the UI shell on the device: navigation, settings, partial redraws, over a fake library
tests/images/t21/   T21: the UI scene against full redraws
tests/images/t22/   T22: calibration probes for the emulator
tests/images/t23/   T23: the UI as an app
tests/images/t20/   T20: the Bluetooth module, listen only: every byte it sends after power-up, at four rates
tests/images/t24/   T24: USB power arriving silences the output: do two lines at stock's level change it?
tests/images/t25/   T25: the first files written on a microSD card (a spare one)
tests/images/t26/   T26: a service loaded on demand: start, work, stop, a crash, a hang, a hundred rounds
tests/images/t27/   T27: the talk with the Bluetooth module, by hand: search, connect, keys, leave
tests/images/t28/   T28: how long writes to the internal flash take, by size and order (MUNIX's own area only)
tests/images/t29/   T29: apps from the card: a home app opens one, and comes back when it has ended
tests/images/t30/   T30: the first files on the internal volume, with checksums of the whole storage before and after
tests/images/t31/   T31: what the chip does with a store to its boot ROM (a null pointer): a bus fault, or nothing
tests/images/t32/   T32: can the core's data watchpoints catch a store through a null pointer
tests/images/t33/   T33: files written on the card while music plays from it, without a gap
tests/images/t10/   T10: timing calibration on both cores, VOP CON write after a store, I2S alignment after an underrun
tests/images/t11/   T11: storage read tuning (DMA burst, read size, spinning or sleeping during the DMA)
tests/images/t12/   T12: input wake-ups (fixed sampling against the low-wake mode)
tests/images/t13/   T13: the display service against direct drawing (free CPU, flush time, tearing)
tests/images/t14/   T14: core A at 200 / 100 / 50 MHz while the music plays
tests/images/t15/   T15: the power manager (screen off, pocket control)
tests/images/t16/   T16: cover art
tests/images/t36/   T36: sound over Bluetooth: the DAC's tone with a speaker connected, each output line by turns
products/ap30-player/  namix, the "AP30 player" preset: the base, the UI app, the codec modules, the EQ, the power manager
                    (the alpha's image; docs/ap30-player.md)
products/stopwatch/ a small complete firmware that is not a player: where to start (docs/new-firmware.md)
tests/host/         kernel core unit tests on a fake port, core-B ring tests (run by `make test`)
tools/blinkdecode.py decodes a test image's backlight blink code from a phone video
docs/               building.md, new-firmware.md (writing your own), releases.md, bugs.md, owners.md, ap30-player.md, ui_backlog.md; a page per test image (m*.md, t*.md);
                    device_queue.md: every run that waits for the device, in order, with the shared flash / restore routine
                    design_review.md: every choice once taken from the stock firmware, its alternatives, the verdict and the experiments
```

## Quick start
```
make            # builds build/t0/T0.IMG and checks it
make test       # host unit tests
```
See [docs/building.md](docs/building.md) and, before putting anything on a device,
[docs/t0.md](docs/t0.md).

## Licences
* Kernel, SoC layer, drivers, board support, services, tools: **GPL-2.0-only**
  ([LICENSES/GPL-2.0-only.txt](LICENSES/GPL-2.0-only.txt)), with the **MUNIX module and application exception**
  ([LICENSES/exceptions/MUNIX-module-exception.txt](LICENSES/exceptions/MUNIX-module-exception.txt), draft):
  changes to MUNIX and code linked into the kernel image stay open; separately built apps and codec modules
  that use only the documented module interface may carry any licence. Summary: [COPYING](COPYING).
* SDK (public app headers, libsys, app linker script, mkapp) and the sample apps in `apps/`: **MIT**
  ([LICENSES/MIT.txt](LICENSES/MIT.txt)). So are the UI's parts an app builds on: `ui/core/`, `ui/scene/`, `ui/pages/`, `ui/theme/`
  and MUNIX Sans, and of the player's interface `scenes/` and `screens/`.
* The four CELT tables of RFC 6716 in the Opus module: BSD-3-Clause (`third_party/APPROVED.toml`, D-038).
* `research/libxaac/`: Apache-2.0 (built with the Apache-2.0 libxaac sources; never part of an image).

Every source file states its licence in an `SPDX-License-Identifier` line.

## Taking part
Everybody is welcome: [CONTRIBUTING.md](CONTRIBUTING.md) says where to start, with or without a player. Security problems:
[SECURITY.md](SECURITY.md). How we treat each other: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## Clean-room note
MUNIX is written from behavioural specifications, the public Rockchip TRM and datasheets,
and Arm architecture documentation. It contains no code from vendor firmware or SDKs.
