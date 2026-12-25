<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# UI polish backlog

The UI runs on the device (T19 R1, 2026-12-23: "works well, many things need polishing"). This page collects
everything still to polish, so a polish round can take it in one go. The design rules are in specs ui.md; decisions
D-025 to D-030.

**State marks:**
* **open:** not started.
* **idea:** to decide with the user first.

## From the user's T19 run
| # | Point | State |
|---|---|---|
| U-1 | The user's own list from the run (to be added when shared) | open |

## Look and layout
| # | Point | State |
|---|---|---|
| L-1 | Retro list values are in capitals, so units read "30 S" and "60 %" (the info line already keeps its case) | **built** 2026-12-24: a unit after a number keeps its case ("30 s", "2 min", "60 %"), other words stay in capitals |
| L-2 | The retro status title is narrow between the corners: long folder names are cut early | **built** 2026-12-24 (in part): a title too wide to centre uses the whole span between the icon and the battery, and the caption font when the title font still does not fit ("A RATHER LONG FO…" against "A RATHER LONG…"); the corners stay the limit |
| L-3 | Now playing (cover left): the title takes one line; the drafts had up to two | **built** 2026-12-24: a title too long for one line goes on two, split at the last space that fits (the second cut with an ellipsis), when the artist, album and year rows still fit above the equalizer sprite |
| L-4 | The modern main menu looks empty: four rows in the middle of the screen | idea |
| L-5 | The status bar shows the pause icon when nothing is loaded; a "stopped" state would be clearer | **built** 2026-12-24: nothing loaded (`playing` < 0, the player STOPPED) shows no play / pause icon |
| L-6 | The now-playing bar shows its empty progress line when nothing is playing | **built** 2026-12-24: no progress line and no icon while nothing is loaded |
| L-7 | Library shows "soon" until the beta's index exists | open (beta) |

## Font (MUNIX Sans)
| # | Point | State |
|---|---|---|
| F-1 | Pixel 12 / 14 px regular: some curves still uneven (beyond the hand-fixed g j & @) | open |
| F-2 | Letter-pair spacing and descender lengths, judged on the real screen | open |
| F-3 | Symbols & @ % $ at the smooth sizes | open |
| F-4 | The pixel font's text looks cropped at the top (seen on the device, 2026-12-24): the square pen grows up from each stroke and the glyph bitmap had no row for it above the cap height, so every capital lost its top row (one row where the other strokes have two) | **built** 2026-12-24: the bitmaps get the pen's headroom and the font's ascent rises to its tallest glyph (one pixel taller text in the retro themes); the 32 px word-mark font cuts the descender of ( ) \| to fit its 32-bit lines |

## Behaviour
| # | Point | State |
|---|---|---|
| B-1 | Settings: EQ (presets, bands) and key remap are not on the screen yet | **Built** 2026-12-24. EQ: the presets row, and an EQ bands editor (Settings → EQ bands): five fixed bands (low shelf 60 Hz, peaks at 250 Hz, 1 kHz and 4 kHz, high shelf 12 kHz), each -12 to +12 dB in 1 dB steps with Left / Right; a band at 0 dB is left out of the stored EQ (core B runs only the bands in use), the preamp is minus the largest boost; the presets row reads "Bands" for the editor's EQ, "Custom" for any other. Keys (Settings → Keys): the D-pad, A, B, Function and Play each take any of the eight actions (Up, Down, Left, Right, OK, Back, Nothing, Play / pause), Left / Right step it, "Reset to default" at the end; a step that would leave no key for Up, Down, OK or Back is skipped, so the UI cannot be locked; Power and the wheel are never remapped (Power is the power and kill-chord key, the wheel has its own setting), and the base's own chords read the physical keys; stored as `SETK_KEYMAP` pairs |
| B-2 | A long press on a list could jump a page; the wheel in list mode could accelerate | idea |
| B-3 | Retro fun: a blinking cursor, an animated equalizer sprite, a spinning disc on Now playing (D-029 asked for "fun") | idea |
| B-4 | The screen-off timeout and the backlight settings change the values, but nothing applies them yet (the power manager joins in the integrated image) | **built** in the AP30 player: the screen-off time through the power manager; since 2026-12-24 the Backlight setting too, through the PWM as stock (PWM0 channel 0 on GPIO2_A4, 15 kHz; 5..100 % = an on-time of 10..100 %, 100 % the pin high as a GPIO; applied at once, kept through the screen going off and the clock changes) |

## Architecture (D-031)
| # | Point | State |
|---|---|---|
| A-1 | The UI becomes the default UI app on the app ABI: services through their interfaces only | **built** 2026-12-24 (apps/ui, T23; emulator-checked, device run queued) |
| A-2 | The player keeps 64 tracks per folder (about 160 bytes each), the browser lists 256: a track past the 64th can't be played from the browser yet | **built** 2026-12-24: 256 tracks, a 16-byte entry each, the names in an 8 KB pool, the details (tags, rate, length, picture) of four tracks in use, read when a track opens or is the paused one; 12.7 KB where 64 full records took 11.5 KB. Also fixed: a file name of 40 characters or more played the folder's first track (the player hashed the cut name, the browser the full one) |
| A-3 | Resume at boot: the last folder is found again only one level below the root for now | **built** in the AP30 player 2026-12-24: through resets (power-offs with the flash store); since the same day from any depth (the folder's path from the root, 8 levels) |
| A-4 | The UI app's kept state has the screen and the selections, not the folder path: after a restart the folder screen starts at the card's root (T23) | **built** 2026-12-24: the kept state has the folders entered (by name hash, 8 levels); after a restart the app enters them again and keeps the place, or stops at the deepest one still there |
| A-5 | The folder screen's title at the card's root is `/`: the volume's name, or "microSD" | **built** 2026-12-24: the file system reads the name from the root's label entry (FAT32 and exFAT; FAT32's boot-sector "NO NAME" counts as none), the browser server returns it at the root, else "microSD" / "Internal" |
| A-6 | A track without tags shows its file name with the extension (`01_GAPLESS_A.WAV`): drop the extension, keep the case | **built** 2026-12-24: the UI app drops a playable extension (.wav .flac .mp3 .dsf .dff, any case) |
| A-7 | The UI app is copied from the image into the arena at boot; services.md § 9 wants it read from the flash (no second copy, ~1 ms) | **built** 2026-12-24: from the booted slot's resource store (T23); the read costs 0.6 ms, the app's check 19 ms (design review K5) |
| A-8 | Music on the internal user volume (216 MiB) does not play: the player and the browser use the microSD only | **built** 2026-12-24 in the AP30 player: the internal volume is mounted at boot (read-only) and is the player's and the browser's volume 1; Folders lists microSD and Internal when both are there, else opens the one; playing from the internal volume is untouched by card swaps; the resume point keeps its volume; a boot without a card plays from the internal volume (`BRS_VOLS` keeps the list current) |

## Cost (D-030)
| # | Point | State |
|---|---|---|
| C-1 | A list scroll redraws and sends the whole list; moving the rows in the frame buffer and drawing only the new one would cut it | **Built** 2026-12-24 (drawing; the sending stays): the scene moves the list's pixels (`ui_scene_scroll`) and the rows with them (rows keyed by their item, `UI_NODE_MOVES`), and repaints only what changed: the row that comes in, the one that loses the selection, the scrollbar. T21 (ap30emu): a scroll's draw 3323 → 2489 µs, the same 46 704 px sent; a move without scrolling 1331 → 1229 µs (retro rows no longer carry a divider flag they do not draw). The sending cannot shrink: the panel is driven in landscape (MADCTL MV), so a controller scroll would move columns, and its data sheet is not available |
| C-2 | A cover takes ~55 ms (the JPEG decoder); decode once per track (in place), or make the decoder faster | **faster** 2026-12-24 (still open: a cover is decoded again each time Now playing is drawn whole; a decoded 128-pixel cover is 32 KB, more than the app has spare): at the reduced scales the decoder keeps only the n x n coefficients the inverse DCT reads (the rest are decoded past, never dequantised or stored), and the 4- and 2-point transforms use the even / odd symmetry the 8-point one had (bit-identical, host-tested at every scale). Then (same day) the output stage converts only the pixels the output picks, its columns stepped without divisions (shifts for the usual sampling), and the converted-line buffer is gone (the work buffer 1 KB smaller). Then the entropy decoding: the bit reader takes the common byte inline (a call only to refill the input or at 0xFF), and the Huffman and extend steps are inlined into the block loop. T16 in ap30emu, 176-pixel box, from the start of the day: 500x500 208 → 124 ms (-40 %), the MP3 cover 278 → 163 (-41 %), the FLAC cover 312 → 211, 1400x1400 511 → 343, 800x300 149 → 103, 150x150 89 → 77, grey 110 → 92; the output byte for byte the same (98 pictures and boxes against the old decoder); the UI app 63 KB of its 77 KB arena |
| C-3 | Smooth text is ~8 µs a character in ap30emu; device figures come from T17 | open |
| C-4 | The scene (ui/scene, T21) wins 48 % on a playback second, 34 % on state changes, 10 % on navigation, and loses 5 % on a screen change: skip builders whose inputs did not change (status-page change counters), for navigation's and screen changes' CPU | **built** 2026-12-25: list rows paint on the background (`UI_NODE_ON_BG`, 2026-12-24) instead of filling their own bands, one run per column each on the column-ordered frame buffer: T21 in ap30emu, scene NAV 1217 → 1025 µs (−16 %), SCREEN 3191 → 2535 (−21 %; the hand path 2510). Then (2026-12-25) the builders: an unchanged rebuild of Now playing took 192 µs of a playback second's 323, mostly text fitting and measuring. A builder's group of nodes now names a hash of its inputs (`ui_scene_memo`), and an unchanged group is copied from the previous build (Now playing's background, cover and track texts; the now bar's icon and title). `ui_span` looks only at the rows near the panel's edges (it walked the whole span: 12 % of a rebuild; the hand path gains too). T21, scene, from the C-4 start: SECOND 323 → 220 µs (−32 %; the hand path 453), STATE 733 → 675, NAV 1217 → 981, SCREEN 3191 → 2514, SCROLL 2474 → 2392; the same pixels sent; the scene 72 bytes larger |
| C-5 | Scene nodes are 36 bytes on the M3 (7.2 KB for two lists): 16-bit boxes and paint functions by index would halve it | **built** 2026-12-24: 16-bit boxes, the paint and diff functions by a one-byte kind index into a table the scene keeps (24 pairs), the text mark a flag bit: 20 bytes a node, the UI app's bss 23 896 → 22 568 B (code +156 B). Cost in ap30emu (T23): the playback second 254 → 270 µs (retro), 327 → 335 (dark), navigation and screen changes 1-2 % faster |
| C-6 | Scene: the UI sleeps until the next visible change (the progress bar knows when its next pixel is due), not every second | open |
| C-7 | T21 on the device: calibrate the scene's flush model (125 µs a rectangle, 66 ns a pixel in ap30emu) | queued (device_queue row 22) |
| C-8 | The shell moves to the scene once C-4 closes; the hand-written partial redraws (dirty flags, ui_list_rows, ui_scr_*_progress) then go | open |
