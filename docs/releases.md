<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Releases: alpha, beta, v1

Two projects are released from this repository, each with its own goals and its own version number:
* **MUNIX**: the kernel, its SDK, the services and modules, and the builder that makes a firmware out of them. It is
  for everyone who wants a firmware of their own;
* **[namix](https://namix.ensui.dev)**, the AP30 player: a firmware built with MUNIX, the proof that the parts are good enough for a complete product.
  The firmware itself is called **namixOS** (D-046).

What a second firmware could use belongs to MUNIX; what only this player needs stays in `products/ap30-player/`.
The milestones (M0-M14) are engineering steps and are counted separately. What alpha, beta and v1 mean for the
player is defined in the specification (architecture.md § 11.1); for MUNIX, the lists below say it.

Status: 2027-01-02. Marks: **done**, **built** (built and checked in ap30emu, waiting for the device), **in work**,
**open** (not started), **waits** (blocked on a decision in the last section).

# MUNIX
## MUNIX alpha: others can build on it
For developers who know the recovery path. Interfaces may still change; each change is named in the release notes.

| # | Gate | State |
|---|---|---|
| X-1 | A second firmware made of the same parts, with nothing copied from the player, and a guide for writing one | **built**: the [stopwatch](new-firmware.md), 57 KB of code; not run on the device |
| X-2 | What both firmwares do lives in components: the screen's start, the power loop, the watchdog, the settings, simple screens (`ui/pages`) | **in work**: these are, and the app's start, the card's slot and the internal storage; so is the slower clock while the screen is off; the services' tasks and switching off are still in the player's `main.c` |
| X-3 | Everything optional can be left out without a trace: no code, no memory, no menu entry | **in work**: USB drive, equaliser, font files, theme files, favourites and each codec module; next the library |
| X-4 | The builder's core and command line: choose parts by what they do, see code size, memory and limits with every choice, get an image that was checked | **in work**: the first version of both is there ([builder.md](builder.md)) |
| X-5 | The builder as an app with its own screens, for people who don't program (D-033) | **open** (after X-4) |
| X-6 | Both firmwares are built, tested and hashed by the public CI on every change | **done** 2026-12-28 |
| X-7 | Guides for an app, a core-B module, a service and a board, each with an example that the CI builds | **open**: building a firmware is described; the ABIs have headers and test images, but no guide |
| X-8 | A tagged release with published hashes (D-024) | **open** |

## MUNIX v1: interfaces frozen
After v1, anything built for 1.x keeps working: apps, core-B modules, services and firmwares. MUNIX can reach it before
the player does.

| # | Gate | State |
|---|---|---|
| K-1 | The player's beta in use long enough, and a firmware by somebody else, to show what the ABIs miss; then the freeze: app ABI (now 1.4), module ABI (now 1.5), containers, settings and library on-disk formats | **open** |
| K-2 | The updater proven repeatedly: power cuts at random points during updates (dozens of runs), failed trial boots rolling back, the return to the official firmware | **open** (after A-13) |
| K-3 | Robustness: multi-day soaks, power cuts during writes, a real battery rundown (the thresholds use stock's figures now), fuzzing of every card-data parser (FAT32 / exFAT, tags, JPEG; the codec modules are fuzzed already) | **open** |
| K-4 | More than one AP30 unit (flash, panel and DAC may differ between batches) | **waits** for N11 |
| K-5 | Every [design review](design_review.md) experiment answered on the device; no release-blocking bug | **open** |
| K-7 | The service interfaces versioned and frozen with the ABIs (D-031): player (commands, DSP chain, status page), settings, browser data, power, USB; a UI app built only against them | **open**. Still growing, within the old sizes: since 2026-12-29 the player's page says when a song's place is about to change (`place_soon`), and the library's counts the songs found before it reads them |
| K-6 | Reproducible release images with published hashes (GitHub releases, D-024); recovery documentation for users | **open**; builds are already reproducible (`SOURCE_DATE_EPOCH`) |

# namix, the AP30 player
## Player alpha: a complete player
For the developer and a few people who know the recovery path (D-019). Since 2026-12-27 the alpha has everything the
finished player is to have (D-040); before, it was a read-only player without a library. What follows it is wider and
longer use, then the freeze of the interfaces.

| # | Gate | State |
|---|---|---|
| A-1 | Device runs passed: [M8a](m8a.md), [M8b](m8b.md), [M12a](m12a.md), [M13a](m13a.md) R3, [T14](t14.md), [T15](t15.md), [M3b](m3b.md) R2 ([device queue](device_queue.md)) | **partly**: M3b R2 (2026-12-26), T14 and M12a's FLAC filter (A3) passed 2027-01-01, T15 done but for the current, M13a R5 and R6 passed in place of R3; open: M8a, M8b, the rest of M12a, the currents of T14 and T15 |
| A-2 | The "AP30 player" preset (D-031 to D-033, architecture § 6.6): the base image (kernel, drivers, core services behind versioned service interfaces: player with its DSP chain and status page, settings, browser data, power, USB) plus the bundled default UI app, the codec modules and the EQ as a DSP module | **done**: the [AP30 player](ap30-player.md) in daily use on the device |
| A-3 | A minimal player UI (D-025, D-026): main menu (Now playing, Folders, Library, Settings; Library opens with A-9) with a now-playing bar; folder and file browser; Now playing in two layouts; Play key = play / pause; wheel = volume, with a setting for other wheel behaviour; dark and light themes; row size and accent as settings | **done**: in daily use; polish points in [ui_backlog.md](ui_backlog.md) |
| A-4 | A 2-hour mixed-use soak without a reboot or an underrun | **open**: 2 h 55 min of listening with 0 underruns on 2026-12-27, on an earlier image; to be repeated, mixed use, on the alpha's |
| A-5 | The vendor reboot reaches loader mode, so an alpha can always be left without the button combination | **done**: M13a R5 and R6 and T40 on 2027-01-01, and several player versions since |
| A-6 | The settings store (volume, EQ, last position, theme, wheel behaviour), surviving power cuts (D-017 stage 1, D-018): a ring of checksummed slots in MUNIX's own area, the last 1 MiB of part 1 | **done**: [M12b](m12b.md) passed on the device 2026-12-27, and the AP30 player's user confirms the same day that theme, key actions and settings stay |
| A-7 | A tagged release with published hashes and an install / recovery guide for the few testers (D-019) | **open** |
| A-8 | Loader mode from the computer, without buttons, with a tool that needs no administrator rights | **partly**: the way works on the device (A-5); the tool still needs administrator rights |
| A-9 | The music library: artists, albums, genres, search by letter, playlists; its index built once and kept, never a rebuild after a power cut | **in work**: runs in ap30emu with 20,000 songs, with the list of favourites and the card's playlists (`.m3u`, `.m3u8`); **in the player since 2027-01-01**: its index is a file in the hidden folder `.munix` on the card, tried on the device for some ten hours on 2026-12-28 and 29 with an earlier image |
| A-10 | Favourites that survive a card swap (F-001), and the actions menu for a track (UI backlog B-8) | **in work**: the menu, and marking the playing track as a favourite; the list of favourites comes with the library (A-9) |
| A-11 | Writes to the card and the user volume: MUNIX's own files first (D-017 stage 1), FAT32 and exFAT | **in work**: T25 passed on the device, with the power cut in the middle of writing; on the card the player writes the library's index since 2027-01-01, on the internal volume nothing yet |
| A-12 | Copying music over USB: the computer writes the card and the user volume (D-017 stage 2) | **open**: the USB class is read-only today |
| A-13 | The updater (D-010, D-017 stage 3): the new version goes to FW2, is tried there and then copied over FW1; header-last writes, return to the old version by itself; the official firmware always accepted | **open**: designed (architecture.md § 8.3); a tool on the computer installs with a saved way back |
| A-14 | AAC, our own decoder, AAC-LC first (D-021) | **open** |
| A-15 | Bluetooth: MUNIX powers and drives the JieLi module (D-022), as a service loaded only when it is switched on (D-041) | **built**, and used on the device: search, connect, remembered speakers, the music and the volume on the way to them, the screens. Open: switching between cable and speaker while the speaker stays connected; loading the service only when it is on ([T26](t26.md)) |
| A-16 | USB DAC mode: the audio path handed to the Realtek chip (D-022), loaded on demand in the same way (D-041) | **open**: the switch order is known from the stock firmware, some pins' roles are not |
| A-17 | A friendly build tool and the configurator (D-033): choose by needs, see at once what fits, get an image | **in work**: MUNIX's X-4 and X-5 |

## Player beta: proven in longer use
For testers beyond the developer.

| # | Gate | State |
|---|---|---|
| B-3 | M12's criteria: a week of daily use without a reboot; an unclean power cut does not force a library rebuild; favourites survive a card swap | **open** (after A-9 to A-11) |
| B-4 | Format decisions settled: DSD128, EQ band budget | **waits** for N7, N8 (M12a) |
| B-5 | A released USB identity in place of the test PID 1209:0001 (D-020: pid.codes; the alpha testers get the test PID) | **open**; application drafted when the beta is near |

## Player v1
MUNIX v1, plus:

| # | Gate | State |
|---|---|---|
| P-1 | What the beta's testers find in the player, settled | **open** |
| P-6 | Presets on the base image (D-033): "AP30 player" and a minimal one; the EQ and later DSP stages as core-B modules (D-032) | **open** |
| P-5 | Non-ASCII text in tags and folder names: font files on the user volume or the microSD, the image keeps ASCII only (D-023) | **done** 2026-12-24, in use on the device since 2026-12-26 |

## Before an image is given away
* If it has the kanji readings (D-053): fetch the newest dictionary first, as `third_party/kanjidic2-readings/UPSTREAM.md` says.
* The download holds the image, its sha256, `NOTICE.generated` from the same build, `COPYING`, and the full text of every licence that the notice names.
* A player and the card apps of the same release belong together when the app interface changed: give both, and say so.

## Decisions needed from the developer
Grouped by the release they block. Each one is answered here when it is taken, and the decision log
(`decisions.md`) gets a D-number where it shapes the design.

| # | For | Decision | What is known | State |
|---|---|---|---|---|
| N1 | Alpha | The player UI: screens, navigation, what the keys and wheel do, where covers are shown | display and input services, text, cover decoding and the library scan exist; stock's layout is not a model to copy | **decided** D-025 (home screen, Play key, wheel, themes) and D-026 (layouts from drafts: Now playing in two layouts, row size and accent as settings); the UI font is next |
| N2 | Alpha | The alpha's scope: read-only is acceptable (no saved settings, no library index, folders browsed live) | the folder scan reads 128 card sectors per folder; fine for browsing, slow for "all artists" views | **decided** D-018: the alpha saves its settings; widened by D-040: the library, favourites and the writes they need are in the alpha |
| N3 | Alpha | Who gets the alpha: the developer only, or a few others who know the recovery path | a shared alpha needs a public install / recovery guide (the AP30 docs have one) | **decided** D-019: the developer and a few others |
| N4 | Alpha | Storage writes: may MUNIX write the user volume and the microSD (settings, library, favourites; USB writes from the computer); may our updater write FW1 / FW2 | every image so far is read-only; brick rules in storage.md stay in force either way | **decided** D-017: all, in stages (own files, USB writes, updater); all three stages in the alpha (D-040) |
| N5 | Beta | The USB identity: apply to pid.codes for a free PID under 1209, or another route | 1209:0001 is for development only (M13a) | **decided** D-020: pid.codes, applied for when the beta is near; the alpha testers get the test PID |
| N6 | Alpha | AAC: when to bring libxaac in (D-013 chose it as the interim decoder; third-party code needs the go-ahead) | the module ABI is ready; core B's budget is shared with the EQ | **decided** D-021: our own decoder; libxaac not brought in; in the alpha (D-040) |
| N7 | Beta | DSD128: what to do when core B can't keep up (only DSD64; DSD128 at a lower PCM rate; refuse it) | ap30emu: DSD128 misses by ~1 % at 200 MHz; M12a measures the device | **waits** for M12a |
| N8 | Beta | The EQ band budget: fixed 10, a budget that follows the codec's load, or 5 | ten bands with a 320 kbit/s MP3 = 87 % of core B (ap30emu) | **waits** for M12a |
| N9 | Alpha | Bluetooth and the USB DAC mode: when | both are separate chips; their control lines are only partly mapped | **decided** D-022: both; in the alpha (D-040) |
| N10 | Player v1 | Scripts beyond Latin in the UI font (tags, folder names) | the stock fonts are not ours to ship; a free font and its size in flash decide it | **decided** D-023: the image has ASCII only; other scripts, CJK included, as font files on the card or user volume |
| N11 | MUNIX v1 | Testers with other AP30 units (e.g. Kickstarter backers): when and how to ask | needs a beta and user-facing recovery documentation | **open**, decided when the beta exists (user, 2026-12-23) |
| N12 | MUNIX v1 | Versioning and release channel: version numbers for kernel and player, where images are published | GitHub releases of ensui-dev/munix with hashes is the obvious default | **decided** D-024: SemVer, kernel and player versioned separately, GitHub releases with hashes |
| N13 | — | Writing the USB FIFO-size registers (design review U1) | undocumented fields; the M13a screen shows the reset values | **waits** for a device run |
| N14 | — | D-016: our own WebAssembly interpreter for the interpreted tier | built as a proof of concept in M11b, passed on the device | **decided**: D-016 approved |
| N15 | Alpha | How the UI is built (asked 2026-12-23) | the UI was a privileged component linked into test images | **decided** D-031 (the UI is an app on service interfaces), D-032 (EQ and other DSP as core-B modules), D-033 (base image, presets, later a configurator), D-034 (the UI toolkit is MIT, in the SDK) |
