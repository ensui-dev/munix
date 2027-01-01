<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M7b: first sound (T5 steps 2-5, 8, 9, 13; AU-A1, AU-A10 part, AU-A13 prep)

M7b is the second half of M7 (audio out). It plays a quiet sine through I2S1 and the CS43198 and measures, on the
device, what a gapless design needs to know: the real sample rate at each rate the stock firmware uses, whether the
DMA ring underruns, whether the DAC reports clocking errors, and how long a rate change takes.

It answers:
* **T5 steps 2-5:** our own clock, I2S, DMA and DAC set-up make sound at 44.1, 48, 88.2, 96, 176.4 and 192 kHz.
* **AU-A10 (part):** the measured frame rate at each of these rates, against the crystal timer. 176.4 kHz uses the
  stock PLL setting with a 564.48 MHz VCO, outside the range the Echo Mini study found to lock (184-369 MHz): does it
  run at the right speed on the AP30?
* **AU-A1 (rest):** which of GPIO1_4, GPIO2_14, GPIO2_1, GPIO0_12 mutes or switches the output (by ear: each line is
  flipped for 2 s while the tone plays).
* **T5 step 8:** reclock time per phase (mute + output off, PLL + I2S restart, output on).
* **T5 step 13:** orderly power-down (DS1156F2 5.5.1: wait for PDN_DONE) and the stock exit order of the lines.

## New parts
* `soc/rknanod/i2s`: I2S1 transmitter, master mode (TRM ch13): clocks and reset, I2S1A pins (GPIO1_0-1_3, mux 1;
  GPIO1_4, the SDI pin, stays a GPIO), format, DMA request, start / stop, underrun flag.
* `soc/rknanod/clk`: `rk_clk_audio_set()`: the ACODEC PLL with the stock per-rate settings (specs audio.md § Audio
  clock tree), clk_acodec_pll from the PLL (MODE_CON bit 5), clk_i2s1 = PLL / 5 (CLKSEL3).
* `soc/rknanod/dmac`: `rk_dma_m2p_ring()`: an LLP ring that loops on itself (no re-arm), the block flag, the current
  read address; a `swap_masters` choice (I2S on AHB master 2 and memory on master 1, as stock).
* `drivers/cs43198`: playback set-up as DS1156F2 5.12.1 with the ASP as slave, pop-free output power-up (5.6.1),
  power-down with PDN_DONE (5.5.1), volume, soft mute, rate.

## Sequence
1. Lines as stock's first music start: GPIO2_1 = 1 (muted), GPIO2_14 = 1, 2 ms, GPIO2_2 = 1, 1 ms, GPIO1_4 = 1,
   8 + 10 ms; CS43198 ID.
2. DAC set-up: crystal bias 0x02 and the internal-MCLK setting stock uses (AU-A2 stays open), XTAL start and wait for
   XTAL_READY, 48 kHz, ASP slave, 32-bit slots, filter 0x02, **volume -40 dB**, **gain 0x20 (1.41 V full scale)**,
   Class H 0x1E, HP detect off; the output stays powered down.
3. Clock and stream at 48 kHz: PLL, CLKSEL3, I2S1 master (64 SCLK per frame, 32-bit words, MCLK / SCLK from the
   rate), DMA request on, DMAC1 channel 5 ring of 1920 frames in 4 blocks (burst 8), 20 ms, I2S on.
4. DAC output on (pop-free sequence, 12 ms); 500 ms later the stock unmute order: GPIO0_12 = 0, 10 ms, GPIO2_1 = 0,
   GPIO2_14 = 0.
5. Live loop every 2 ms: read position of the DMA against TIMER (2 s windows, the first after a start discarded),
   I2S underrun flag, DMA still running; every 500 ms the DAC's ASP error bits (0x0F0001, sticky, accumulated).

The tone: a sine at -6 dBFS (24 bits in 32-bit words), a whole number of periods in the ring: 1102.5 Hz in the
44.1 kHz family (40 / 80 / 160 frames per period), 1000 Hz in the 48 kHz family (48 / 96 / 192). With volume -40 dB
and the 1.41 V gain, about 7 mV at the jack.

## Keys
Up / Down: next / previous rate (timed reclock). Wheel: volume, -80 to -20 dB (no louder). B: DAC soft mute on / off.
A: line test, next line each press (GPIO1_4, GPIO2_14, GPIO2_1, GPIO0_12), 2 s flipped, DAC ACK checked during.
Play long: orderly power-down. Left / Right: page.

## Screen
1 status (rate, measured rate and error in ppm, MCLK, PLL time, CKR / TXCR, FIFO level, underruns, DAC error bits,
XTAL); 2 log; 3 measured rate and reclock times per rate + line test results.

## Procedure
1. **Earphones on the 3.5 mm plug, not in or on the ears**: lay them down or hold one 2-5 cm from an ear. Nothing on
   the 4.4 mm jack. Optional: a phone recording near the earpiece for the whole run.
2. Loader mode, write M7B to FW1, `rk reset`.
3. At 48 kHz: listen (a quiet 1 kHz tone), wait 6 s, photograph page 1.
4. Up, step by step through 88.2, 96, 176.4, 192, 44.1 kHz: at each, listen (1 kHz in the 48 k family, 1102.5 Hz in
   the 44.1 k family: a little higher), wait 6 s. Then photograph pages 3 and 1.
5. B (mute on), B (mute off): does the tone fade out and back?
6. A four times, about 3 s apart, listening each time: which line silences the tone, makes a click, or changes
   nothing? Note it per press (1 GPIO1_4, 2 GPIO2_14, 3 GPIO2_1, 4 GPIO0_12). Photograph page 3.
7. Play held 1 s: power-down. Photograph pages 2 and 1.
8. Leave with the 8 s wheel hold, cable in, D-pad Right held; restore FW1.

## Pass criteria
* Sound at all six rates, and no reset (I2C without timeouts).
* Measured rates within ±100 ppm of nominal at 44.1, 48, 88.2, 96, 192 kHz (the crystal tolerance; the clock chain is
  exact in arithmetic). 176.4 kHz: the measured value is the finding, not a pass condition.
* No underruns and no stopped ring during a 1-minute stretch at one rate.
* Power-down: PDN_DONE seen, the DAC NAKs after GPIO2_2 = 0.
* The line-test results and DAC error bits are findings, not pass conditions.

## Emulator pre-check
`--headless --until 39s` with a scripted run (all rates, mute, wheel, line test, power-down): sound at every rate
(WAV: 1000.1 / 1102.5 Hz, -49.1 dBFS = -6 dBFS tone, -40 dB volume, -3 dB for the 1.41 V gain), measured rates within
±61 ppm, no underruns, no DAC error bits, no clicks in the steady tone (steps only where the emulator's mute is
instant). One hardware warning, expected: the 176.4 kHz PLL setting (VCO 564.5 MHz) is outside the Echo Mini's lock
range; the emulator models it as exact, the device decides. With `--strict` the run stops there. The model sets
PDN_DONE late (reclock "STOP" ~458 ms), so the device number is the real one.

## Runs
R1, 2026-11-30, **pass** (image sha256 4904125a...), power-down step not run. No reset, I2C without NAKs or
timeouts. DAC ID 43 19 80 rev A1; set-up OK, XTAL_READY at the first poll (INT_STATUS1 0x10), PDN 0xA6 with the
output on. Earphones on the 3.5 mm plug, not worn.
* **Sound at all six rates**, by ear the right tone per family (1000 Hz in the 48 k family, 1102.5 Hz in the
  44.1 k family). Underruns 0, ring stops 0, DAC ASP error bits 0x00 for the whole run (several minutes, all rates).
  TX FIFO level 18-22 of 32 when read.
* **Measured frame rates** (TIMER against the DMA read position, steady 2 s windows): 44100.4-44100.5 (+10 / +12 ppm),
  48000.4-48000.5 (+8 / +11), 88198.7 (-13), 96000.7 (+8), 192001.3 (+7), and **176400: 177606.1 Hz (+6837 ppm,
  +0.68 %)**. Both clocks come from the same 24 MHz crystal, so the five exact settings should read 0: the ±15 ppm
  is the method's noise. The 176.4 kHz setting (VCO 564.48 MHz, outside the 184-369 MHz range) runs 0.68 % fast,
  about 12 cents sharp: a real error of the stock PLL entry on the AP30 (EM measured -0.28 % on its unit).
  Readings taken while the audio task was blocked (line test: 2 s sleeps) are not valid (+55 ... +101 / -99 ppm
  seen); the image should not report windows that contain a blocking step.
* **Reclock** (mute + output off / PLL / I2S start / output on): 81 / 5 / 38 / 16 = 137-138 ms, 146 ms for 48 kHz
  (STOP 89). The 81 ms are mostly the PDN_DONE wait after the 30 ms soft ramp.
* **B mute:** the tone stops and comes back (a slight fade, if any: the soft ramp is short at -40 dB).
* **Line test (by ear, tone playing):** GPIO1_4 1 → 0: **tone stops** (amp enable, active high); GPIO2_14 0 → 1:
  **no change**; GPIO2_1 0 → 1: **tone stops** (mute line, 1 = muted, as stock); GPIO0_12 0 → 1: **tone stops**
  (output source switch: 1 = away from the RKNanoD/CS43198 path, as stock's USB DAC mode). The DAC answered during
  every flip.
* **4.4 mm jack (extra, by the user):** the tone plays on the 4.4 mm jack alone and on both jacks at the same time:
  the two outputs are live in parallel, no switching.
* Power-down (Play long) was not exercised in this run.

R2, 2027-01-01, **pass** (image sha256 65e8c5c7...), for 176.4 kHz (M-162, M-202). Measured while the window grew: 176391.6, 176389.9,
then 176388.5 Hz; 176,389 is the setting's own rate, 63 ppm below the nominal one. I2S divider 2 (CKR 00013F3F). The others, last reading: 44099.0,
47998.2, 88201.9, 96004.0, 192005.5 Hz; readings scatter by up to 80 ppm shortly after a change. Underruns, ring stops, DMA and
DAC errors 0 at each. Leaving a rate (30 ms ramp, then the DAC off) takes 91 ms, from 44.1 kHz 99 ms. Power-down at 176.4 kHz: PDN_DONE
at once after the 150 ms wait. The line test was not run, and nothing was noted about the sound.
