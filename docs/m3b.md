<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M3b: DMA reach, IRQ routing and the audio ring in HIGHRAM1 (T1 steps 5-6, AU-A13)

M3 answered most of T1 (core B's probes, the mailbox, exclusives, PD_HIGH retention). Two questions were left open,
and M8b's audio engine depends on both:
* **Risk R2, DC-5 / AU-A13:** can DMAC1 stream the PCM ring to I2S1 **from HIGHRAM1**, continuously and without
  glitches, while core B is busy in the same memory? The design puts the 64 KiB PCM ring there (architecture.md
  § 4.2, § 7.1). If not, the ring moves to PMU-SRAM (48 KiB, shorter cover at high rates) and core B writes across
  the bridge.
* **Risk R3, DC-4:** which interrupt lines does core B see? The executive's time base and its use of DMA
  interrupts depend on it.

M3b answers both in three parts, all on the LCD:
1. **DMA reach:** DMAC1 copies 4 KiB memory to memory between SYSRAM0 and each of SYSRAM0, HIGHRAM0, HIGHRAM1 and
   PMU-SRAM, in both directions, with each pairing of the DMAC's two AHB masters (source / destination: 1/1, 1/2,
   2/1, 2/2). Each copy is checked word by word. The whole table runs twice: core B idle, then core B running a
   memory load on HIGHRAM1.
2. **IRQ routing:** core B clears its NVIC pending bits, core A makes one source assert, both read their pending
   bits after 50 ms. Sources: none (baseline: shows what background sources reach core B, here the kernel's TIMER
   deadline, line 19, and the input service's SAR-ADC, line 20), a DMAC1 transfer-complete (line 6), mailbox A→B
   channels 2 and 3 (lines 11 and 12, raised for core B; channels 0 and 1 are the executive's doorbells), mailbox B→A channels 1 and 3 (raised for core A). Core B
   keeps every line but its doorbell disabled, so a pending bit is only latched, never taken.
3. **Audio ring placement:** the M7 tone ring (5760 stereo frames, 45 KiB, a whole number of tone periods at every
   rate) is streamed by DMAC1 to I2S1 from **SYSRAM0** (the M7 reference), **HIGHRAM1** or **PMU-SRAM**. Core B can
   run a **memory load**: a read-modify-write loop over 96 KiB of HIGHRAM1 (the future module data slots), so the
   DMA reads from HIGHRAM1 compete with core B's own traffic. Per setting the page shows underruns, a stopped ring,
   the DAC's ASP error bits, the **lowest I2S TX FIFO level** (how close the DMA came to an underrun), the frame
   rate over 10 s windows, the load traffic in MB/s and a 10-minute soak timer.

## New parts
* `soc/rknanod/dmac`: `rk_dma_m2m_start()`, memory to memory, one block, the AHB masters chosen by the caller.
* `coreb/exec`: test commands `COREB_R_NVIC` (clear / read
  core B's pending and enabled lines and `A2B_STATUS`, enable spare A→B channels, ring a spare B→A channel) and
  `COREB_R_LOAD` (start / stop the memory load; `load_passes` in the control block counts the passes). The load runs
  in 1 KiB slices between checks of the command ring, so core B stays responsive. (Added as protocol 1.1; the
  image now builds with protocol 2.0, the audio engine of M8b, whose executive keeps these commands.)

## Keys
Up / Down: rate. Left / Right: ring placement. A: core-B memory load on / off. B: DAC soft mute. Wheel: volume,
-80 to -20 dB. Function: next page. Play long: run parts 1 and 2 again.

## Screen
1 stream, core B, rate, FIFO, counters, soak; 2 DMA reach (OK / ER DMA error / TO timeout / BD data wrong, and the
time of one 4 KiB copy to and from HIGHRAM1); 3 IRQ routing (core B's ISPR0 / ISPR1, core A's view of lines 6, 10,
12, and the lines that are new against the baseline); 4 log.

## Procedure
1. **Earphones on the 3.5 mm plug, not in or on the ears.** Nothing on the 4.4 mm jack.
2. Loader mode. FW1 currently holds Aerogel: save the 1 MiB that M3b overwrites, then flash:
   ```
   rk tur
   rk rr 0 0x800 $T/fw1_head_before_m3b.bin
   head -c 1048576 build/m3b/M3B.IMG > $T/m3b_fw1.bin
   rk wl 0 $T/m3b_fw1.bin --yes --fw-zone && rk reset
   ```
3. When the tone plays: photograph pages 2, 3 and 4 (Function).
4. **Soak matrix**, 10 minutes each, photograph page 1 at the end of each (or as soon as anything turns red):
   | # | Rate | Ring | Core B |
   |---|---|---|---|
   | a | 192 kHz (Up four times from 48) | HIGHRAM1 (the start setting) | load on (A) |
   | b | 192 kHz | PMU-SRAM (Right) | load on |
   | c | 192 kHz | SYSRAM0 (Right) | load on |
   | d | 48 kHz | HIGHRAM1 | load on |

   192 kHz is the highest DMA load (the ring lasts 30 ms). Listen now and then for clicks or dropouts.
5. Play long (tests again, with the stream running), photograph pages 2 and 3.
6. Leave with the 8 s Power hold, cable in, D-pad Right held. Restore what FW1 held (Aerogel):
   `rk wl 0 $T/fw1_head_before_m3b.bin --yes --fw-zone && rk reset`.

## Pass criteria
* Every DMA reach and routing cell gives a definite answer (any of OK / ER / TO / BD is a result; "--" is not).
* The stream plays in all three placements.
* **R2 is retired for HIGHRAM1** when setting a is clean for 10 minutes: no underrun, no stopped ring, no ASP error
  bit, no click by ear, FIFO minimum above 0. If a fails and b passes, the PCM ring goes to PMU-SRAM (architecture.md
  § 7.1 fallback).
* Rate reading within ±50 ppm on every 10 s window.

## Reading the results
* DMA reach: a master pairing that fails only for HIGHRAM tells the driver which master to use for core-B memory.
  ER means the bus answered with an error, TO that the transfer never finished.
* Routing: a source line that shows up on core B can be taken by the executive (e.g. DMAC1 or TIMER for a core-B
  time base). A line missing on core B means core A has to forward that event through the mailbox.
* The FIFO minimum is the margin: the I2S FIFO holds 32 words, the DMA refills it in bursts of 8. A minimum near 0
  under load means the HIGHRAM1 path is close to underrunning even if no underrun was counted.

## Emulator pre-check
ap30emu, `--headless`, 19 s with Right, A, Up and the page key scripted: no reset, no hardware warning.
Core B READY after 26 µs (48 MHz). DMA reach: all 64 copies OK, idle and under load (the model gives every master
access to every RAM, so this says nothing about the device). Routing: baseline on core B = lines 19 and 20; DMAC1
done adds line 6 on both cores; A→B channels 2 and 3 add lines 11 and 12 on core B; B→A channels 1 and 3 add lines
10 and 12 on core A and nothing on core B. The stream plays from all three placements, the load toggles (30 MB/s
in the model), placement and rate changes work. These confirm the image's logic, not the hardware.

Image sha256 5633901d016f50b79777ca4cc1d64f1497a8639352642629b572d0024f8a8766 (2027-01-02: shared code only: a failed read of the DAC is tried again the same way (M-214); 2027-01-02: shared code only: the watchdog's start takes a warning from before a restart back (M-213); 2027-01-01, last: shared code only: the panel gets its 120 ms after a reset, and the reset comes 90 ms earlier; the kick reads the warning flag (M-204); 176.4 kHz at its right speed (M-202); 2027-01-01, last: shared code only: the chip's set-up code is smaller through other compiler settings; a longer wait for the DAC to go down (T22); core B: no lost signal before it sleeps (M-189), an empty sound buffer after a crash (M-194), no lost samples at a song's start (M-199); 2027-01-01, later: shared code only: the same code, made smaller by other compiler settings; 2027-01-01: shared code only: a new task's code is run only after all of it has arrived (M-174); a late fault counts for the task that caused it (M-163); hooks bound when linked (M-152); the rights of a request are kept by the kernel (M-126); pins that share a register change without a gap (M-175); a handler ends only when its last store has arrived (M-164); the converter is reset at start (M-185); keys: the wheel timer stops (M-159), releases are never dropped (M-179), a silent converter is started again (M-185); the setting for 176.4 kHz (M-162); DMA: a channel that won't stop stays suspended (M-122), which masters may write (M-147), shorter bursts (M-178); GPIO1_0 is left as it is (M-168); core B's memory timing at 150 MHz (M-178); the DAC is switched off in the order of its data sheet (M-161); the screen gets the pauses its data sheet asks for around sleep; I2C's pins and interrupt end (M-164, M-175); core B: files with more than 2 GiB of sound (M-165), dropouts at a start (M-188); after a failure the FLAC accelerator stays off (M-169), and every interrupt has the priority its manifest states; 2026-12-30: shared code only: a task's record has one word more (M-113); 2026-12-30: shared code only: core B can give back a stream it hasn't begun; 2026-12-29: shared code only: a fault on the main stack is reported with its right address (M-096); 2026-12-27: the kernel finds a task below its stack at the next task switch; 2026-12-27: the silent lead ahead of new audio grows with the time the first decode took (M-049); the first audio after a start or a seek gets its full lead of silence again (M-046); 2026-12-25: core B posts a new segment after a resync, so the play position stays right (M-018); 2026-12-25: the kernel reads the clock once per kernel entry (design review K8); 2026-12-25: M-014 on core B: a decode() slow enough for the DMA to pass the write position resyncs before its chunk is written, so the chunk plays a lead late and never after newer sound; nothing else changes in what this image does; 2026-12-25: M-014 on core B: a slow open() leaves silence instead of older audio (its SysTick clears the played part of the PCM ring every 16 ms); nothing else changes in what this image does; 2026-12-25: design review I4 and M-014 (the I2C data phase sleeps on the controller's interrupt; core B keeps the PCM ring silent behind the DMA, so a late core B leaves a gap instead of replaying old audio; an ADC conversion without its flag returns its code again); nothing else changes in what this image does; 2026-12-25: design review I3 (the input service's ADC reads sleep through each conversion on its interrupt instead of polling; the battery every 50 ms); nothing else changes in what this image does; 2026-12-25: design review K6 and D10 (the kernel checks a task's seal when it is switched in, and a user task's as it leaves; the display's FIFO drains count from its DMA's end); nothing else changes in what this image does; 2026-12-25: the base round of design review D8, D9, S4, S5 (the display's and the storage's DMA waits end on their completion interrupts through the kernel's new k_park; card reads retry CRC and data errors; a card gone silent is initialised again; core-B read_at, protocol 3.1); nothing else changes in what this image does; 2026-12-24: memset, memcpy and memmove move words instead of bytes (soc/rknanod/src/libc.c, design review K5); the same bytes, fewer accesses; 2026-12-24: core-B executive protocol 3.0 and module ABI 1.4: DSP stages (specs services.md § 10); this image runs no stages: decoded samples go to the ring as before; 2026-12-22: the log page shows each task's unused stack, `STACK FREE`, design review D2; the core-B executive tells a module when a stream continues the previous one (module ABI 1.3); input low-wake by default (T12 passed); the core-B executive stamps its start (T10 split); DMA channels keep their reset priorities (design review C7); the underrun flag checked after every test copy and probe (TEST UNDERRUNS line); page 5: every test copy's time) (`SOURCE_DATE_EPOCH=1795564800 make PRODUCT=tests/images/m3b/image.toml`).

## Runs
R1, 2026-12-22, **pass** (image sha256 3c24ed1b...). Full record: `tests/results/2026-12-22-m3b-ap30.toml`.
* **DMA reach:** every pair OK, core B idle and loading HIGHRAM1; 4 KiB SYSRAM0 <-> HIGHRAM1 225 / 226 us (245 /
  244 under load; 322 / 228 while a 192 kHz stream plays).
* **Interrupt routing:** DMAC1 done -> line 6 on core B; A2B mailbox channels 2 / 3 -> lines 11 / 12; B2A channels
  reach core A only; lines 19 (timer) and 20 (ADC) pending on core B from the start.
* **The ring under load** (192 kHz, core B loading HIGHRAM1 at 35 MB/s): HIGHRAM1 13:47 (10 MIN CLEAN), PMU-SRAM
  2:03, SYSRAM0 2:41, no underrun, stop or ASP error, FIFO minimum 16 of 32, rate within +-4 ppm. Retires R2.
* **Each long-Play rerun of the tests during playback cost an underrun and an audible click** (one counted per rerun:
  a floor, the sticky flag is polled by the task that runs the tests). Suspected cause: all DMA channels had
  priority 0, so a 4 KiB test copy on channel 2 could hold off the I2S channel; the driver now keeps each channel's
  reset priority (design review C7), and the image checks the flag after every copy and probe. **R2** (3 min): 192
  kHz playing with the core-B load on, hold Play twice, photograph the log page: the line `TEST UNDERRUNS n FIRST s
  LAST s` (s = load << 8 | region << 4 | direction << 2 | masters for a copy, 0x300 + probe for routing); 0 = fixed.
  Then page 5 (new): every copy's time in us, 4 regions x 2 directions x 4 master pairs, idle and under load, from
  the last run of the tests (its bottom row says whether audio played), for ap30emu's DMA model.

R2, 2026-12-26, **pass** (image sha256 6b53f764...). Full record: `tests/results/2026-12-26-m3b-ap30.toml`.
* **TEST UNDERRUNS 0** after two reruns while 192 kHz played from HIGHRAM1 with core B loading it at 35 MB/s: the
  channels' reset priorities hold (design review C7).
* **Copy times** (page 5, 4 KiB, idle / load): SYSRAM0 66-92 / 66-93 us, PMU-SRAM 47-67 / 45-76, HIGHRAM0 198-231 /
  270-309, HIGHRAM1 222-257 / 240-279.
