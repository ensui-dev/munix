<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M4 part 2 self-test: DMA display flushes and the 200 MHz clock

The M4D image adds MUNIX's DMAC1 driver (`soc/rknanod/dmac/`) and system clock driver (`soc/rknanod/clk/`) to the M4
display stack, and answers what M4 left open: DMA flush times, the CPU time a flush leaves free, tearing, the bus
timing at 200 MHz, and the numbers for the full-frame vs band decision (DI-15). It **never writes the flash**
(`mkimage.py --forbid-storage`). The full 296×240 RGB565 frame buffer (142 KiB) lives in SYSRAM0 bss.

## DMA flush (as programmed)
DMAC1 channel 0, memory → VOP data register, 32-bit items (16-bit for the two-phase band), bursts of 16, memory on
AHB master 2, VOP and the linked-list items on master 1, destination hardware handshake on request 14, source software handshake, FIFO mode
and flow-control mode (the stock settings, display_input.md § DMAC1). A full frame is 35,520 words in 9 linked
blocks of at most 4080 items. Completion by the DMAC1 interrupt (IRQ 6); after it, the VOP FIFO is drained
before the next window. Frame buffer in natural layout (pixel x at index x), flushed in four-phase mode with the
half-word swap bit (M4 R8: lower half first).

## What runs (about 25 s, then the result screen stays)
1. Panel up as in M4, backlight on, DMAC1 on.
2. **48 MHz:** full-frame DMA flush times at strobe widths 1/1/1, 1/2/1, 1/4/1, 1/8/1; for each, the CPU time left
   free during the flush (a low-priority task counts while the test task sleeps on the DMA interrupt, compared
   with its rate when nothing else runs); a 40-row band flush; the same frame by CPU stores.
3. **Tearing** (strobe width 1/1/1, 4 s each): a 16-px white bar on grey moving 8 px per frame with full-frame
   flushes as fast as possible, first vertical (moving right), then horizontal (moving down), then horizontal with
   only the changed rows flushed (dirty band). Film these in slow motion: a tear is a bar broken across the scan.
4. **200 MHz (guarded):** VOP timing set to 4/16/4 first, then the PLL to 200 MHz with the stock factors (24 / 6 ×
   100 = 400 MHz VCO, / 1 / 2) and the stock order, system core divider 1, APB / 8 (stock: / 4) (pclk 25 MHz, close to the 24 MHz the watchdog timeout assumes), SRAM response cycles on.
   Full-frame DMA flush times at 1/2/1 (the stock rule's value for 200 MHz), 1/1/1, 1/4/1, 2/8/2, 4/16/4; a
   CPU-store frame at 1/2/1; 3 s of the vertical-bar animation at 1/2/1. A hang in the clock change is written to
   PMU-SRAM first; if the watchdog resets the player, the next boot skips this step (`PLL EE`).
5. **Result screen** (composed in the frame buffer, flushed at 4/16/4):
   * bands **A HWS** (four-phase + swap, natural layout), **B STK** (four-phase, stock layout: pixel pairs swapped),
     **C W16** (two-phase, 16-bit DMA items), each flushed again in its own mode: red / green / blue / white bars
     and a strip of 1-pixel red / blue columns; all three should look the same;
   * the 48 MHz flush times (µs) and CPU free (%), band and CPU-store times, frames per second ×1 with one decimal
     (V, H, BAND);
   * `PLL rr LOCK uuuu US SYS mmm LOOP ppp`: result (00 = ok, 02 = no lock, EE = skipped after a hang, FF = not
     run), lock time, system clock read back from the CRU, and the speed of a fixed busy loop after vs before in
     percent (≈ 400 if the core really runs 4× faster; less with the extra SRAM response cycle);
   * `200MHZ CPU … FPS V …`, then five patch rows: the 200 MHz strobe width, its full-frame DMA time and four
     colour squares **flushed at that strobe width**: a noisy or wrong row marks a width the panel cannot take;
   * previous boot record (00 = none, 1x watchdog, 2x fault, 3x stray interrupt), DMA errors and timeouts, `DONE`.

## Readout
Film in **slow motion** (240 fps) from power-on to the result screen (about 25 s; the animations are the part that
matters). Then a sharp photo of the result screen (straight on, the small text readable).

## Pass criteria
* The result screen readable; bands A, B and C alike; DMA errors and timeouts 0; previous boot record 00.
* Four 48 MHz flush times shown, none 0 and none at the 200 ms timeout.
* The 200 MHz step: `PLL 00`, SYS 200, LOOP well above 100; at least one 200 MHz patch row right. (A failed or
  skipped clock step is an answer too; the rest of the run still counts.)

## If it fails
* **DMA errors or timeouts not 0:** the DMA did not reach the VOP (handshake, master select or addresses); the result
  screen is then drawn by CPU stores instead (bands A-C all look alike then and say nothing about DMA).
* **Black or frozen after the animations, then a restart:** the clock change hung; the next boot shows `PLL EE`.
* **Wrong colours in A but right in B (or the reverse):** the half-word layout of DMA words differs from CPU words.

## Runs
* **2026-11-25** (image `ad92676f…`, built from the uncommitted tree; identical to the image the code commit
  builds): pass. Result screen: bands A, B, C alike (DMA words in both layouts and 16-bit DMA items right);
  48 MHz full-frame DMA 19281 / 22245 / 28172 / 40028 µs at 1/1/1, 1/2/1, 1/4/1, 1/8/1 (the same as CPU stores:
  bus-bound), CPU free 100 % during each (no measurable slowdown of the spinner); 40-row band 3243 µs; CPU-store
  frame 20733 µs; animations 48.4 fps (vertical), 48.1 fps (horizontal), 247.5 fps (horizontal, dirty band);
  `PLL 00 LOCK 0082US SYS 200 LOOP 300` (the busy loop ran 3.0× faster: the extra SRAM response cycle costs the
  rest of the 4.17× clock gain); 200 MHz CPU frame 5701 µs, vertical-bar animation 172.0 fps; 200 MHz full-frame
  DMA 5366 / 4650 / 6796 / 11089 / 19675 µs at 1/2/1, 1/1/1, 1/4/1, 2/8/2, 4/16/4, **every patch right**;
  previous boot 00, no DMA errors or timeouts. The 240 fps video shows tearing in every animation (a vertical bar
  broken along a horizontal line, a horizontal bar in vertically offset pieces: the panel scans along screen
  columns, across our row writes) and LCD response-time ghosting.
