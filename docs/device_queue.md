<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Device test queue

Everything that waits for the AP30, in the order to run it. The experiments of the [design review](design_review.md)
(choices once taken from the stock firmware, now measured) are part of the M12a, M13a and T11 runs. Each image here is built, checked in the emulator and
documented; its page has the full procedure, the pass criteria and what to photograph. This page is the checklist:
what to prepare, the order, and the one routine that every run shares. Status: 2026-12-24.

## Before the session
* Tools as in [T0 § Before the session](t0.md): `rk` (the Rockusb client for loader mode), USB autosuspend off,
  `dmesg -w` in a second terminal, a scratch folder `$T` on disk.
* **Build the images reproducibly** and check each hash against its page:
  `SOURCE_DATE_EPOCH=1795564800 make PRODUCT=tests/images/<name>/image.toml`, then `sha256sum build/<name>/*.IMG`.
* **microSD card** for M8a and M8b (FAT32 or exFAT): the `M8A` and `M8B` test folders, see each page's "Test files"
  (M8b also needs `flac` and `lame` on the computer to make its FLAC and MP3 test files), plus your own WAV / FLAC /
  MP3 files, a few hi-res ones.
* Phone for photos (and a video for anything that changes too fast to photograph). Earphones (3.5 mm).
* The runs still open take about 4 hours in all (the alpha's, releases.md gate A-1), most of it the soaks and M3b's
  matrix; each row below gives its own time.

## The routine for every image (FW1 only)
The player's FW1 holds the firmware you use day to day (Aerogel at the time of writing); every test image overwrites
the first 1 MiB of FW1, so save it first and put it back at the end. FW2 is never written.
1. **Earphones on the 3.5 mm plug, not in or on the ears.** Nothing on the 4.4 mm jack.
2. Loader mode: USB cable in, hold **D-pad Right + Power** until dmesg shows `2207:262d`. `rk tur` → status 0.
3. Save, then flash (replace `NAME` with the image, e.g. `t10`):
   ```
   rk rr 0 0x800 $T/fw1_head_before_NAME.bin
   head -c 1048576 build/NAME/*.IMG > $T/NAME_fw1.bin
   rk wl 0 $T/NAME_fw1.bin --yes --fw-zone && rk reset
   ```
4. Run the image's procedure; photograph what it asks for.
5. Leave: hold **Power 8 s** (hard power cut) with the cable in and **D-pad Right** held, so it lands in loader mode.
   Restore: `rk wl 0 $T/fw1_head_before_NAME.bin --yes --fw-zone && rk reset`. The player must boot your firmware.
6. Write the result file `tests/results/<date>-<name>-ap30.toml` (as the earlier ones) and the run under the page's
   "Runs" heading, failed runs included.

If an image hangs or the screen stays dark: step 5 works from any state (the 8 s power cut is hardware).

## The queue

| # | Image | Answers | Time | Needs | Page |
|---|---|---|---|---|---|
| 1 | **M3b** | DMAC1 reach into HIGHRAM and PMU-SRAM; which IRQ lines reach core B (T1 steps 5-6); the audio ring played from HIGHRAM1 under core-B load (AU-A13, risk R2 for M8b) | 50 min (soak matrix 4 × 10 min) | earphones | [m3b.md](m3b.md): **R1 pass 2026-12-22**; **R2 pass 2026-12-26** (no underrun from the reruns during 192 kHz playback) |
| 2 | **T10** | timing calibration on both cores at 48 / 200 MHz (emulator accuracy); VOP CON write after a store (display Q18); I2S frame alignment after an underrun (audio A16) | 10 min | earphones; listening (A16) | [t10.md](t10.md): **R1 pass 2026-12-21**; **R2 pass 2026-12-22**; **R3 pass 2026-12-26** (PMU-SRAM as fast as SYSRAM0 for the CPU) |
| 3 | **M8a** | WAV playback on core A from the microSD, gapless joins, keys, read times; the 30-minute soak (AU-A4, still open from M7) | 45 min | card with `M8A` | [m8a.md](m8a.md) |
| 4 | **M8b** | the two-core audio engine: WAV, FLAC and MP3 modules on core B, gapless across codecs, seek / skip / pause, decode load at 200 / 100 MHz, the re-clock time per phase (M9 target < 30 ms), 30-minute soak | 50 min | card with `M8B`; M3b passed (setting a) | [m8b.md](m8b.md) |
| 5 | **M10a** | user tasks: an unprivileged app's crashes (faults, stack overrun, hangs, bad syscalls) end only the app; the heartbeat and the watchdog keep going; the no-MPU limit shown | 10 min | nothing | [m10a.md](m10a.md): **R1 pass 2026-12-21**; **R2 pass 2026-12-26** (the stack check on every system call) |
| 6 | **M10b** | apps from the microSD **while music plays**: the `.mapp` loader (hash, ABI, relocation) on real card reads, three sample apps (hello, crash test, Snake) through the display and input services, the kill chord Power + B on real keys, the "not responding" flag; the music unbroken through every crash (M10's success criterion) | 20 min | card with `APPS` (m10b_card.py) and `MUSIC` (the M8b test set); earphones; listening | [m10b.md](m10b.md): **R1 pass 2026-12-21** |
| 7 | **M11a** | corruption without an MPU: guard zones end an app that stores next to its memory; a store into kernel code, a task struct or the vector table reboots in a controlled way and the music resumes where it was; the limit (kernel data) shown | 15 min | card with `APPS` (m10b_card.py --apps build/m11a/apps) and `MUSIC`; earphones; listening | [m11a.md](m11a.md): **R1 pass 2026-12-21** |
| 8 | **M11b** | the interpreted tier: a WebAssembly module's every escape attempt (kernel data, past its memory, null call, recursion, division, bad pointer, hang) trapped or refused while the music plays; Snake in the VM | 15 min | card with `APPS` (m10b_card.py --apps build/m11b/apps) and `MUSIC`; earphones | [m11b.md](m11b.md): **R1 pass 2026-12-21** |
| 9 | **M12a** | the parametric EQ on core B: presets audible, FLAT bit-perfect, core B's EQ time per band (sets the band budget); experiments C4 (core B at 200 MHz, Up held at start, 30-minute soak), C2 (0.5 ms PLL wait, Down held) and A3 (FLAC on HIFIACC: Right held = verify, Left held = use) | 65 min | card with `M8B`; earphones; listening | [m12a.md](m12a.md) |
| 10 | **M13a** | USB mass storage, read-only: two disks on the computer (internal user volume, microSD), mounted and read, every write refused; card swap and re-plug; the controller's FIFO sizes after reset (specs § 2.3); leaving through the vendor command into loader mode; experiments U3 (overlapped reads, key A), U5 (VBUS bounce), U6 (current), U7 (minimal reset, key B) | 25 min | card with files; a computer with `dmesg`, `mount`, `dd`; `tools/usbreboot.py`; a USB power meter if at hand | [m13a.md](m13a.md): **R1 partial 2026-12-21**; **R2 partial 2026-12-22** (multi-packet IN hung, vendor reboot failed; both fixed); **R3 to run** (10 min): `dd` default and Up (photograph the PKT STORE row after each), Down then the cable pulled (photograph the PULL row, T22 part 4), then the vendor reboot with the cable left in |
| 11 | **T11** | storage read tuning: DMA burst 4 / 8 / 16 words × read size 8-256 sectors on both devices, spinning against sleeping during the DMA (design review C6, U8, D3, S2) | 5 min | any microSD card | [t11.md](t11.md): **R1 pass 2026-12-21** |
| 12 | **T12** | input wake-ups: the wheel and keys in the fixed sampling M5 proved against the low-wake mode (edge-started wheel sampling, 10 ms key scan at rest): every detent counted in both, wake-ups at rest (design review I2) | 10 min | nothing | [t12.md](t12.md): **R1 pass 2026-12-21** |
| 13 | **T13** | the display service (frame buffer in native order, DMA flushes paced at the panel period) against direct drawing: free CPU at the same 60 fps, flush times, tearing (240 fps video of a sweeping bar) | 10 min | a phone that records 240 fps | [t13.md](t13.md): **R1 pass 2026-12-21**; **R2 pass 2026-12-26** (rectangle flushes; FREE as in R1) |
| 14 | **T14** | core A at 200 / 100 / 50 MHz while the music plays (core B unchanged): playback unbroken through the switches, the free CPU, and the current drawn per level (design review C8) | 20 min (+ 60 min for the battery method) | card with music; earphones; a USB power meter if at hand | [t14.md](t14.md) |
| 15 | **T15** | the power manager: screen off by timeout and Power, pocket control (play/pause, prev / next, wheel with the screen off), the panel asleep and core A at 50 MHz while off, the current per policy (design review P1-P3) | 20 min | card with music; earphones; a USB power meter for step 5 | [t15.md](t15.md) |
| 16 | **T16** | cover art: the JPEG decoder and embedded covers (MP3 APIC, FLAC PICTURE) on the device: right pictures at the right size, refusals with reasons, the decode time per cover (user pain p-coverart-unreliable) | 10 min | the card with `/COVERS` (session folder `t16_covers`) | [t16.md](t16.md): **R1 pass 2026-12-22** |
| 17 | **M12b** (decided 2026-12-24: run it; if it passes, the AP30 player gets the flash store) | the settings store and MUNIX's first flash writes (D-017 stage 1): writes only inside MUNIX's area (the last 1 MiB of part 1) through the write guard; settings kept across power cuts, also during writes; the commit time on the device | 15 min | nothing (writes the internal flash in MUNIX's area: run it only once you decide to) | [m12b.md](m12b.md) |
| 18 | **T17** | MUNIX Sans on the device: every font readable in three colour sets, and the time per string (D-027, D-030) | 5 min | nothing | [t17.md](t17.md) |
| 19 | **T18** | the UI screens on the real panel: the shape around the corners, every theme and both font styles, the draw time per screen | 10 min | nothing | [t18.md](t18.md) |
| 20 | **T19** | the UI shell: navigation, settings and redraws through the scene (since UI backlog C-8; R1 ran the hand-written partial redraws) with the real keys and wheel, over a fake library | 10 min | nothing | [t19.md](t19.md): **R1 pass 2026-12-23** (works well; polish points in [ui_backlog.md](ui_backlog.md)) |
| 21 | **T20** | the Bluetooth module, listen only: what it sends after power-up at four rates (for ap30emu's module model; D-022) | 2 min | nothing | [t20.md](t20.md) |
| 22 | **T21** | the UI scene against full redraws (the panel shows SCENE VS FULL; HAND until UI backlog C-8): draw and flush times per kind of step on the device's CPU and panel (calibrates the flush cost model) | 2 min | nothing | [t21.md](t21.md): **R1 pass 2026-12-26** |
| 23 | **T22** (parts 1-3, 5-8 built) | emulator calibration for ap30emu: the DMACs as the loader leaves them, code-bank contention (K rows), card read latency by pattern with the CID, a USB cable pull, a peripheral with its clock gated, CS43198 PDN_DONE without serial clocks and its ramp per rate, the PLL lock, one DAC I2C write; part W (flash busy time, writes MUNIX's own area) only after M12b and the user's go-ahead | ~10 min | a card; earphones out | [t22.md](t22.md): **to run** (5 min, the Kingston card in, earphones out: ten photographs, then part 5 with A, last: it may hang, the watchdog recovers) |
| 24 | **T23** | the UI as an app (D-031): the UI app's draw and flush times through the frame-buffer lease against T21's; the UI over the card's folders with real playback; the kill chord restarts the UI with its kept state, the music never stops, three ends in a minute give the recovery screen | 15 min | a card with music; headphones on the plug, not on the head | [t23.md](t23.md) |
| 25 | **AP30 player** (preset, phase 1; optional) | using it: the UI over the card's folders with the EQ stage (presets and the band editor) and the power manager (screen off by Power and by the timeout, pocket control, the screen back drawn in the new state), the battery level, covers, key remaps, list scrolling, **Japanese and other non-ASCII names** (with the MUNIX font file in a `MUNIX/FONTS` folder on the internal user volume or the microSD: names and titles drawn, not boxes), the Backlight setting (20..100 % in steps of 20: brightness should rise at each step; 100 % as before); **a folder of more than 256 tracks** (up to 4096: every track listed, Up from the top reaches the end within about a second, playback goes on across the chunk edges with a short gap about every 100 tracks, next / previous across them); **music on the internal user volume** (copied there with the stock firmware or a computer before: Folders lists microSD and Internal, playback from Internal goes on while the card is pulled and put back, resume after a reset keeps the volume; also a boot without a card); USB storage mode (both volumes read-only on a computer, the music playing on; the vendor reboot to the loader); not yet a release (settings in RAM only unless M12b passes) | as long as you like | a card with music, and some music on the internal volume; headphones on the plug, not on the head | [ap30-player.md](ap30-player.md): first use 2026-12-26, see its Runs |
| 26 | **AP30 player: Japanese names** (UI, F-006; the same image as row 25, sha256 9c2faf4e…; optional, during row 25) | the glyph cache on the device: a Japanese folder opened for the first time (cold: its glyphs fetched from the font file) and again (warm): does the list appear at once both times, or is the cold one visibly slower (about how long)? Scrolling a long Japanese list: any stutter? Any name or title that still shows boxes (note the name: a character the font file lacks); the retro theme (Unifont) and a smooth theme (Noto) both; a cover shown and then a Japanese list again (the cache shares the cover decoder's buffer, so it refills); if the font file is on the card: the card pulled and put back (once it is back, Japanese names drawn again within about a second, not boxes) | 10 min within row 25 | row 25's card with Japanese names; the font file `munix-cjk-ap30.mfnt` in `MUNIX/FONTS` | [ap30-player.md](ap30-player.md) |
| 27 | **AP30 player: Opus** (media, F-007; optional, with row 25) | Ogg Opus on the device: an Opus album plays at 48 kHz, gaplessly from track to track (no click or gap at the joins); a low-bitrate or speech file (SILK or hybrid, often 24-64 kbit/s from voice apps) shows FORMAT NOT SUPPORTED and the next track plays (CAN'T PLAY THIS FILE would mean core B was restarted: a failure); the length shown is right; seeks forward and back and near the end land at the right place, and a pause and resume continues cleanly (the time from the key to the sound, roughly); a WAV or FLAC between Opus tracks (the output re-clocks to 44.1 kHz and back); core B's share while an Opus track plays (the status line, if shown), to set the decoder's cost | 15 min within row 25 | row 25's card with an Opus album (128 kbit/s or more, from opusenc or ffmpeg) and, if at hand, a voice recording in Opus | [ap30-player.md](ap30-player.md) |
| 28 | **AP30 player: Large text** (UI, F-5, D-039; the same image as row 25; optional, during row 25) | Settings > Text size = Large on the device, in a smooth theme and in retro: does every screen switch at once? A folder and Now playing the first time and again (cold and warm: the Large glyphs come from the image's own font file in the firmware slot, through the glyph cache): visibly slower than Normal, and about how long? Now playing after a track with a cover (the cover decode empties the cache): is that redraw slower than in Normal? At arm's length: does Large's list text read where Normal's is hard to read (the reason for F-5)? A long title on Now playing with the cover left: two title lines, the year line left out. If the font file is on the card: the card pulled while Large shows (the Latin stays, the Japanese already shown stays, as in Normal) | 10 min within row 25 | row 25's card, a long album or track title, a track with a cover | [ap30-player.md](ap30-player.md) |
| 29 | **AP30 player: large folders** (media, F-004 and F-005; the image from munix df219e8 on (the second chunk), sha256 on its page; optional, during row 25) | the card's largest folders (more than 256 tracks each; the larger the better) with a 96 or 192 kHz FLAC playing from another folder, on 3.5 mm IEMs: does the folder list every track (Up at the top wraps to the last entry: the count shown is the folder's and the last name is its last file)? Open the large folder: about how long until the list shows? Up at the top (to the end) and Down at the end (back to the top); then Down held for 6 s and Up held for 6 s: does the music ever stop, skip or click, and is a faint hum heard while the list moves (as with card reads on the earlier firmware)? Start track 127 or so of the large folder, let it play on past 128 and press Next and Previous there: does 129 follow 128 with no gap in the music, and does 128 come before 129? Pause and Play twice on a late track with a large cover: does the time go on from where it stopped (M-035)? Start one of the folder's last tracks: about how long until it plays (M-026: under 1 s in ap30emu with 2,100 files)? Pull the card while one plays and put it back: does the music go on from where it stopped (M-029)? The longest wait between a key and the list moving, roughly. If the player page shows GAPS n with n > 0, a photo of it | 10 min within row 25 | row 25's card with its large folders, 3.5 mm IEMs | [ap30-player.md](ap30-player.md): 128 to 129 without a gap by ear, 2026-12-26; the rest open |
| 30 | **AP30 player: theme files** (UI, S-1 to S-6; the image from the commit that adds this row on, sha256 on its page; optional, during row 25) | two or more `.mthm` files in `MUNIX/THEMES` on the card, one of them cut short on purpose. Settings > Theme, OK: about how long until the list shows the first time, and again? OK on a file: does the whole screen change at once, with no piece of the old theme left on any screen (menu, a folder, Now playing in both layouts, the volume overlay)? OK on the cut file: "Damaged" on its row, nothing else changes. A track playing meanwhile: does it ever stop or click? In a folder: the theme's glyph on the playing track's row only, and it moves with the next track. The card pulled: the theme stays; put back: the list has the files again. On the panel, at arm's length: is the quiet number visible but never in the way, and are the tiles apart from the ground? After a power-off the built-in theme shows until test M12b has passed (the settings are not in flash yet) | 10 min within row 25 | row 25 |
| 31 | **AP30 player: switching off** (base, UI backlog S-9; the image from the commit that adds this row on, sha256 on its page; during row 25) | on battery: Power held alone, screen on, then again with the screen off: the theme's screen after about 2 s, then off when Power is let go? Does the player stay off, and start normally with a new press? Any click in the earphones at either moment (3.5 mm)? With the USB cable in: does it go dark and stay dark (photo after a minute: note if it comes back by itself), and does a new press start it? Power + B held 1 s still restarts the UI and nothing else; a short press still only switches the screen. At start: is the MUNIX screen seen, and any flash or garbage before it? With the flash store (after M12b, its own image): music playing at power-off comes back at the same place, and a chosen theme file's start-up screen shows with the card out | 5 min within row 25 | row 25; the USB cable | [ap30-player.md](ap30-player.md) |
| 32 | **AP30 player: volume 0 to 100** (F-011; the image from the commit that adds this row on, sha256 on its page; about 10 min) | **start with the headphones off the head**; what headphones, on which jack. After the update: is the volume as loud as before (old 40 = 41, 50 = 61, 60 = 81)? The wheel slowly, then fast (two levels a detent below 81): easy to set, neither too slow nor jumpy? Up to the end: does it stop at 81 with "Max volume", once per turn against it? Between 0 and 1, a few times each way in a quiet passage: any click; is 0 silent, and does one step up bring the sound back? 41 and 81, where the step size changes: any jump in loudness? Settings > Max volume, **music playing quietly**: does it ask before going past 81; lowered below the volume playing: does the music come down at once, without a click? Set to 85 at most, headphones still off: does the wheel now go past 81, one level at a time? Then back to 81. Shown as dB: status bar, overlay and row agree. About's Underruns: after five skips and three pauses on a track with a large cover it should not have moved (M-041). The card pulled right after opening Now playing on that track, while its cover still loads, and put back: does the song go on at the same time, with the cover whole? | [ap30-player.md](ap30-player.md) |
| 33 | **AP30 player: the pause when USB power arrives** (F-012, M-044, M-045; the image from the commit that adds this row on, sha256 on its page) | while a track plays, plug in a charger, then a computer: does the music pause, count down and go on by itself; is the start of it audible or is the output still silent then? Play during the countdown. The same with the screen off. About ten insertions in all: does the screen ever switch off or on by itself? | 5 min | a charger, a computer, headphones | [ap30-player.md](ap30-player.md) |

Why this order: M3b first, because M8b plays from HIGHRAM1 and M3b's soak says whether that is safe (if it is not,
M8b's ring moves before M8b runs). T10 next: short, no card, and its timings explain any load figure M8a / M8b show.
M8a before M8b: the same card logic on one core, so an M8b problem can be told apart from a storage one.

### What to bring back from each run
* **M3b:** pages 2, 3, 4 at the start; page 1 after each of the four soak settings; pages 2, 3 after Play long.
* **T10 R3:** pages 1, 5 and 6 once page 1 says DONE.
* **T10:** page 1 (timing) and page 4 (raw ticks); page 3 (Q18 squares, twice); page 2 after the nine A16 answers,
  then page 4 again.
* **M8a:** pages 3 and 2 after one loop; page 2 after the keys; page 1 at the highest rate; page 1 at
  "30 MIN CLEAN", then page 2.
* **GAPS on the player pages** (M10b, M11a/b, M12a, T14 since 2026-12-21): `GAPS n (a/b MS)` = n late position polls, a = the longest, b = the slowest card read. Photograph it whenever n > 0 (design review D6).
* **M10a:** page 1 after Play (PASS 13 OF 13) and page 2; the hang test held for 20 s without a reset.
* **M11a:** page 1 after each of the three reboots (REBOOTED line, PREV, the music row), page 2 after test 6
  (VICTIM); by ear: the time without music at each reboot and whether it came back at the same place.
* **M11b:** page 2 after the ten VM tests; page 1 (music rows, PREV 00); how Snake (VM) feels next to the native one.
* **M12a:** page 1 with TEN BANDS on the 320 kbit/s MP3 and on a 192 kHz FLAC (CORE B EQ %, DECODE %, UNDERRUNS);
  by ear: each preset, and FLAT against the EQ-free M8b.
* **T11:** the page at DONE.
* **T12:** the page at rest and after the turns, in each mode.
* **T13:** the page in each mode after 10 s; the 240 fps sweep video.
* **T14:** page 1 at each clock level; the meter readings (or battery mV before / after).
* **M12a experiments:** page 1 after a start with Up held (TEN BANDS on the MP3) and at "30 MIN CLEAN"; page 1 after
  the folder looped once with Down held; a note on clicks at rate changes; page 1 with Right held after the two
  short-block FLACs (VERIFY row, TIME row), and with Left held on a 96 kHz FLAC (DECODE share); **S3 card swap** (pull and reinsert while playing, then while paused); **A5 DSD** (copy the two
  files of the session folder `m12a_dsd/` into `/M8B` after the M8b run): page 1 during each, normal start and Up held.
* **M13a:** the page right after the computer mounted both disks (the FIFO / HWCFG rows), after the `dd` read and
  after the refused writes; `lsusb` and the dmesg lines of the attach; whether `usbreboot.py` reached loader mode.
* **M10b:** the launcher (page 1, with the music rows) before and after the ten crash tests, the log page (page 2)
  after them; a photo of Snake and of Hello; the status bar turning red on a hung app; a video of the kill chord
  (Power first, then B) stopping the hang, with the time it took to feel; a note whether the tone broke anywhere.
* **M8b:** pages 2 and 3 after one loop; page 2 after the keys; page 1 at 44.1 kHz FLAC, 96 kHz, 192 kHz and a
  320 kbit/s MP3; page 2 and page 1 after one more loop for the re-clock lines; page 1 at "30 MIN CLEAN".
* **T15 battery:** the BATTERY row with and without USB; a rundown if there is time (T15 steps 7-8).
* **T16:** each file's screen (picture, size, scale, time), then the first files in the 96 box.
* **Every image with a log page** (M3b, M8a, M8b, M12a, M13a, T10, T14, T15): one photo of the log page at the
  end of the run, for its `STACK FREE` row (design review D2).

## Checks without a test image
No flash write; any time the player runs its normal firmware.
* **USB DAC mode descriptors** (specs usb.md US-4, audio AU-A15): with the player in USB DAC mode on the computer,
  save the output of `lsusb -v -d 0bda:4a35`, `cat /proc/asound/cards`, `arecord -l`. Keep the serial number out
  of anything published.
* The specs' test plan (test_images.md § 3) lists further checks that need tools (a USB-UART adapter on the board's
  `TX` pad, a recorder for output levels, a multimeter). They are optional for this session.

## After the session
For each run: the result file, the "Runs" entry, and the answers carried into the specs (each page's "Reading the
results" says where). Questions a run leaves open go back into this queue.
