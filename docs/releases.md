<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Releases: alpha, beta, v1

Milestones (M0-M14) are engineering steps. Releases are counted separately, and this page tracks how far each
release is. The definitions are in the specification (architecture.md § 11.1). Two things carry their own version:
* **the kernel**: everything apps and core-B modules are built against (app ABI, module ABI, system call numbers,
  the `.mapp` / `.mmod` containers, the image format, the updater);
* **the player**: the product on top of the kernel (UI, library, settings).

The kernel can reach v1 before the player does.

Status: 2026-12-24. Marks: **done**, **built** (built and checked in ap30emu, waiting for the device), **open**
(not started), **waits** (blocked on a decision in the last section).

## Alpha: a read-only player you can use
For the developer and a few people who know the recovery path (D-019). Settings are kept across power-offs (D-018);
the library index and favourites come with the beta.

| # | Gate | State |
|---|---|---|
| A-1 | Device runs passed: [M8a](m8a.md), [M8b](m8b.md), [M12a](m12a.md), [M13a](m13a.md) R3, [T14](t14.md), [T15](t15.md), [M3b](m3b.md) R2 ([device queue](device_queue.md)) | **built**; about 4 hours on the device |
| A-2 | The "AP30 player" preset (D-031 to D-033, architecture § 6.6): the base image (kernel, drivers, core services behind versioned service interfaces: player with its DSP chain and status page, settings, browser data, power, USB) plus the bundled default UI app, the codec modules and the EQ as a DSP module | **built** (2026-12-24): [AP30 player](ap30-player.md): the base with the player and its DSP chain (the EQ as the core-B stage `PEQB`), the codec modules read from the slot's resource store, the bundled UI app ([T23](t23.md)) on the services' interfaces, the power manager, USB storage (read-only), both volumes (the microSD and the internal user volume); emulator-checked, the device run queued ([device queue](device_queue.md) row 25) |
| A-3 | A minimal player UI (D-025, D-026): main menu (Now playing, Folders, Library greyed, Settings) with a now-playing bar; folder and file browser; Now playing in two layouts; Play key = play / pause; wheel = volume, with a setting for other wheel behaviour; dark and light themes; row size and accent as settings | **built and run**: components, screens, covers ([T18](t18.md)) and the shell (navigation, settings, partial redraws; [T19](t19.md) **R1 pass 2026-12-23**); polish points in [ui_backlog.md](ui_backlog.md) |
| A-4 | A 2-hour mixed-use soak without a reboot or an underrun | **open** (after A-2) |
| A-5 | The vendor reboot reaches loader mode, so an alpha can always be left without the button combination | **built** (M13a R3) |
| A-6 | The settings store (volume, EQ, last position, theme, wheel behaviour), surviving power cuts (D-017 stage 1, D-018): a ring of checksummed slots in MUNIX's own area, the last 1 MiB of part 1 | **built**: [M12b](m12b.md), host-tested, and in ap30emu through power cuts at chosen bytes (torn and unreadable sectors); device run to come. The settings service on top (`services/settings`: typed fields, when to write) is host-tested; in the AP30 player since 2026-12-24 behind the option `flash_settings` (off: a RAM store), switched on once M12b passes on the device |
| A-7 | A tagged release with published hashes and an install / recovery guide for the few testers (D-019) | **open** |

## Beta: daily-driver complete (M12 and M13 done)
For testers beyond the developer.

| # | Gate | State |
|---|---|---|
| B-1 | Storage writes: FAT32 writes, the library index, favourites by path (D-017 stage 1; the settings store comes with the alpha), then USB writes from the computer (stage 2) | **open** |
| B-2 | Our updater: FW2 = previous good, header-last writes, trial boot, rollback (D-010), the return to the official firmware (D-017 stage 3) | **open** |
| B-3 | M12's criteria: a week of daily use without a reboot; an unclean power cut does not force a library rebuild; favourites survive a card swap | **open** (after B-1) |
| B-4 | Format decisions settled: DSD128, EQ band budget | **waits** for N7, N8 (M12a) |
| B-5 | A released USB identity in place of the test PID 1209:0001 (D-020: pid.codes; the alpha testers get the test PID) | **open**; application drafted when the beta is near |

## Kernel v1: interfaces frozen
After v1, anything built for 1.x keeps working.

| # | Gate | State |
|---|---|---|
| K-1 | A beta in use long enough to show what the ABIs miss; then the freeze: app ABI (now 1.1), module ABI (now 1.3), containers, settings and library on-disk formats | **open** |
| K-2 | The updater proven repeatedly: power cuts at random points during updates (dozens of runs), failed trial boots rolling back, the return to the official firmware | **open** (after B-2) |
| K-3 | Robustness: multi-day soaks, power cuts during writes, a real battery rundown (the thresholds use stock's figures now), fuzzing of every card-data parser (FAT32 / exFAT, tags, JPEG; the codec modules are fuzzed already) | **open** |
| K-4 | More than one AP30 unit (flash, panel and DAC may differ between batches) | **waits** for N11 |
| K-5 | Every [design review](design_review.md) experiment answered on the device; no release-blocking bug | **open** |
| K-7 | The service interfaces versioned and frozen with the ABIs (D-031): player (commands, DSP chain, status page), settings, browser data, power, USB; a UI app built only against them | **open** |
| K-6 | Reproducible release images with published hashes (GitHub releases, D-024); recovery documentation for users | **open**; builds are already reproducible (`SOURCE_DATE_EPOCH`) |

## Player v1
Kernel v1, plus:

| # | Gate | State |
|---|---|---|
| P-1 | The player UI and library finished | **waits** for N1 |
| P-2 | Our own AAC decoder, AAC-LC first (D-021); until then AAC files are skipped with a reason | **open** |
| P-3 | Bluetooth: MUNIX powers and switches the JieLi chip (D-022) | **open**; control lines partly mapped (peripherals.md § 3) |
| P-4 | USB DAC mode: the audio path handed to the Realtek chip, as stock does (D-022) | **open**; switch GPIOs known from stock, roles not yet |
| P-6 | Presets on the base image (D-033): "AP30 player" and a minimal one; the EQ and later DSP stages as core-B modules (D-032) | **open** |
| P-7 | The configurator (D-033): choose by needs, live size and fit against the board | **later**; after player v1 unless it proves easy |
| P-5 | Non-ASCII text in tags and folder names: font files on the user volume or the microSD, the image keeps ASCII only (D-023) | **open** |

## Decisions needed from the developer
Grouped by the release they block. Each one is answered here when it is taken, and the decision log
(`decisions.md`) gets a D-number where it shapes the design.

| # | For | Decision | What is known | State |
|---|---|---|---|---|
| N1 | Alpha | The player UI: screens, navigation, what the keys and wheel do, where covers are shown | display and input services, text, cover decoding and the library scan exist; stock's layout is not a model to copy | **decided** D-025 (home screen, Play key, wheel, themes) and D-026 (layouts from drafts: Now playing in two layouts, row size and accent as settings); the UI font is next |
| N2 | Alpha | The alpha's scope: read-only is acceptable (no saved settings, no library index, folders browsed live) | the folder scan reads 128 card sectors per folder; fine for browsing, slow for "all artists" views | **decided** D-018: the alpha saves its settings |
| N3 | Alpha | Who gets the alpha: the developer only, or a few others who know the recovery path | a shared alpha needs a public install / recovery guide (the AP30 docs have one) | **decided** D-019: the developer and a few others |
| N4 | Beta | Storage writes: may MUNIX write the user volume and the microSD (settings, library, favourites; USB writes from the computer); may our updater write FW1 / FW2 | every image so far is read-only; brick rules in storage.md stay in force either way | **decided** D-017: all, in stages (own files, USB writes, updater) |
| N5 | Beta | The USB identity: apply to pid.codes for a free PID under 1209, or another route | 1209:0001 is for development only (M13a) | **decided** D-020: pid.codes, applied for when the beta is near; the alpha testers get the test PID |
| N6 | Beta | AAC: when to bring libxaac in (D-013 chose it as the interim decoder; third-party code needs the go-ahead) | the module ABI is ready; core B's budget is shared with the EQ | **decided** D-021: our own decoder, for player v1; libxaac not brought in |
| N7 | Beta | DSD128: what to do when core B can't keep up (only DSD64; DSD128 at a lower PCM rate; refuse it) | ap30emu: DSD128 misses by ~1 % at 200 MHz; M12a measures the device | **waits** for M12a |
| N8 | Beta | The EQ band budget: fixed 10, a budget that follows the codec's load, or 5 | ten bands with a 320 kbit/s MP3 = 87 % of core B (ap30emu) | **waits** for M12a |
| N9 | Player v1 | Bluetooth and the USB DAC mode: in v1, or later | both are separate chips; their control lines are only partly mapped | **decided** D-022: both in player v1 |
| N10 | Player v1 | Scripts beyond Latin in the UI font (tags, folder names) | the stock fonts are not ours to ship; a free font and its size in flash decide it | **decided** D-023: the image has ASCII only; other scripts, CJK included, as font files on the card or user volume |
| N11 | Kernel v1 | Testers with other AP30 units (e.g. Kickstarter backers): when and how to ask | needs a beta and user-facing recovery documentation | **open**, decided when the beta exists (user, 2026-12-23) |
| N12 | Kernel v1 | Versioning and release channel: version numbers for kernel and player, where images are published | GitHub releases of ensui-dev/munix with hashes is the obvious default | **decided** D-024: SemVer, kernel and player versioned separately, GitHub releases with hashes |
| N13 | — | Writing the USB FIFO-size registers (design review U1) | undocumented fields; the M13a screen shows the reset values | **waits** for M13a R3 |
| N14 | — | D-016: our own WebAssembly interpreter for the interpreted tier | built as a proof of concept in M11b, passed on the device | **decided**: D-016 approved |
| N15 | Alpha | How the UI is built (asked 2026-12-23) | the UI was a privileged component linked into test images | **decided** D-031 (the UI is an app on service interfaces), D-032 (EQ and other DSP as core-B modules), D-033 (base image, presets, later a configurator), D-034 (the UI toolkit is MIT, in the SDK) |
