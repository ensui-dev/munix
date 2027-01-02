<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M7d: microphone probe, second try (AU-A15)

M7c R1 read the same words from every ACODEC input: mic or line, +20 or +30 dB, 2.5 or 3.3 V bias, taps and voice
or silence (`docs/m7c.md` § Runs). The Rockchip SDK facts in the MUNIX specs (audio.md § Internal ACODEC,
[SDK, not AP30-confirmed]) explain one likely cause: **LICFG4 (0x190) holds the power-down bits of the mic amps
(bits 5 / 4) and the input muxes (bits 1 / 0), 1 = off**. The TRM prints this register as a copy of LICFG3, so M7c
never wrote it. If those bits are set after reset, no input reaches the ADC.

M7d is the M7c image with two changes:
* **LICFG4 written** (project decision 2026-12-06: the one exception to "undocumented bits are never written"). Mic
  settings clear all four bits (0x00); line settings clear the mux bits only (0x30). After a mic bias change the
  driver waits 50 ms before LICFG1 / LICFG4, as the SDK does. Probe off writes 0x33 (the SDK's exit value).
* **More on page 4:** LICFG4 as found before the first write ("L4 WAS"), LICFG3 / LICFG4 live, and the first four raw
  RX words of the last capture window in hex ("RAW"), to see the bit layout of the ADC words.

Settings 1 and 2 now use the SDK's bias code 6 (3.0 V); 3 and 4 stay 2.5 V and 3.3 V single-ended (the bias
discriminator); 5 and 6 are line 1 and 2. ADCHPF and the noise gate stay off (the SDK turns both on; they would hide
the DC and quiet signals this probe looks for). Soak, power cycle, keys and pages are M7c's.

## Procedure
1. **Earphones on the 3.5 mm plug, not in or on the ears.** Nothing on the 4.4 mm jack.
2. Loader mode, write M7D to FW1, `rk reset`.
3. B (mute the tone), Right three times (page 4).
4. Press A: setting 1. Photograph page 4 straight away (L4 WAS, RAW). Wait 2 s, tap the case next to the capsule
   (side B, by the gold 4.4 mm jack), then speak or blow near it for 3 s. Photograph page 4.
5. A for the next setting, the same each time, through all six. Photograph page 2 at the end.
6. Leave with the 8 s wheel hold, cable in, D-pad Right held; restore FW1.

## Reading
* **L4 WAS:** 0x33 (or any set bit) means the inputs were off in M7c, which explains R1. 0x00 means LICFG4 was not
  the cause.
* **Level follows taps / voice** on a mic setting: the capsule is on that ACODEC input. A DC step between settings 3
  and 4: the bias is live with something connected.
* **Settings now differ, nothing follows taps:** the input path works and the capsule is elsewhere (or unbiased); N16
  / N14 then decide.
* **Still identical:** look at RAW. A sample in the upper bits with the low byte zero would mean the words are
  stored left-aligned and M7c's sign extension reads the wrong bits.

## Emulator pre-check
`--headless --until 22s`, B, page 4, A through all six settings: no reset, only the known I2S1 interrupt warning.
LICFG4 reads back 0x00 on mic settings and 0x30 on line settings, "L4 WAS 00" (the emulator's reset value then; the
device read 0x33, and since 2026-12-19 the emulator resets LICFG4 to 0x33 too), RAW shows the emulator's stand-in noise words, OVR 0, ADC rate about 48 kHz. Image sha256
6aea11bd97733ffe3f481dfa2bd0862c401b7d3bdc8d025500db613e47abcaba (2027-01-02: shared code only: a failed read of the DAC is tried again the same way (M-214); 2027-01-02: shared code only: the watchdog's start takes a warning from before a restart back (M-213); 2027-01-01, last: shared code only: the panel gets its 120 ms after a reset, and the reset comes 90 ms earlier; the kick reads the warning flag (M-204); 176.4 kHz at its right speed (M-202); 2027-01-01, later: shared code only, as on the M7c page; before that: shared code only: a new task's code is run only after all of it has arrived (M-174); a late fault counts for the task that caused it (M-163); hooks bound when linked (M-152); the rights of a request are kept by the kernel (M-126); pins that share a register change without a gap (M-175); a handler ends only when its last store has arrived (M-164); the converter is reset at start (M-185); keys: the wheel timer stops (M-159), releases are never dropped (M-179), a silent converter is started again (M-185); the setting for 176.4 kHz (M-162); DMA: a channel that won't stop stays suspended (M-122), which masters may write (M-147), shorter bursts (M-178); GPIO1_0 is left as it is (M-168); the DAC is switched off in the order of its data sheet (M-161); the screen gets the pauses its data sheet asks for around sleep; I2C's pins and interrupt end (M-164, M-175), and every interrupt has the priority its manifest states).

## Runs
R1, 2026-12-06, **pass** (image sha256 ca8da164...): two full passes through the six settings, taps and voice each
time, DAC muted. Full record: `tests/results/2026-12-06-m7d-ap30.toml`.
* **L4 WAS 33:** after reset the mic amps and input muxes are powered down, as the SDK facts say. That explains M7c R1.
* **The input path works:** with LICFG4 cleared the words depend on the setting. Mic DC about -164 000 / +224 000
  counts at +20 dB and three times that at +30 dB (the 10 dB step); line inputs DC +22 300 / +2 500, noise -80 ..
  -95 dBFS. RAW shows right-justified 24-bit samples, one channel per word: the M7c bit layout was right.
* **No microphone on MIC1 / MIC2:** taps and voice raised nothing on any setting (peaks stay at the crest of plain
  noise), and 2.5 vs 3.3 V bias gives the same DC. The only full-scale peaks come when setting 1 starts (mic amps
  powering up). Most likely the capsule is on another chip [inferred]; an unbiased electret here is not ruled out
  (no bias enable is known). N16 / N14 confirm.
* Side findings: the receiver starts on either word of the frame (left / right swap between captures); "RMS -150"
  is the display floor of the probe's v / 16 arithmetic, not a level.
