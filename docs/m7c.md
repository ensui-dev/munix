<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M7c: soak, power cycle, microphone probe (T5 steps 9, 13; AU-A4, AU-A15)

M7c finishes M7 (audio out). It keeps the M7b stream (a quiet sine through I2S1 and the CS43198, fed by a DMAC1
ring that loops on itself) and adds three things:

* **Soak (T5 step 9, AU-A4):** a timer since the last (re)start with the underruns, stopped-ring count, DAC ASP error
  bits and the measured-rate range over that time. After 10 minutes with none of them, page 1 shows
  "10 MIN CLEAN" and the log records the result.
* **Power cycle (T5 step 13):** Play long powers the audio path down in order: soft mute, output off with the
  PDN_DONE wait (DS1156F2 5.5.1), stream off, DAC off, then the stock exit lines. The DAC must stop answering
  once GPIO2_2 = 0. Play long again runs the full start sequence. This is the step M7b R1 did not run.
* **Microphone probe (AU-A15):** a 4 mm capsule on side B may be a microphone (AP30 board photos, https://ap30.ensui.dev/hardware/, § Round gold
  disc). The RKNanoD's internal ACODEC has two mic inputs, a mic bias output and an ADC (TRM ch9), wired inside
  the chip to I2S0 (GRF_IOMUX_CON bit 12). The probe switches on the ACODEC's reference, ADC and mic boost, reads
  I2S0 RX with the CPU and shows the level and DC per channel for six input settings. If the level rises when
  you tap near the capsule or speak, the mic is on the RKNanoD. If nothing moves, the mic belongs to the Realtek
  or Bluetooth chip, or its bias is not on (see Open below).

M7b's measuring fault is fixed: the image drops any rate window that contains a gap over 20 ms in the audio loop
(blocking steps, the probe's capture windows). It counts them as "DROPPED" and reports no reading for them.

## New parts
* `soc/rknanod/acodec`: ACODEC input side: reference block, ADC path as TRM 9.3.1 (mute, source, volume control,
  rate, analogue on, clocks, the ACODEC's I2S transmitter as master at 64 SCLK and 24 bits, ADC on, unmute),
  input change, off. ALC, noise gate and high-pass filter stay off. The ACODEC DAC and headphone side is never
  touched.
* `soc/rknanod/i2s`: I2S0 receiver as slave on the internal ACODEC connection, clk_i2s0 = ACODEC PLL / 5. The RX
  data register is located at run time: `+0x28` (next to TXDR at `+0x24`, which stock uses) or the TRM's `0x800`
  window, whichever takes words out of the FIFO.

## Probe settings (A steps through them)
| # | Source | Mode | Boost | Bias code |
|---|---|---|---|---|
| 1 | mic (MIC1 left, MIC2 right) | differential | +20 dB | 2.5 V |
| 2 | mic | differential | +30 dB | 2.5 V |
| 3 | mic | single-ended | +20 dB | 2.5 V |
| 4 | mic | single-ended | +20 dB | 3.3 V |
| 5 | line 1 | - | MUX 0 dB | - |
| 6 | line 2 | - | MUX 0 dB | - |

The probe runs only at 44.1, 48 and 88.2 kHz, the rates where the stock PLL setting gives the ACODEC core the
clock it expects (56.448 / 61.44 MHz). At other rates it moves to 48 kHz first. It captures 2048 frames every
300 ms and shows, per setting and channel: the RMS level (dBFS, mean removed), the loudest peak seen, and the DC
mean (raw 24-bit counts). The DAC soft mute (B) keeps the tone out of the mic while listening.

## Keys
Up / Down: rate. Wheel: volume, -80 to -20 dB. B: DAC soft mute. A: mic probe on / next setting.
Play long: power-down, then power-up. Left / Right: page.

## Screen
1 status and soak; 2 log; 3 measured rate and reclock times per rate; 4 mic probe.

## Procedure
1. **Earphones on the 3.5 mm plug, not in or on the ears.** Nothing on the 4.4 mm jack.
2. Loader mode, write M7C to FW1, `rk reset`.
3. **Soak:** at 48 kHz, leave it for 10 minutes. Listen now and then (a quiet 1 kHz tone) for clicks or dropouts.
   Optional: a phone recording near the earpiece for the 10 minutes. Photograph page 1 when it shows
   "10 MIN CLEAN" (or when anything turns red).
4. Optional second soak at 192 kHz (Up four times): the highest DMA load. Another 10 minutes, photograph page 1.
5. **Power cycle:** Play held 1 s: the tone stops. Photograph pages 1 and 2. Play held 1 s again: the tone comes
   back. Photograph page 2. Repeat the pair once.
6. **Mic probe:** back to 48 kHz. B (mute the tone). Right three times (page 4). Press A: setting 1. Wait 2 s, then
   tap the case gently next to the capsule (side B, by the gold 4.4 mm jack) a few times, then speak or blow near
   it for 3 s. Photograph page 4. A for the next setting, the same each time, through all six. Photograph page 4
   and page 2 at the end.
7. Leave with the 8 s wheel hold, cable in, D-pad Right held; restore FW1.

## Pass criteria
* Soak: 10 minutes at 48 kHz with no underrun, no stopped ring and no DAC ASP error bit; measured rate within
  ±100 ppm; no click by ear.
* Power cycle: PDN_DONE seen, the DAC NAKs after GPIO2_2 = 0, and the stream plays again after the power-up, twice.
* Mic probe: a finding, not a pass condition. The result is one of: level follows taps / voice on some setting
  (mic on the RKNanoD, which input); data flows but nothing follows (mic elsewhere, or no bias); no data at all
  (RXDR NONE: the I2S0 / ACODEC link is not working, a driver question).

## Mic bias
The TRM describes the bias voltage (LICFG0[6:4]) but no bias power bit (LICFG4 is printed as a copy of LICFG3), and
the datasheet names none either. The stock firmware cannot fill the gap: it never writes the ACODEC input side
[AP30]. So the probe relies on the bias coming on with the reference and ADC power. To
test that, settings 3 and 4 differ only in the bias code (2.5 V vs 3.3 V, single-ended). A DC shift between
them means the bias is live and something is on that input. No DC shift and no response to taps leaves two
readings: the mic is elsewhere, or the bias is off. The N16 continuity check and the N14 host check then decide.
Undocumented register bits are never written.

The ACODEC I2S transmitter's bit order (I2STXCR1 bit 0) and start bit (I2STXCMD) are contradictory in the TRM;
the driver follows the register table (TXS = bit 1) and the flow text (bit 0 = 0). Wrong choices would show as
RXDR NONE or a level stuck near full scale.

## Emulator pre-check
`--headless --until 36s` with a scripted run (probe on and through all six settings, power-down, power-up, rate
up and down): no reset, no hardware warning. Power-down logs PDN_DONE after 34 ms and the DAC NAK; power-up plays
again; the reclocks work. With the emulator's I2S0 receive model (silence plus noise standing in for the ADC):
RXDR found at `0x40020028`, about -108 dB RMS, peak -102 dB, DC +39 / -26, ADC rate about 48 kHz, no overruns
(the image empties the FIFO before each capture window), REF found as 0x07 (reset value).

The emulator's DAC model, once it honoured the PCM mute bits (ap30emu, 2026-12-06), showed a leak in the first
build (sha256 a53cc318...). A power-down cuts the DAC supply, so the DAC comes back unmuted. The power-up then
restored the B mute only after the output lines opened, and about 0.65 ms (31 frames) of tone got through. The image
now writes the mute right after the DAC set-up, before any output. A rerun of the same script (B, power-down,
power-up) gives no audible frame after the mute; the screen shows MUTED, PDN_DONE after 34 ms and the DAC NAK.
Image sha256 e748045a7bd2794aa8c49c265bc143762235293680ab3239a56e96b3d63ded4e (2027-01-02: shared code only: a failed read of the DAC is tried again the same way (M-214); 2027-01-02: shared code only: the watchdog's start takes a warning from before a restart back (M-213); 2027-01-01, last: shared code only: the panel gets its 120 ms after a reset, and the reset comes 90 ms earlier; the kick reads the warning flag (M-204); 176.4 kHz at its right speed (M-202); 2027-01-01, last: shared code only: the chip's set-up code is smaller through other compiler settings; a longer wait for the DAC to go down (T22); 2027-01-01, later: shared code only: the same code, made smaller by other compiler settings; 2027-01-01: shared code only: a new task's code is run only after all of it has arrived (M-174); a late fault counts for the task that caused it (M-163); hooks bound when linked (M-152); the rights of a request are kept by the kernel (M-126); pins that share a register change without a gap (M-175); a handler ends only when its last store has arrived (M-164); the converter is reset at start (M-185); keys: the wheel timer stops (M-159), releases are never dropped (M-179), a silent converter is started again (M-185); the setting for 176.4 kHz (M-162); DMA: a channel that won't stop stays suspended (M-122), which masters may write (M-147), shorter bursts (M-178); GPIO1_0 is left as it is (M-168); the DAC is switched off in the order of its data sheet (M-161); the screen gets the pauses its data sheet asks for around sleep; I2C's pins and interrupt end (M-164, M-175), and every interrupt has the priority its manifest states; 2026-12-30: shared code only: a task's record has one word more (M-113); 2026-12-29: shared code only: a fault on the main stack is reported with its right address (M-096); 2026-12-27: the kernel finds a task below its stack at the next task switch; 2026-12-25: the kernel reads the clock once per kernel entry (design review K8); 2026-12-25: design review I4 and M-014 (the I2C data phase sleeps on the controller's interrupt; core B keeps the PCM ring silent behind the DMA, so a late core B leaves a gap instead of replaying old audio; an ADC conversion without its flag returns its code again); nothing else changes in what this image does; 2026-12-25: design review I3 (the input service's ADC reads sleep through each conversion on its interrupt instead of polling; the battery every 50 ms); nothing else changes in what this image does; 2026-12-25: design review K6 and D10 (the kernel checks a task's seal when it is switched in, and a user task's as it leaves; the display's FIFO drains count from its DMA's end); nothing else changes in what this image does; 2026-12-25: the base round of design review D8, D9, S4, S5 (the display's and the storage's DMA waits end on their completion interrupts through the kernel's new k_park; card reads retry CRC and data errors; a card gone silent is initialised again; core-B read_at, protocol 3.1); nothing else changes in what this image does; 2026-12-24: memset, memcpy and memmove move words instead of bytes (soc/rknanod/src/libc.c, design review K5); the same bytes, fewer accesses; 2026-12-22: DMA channels keep their reset priorities (design review C7)) (2026-12-22: input low-wake by default (T12 passed)) (current build; R1 ran 95c71233..., before shared-driver changes that leave this image's behaviour as it was: docs/design_review.md).

## Runs
R1, 2026-12-06, **partial** (image sha256 95c71233...): soak and power cycle pass, the rate-reading bound was missed by
the reading's spread, the mic probe is inconclusive. Earphones on the 3.5 mm plug, not worn. Full record:
`tests/results/2026-12-06-m7c-ap30.toml`.
* **Soak:** 10:01 at 48 kHz, underruns 0, ring stops 0, DAC ASP bits 0x00, dropped windows 0, no click by ear; log
  "SOAK 10 MIN AT 48000: CLEAN". I2C 2460 transfers without a NAK or timeout. FIFO level 17-24 of 32.
* **Rate reading:** single 2 s windows -79 .. +120 ppm (soak), -107 .. +63 ppm after the power-ups, against +-15 ppm in
  M7b with the same clocks. Most likely the 8-frame DMA burst step of the read position (83 ppm of a window), which
  M7c's busier loop no longer hides [inferred]. Not a clock fault; later images should average or interpolate.
* **Power cycle, twice:** PDN_DONE at once (0 ms; the emulator's 34 ms is the model), the DAC NAKs after GPIO2_2 = 0
  (one NAK per cycle in the I2C count), power-up re-identifies the DAC (43 19 80 rev A1), XTAL ready at the first poll,
  PDN 0xA6, tone back. PLL lock 0 us after a power-up: the PLL was not re-programmed for the same rate.
* **Mic probe:** RXDR at `+0x28`, 731 windows, no overrun, ADC rate 48000-48005 Hz, registers read back as written.
  All six settings read the same: one slot DC about +25 400 counts with RMS -62 / peak -57 dBFS, the other slot DC -2
  with RMS -87 dBFS; the slot order changes between settings. Taps and voice changed nothing; neither did +10 dB of
  boost, mic vs line, or 2.5 vs 3.3 V bias. So the captured words do not come from the analogue inputs: either an
  undocumented analogue enable is missing, or the words are read at the wrong bit position. **The microphone question
  stays open** (N16, N14 next); a later image should show raw RXDR words.
