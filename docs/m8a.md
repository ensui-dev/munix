<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M8a: WAV playback from the microSD, core A only (M8 first half; AU-A4)

M8a is the first image that plays files. It joins the M6b read-only storage path (microSD, 4-bit, 50 MHz, DMAC1
channel 1, FAT32 / exFAT) to the M7 audio path (I2S1 → CS43198, DMAC1 channel 5 ring). Core B stays held; FLAC on
core B is M8b.

* **Files:** the `.WAV` files in the folder `M8A` in the card's root, or in the root when there is no such folder,
  sorted by name, played in a loop. Up to 64 files.
* **Formats:** PCM (`WAVE_FORMAT_PCM` or `WAVE_FORMAT_EXTENSIBLE` with the PCM sub-format), 16 / 24 / 32 bit, mono
  or stereo, at 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz. Anything else is skipped and the reason is shown: float,
  other rates, more than 2 channels, broken headers, more than 256 cluster runs ("TOO FRAGMENTED"), read errors.
* **Ring:** 16384 stereo frames of 32-bit words (128 KiB in SYSRAM0 at 0x03010000), 16 LLI blocks. That is 371 ms at
  44.1 kHz and 85 ms at 192 kHz. The DMA loops over it. The audio task reads the DMA position, then reads the next
  piece of the file (up to 128 sectors, staged at 0x03030000) and converts it into the ring ahead of the position.
  New data after a seek / skip starts 1024 frames ahead, with silence in front of it.
* **Track joins:** the next file at the same rate is appended directly behind the last frame of the current one: no
  gap, no re-clock. A file at another rate waits until the queued audio has played out, then the stream is
  re-clocked (DAC mute, output off, PLL / I2S / DAC rate, output on, unmute), as in M7b.
* **Measurement:** ring fill (now and minimum since the last track start / seek), underruns (the DMA overtook the
  written data while a track was playing) plus the I2S FIFO underrun flag, stopped ring, slowest card read, read
  rate, read errors, skipped files, re-clocks, the DAC's ASP error bits. The frame rate is measured over **10 s
  windows** (M7c R1's 2 s windows spread by ±100 ppm: the read position moves in 8-frame DMA bursts, 83 ppm of a 2 s
  window; 10 s brings that to 17-18 ppm). The first window after a re-clock is not reported, so the first reading
  comes after 20 s.
* **Soak (AU-A4):** the timer runs from the last re-clock and turns "30 MIN CLEAN" after 30 minutes with no underrun,
  no stopped ring and no ASP error bit. Track changes at the same rate, pause and seek do not restart it.

## Keys
Play: pause / resume. Right: next track. Left: previous track (restart the current one when more than 3 s in).
Up / Down: seek +10 s / -10 s (+10 s near the end goes to the next track). A: repeat one on / off. B: DAC soft mute.
Wheel: volume, -80 to -20 dB (starts at -40 dB). Function: next page.

Pause, seek and skip use the DAC soft mute around the change (30 ms ramp, as M7), so the data under the play head is
never swapped while the output is open.

## Screen
1 track, format, position, volume, ring, counters, measured rate, soak; 2 log (20 lines); 3 the folder's files with
rate / bits ("M" = mono) or the reason a file was refused.

## Test files
`tests/images/m8a/mkwav.py OUTDIR` writes `OUTDIR/M8A/` (about 22 MB):
* `01`-`03_GAPLESS`: one continuous 441 Hz tone split over three 20 s files (44.1 kHz, 16 bit). Every file holds whole
  periods, so the tone runs on unbroken across the joins. A gap, a repeated block or a lost block is a click.
* `04`-`08`: one 10 s tone per format: 48 kHz 24 bit EXTENSIBLE, 88.2 kHz 32 bit, 96 kHz 24 bit, 192 kHz 24 bit,
  44.1 kHz 16 bit mono.
* `09`-`11`: must be skipped: float ("FLOAT: NOT YET"), not RIFF ("NOT RIFF WAVE"), 22.05 kHz ("RATE").
* All at -20 dBFS, each with an odd-sized `LIST` chunk before `data` (the parser must skip the pad byte).

Add some music of your own as WAV next to them (CD rips at 44.1 kHz / 16 bit; hi-res 96 / 192 kHz if you have
any). For the soak, a 44.1 kHz file of a few minutes is enough (repeat one).

## Procedure
1. **Earphones on the 3.5 mm plug, not in or on the ears.** Nothing on the 4.4 mm jack.
2. Card: run `mkwav.py`, copy its `M8A` folder to the root of the microSD (FAT32 or exFAT), add your own WAV files to
   that folder, eject cleanly, put the card in the player.
3. Loader mode, write M8A to FW1, `rk reset`.
4. **Formats and joins:** listen through one loop of the folder (about 2 minutes for the test files). The three
   gapless files must sound like one tone for 60 s. Each rate change may be a short silence, no loud pop.
   Photograph pages 3 and 2.
5. **Keys:** Play twice (pause, resume), Right, Left, Up, Down, A twice, B twice, the wheel a few steps each way.
   Each must do what the key list says, with no click louder than the music. Photograph page 2.
6. **Own music:** play your files for a few minutes, a hi-res one if you have it. Page 1: photograph the ring minimum
   and the read times at the highest rate you have.
7. **Soak (AU-A4):** pick a 44.1 kHz file (Right / Left), press A (repeat one), wait 30 minutes. Listen now and then.
   Photograph page 1 when it shows "30 MIN CLEAN" (or when anything turns red), then page 2.
8. Leave with the 8 s power hold, cable in, D-pad Right held; restore FW1.

## Pass criteria
* The card mounts, the folder is found, the three bad files are refused with the right reasons, every other test file
  plays at its rate (page 1 format line) and at the right pitch.
* Gapless: the 60 s tone is unbroken by ear, and the log shows "NEXT ... NO GAP" for 02 and 03.
* Keys as listed; no underrun from any of them.
* Soak: 30 minutes at 44.1 kHz with no underrun, no stopped ring, no ASP error bit, no click by ear.
* Rate reading: every 10 s window within ±50 ppm of the nominal rate (M7b: +8 ppm with the same clocks; the burst step
  is 18 ppm of a window).
* Read errors 0.

## Emulator pre-check
ap30emu with `--sd-dir` (a FAT32 card built from a host folder holding the `mkwav.py` set), `--headless`, 120 s
unattended plus a scripted key run (pause, resume, seek up / down, next, previous, repeat one on / off, mute on / off,
pages):
* Mount FAT32, 11 files, the three bad ones skipped with the expected reasons, every other format played, four
  re-clocks per loop (48, 88.2, 96, 192 kHz, back to 44.1). 08 → 01 joins with no gap (both 44.1 kHz; the skipped
  files in between do not re-clock).
* Underruns 0 + 0, stops 0, gaps 0, read errors 0. Ring minimum 351 ms of 371 at 44.1 kHz, 63 ms of 185 at 88.2 kHz
  32 bit. Slowest read 3.4 ms (the emulated card is about 10 MB/s).
* The recorded output (the WAV the emulator writes): 60 s of the 441 Hz tone with no discontinuity at the 20 s and
  40 s joins; tracks 2 → 3 of a smaller set (16-bit stereo → 24-bit mono, same rate) joined cleanly too.
* Keys did what they should. The only steps in the output are at mute on / off: the emulator applied the PCM mute at
  once and did not model the DAC's soft ramp at the time (ap30emu `src/board/cs43198.c`; since ap30emu 3a10cc3,
  2026-12-19, it ramps at 1.08 dB/ms as fitted to M7b, so mutes fade in its recordings too).

Fixed in the image during the pre-check, before any device run:
* Underruns were counted at start-up and at the end of a track before a rate change, while the ring correctly held
  silence. Now only a shortfall while track data is due counts, and the drain before a re-clock keeps topping up
  silence.
* After a seek or skip, the 1024 frames between the play head and the new data still held the old track. About 4 ms
  of it played after the unmute. That area is now filled with silence on every flush.
* A re-clock or the start-up's unmute wait blocked the loop for 40 ms and more, so the first ring check after it could
  miss a full ring turn at 192 kHz (85 ms ring). The counters are now set again from the live DMA position after
  those steps.

Image sha256 0f7d40f65d8288d3616ccf27a9e763570b695af4e881ab76123fb7318dff1287 (2027-01-02: shared code only: the card driver can keep a read open for the next one; 2027-01-02: shared code only: a failed read of the DAC is tried again the same way (M-214); a folder whose chain is a ring ends with an error (M-216); 2027-01-02: shared code only: the watchdog's start takes a warning from before a restart back (M-213); 2027-01-01, last: shared code only: the panel gets its 120 ms after a reset, and the reset comes 90 ms earlier; the kick reads the warning flag (M-204); 176.4 kHz at its right speed (M-202); 2027-01-01, last: shared code only: the chip's set-up code is smaller through other compiler settings; a longer wait for the DAC to go down (T22); a place for test logs in the area; 2027-01-01, later: shared code only: the same code, made smaller by other compiler settings; 2027-01-01: shared code only: a new task's code is run only after all of it has arrived (M-174); a late fault counts for the task that caused it (M-163); hooks bound when linked (M-152); the rights of a request are kept by the kernel (M-126); pins that share a register change without a gap (M-175); a handler ends only when its last store has arrived (M-164); the converter is reset at start (M-185); keys: the wheel timer stops (M-159), releases are never dropped (M-179), a silent converter is started again (M-185); the setting for 176.4 kHz (M-162); DMA: a channel that won't stop stays suspended (M-122), which masters may write (M-147), shorter bursts (M-178); card and flash: the writable area is checked at the register (M-143), no reset during a write (M-154), a slow write is waited for (M-155); the block server runs only its own steps (M-149); damaged volumes: sums that wrap (M-129), rings (M-132); GPIO1_0 is left as it is (M-168); the DAC is switched off in the order of its data sheet (M-161); the screen gets the pauses its data sheet asks for around sleep; I2C's pins and interrupt end (M-164, M-175); writing to a volume ends at rings too (M-132), and every interrupt has the priority its manifest states; 2026-12-30: shared code only: a task's record has one word more (M-113), the block server answers no app (M-113), a folder without an end is given up (M-115); 2026-12-30: shared code only: reads without DMA from the card or the flash take less time (M-103); 2026-12-29: shared code only: a fault on the main stack is reported with its right address (M-096); the card driver can sleep during a slow short read (M-095), which this image doesn't turn on; 2026-12-28: shared code only: a volume without a name no longer shows question marks (M-080), and files marked as hidden can be told apart; 2026-12-27: the kernel finds a task below its stack at the next task switch; 2026-12-27: shared code only: an exFAT folder is read on past an entry that was cut off, M-071; 2026-12-27: shared code only: a folder's entry also gives the file's time of change; 2026-12-27: shared code only: folders and file chains are read through the file system's shared form, `fs_dir_turn` and a new error code; 2026-12-27: shared code only: the file system keeps the volume's serial number; 2026-12-27: shared code only: the flash driver lets other tasks run during a long write, a sector that can't be read no longer blocks the card (M-063), and a read that fails while the card still answers has its own error (M-065); 2026-12-26: the file system reads directory records in place and can leave out files by extension before their names are built (fs_dir_filter); 2026-12-25: the kernel reads the clock once per kernel entry (design review K8); 2026-12-25: design review I4 and M-014 (the I2C data phase sleeps on the controller's interrupt; core B keeps the PCM ring silent behind the DMA, so a late core B leaves a gap instead of replaying old audio; an ADC conversion without its flag returns its code again); nothing else changes in what this image does; 2026-12-25: design review I3 (the input service's ADC reads sleep through each conversion on its interrupt instead of polling; the battery every 50 ms); nothing else changes in what this image does; 2026-12-25: design review K6 and D10 (the kernel checks a task's seal when it is switched in, and a user task's as it leaves; the display's FIFO drains count from its DMA's end); nothing else changes in what this image does; 2026-12-25: the base round of design review D8, D9, S4, S5 (the display's and the storage's DMA waits end on their completion interrupts through the kernel's new k_park; card reads retry CRC and data errors; a card gone silent is initialised again; core-B read_at, protocol 3.1); nothing else changes in what this image does; 2026-12-24: long file names are read as UTF-8 (they were ASCII with ?); 2026-12-24: the file system reads the volume's name from the root's label entry (UI backlog A-5); 2026-12-24: memset, memcpy and memmove move words instead of bytes (soc/rknanod/src/libc.c, design review K5); the same bytes, fewer accesses; 2026-12-24: the storage driver gives each controller its own DMA channel and descriptor chain (mshc_use_dma_for), so the card and the internal flash can be read from two tasks at once; nothing changes in what this image does; 2026-12-22: DMA channels keep their reset priorities (design review C7)) (2026-12-22: directories read 8 sectors at a time) (2026-12-22: input low-wake by default (T12 passed)) (2026-12-22: the log page shows each task's unused stack, `STACK FREE`, design review D2) (2026-12-19: the DAC driver polls PDN_DONE every 0.5 ms; `SOURCE_DATE_EPOCH=1795564800 make PRODUCT=tests/images/m8a/image.toml`).

## Runs
None yet.
