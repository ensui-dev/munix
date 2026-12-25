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
| U-2 | The theme pack (§ Themes with their own shapes): its names and where it lives | **decided** 2026-12-25: neutral theme names, no character art, no logos; the pack is theme files outside the image and this repo; MUNIX carries only the engine items (S-1 to S-6) |

## Look and layout
| # | Point | State |
|---|---|---|
| L-1 | Retro list values are in capitals, so units read "30 S" and "60 %" (the info line already keeps its case) | **built** 2026-12-24: a unit after a number keeps its case ("30 s", "2 min", "60 %"), other words stay in capitals |
| L-2 | The retro status title is narrow between the corners: long folder names are cut early | **built** 2026-12-24 (in part): a title too wide to centre uses the whole span between the icon and the battery, and the caption font when the title font still does not fit ("A RATHER LONG FO…" against "A RATHER LONG…"); the corners stay the limit |
| L-3 | Now playing (cover left): the title takes one line; the drafts had up to two | **built** 2026-12-24: a title too long for one line goes on two, split at the last space that fits (the second cut with an ellipsis), when the artist, album and year rows still fit above the equalizer sprite |
| L-4 | The modern main menu looks empty: four rows in the middle of the screen | **built** 2026-12-25 (renders of a word mark above the rows and of tiles; the user took the recommendation, tiles): the modern menu is a 2 x 2 grid of tiles, each the item's icon at 32 px (the same strokes at twice the icon size, a second icon table: `struct ui_theme` icons_big, UI_TABLES_VERSION 2) above its label; the selected tile in `select`, the others in `surface`. D-pad Up / Down change the row, Left / Right the column, A opens (retro keeps its list in a window, Right opening as before). One opaque scene node per tile; the UI app grows 660 bytes, the shared tables by the big icons; a tile's hint shows under its label (Library: "soon", as the list had it) |
| L-5 | The status bar shows the pause icon when nothing is loaded; a "stopped" state would be clearer | **built** 2026-12-24: nothing loaded (`playing` < 0, the player STOPPED) shows no play / pause icon |
| L-6 | The now-playing bar shows its empty progress line when nothing is playing | **built** 2026-12-24: no progress line and no icon while nothing is loaded |
| L-7 | Library shows "soon" until the beta's index exists | open (beta) |
| L-8 | The icons look small in every theme (the user, 2026-12-25): the icon box (tokens `list.icon`, 12 px; the list, the status bar and the now bar) next to 13 px text in 24 px rows reads like a letter, not an icon. Renders at 12 / 14 / 16 px: 16 balances the rows (on the grid unit, the label moves 4 px right). With it: the icon strokes a little heavier at 16, the battery (drawn apart) grown to match, the retro sprites redrawn at 12 or 16 instead of 8 x 8 centred in the box; flash: the modern icons at 16 px are ~1.8 x the 12 px ones | **built** 2026-12-25 (the user chose 16 px): `list.icon` 16; the modern icons from the same strokes (munix-icons.strokes) at weight 1.8 (was 1.5); the retro sprites are the same 8 x 8 art drawn at 2x by the generator (the cursor's width follows them: retro rows' text starts 8 px further right); the battery sized from the icon box (22 x 12, was 18 x 10; at 12 px the same pixels as before). The UI app grows 72 bytes |

## Font (MUNIX Sans)
| # | Point | State |
|---|---|---|
| F-1 | Pixel 12 / 14 px regular: some curves still uneven (beyond the hand-fixed g j & @) | **in part** 2026-12-25 (a magnified review of every glyph at 12 and 14 px): y at both sizes now has the g's descender hook (it ended in a lone pixel), x at both sizes and X at 14 px cross without the 2 x 2 blob; to judge on the device: the other curves (S, s, 2, 3, 5) |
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
| C-6 | Scene: the UI sleeps until the next visible change (the progress bar knows when its next pixel is due), not every second | open, small gain (2026-12-25): while playing, every screen shows the elapsed time (Now playing, or the now bar under the lists), which changes each second, so the UI wakes each second anyway; it would gain only with a screen that shows no time (none today) or a setting that hides it |
| C-7 | T21 on the device: calibrate the scene's flush model (125 µs a rectangle, 66 ns a pixel in ap30emu) | queued (device_queue row 22) |
| C-8 | The shell moves to the scene once C-4 closes; the hand-written partial redraws (dirty flags, ui_list_rows, ui_scr_*_progress) then go | **built** 2026-12-25: the shell keeps one flag (the screen changed) and `ui_shell_draw` draws the whole screen (the reference, and the way of an image without ui/scenes); the partial painters (`ui_list_rows`, `ui_scr_list_rows`, `ui_scr_now_progress`) and the row bookkeeping are gone. T19 draws through the scene (a selection move 1.1 ms draw, 1.5 ms flush in ap30emu); the host shell test compares every scene draw with a full redraw; T21 compares the scene with full redraws. Found on the way: the scene's draw needs 4.4 KB of stack, more than T19's and T21's 4 KB (M-015) |

## Themes with their own shapes (user request 2026-12-25)
The user asked for a set of colour themes with their own shapes and motifs (a number mark, a leek, a baguette, ...).
Today a theme sets colours, style (modern or retro), font and weight (ui/theme/tokens.toml), but no shapes: the
retro sprites (ui/theme/sprites.txt) and the modern icons (ui/fonts/munix-icons.strokes) are the same for every
theme, the selected row is always a rounded fill or a square one, the progress knob always a disc. The themes are
compiled into the base's shared UI tables, and the theme setting (storage.md § Settings keys, 0x0101) names only the
four built-in ones. So the engine items come first; the set itself is a theme pack of files, kept out of the image
and out of this repo (U-2).

| # | Item | State |
|---|---|---|
| S-1 | Theme files on the card (`MUNIX/THEMES`, found as the font file is): colour roles, style and the S-2 to S-5 overrides, read by the UI app into its own RAM; the built-in four stay in the shared tables. Interface with the base: 0x0101 names a theme file as well as the four (by a short name, not a number), and the browser's server task finds the files again after a card swap, as for the font. Budget: colours ~40 B, sprites 8 B each, a mark a few bytes; modern icons ~144 B each (12 × 12), so they come later or on demand; a retro file's dither table (1 KB) is built from its palette at load, not stored. To measure against the UI app's headroom (~4.9 KB in the AP30 player's arena) | idea (design first: the file format, then the settings key with the base) |
| S-2 | Per-theme shapes: a theme replaces any of the retro sprites (C F N P S G L) and any modern icon, and brings its own item glyph: 16 x 16 pixel art in 4 bits a pixel (128 bytes, 15 colours + clear), drawn as the list cursor in place of the selected row's icon, as the status bar's mark when the theme has no number, and 2x on Now playing. The pack's drafts: a three-tone ramp per material lit from the top left, a 1 px outline in the darkest tone, diagonals on 45 degrees (draft 3, 2026-12-25) | idea (designed) |
| S-3 | Number plates: a theme's 2-4 character mark (e.g. "01") on a solid slanted plate in the status bar after the play icon; the list's track numbers ("01 …") on small plates; a large plate on Now playing beside the cover. A slanted fill and a text draw each, inside nodes the memo keeps | idea (designed) |
| S-4 | The progress line's height and segments per theme (the pack: 6 px in 5-on-2-off segments, one fill per segment) and the item glyph as its knob instead of the disc; the scene redraws it only when its pixel moves | idea (designed) |
| S-5 | Colour roles: `on_surface` (text and icons on the status bar and the now bar) and `on_select` (on the selection band), so a theme can fill its bars and selection with a bright signature colour and keep dark text on them (prototyped in a scratch copy: a theme without them draws as today); `mark`, `alt` (every other list row's ground), a pointer colour for the one focused mark; the selection shape `round` / `square` / `slant` / `tab`; two panel lights (green, red) in the status bar; a row of small dots along the foot of Now playing | idea (prototyped) |
| S-6 | Settings > Theme lists the theme files after the built-in four, with a colour swatch per row | idea (after S-1) |
| S-8 | A pack style (the user's reviews of drafts 1-2, then a study of how fan themes and official products are recognised at a glance, 2026-12-25): the signature colour on the largest surfaces (the bars and the selection band, about a fifth of the screen) with dark text on it, the grounds tinted toward it, the number plates (S-3), the item glyph (S-2), the panel lights and dots (S-5), the slanted selection, and one structural idea per theme as data: vertical bands with end blocks, one edge band, a double stripe under the status bar, a stepped scrollbar thumb, two rings, rows tinted in turn. Dropped from the earlier draft: corner brackets, dashed dividers (one run per dash on the column-ordered frame buffer), a faint number | idea (designed, mock-ups) |
| S-7 | The pack's themes, as files; each checked in ap30emu on every screen and both cover layouts, its text-on-bg and text-on-select contrast against the built-in themes', and its colours tuned on the panel in RGB565 | idea (after S-1 to S-3) |
| S-9 | A theme's boot, shutdown and charging screens (a theme file brings them): its colour as a full field, its plate large, its item, the row of dots; no cost while running | idea |
| S-10 | Date events: a theme may name days (a palette swap or a splash for the day) and seasonal variants by month; needs the date (the RTC) and a palette pointer | idea |

**The pack, first draft** (eight themes, working names Negi, Mirror, Tuna, Ice, One Cup, Baguette, Carrot and
Ensemble; colours and motifs in the pack's own notes). What they ask of the engine: a 2-4 character mark with a bar
under it (S-3); sprite cursors and knobs such as a leek, a baguette, a bow, a cup or an ice cream (S-2, S-4); slanted,
tab and square selections, a waveform EQ and a scrollbar in squares (S-5); rows tinted in two colours in turn,
doubled dividers and the battery inside a sprite frame (later, if S-2 and S-5 allow); a light twin of one theme and
a 16-colour retro theme. A theme with a yellow accent needs dark text on it.

**Order:** S-1 (with the base's settings key), S-2 and S-3: enough for the two themes the user named first; then
S-4 and S-5 and the rest of the pack; the retro theme and the light twin last. No theme of the pack becomes a
default (D-029 keeps retro as the AP30's).
