<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M4N self-test: native-orientation panel writes (DI-17)

M4 and M4D drew in the screen orientation (MADCTL 0xA0, row / column exchange): our row-by-row writes then run
across the panel's scan, and every full-frame update tears (M4D). M4N writes the whole 320×240 GRAM in other
orientations to learn the panel's native geometry, the direction and rate of its scan, and whether updates in scan
order tear less (specs display_input.md open question 17, high priority). It **never writes the flash**.

## What runs (about 85 s, then a summary screen)
1. **MADCTL sweep** (48 MHz, strobe 1/1/1), 4 s each, values 00, 40, 80, C0, 20, 60, A0, E0 (bits: 7 MY, 6 MX,
   5 MV). With MV the window is 320 columns × 240 rows, without it 240 × 320; the whole GRAM is written each time:
   a gradient (red grows along columns, green along rows), a 1-pixel white frame on the outermost GRAM lines,
   corner squares at address (0, 0) **white**, (last column, 0) **yellow**, (0, last row) **cyan**, (last column,
   last row) **magenta**, white bars along increasing columns and rows from the white corner, and "MADCTL" plus the
   value as text at address (40, 40). Where the corners land, which way the text reads and which frame lines are
   missing (off-glass) give the native geometry.
2. **System clock 200 MHz** (as M4D; guarded: a hang is recorded and the next boot stays at 48 MHz), strobe 1/1/1:
   a full GRAM frame in about 4.7 ms, about a third of one refresh.
3. **Bars in three write orders**, each announced by a label screen (`SCREEN ORDER A0`, `NATIVE ORDER 00`,
   `NATIVE REV 80`), then 3 s of a 16-px white band moving across the columns and 3 s moving across the rows, on
   grey, full-frame flushes as fast as possible. If the scan runs along native rows, one of the native orders
   should tear at most once per refresh and the other should show a tear in every frame.
4. **Beat test** (native order 00), periods 15.40, 15.60, 15.80, 16.00, 16.20, 16.40 ms, each announced
   (`BEAT 15.40 MS`, `TEAR STILL = MATCH`), then 4 s of full frames alternating two greys at exactly that period.
   The screen flickers. Where our period differs from the panel's, the boundary between the two greys (the tear)
   drifts; its speed and direction give the refresh period and the scan direction; at a match it stands still.
5. **Summary:** frames drawn per animation, slots missed per beat period (0 expected), PLL result, previous boot
   record, DMA errors and timeouts, `DONE`.

## Readout
Film the whole run in **slow motion** (240 fps), about 85 s, from power-on until `DONE`. A photo of the summary at
the end. The sweep screens are static for 4 s each, so the video is enough for them.

## Pass criteria
The run reaches `DONE` with DMA errors and timeouts 0, previous boot 00 and no missed beat slots; all eight sweep
screens visible. Everything else is an answer, not a criterion.

## Emulator pre-check
Before the device run the image was run in the ap30emu emulator (`--headless --strict --stop-on-reset`): it reached
`DONE` with no hardware warning. The emulator's panel orientation model is generic, so its sweep pictures are a
prediction; the device decides.

## Runs
* **R1, 2026-11-25** (image `918f6c4a…`, 120 fps video, summary photo): reached `DONE`, PLL 00 (200 MHz), previous
  boot 00, DMA errors and timeouts 0, no missed beat slots; animation frames A0 539 / 529, 00 525 / 543, 80 525 / 543
  in 3 s (about 180 fps). Answers:
  * **sweep:** all eight MADCTL values behave as MV = exchange, MY = reverse physical rows (screen left / right),
    MX = reverse physical columns (screen up / down); native 240 columns × 320 rows; physical columns run top to
    bottom, physical row 0 is at the right edge; text at address (40, 40) landed top-right (00), bottom-right (40),
    top-left (80), bottom-left (C0), top-right mirrored (20), bottom-right turned 180° (60), top-left upright (A0),
    bottom-left flipped (E0). With 0xA0 the visible columns 24..319 are physical rows 0..295, so the off-glass rows
    are 296..319 (derived);
  * **bars:** a vertical bar written in screen order (A0) tears (slanted breaks); in native order (00, 80) it stays
    straight. Horizontal bars show a staircase in every order (several updates per refresh). The A0 staircase steps
    lower toward the left: the scan runs from the right edge to the left (inferred);
  * **beat test: no result.** The camera recorded at 120 fps (each frame spans half a refresh) and the screen was
    overexposed, so the two alternating greys averaged out and no tear line could be tracked.
* **R1 again, 2026-11-25** (same image, **240 fps** video): same summary values. The beat segments now resolve the
  panel's repaint front in each camera frame: it sweeps from the right edge to the left in about 15 ms (scan
  direction confirmed), and its position against time fits one sawtooth of period **16.68 ms ± 0.01 (59.95 Hz)** in
  all six segments, independent of our update period (sharp peak; the four-frame camera alias at 16.667 ms shows
  nothing). The test's period range (15.4-16.4 ms) did not include the panel's, so no standing tear appeared. The
  M4 R10 estimate of ~63 Hz was wrong.
