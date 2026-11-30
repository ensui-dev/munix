<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M7a: CS43198 bring-up, silent (T5 step 1, AU-A1 part, AU-A5)

M7a is the first half of M7 (audio out). It makes **no sound**: no audio clock, no I2S, and the DAC's power-down
bits are never cleared, so the DAC stays in its reset state and runs from its internal RC oscillator. That is
enough for the control port and for the DAC's own headphone detect (DS1156F2 4.5.1: "RCO mode ... can support HP
detection and I2C communication").

It answers:
* **T5 step 1:** does the CS43198 answer on I2C1 route C at 7-bit address 0x33, with the expected ID?
* **AU-A1, silent part:** what the audio lines do to the DAC. A marker value is written into a DAC register; each
  line is then pulled low for 150 ms. If the DAC stops answering while the line is low, or the marker is back at
  its reset value afterwards, that line powers or resets the DAC.
* **AU-A5 / the 4.4 mm question:** the DAC's own headphone-detect input, which the stock firmware switches off, is
  switched on and shown live next to GPIO0_13 (3.5 mm) and GPIO2_8. If the 4.4 mm jack's detect contact is wired
  to the DAC's HP_DETECT pin, plugging it in shows up here.

## New parts
* `soc/rknanod/i2c`: I2C0-2 masters, polled, routes A/B/C (TRM ch22; route select GRF_IOMUX_CON). One call = one
  transaction (START, transmit or receive, STOP). Reads can use either of the controller's two read forms. The
  driver tries one, falls back to the other, and the image reports which one worked.
* `soc/rknanod/clk`: `rk_clk_pclk_hz()` (APB clock, for the I2C divider).
* `drivers/cs43198`: control-port register access (24-bit register numbers, control byte 0x00), identification,
  headphone detect on/off (DS1156F2 4.12.1, 4.4.1, ch. 7).
* `boards/ap30/board.toml`: the I2C1C pin roles were swapped; GPIO2_12 is SDA and GPIO2_13 is SCL (TRM 22.5).

## Sequence
1. Record the audio lines (GPIO2_1, GPIO2_2, GPIO2_14, GPIO1_4, GPIO0_12) as the loader left them: mux, direction,
   output and input level.
2. I2C1C at 100 kHz; read the ID (0x010000-0x010005) **before** touching any audio line.
3. The lines as stock's first music start: GPIO2_1 = 1, GPIO2_14 = 1, 2 ms, GPIO2_2 = 1, 1 ms, GPIO1_4 = 1, 8 ms,
   then 10 ms; read the ID again.
4. Read 14 registers: clocking, rate, power-down, crystal bias, gain, filter, volume, Class H, HP detect / status,
   interrupt status and mask.
5. Line test with HP_DETECT = 0x02 as the marker (reset value 0x04), in the order GPIO1_4, GPIO2_14, GPIO2_1,
   GPIO2_2 (power last). GPIO0_12 is only observed, never driven.
6. HP detect on, no debounce (HP_DETECT = 0xC0). The image then polls every 50 ms and logs every change of the DAC's
   plug status, its sticky plug / unplug bits, GPIO0_13 and GPIO2_8.

Never touched: GPIO0_14 (USB switch), GPIO1_0 (charge control), the flash (no SD/eMMC controller address in the
image: `--storage-in mshc_` check).

## Screen (Left / Right)
1 log (also the change log of the live part); 2 audio lines at entry + ID before / after the lines + read form;
3 register dump; 4 line test + live headphone detect.

## Procedure
1. **Nothing plugged into either jack** at boot (the line test switches the amp line; no headphones on your head at
   any time during M7 test images). Loader mode, write M7A to FW1, `rk reset`.
2. Wait for DONE (about 2 s), photograph pages 1-4.
3. On page 4, slowly, about 3 s per step, watching the screen: plug a 3.5 mm plug in, out; then a 4.4 mm plug in,
   out. Then the 3.5 mm and the 4.4 mm plugs in at the same time, then both out. A plug with no headphones on it is
   fine, and a cable with nothing at the other end is best. Photograph page 4, then page 1 (the change log).
4. Leave with the 8 s wheel hold, cable in, D-pad Right held; restore FW1.

## Pass criteria
* No reset, I2C count without timeouts; the ID after the lines reads 43 19 8x (CS43198).
* Page 3 shows the reset values the data sheet lists for an untouched DAC (CLK CTRL 06, POWER DOWN FE, HP DETECT 04
  before the marker; a different value is a finding, not a failure).
* The line test completed for all four lines.
* The live page polled without errors through all plug steps. Whether the 4.4 mm plug changes the DAC status is the
  measurement, not a pass condition.

## Emulator pre-check
`--headless --strict --stop-on-reset`, with plug events scripted: no hardware warning; the ID read, the line test,
the register dump and the live polling all ran, and the GPIO plug pins showed in the change log. A later ap30emu
build (2026-11-30) has the data sheet's reset values and the DAC's headphone detect. The detect pin's wiring is a
setting (`--dac-hp-detect none|3.5|4.4`) because the real wiring is what this run measures. With that build page 3
shows the data sheet defaults and page 4 follows scripted plugs. The model's DAC still answers whatever the audio
lines do (unknown until this run).

## Runs
R1, 2026-11-30, **fail** (image sha256 cc3a72b6...). No reset. The audio lines as the loader left them: GPIO2_1,
GPIO2_2, GPIO2_14 and GPIO1_4 all GPIO inputs reading 0; GPIO0_12 a GPIO input reading 1; GRF_IOMUX_CON 0 (I2C1 on
route A); GPIO2B mux all GPIO; GPIO0 / GPIO1 not in reset. ID before the audio lines: NAK (expected: the DAC is
unpowered). ID after the lines: TIMEOUT, so the image skipped the rest. Two transactions in total (1 NAK, 1 timeout),
last IPD 0: the failing phase was not recorded. The stock driver never addresses the DAC before powering it, and it
resets the I2C block only in `I2C_Open` [AP30]. R1 left the block untouched after the NAK.
Changes for R2: after any failed transaction the driver resets the I2C block and, if SDA reads low, runs a bus
recovery (up to 9 SCL pulses, then STOP). It records the phase that failed (start / transfer / stop), IPD, CON,
FCNT and the SCL / SDA levels. The image reads the ID at 20, 50, 100, 250, 500 and 1000 ms after the audio lines and
shows the line levels at entry, after the I2C mux and after the lines.

R2, 2026-11-30, **pass** for the bring-up and the line test (image sha256 1442f9e8...); headphone detect
inconclusive. ID before the lines NAK (DAC unpowered); after the controller reset the ID read **43 19 80, REV A1,
SUBREV 06** on the first attempt (+20 ms after the lines). SCL / SDA high at entry, after the I2C mux and after the
lines; no bus recovery was needed, the controller reset after the NAK was enough. Reads used the TRX form. Register
dump = the data sheet's reset values except PCM FILTER (0x0A read, 0x02 in the data sheet: reserved bit 3 set): CLK CTRL 06, ASP SPRATE 01, POWER DOWN FE, XTAL BIAS 04, OUT FS 30, PCM FILTER
0A, PCM VOL A / B 78, CLASS H 1E, HP DETECT 04, HP STATUS 00, INT STATUS 1 / 2 00, INT MASK 1 FF.
Line test: GPIO1_4, GPIO2_14, GPIO2_1 low for 150 ms: the DAC still answers and keeps the marker; **GPIO2_2 low: the
DAC stops answering (NAK) and comes back with its reset value, so GPIO2_2 switches the DAC's supply (or holds
its reset)**.
Headphone detect (HP_DETECT = C0, no debounce): HP STATUS stayed 0x20 (UNPLUG_DBC) for the whole live part, with
GPIO0_13 at 1 (3.5 mm in) as well as at 0. One sticky plug event in 3502 polls, probably at enable. The sticky
unplug bit re-set on every read while UNPLUG_DBC was set (3502 of 3502 polls), so it behaves like a level. That
flooded the 14-line change log, so the per-step history was lost. Neither jack changed the DAC's detect status with
the plugs used. Caveat: the data sheet's method needs the plug's tip pulled low through the load or the HP output
stage, and here the DAC output and the amp were off. With bare plugs (no load) the test cannot show a tip-sensing
detect. R3: the same image with the log fixed (changes and plug events only), with headphones on the plugs (not
worn).

R3, 2026-11-30, **pass** for the bring-up and the line test (image sha256 d0c0d3bc...); headphone detect answered
for the DAC and the 3.5 mm jack, 4.4 mm still open. Bring-up, ID (43 19 80, REV A1, SUBREV 06, first attempt),
line levels, register dump and line test identical to R2. Headphone detect with headphones attached to the plugs
(not worn), plugs inserted one at a time: HP STATUS 0x20 (UNPLUG_DBC) in every one of 8100+ polls (50 ms), one sticky
plug event at enable (t = 0.0 s), no plug event afterwards. GPIO0_13 followed every 3.5 mm insertion (0 empty, 1
plugged; 15 transitions logged between 142.7 s and 569.6 s, down to ~1 s apart, no bounce seen at 50 ms polling).
GPIO2_8 stayed 1 throughout, including with the 4.4 mm plug in. No I2C errors.
Conclusions: GPIO0_13 = 3.5 mm detect, active high (confirms M5). **The CS43198's headphone-detect input sees
neither jack, even with a load on the plug**, so it is not wired to a jack's tip (or the jacks are driven by the
RT6863, not by the DAC's HP output, so the DAC's tip sensing is never in the path). The 4.4 mm detect reaches
neither GPIO2_8 nor the DAC. Next: continuity on the 4.4 mm jack's pins (power off), and whether the stock
firmware switches between the outputs (asked the RE session).
