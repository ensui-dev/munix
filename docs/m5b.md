<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M5b: input service, power-off and charge screen (M5 part 2, T3)

M5b closes M5. It runs the real input service (`services/input`) and checks the milestone criteria: a live input
monitor fed by the event queue, no lost wheel steps on a fast spin, power-off, and the charge screen. It also
tries the 4.4 mm detect a second time, with the stock pull-ups on the headphone detect pins. It **never writes the
flash** and never drives GPIO1_0 (charge control).

## The input service
* **Ladder:** SAR-ADC channel 1 every 1 ms. The key is the lowest slot that stays for 3 samples, decided 20 ms
  after the code leaves "released" (the code ramps down and settles within 13 ms, M5). A tap shorter than 20 ms
  still gives a press. The key stays the same until it is released (3 released samples).
* **Events:** press, long (400 ms), repeat (every 120 ms), short release, long release (stock nominal times), in a
  32-entry queue. A press carries the settled ADC code; a release carries the hold time.
* **Power key** (PLAYON, the wheel press): debounced 20 ms, same events, key name POWER.
* **Wheel:** SysTick at 10 kHz, x4 decoding, one detent per 2 steps (board.toml), counted without loss
  (`input_wheel_take()`), + = volume up. Detents within 100 ms of a wheel-press edge are dropped (R-IN-4) and
  counted as MASKED.
* The service owns the SAR-ADC: battery (channel 0) every 10 ms, channels 2-7 every 50 ms for this test.

## Screens
**Monitor** (boot without USB): live key, Power hold time, wheel total and a simulated volume 0-100, INVALID (wheel
samples with both phases changed: steps lost), MASKED, event and drop counters, battery mV and level, USB, charge
pin, card and 3.5 mm detect, and the last 16 events. Wheel turns are logged once the wheel stops for 0.3 s.

**Charge screen** (boot with USB, or a power-off with USB present): CHARGING / FULL (GPIO2_3 high with USB) / NO
USB POWER, a battery with 4 bars (stock thresholds 3450 / 3540 / 3666 / 3774 / 3964 mV; animated while charging,
as stock), mV and level. A short wheel press opens the monitor; in the monitor a short wheel press goes back (with
USB). Unplugging on the charge screen powers off after 2 s.

**Power-off:** hold the wheel 2 s (stock). Without USB: GOODBYE, backlight off, panel sleep, record 0x50,
POWERHOLD low. The board stays on while the wheel is still held (PLAYON) and drops when you let go. With USB it goes to
the charge screen instead (stock). If the board is still on 3 s after the key is let go, it says STILL ON. The next
boot shows PREV 50 and "LAST RUN ENDED IN OUR POWER-OFF".

## Procedure (about 10 minutes)
Have the 3.5 mm and 4.4 mm plugs ready. Photos after each step.
1. After `rk reset` with the cable in, the **charge screen** shows. Photo. Tap the wheel → monitor.
2. **Keys:** press each of the 8 buttons once (Up, Down, Left, Right, Select, Start, B, A); one PRESS and one SHORT REL
   each, with the right name. Hold Up 2 s: LONG, then REPEATs about 8 per second, then LONG REL. Photo.
3. **Wheel:** hold A 3 s (counters cleared). Turn 15 clicks up at a normal pace: WHEEL +15,
   VOL 65. Then 30 clicks down **as fast as you can**: TOTAL should end at −15 (15 − 30), INVALID 0. Photo. (One
   revolution is 12 clicks, T12 2026-12-21, not 15 as first written here.)
4. **Wheel press and turning:** press the wheel in and turn it slightly while pressing, a few times; MASKED may count,
   VOL should not move. Photo.
5. **Jacks:** 4.4 mm plug in, 2 s, out; then 3.5 mm in, 2 s, out. Photo of the log.
6. **Charge screen:** tap the wheel (charge screen), wait 10 s, photo. Unplug the cable: after 2 s it powers off.
7. **Power on** with the wheel press (cable out): the monitor shows PREV 50 and "LAST RUN ENDED IN OUR POWER-OFF".
   Photo. (R1: a real power-off clears PMU-SRAM, so this shows PREV 00 BOOT 1: a cold boot.)
8. **Power-off by the key:** hold the wheel 2 s: GOODBYE, then let go: the player switches off. Power on again:
   PREV 50 again. Photo.
9. Cable in, loader mode, restore FW1.

## Pass criteria
* Every key: PRESS with its name and SHORT REL; the Up hold gives LONG, REPEATs, LONG REL.
* Wheel: +15 for the slow turn, −30 for the two fast turns (TOTAL −15), INVALID 0, DROP 0.
* Wheel press: no VOL change from pressing (MASKED counts what was dropped).
* Charge screen shows with USB at boot; unplugging powers off; the next boot is a cold boot (BOOT 1).
* Holding the wheel 2 s powers off without USB; the next boot is a cold boot (BOOT 1).
  (Originally "PREV 50": wrong, PMU-SRAM loses its contents when the board loses power; R1.)
* 4.4 mm detect: an answer either way (a line logged on insertion, or nothing with the pull-ups on either).

## Emulator pre-check
Two scripted runs in ap30emu (`--headless --strict --stop-on-reset`): without VBUS (keys, Up hold with LONG and
REPEATs, wheel, Power tap, 4.4 mm plug, Power hold 3 s → POWERHOLD low) and with VBUS from boot (charge screen, tap →
monitor, Power hold 2.5 s → charge screen, VBUS off → POWERHOLD low 2.5 s later). No hardware warning. The emulator's
wheel model moves one phase edge per step, so its wheel counts are not the device's. (Since 2026-12-19 the
emulator moves one detent per step, as measured on the device.)

## Runs
### 2026-11-29, R1: pass, M5 closed (`tests/results/2026-11-29-m5b-ap30.toml`)
* Image `3e504066…`. Keys, long press, repeats and releases right; one slow turn = +15; fast spins with INVALID 0;
  charge screen, power-off by unplugging and by the 2 s wheel hold all worked, each followed by a cold boot.
* Found: (1) with USB in and the wheel still held after the 2 s power-off request, the request repeated every 100 ms
  and the charge screen was redrawn until the 8 s hardware reset; (2) turning while the wheel was held reached the
  volume after the 100 ms edge window. Both fixed, and (3) the charge-screen title flickered (cleared and redrawn every 100 ms; now only on change):
  image `a323c118…` (emulator-checked, not yet run on the device).
* Not found: the 4.4 mm detect, also with the stock pull-ups. PMU-SRAM does not survive a power-off.

