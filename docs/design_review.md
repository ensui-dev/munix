<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Design review: choices taken from the stock firmware

The specs learn what the hardware does from the stock firmware, because often nothing else documents it. That is
right for **facts** (register meanings, pin wiring, which bits a block needs). It is not automatically right for
**choices**: a timeout, a clock, a buffer size, a transfer mode or an order that the stock firmware happens to use. This
page lists every place where MUNIX took such a choice from the stock firmware (or picked a default without measuring),
what the alternatives are, and what decides between them. Review of 2026-12-20, after the user asked for exactly this.

Verdicts: **keep** (a hardware limit or fact, or already better than stock), **changed** (decided on evidence we have),
**experiment** (only the device can decide: queued in [device_queue.md](device_queue.md) with the image that runs it),
**your call** (a product or UX decision, or a step outside the rules, such as writing an undocumented register).

## Clocks, buses and DMA

| # | Choice | Stock | Alternatives | Evidence / reasoning | Verdict |
|---|---|---|---|---|---|
| C1 | Display bus timing (`VOP_MCU_TIMING` csrw / rwpw / rwcs) | 1/2/1 at 200 MHz | 1/1/1 | Device-measured (M4D): every setting draws correctly at 200 MHz, 1/1/1 included: a full frame in 4.65 ms. The player images still used **4/16/4** at 200 MHz (19.7 ms a frame), the guarded value M4D set before its sweep, never revisited | **changed**: 1/1/1 at 200 and 48 MHz in the player images (M8b, M10b, M11a / b, M12a) and M13a / T11: a frame 4× faster; the M4 / M4D / T10 test images keep their own settings |
| C2 | Audio PLL lock wait after a rate change | fixed 5 ms, no lock poll | the TRM's minimum (≥ 200 µs) plus margin | No lock status bit is documented for the ACODEC PLL; the TRM gives ≥ 200 µs. ap30emu (instant lock): re-clock 22 → 18 ms with 0.5 ms | **experiment** M12a, Down held at start: 0.5 ms; the re-clock time, the measured rate (MEASURED / RANGE rows) and clicks at rate changes against a normal start (`rk_clk_audio_lock_wait()`) |
| C3 | I2C speed to the DAC | 400 kHz | up to 1 MHz (CS43198 DS1156F2: I2C up to 1 MHz) | The SoC's I2C controller is specified for up to 400 kbit/s (TRM ch1 features) | **keep** (SoC limit) |
| C4 | Core B clock | PLL / 2 = 100 MHz | PLL / 1 = 200 MHz with one more HIGHRAM response cycle (`GRF_INTER_CON0` bits 15:14, TRM ch4; the TRM's single-cycle limit is ~150 MHz, so 100 MHz was stock's choice, not a limit); a 133 MHz step would need another PLL set-up | ap30emu (models the response cycle): MP3 320 kbit/s 37 % → 28 %, ten EQ bands 37 % instead of 42 %: about 1.3× the capacity (memory accesses cost the same time), all ten bands fit with 35 % left | **experiment** M12a, Up held at start: core B at 200 MHz (`rk_coreb_set_clock` now sets the response cycles above 150 MHz); decode and EQ shares, stability over a 30-minute soak, battery drain if measurable |
| C5 | DMAC1 master assignment (memory on master 2 for VOP, on master 1 for I2S) | as listed | swapped | Matters only under contention (display + audio + storage DMA at once) | **wait for evidence**: the M8b / M12a / T14 device runs play while storage and display DMA run, and count every underrun; a dedicated contention experiment is built only if they show any (T11 measures burst and read size, not this) |
| C8 | Core A's clock while playing | stock: 96 MHz base, 200 MHz for UI / display, raised per activity; MUNIX so far: 200 MHz all the time | 100 or 50 MHz while playing (PLL and core B unchanged), 200 MHz for UI work | ap30emu (T14): playback unbroken at 50 MHz and through every switch; core A about 10-20 % busy at 50 MHz; `rk_clk_core_div()` added | **experiment** T14: the current drawn (USB meter with a full battery) or the battery drop per level; then a clock policy by activity |
| C6 | SD/eMMC FIFO burst (`FIFOTH` burst 16, RX watermark 15) | stock value | 4 or 8 words (TRM-documented fields, `mshc_set_burst()`) | M6b: 19.8 / 18.9 MB/s with the stock value; ap30emu does not model the FIFO timing (all bursts equal) | **experiment** T11 (new image): the burst × read-size table on both devices; **device (T11, 2026-12-21): the burst makes no difference** on either device (internal 256 sectors 19 348 / 19 374 / 19 350 KiB/s for 4 / 8 / 16 words; microSD 19 735 / 19 714 / 19 717; every row within 0.5 %): **keep 16** (no reason to change a value the hardware does not care about) |
| C7 | I2S DMA on DMAC1 channel 5 | channel 5 | any free channel; the channel's priority | The channel number is arbitrary; what matters is the arbitration priority against storage and display DMA | **wait for evidence**, as C5 |

## USB (M13a)

| # | Choice | Stock | Alternatives | Evidence / reasoning | Verdict |
|---|---|---|---|---|---|
| U1 | FIFO sizes | reset values, never written; bulk IN shares TX FIFO 0 with EP0 | sizes for a dedicated bulk-IN FIFO of 2 × 512 bytes (double buffering) | The size registers' fields are not documented in our sources (DesignWare names only); the reset values are unknown on the device (the M13a screen shows them) | **your call** after the M13a run: writing them means writing undocumented fields |
| U2 | One packet per transfer, one interrupt and one task wake per 512 bytes | one packet | multi-packet transfers (packet count > 1 in `DIEPTSIZn`) | The packet-count field's position is known (bit 19 up), its width inferred; with every IN endpoint sharing FIFO 0, more than one 512-byte packet fits only if FIFO 0 is large enough | after M13a's run: depends on the FIFO sizes it reports (U1) |
| U3 | Storage read, then USB send, in turn | (stock reads in 64 KiB pieces from its main loop) | two buffers: the next chunk is read by a reader task while the USB task sends the current one | Serial: per 16 KiB an SD read (~0.8 ms) plus the USB packets | **changed**: `services/usb` fills two buffers through `read_start` / `usbmsc_read_done`, M13a's reader task does the reads (host-tested both ways, fuzzed); **experiment** M13a key A (overlapped / one at a time): `dd` rate in both modes |
| U4 | FIFO copies byte by byte (any alignment) | word copies, DMA1 for ≥ 512 bytes | word copies for aligned buffers; DMA | A 512-byte packet: 128 word stores against 512 byte loads + shifts | **changed**: aligned word path (every MSC buffer is aligned); DMA not worth its setup for 128 words |
| U5 | VBUS debounce before connecting | 0.5 s (stock attach detection) | shorter | USB 2.0 puts the attach debounce (100 ms) in the host; the device only needs VBUS to stop bouncing | **changed**: 100 ms; **experiment** M13a samples the line every 1 ms for 300 ms after each change and logs the edges (the real bounce) |
| U6 | Bus power claimed in the configuration | 400 mA | 100-500 mA in 2 mA steps (USB 2.0 § 9.6.3) | What the player really draws from USB while charging is not measured | **experiment** M13a run: USB power meter reading while attached and charging; then set the claim to the measurement (≤ 500 mA) |
| U7 | Writes with unknown meaning at core reset: `PCGCCTL` = 0xF for 10 ms, `GAHBCFG` bit 7, `GRSTCTL` bit 3 | written | leave them out | Only known as "stock writes them"; ap30emu does not model them (enumeration works either way) | **experiment** M13a key B, then re-plug: a reset without them (`rk_usbd_set_skip()`); if USB works the same, they go; **device (M13a R1): the minimal reset works**; since then GAHBCFG bit 7 is known (NPTxFEmpLvl, needed by U10) and is always written: the minimal reset leaves out only the PCGCCTL pulse and GRSTCTL bit 3 |
| U8 | Chunk size of storage reads for USB | 64 KiB pieces | 16 KiB (now), 64 KiB | ap30emu (T11): 32 sectors 15.6 MB/s, 128 sectors 18.3, 256 sectors 19.2: per-command card latency dominates small reads | **experiment** T11 (read-size rows); then M13a's chunk (two buffers of 64 KiB need a larger RAM region); **device (T11, 2026-12-21)**, KiB/s for 8 / 32 / 128 / 256 sectors: microSD 4 007 / 11 160 / 17 289 / 19 735, internal 8 005 / 16 000 / 18 287 / 19 348. **64 KiB chunks give the card +55 % over 16 KiB** (internal +14 %); 128 KiB only +14 % more. Next: 64 KiB chunks for M13a if its buffer region can hold two |
| U9 | PHY tuning values (eye height, pre-emphasis, bias) | stock values | others | Board- and cable-specific; needs a scope or a long error-count test | **keep** (no way to judge without measuring equipment) |
| U10 | Bulk IN: how data reaches the controller | (stock: one packet per write, the FIFO polled 11 x 1 µs) | one transfer per 16 KiB buffer (`DIEPTSIZ` PktCnt up to 32), the next packet pushed from the interrupt on FIFO-empty without a task wake-up; DMA into the FIFO (the stock driver uses DMA1 for 512-byte packets) | **device (M13a R1, 2026-12-21): 3.8 MB/s** with one packet per transfer: the shared 128-word FIFO holds one packet, each refill waited for a task switch at 48 MHz, so the host found the FIFO empty and retried later (about 135 µs per packet). The chip runs in shared-FIFO mode (GHWCFG4 bit 25 = 0); GAHBCFG bit 7 is NPTxFEmpLvl [TRM RK3128 ch26] | **changed**: multi-packet transfers with interrupt-context refills (driver picks the empty signal by GHWCFG4: shared or dedicated); host tests in all four modes (584 checks), 2.2 M fuzz inputs, ap30emu USB/IP 300 random reads byte-identical. **Experiment** M13a R2: the read rate with Up (one packet, as R1) against the default; then the core clock (M13a runs at the loader's 48 MHz) and DMA if still short of the card's 11-17 MB/s |

## Storage, audio, input

| # | Choice | Stock | Alternatives | Evidence / reasoning | Verdict |
|---|---|---|---|---|---|
| S2 | Storage reads spin the CPU while the DMA moves the data | (stock polls too) | sleep in 200 µs steps | A 16 KiB read is ~0.8 ms of transfer plus up to ~1 ms of card access; while the player streams, about 5 % of core A spent spinning [estimate]. ap30emu (T11): sleeping costs 2.5 % of the read rate (19.2 against 19.7 MB/s) | **changed**: `mshc_sleep_while_waiting(1)` in the player images, M13a and T11 (default off: the M6 images keep their measured behaviour); **experiment** T11 (SPINNING row); **device (T11, 2026-12-21): sleeping costs 1.8 % (internal, 19 350 against 19 696 KiB/s) and 1.0 % (microSD, 19 717 against 19 940)** at 256 sectors: keep sleeping |
| S1 | Card size limit | the stock library stops at 256 GB (user reports) | 32-bit sector numbers (2 TiB), exFAT | ap30emu: playback from a 1 TiB exFAT card (sectors up to 1.4 × 10⁹); a card of exactly 2³² sectors (2 TiB, emulator only) was read as 0 sectors | **changed**: the count is capped instead of wrapping; real 1-2 TB cards are below 2³²; **experiment**: a real card > 256 GB on the device when one is at hand |
| A1 | Audio power-up order and delays (GPIO2_1 mute, GPIO2_14, 2 ms, GPIO2_2, 1 ms) | as listed | the DAC datasheet's minimum times | Only at start-up, not in the re-clock path | **keep** (no gain) |
| A2 | MP3 hardware blocks (SYNTH, IMDCT36) | used | CPU (ours) | SYNTH outputs 16-bit PCM and differs by 1-2 LSB from the reference (dualcore.md): below the standard's full-accuracy bar | **keep** CPU (accuracy) |
| A3 | FLAC LPC on HIFIACC | used for orders ≥ 3 | CPU (ours) | Exact on the device per the specs (dualcore.md); FLAC takes 15-22 % of core B on the CPU. Built 2026-12-20: executive service `hifi_lpc` (coreb/exec/hifi.c, DMAC2-fed, passes of ≤ 4088 samples), FLAC uses it for orders 3-32 in the HIFI mode. ap30emu: bit-identical output (order 12 and order 32, 1024- and 4096-sample blocks, 44.1 and 96 kHz), 24-bit / 96 kHz decode 25 % → 10 % | **experiment** M12a: Left held at start = HIFI, Right held = VERIFY (both paths on subframes ≤ 1024 samples, compared: CHECKED / BAD); the decode share and the BAD count decide |
| A4 | HIFIACC's stream set-up words (`+0x10` = 3, `+0x00` = 0x01080108, `+0x04` = 0x00830083) and its clocks | written once, as stock; the block clocked whenever core B is | — | The meaning of most of their bits is open (dualcore.md); the block does not work without them. HIFIACC and DMAC2 are clocked and out of reset only when a mode uses them (`rk_coreb_hifi()`, called by the player for HIFI / VERIFY), as the specs' architecture asks | **keep** the set-up words for now (needed); the clocks follow the mode |
| I1 | Long press / repeat times | stock nominal values | any | A user-experience choice | **your call** with the player UI |
| P1 | Core B's power domain off until needed | off | on | Power | **keep** |

## Kernel, input and drawing (from a core-A profile, 2026-12-20)
A PC-sample profile of core A in ap30emu while M12a plays an MP3 (25 s): core A busy about 16 % of the time, and of
that **36 % in `port_now` (busy-waits), 15 % the task seals, 23 % drawing the test page, 4 % the idle task's watchdog
check**. These are MUNIX's own choices, so they get the same treatment:

| # | Choice | Was | Alternatives | Evidence | Verdict |
|---|---|---|---|---|---|
| K1 | Task-seal hash (M11a), checked for both tasks at every switch | FNV-1a over the bytes of 11 words (44 multiplies) | the same over whole words plus a final mix (11 multiplies): every step a bijection, so a change in any one word always changes the seal, several words escape with ~2^-32 as before | seal_of 118k → 39k profile samples; kernel host tests (seal tamper cases) pass | **changed** |
| K2 | The idle task's watchdog check | all tasks checked and the watchdog kicked at every wake-up | at most every 50 ms (the hardware timeout is over a second) | `k_wd_all_ok` 4 % of core A's busy time → gone from the profile | **changed** |
| D4 | Text drawing (`con_text`) | a panel window per character: two FIFO drains (busy-waits) each | one window per string, the pixels streamed row by row across the glyphs | core A's busy samples 664k → 427k (−46 % with K1 / K2: 792k at the start), frames unchanged (T10 / M6b pages compared pixel by pixel: only their measured numbers differ) | **changed**; and the specs' display design built as `services/display` (frame buffer in native order, DMA flushes paced at the panel's period): in ap30emu at the same 60 fps it leaves ~65 % more CPU than direct drawing (T13); text without per-pixel divisions in both paths; **experiment** T13 for the device's figures and the tearing |
| I2 | Input sampling at rest | the wheel sampled at 10 kHz (M5: no step lost; stock samples at 5 kHz) and the key ladder every 1 ms, all the time: > 11,000 wake-ups a second with nothing touched | low-wake: a GPIO2 edge interrupt (TRM ch19; GPIO2 is the always-on bank) starts the same 10 kHz sampling, 50 quiet ms stop it; the ladder every 10 ms at rest (the stock key scan), 1 ms while a key moves | ap30emu (T12): at rest task switches 2001 → 202 per second, wheel samples 10000 → 0; turns of +5, +30, −12 detents counted exactly | **experiment** T12 (new): the same turns, slow and fast, in both modes (the emulator's encoder does not bounce; the device's does: up to 39 edges per detent); then the default |
| K3 | `port_now` (four APB reads with a consistency guard) | as M2 built it | three reads | the doubled low-word read is M2's guard against an unexplained counter read; the remaining calls are the drawing busy-waits (D4) | **keep** |

## Own defaults chosen without measurement
| # | Choice | Where | Next step |
|---|---|---|---|
| D1 | EQ budget 25 % of core B | M12a | the device's cycle counts (T10, M12a run), then the budget |
| D2 | Task priorities and stack sizes of the test images | all | stack high-water marks are reported by M10a / M11a; review after the device runs |
| D3 | 16 KiB read chunks, 32-block storage reads | M13a | U3 / U8 above |
| D5 | Test pages redraw by clearing the whole panel, then drawing row by row, every 250 ms (M3b ... T14) | all test images | **seen on the device (M10a, 2026-12-21):** the screen flickers once about every 290 ms, one dark, half-drawn frame in seven at 24 fps. The panel refreshes from its own memory, so the cause is the clear-then-draw, not its timing. Move the test pages to the display service (whole frames sent between the panel's refreshes, T13) or to clearing once and overwriting rows in place; T13's device run (2026-12-21) settles it for the first: no brightness dips, no torn frame seen, ~75 % more CPU left than direct drawing |

## Where the experiments run
| Image | Experiments | How |
|---|---|---|
| M12a | C4 core B at 200 MHz; C2 the 0.5 ms PLL wait; A3 FLAC on HIFIACC | start with Up, Down, Left (HIFI) or Right (VERIFY) held; compare with a normal start |
| M13a | U3 overlap, U5 bounce, U6 current, U7 minimal reset, U1 FIFO sizes (read only) | key A, log lines, a USB power meter, key B + re-plug, the register rows |
| T11 (new) | C6 burst, U8 / D3 read size, S2 spinning against sleeping | runs by itself, one table |
| T12 (new) | I2 low-wake input | key A switches the mode; wake-ups per second and the wheel count on one page |
| T13 (new) | D4 the display service against direct drawing; tearing | key A switches; B a sweep for a 240 fps video |
| T14 (new) | C8 core A at 200 / 100 / 50 MHz while playing | key A cycles; a USB power meter or the battery drop |

Rebuilding with these changes also changed the binaries of images that already passed on the device (M3, M6a, M6b,
M7b-d) and of queued ones: the shared drivers gained the new options, with their defaults doing exactly what they did
before (no extra register write). Their pages carry the new hashes. The kernel and drawing changes of K1, K2 and
D4 (2026-12-20) are in every image: the device runs of M2-M7 were made with the earlier kernel; the next run of any
image (the queue) uses the new one.
