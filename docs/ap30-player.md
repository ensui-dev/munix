<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# namix, the AP30 player (preset, phases 1 and 2)

**namix** is the name of the music player for the AP30 that is built with MUNIX; **namixOS** is its firmware (D-046). In this
repository it is the preset `products/ap30-player`, and most pages call it "the AP30 player".

This preset (specs architecture.md § 6.6, order of work step 4; D-031 to D-033) is the first product
that is not a test image. It is the integrated alpha image (gate A-2) under construction,
grown from T23 (the UI as an app), which stays the test of the app path.

## What it has (phase 1)
* **The base**, owning the hardware and the services, as T23: the player (WAV, FLAC, MP3, DSD and Opus on core B), the
  folder browser over the microSD and the internal user volume, the settings, the system page, the display with the frame-buffer lease, the input,
  all served to apps by `services/appsrv`. The base keeps Power, the volume wheel in volume mode and the kill chord
  (Power + B held 1 s), and restarts the UI app with its kept state when it ends (3 ends in 60 s: the recovery
  screen).
* **The UI app** (`products/ap30-player/ui`), read from the booted slot's resource store at boot (no benchmark run).
* **The codec modules from the store too:** `wav.mmod`, `flac.mmod`, `mp3.mmod`, `dsd.mmod`, `opus.mmod` are not
  linked into the base. The player reads each container's header at start-up and the whole container on demand, straight into the
  core-B code slot it goes to, where it is checked and placed in place (`player_cfg.mod_read`). The internal flash
  has a block server of its own, so the app's loads and the modules' never meet in the driver; all reads go by
  DMA (DMAC1 reaches all of the memory: M3b on the device).
* **The EQ:** the stage `PEQB` on core B with its core-A half (`services/eq`). The stored EQ setting (key 0x0110) is
  applied at boot and whenever the key changes, so a UI only stores it (or sets it live with `PL_DSP_SET`).
  The stage is a part of the store too (`peq.mmod`), read into core B's memory each time core B starts. Without it the music plays
  without the EQ, and the setting says "failed". Beside stereo FLAC with more than
  16 bits above 96 kHz there is time for one band, as long as the chip's FLAC filter (HIFIACC) works; if it fails, the EQ goes off
  for such files, in the middle of a song too (M-187). Beside DSD64 there is time for two
  bands; for DSD128 it is off.
* **The power manager** (`services/power`, as T15):
  * Power's short press switches the screen off and on; held alone for 2 s it switches the player off (below; the
    hardware's own cut comes at about 8 s and saves nothing);
  * the screen goes off after the screen-off setting (30 s by default, `SYSI_POLICY` changes it);
  * while off, keys reach the player directly (pocket control) and the wheel sets the volume: Play, Left and Right
    are play / pause, previous and next, or what Settings > Buttons > Keys and Long press give them; any other key works only
    when the user gave it an action of the player (play / pause, next, previous, 10 s forward or back, mute). A key
    with a long press does its short action when it is let go, as with the screen on; one that went down before the
    screen went off does nothing. The decision is `settings_key_off()`. The panel sleeps and core A drops to 50 MHz;
  * the UI app draws nothing while the system page says the screen is off, and the display server holds its
    flushes (`dispapp_hold`), so nothing is sent to a sleeping panel; on wake the app draws what changed.
* **USB power arriving (F-012, `services/power/plug.c`):** the AP30's headphone output falls silent half a second later and is back
  4.3 s after the power, from a charger as from a computer (M-044, [T48](t48.md)). So when music plays, the base pauses it for 4.5 s (5 s until
  2027-01-02) and goes on by
  itself; the system page counts the seconds (`resume_in_s`) and the UI shows them. Nothing that would be heard is lost:
  Play changes nothing in that time, another song starts from its beginning when the time is over, and so does the first
  song started after the cable went in. "Stay paused" (`SYSI_STAY_PAUSED`) ends the countdown; so does a card taken out. A short press of Power that begins within 1 s of the power's arrival is
  ignored, because the line can rise by itself then (M-045).
* **The battery:** the level on the system page, the low-battery warning in the log, power-off when the cell is
  empty, no start below the boot threshold without USB.
* **Resume (backlog A-3):** while something plays, the base updates the settings' resume point every half second
  (the folder by the hash of its name, the file, the exact frame, playing or paused) and the volume setting with it.
  The store writes it soon after a track change or a pause, otherwise every 60 s (below). A reset in between goes back
  to the last place stored, so by up to a minute; after a pause it is the exact frame. At boot it finds the folder again by its path from the
  card's root (up to the browser's 8 levels, a hash of each level's name, `SET_K_RES_PATH`) and starts there: playing if it was playing, else paused at the same frame (`player_cfg.resume_paused`;
  Play starts it). After a fault, a watchdog restart or a loss of power it is always paused. No start is louder than level 81 (-20 dB): a
  higher stored volume comes down to it, and the listener chooses more again. It holds through a reset and through switching off. A kept store also keeps its theme: the player's
  default (blue) seeds only a fresh one.
* **A hang:** when a part of the player stands still, the watchdog warns first and restarts the player 1.3 s later. The warning
  switches the amplifier off, so the restart can't be heard (M-210). If everything goes on after all, the sound comes back.
* **Card swaps:** the microSD can be pulled and put back (or swapped) at any time, with or without USB. Out: every
  card read fails at once, one already waiting for data within about 4 ms (ap30emu, M-029: the driver looks at card
  detect meanwhile), the player holds its place (CARD OUT), the browser ends the app's
  session, and USB reports the medium gone. In, once settled: the card is identified again inside the block
  server's task (every card access already runs there, so nothing overlaps), the browser's view is remounted once
  its requests have drained, the playing folder is found again by its path, the player picks up where it was
  (playing if it was), the UI app opens the root and its kept folder path again, and USB reports UNIT ATTENTION
  (medium may have changed). A boot without a card starts the player when the first card goes in.
* **Places the card can't read (M-064 to M-066):** a read that fails while the card still answers is not a pulled card:
  that piece plays as silence and the track goes on; the second lost piece in a row ends the track and the next one
  plays. ap30emu, one unreadable sector: 93 ms of silence at 44.1 kHz, 168 ms at 192 kHz. A card that goes silent at such
  a place is identified again; the second time in a row the player leaves the place out until the card leaves its slot
  or a folder is opened. A folder that can't be read says so in Folders, and Now playing says why nothing plays.
* **The internal user volume (2026-12-24):** the 216 MiB FAT32 volume in part 2 of the internal flash (its MBR,
  the volume at +0x40) is mounted at boot, read-only, and the player and the browser use it as volume 1. Folders
  starts on a list of the two (microSD, Internal) when both are there, and goes straight to the one that is;
  Back at a volume's root goes to the list. The player plays from either one (it remounts when a folder on the
  other is opened); while it plays from the internal volume, the card can be pulled and put back without touching
  playback (the base attaches it for the browser and USB itself). The resume point keeps its volume. Without a card
  the player starts on the internal volume. The list follows card swaps through the browser's `BRS_VOLS` (which
  volumes are there and a change counter; nothing is read), asked once a second while the list or a volume's root
  is on the screen.
* **Cover art (phase 3):** the UI app decodes the playing track's embedded picture itself (services/image's JPEG
  decoder, compiled into the app). The base only hands out the picture's bytes: `BRS_PIC` (its kind, length and a token per track, from
  the tag reader's note of where the picture is) and `BRS_PIC_READ` (512 bytes at a time) on the browser server,
  whose task may block on the card. The app needs the decoder's tables (5.1 KB) and a 6 KB work buffer; the base gave
  up its own FAT volume (4 KB) and keeps 12 bytes per track. **Kept since 2026-12-28:** a picture is decoded once and
  stays packed in the app, two colours and two steps between them for each 4 x 4 pixels (6.1 KB for 112 x 112). The song's
  screen is drawn from it at once when it comes back, in the four shades or in full colour. After a skip the box is empty
  until the new cover is there, and an album's one cover stays. Back to
  the song from home in ap30emu, with a JPEG of 600 x 600 (27 KB): the cover is whole about
  0.04 s after Function is let go; decoded again each time, it was 0.24 s.
* **USB storage mode (phase 2,** M13a's driver and class**):** with USB power the device starts. A computer then sees
  LUN 0 "AP30 INTERNAL" (the internal user volume) and LUN 1 "AP30 MICROSD" (the whole card), both **read-only**:
  writes fail as write-protected. The player and the browser go on reading the same media: two readers, no writer,
  so the music keeps playing. The system page reports `SYSI_USB_PC` once a computer has configured the device, and
  `SYSI_USB_CHARGER` with only power; a computer reading keeps the screen on, and core A keeps its full clock while
  USB is up. The Rockchip vendor command, or the UI through the system service (`SYSI_LOADER`), restarts the player into
  loader USB mode (alpha gate item 5): the app and the sound end, everything is saved, a page says so and stays lit, as nothing clears the screen on the way. With the cable gone by then
  it restarts normally, since the loader would hang there. The class state,
  its two 8 KiB transfer buffers (`products/ap30-player/workram`, which the library borrows while it builds its index) and
  the USB tasks' stacks live in PMU-SRAM. A computer's READ is one transfer of the card, which stays
  open from one 8 KiB piece to the next (`blk_read_on`, `mshc.c`): the time a card takes before its first byte counts once
  for the whole READ. Another reader, such as the music, ends it, and the next piece opens a new one.
* **Start-up and power-off screens:** the firmware's name in the chosen colours, drawn by the base: at start from the
  moment the settings are read until the UI's first frame (nothing waits for it), and for 0.7 s when an app asks for the
  power-off (`SYSI_POWER_OFF`) or Power is held. The base then keeps the place and the settings, ends the app, draws the
  screen and releases the supply; where USB power keeps the chip on it stays dark until Power is pressed anew. The
  drawing is `products/ap30-player/ui/look/name.txt`; `namepix.py` beside it makes the rows the base draws (1 KB). No
  text or font is drawn by the base, which makes its code 8.8 KB smaller than with the kit's start screen
  (`ui/core/card.c`, where a theme file can bring its own pictures); that one stays in the kit for other firmwares.
* **The start (2026-12-27):** the image has a small first stage (`products/first-stage`, `soc/rknanod/first`): the
  boot loader reads only that, and it reads the rest itself, at the internal flash's full speed. Each part is
  checked by its CRC, with three tries; when one stays bad, it restarts into the loader's USB mode with a cable in,
  else it switches the player off. The base then sets up the panel in a task of its own while it brings up the
  flash, the settings and the card, and fills the apps' pages before the UI starts. The backlight goes on 40 ms
  after the start-up card is sent (M-058). ap30emu: the menu is drawn 0.40 s after the first stage begins; the
  loader's own time is not in that. On the device, from a restart to the player's USB in the computer's log: 1.53 s with a
  build that has this start and more (one restart), 2.71 to 2.74 s before; device_queue.md row 35 has the rest.
* **Home:** the player's home is the library's first screen: Artists, Albums, Songs, Genres,
  Playlists (Favourites is its first row), Folders and Settings. Function goes there from anywhere, and pressed again
  there it returns to the place it came from: the screen, its list and the row. When home was reached another way, it goes to
  the song. The playing song's line under the rows can be chosen like a row, and OK opens the song. After switching on the player goes to the song it was at, or stays at home without one. While the music is read for
  the first time, home says so with the waiting sign, how many songs of how many, and Folders works meanwhile. In an image
  without the library, home is a menu. What the library writes: one index file in the hidden folder `.munix` on the card; the
  music itself is only read.
* **The song's options (UI backlog B-8):** OK on the song, or holding Function (400 ms) anywhere, opens them beside the song:
  Favourite, Repeat (Off, List, Song), Equaliser (the preset, as in Settings) and Show folder, which lists the song's folder with the
  song selected. A row that can't be used now is dimmed, and OK on it says why. Left and Right step the others. Back, or
  Function held again, closes them, and the screen under them is as it was left.
  * Because Function has a long press, its short press acts when the key is let go.
  * A key's own setting comes first: an action chosen for Function in Settings > Buttons > Long press stays, and the
    options then have no key until Options is chosen there for one. The same with Nothing. "Reset to default" in that list
    gives it back to Function.
  * With the screen off the options do not open.
* **Settings** has five groups: Sound (Equaliser, Highest volume, Volume unit), Screen (Colours, Covers, Text
  size, Brightness, Screen off, Battery %), Buttons (Wheel, Keys, Long press), Music (Read card again) and System (About,
  Switch off). Under a group's rows stands what the selected setting is for. Covers: drawn in the screen's four shades, or in
  full colour.
  * **Equaliser** is one screen with the five bands side by side, 60 Hz to 12 kHz, each from -12 to +12 dB round a middle
    line, so its shape shows what it does. Left and Right choose a band, Up and Down change it by 1 dB, OK goes to the next
    preset and after the last to your own bands. A preset shows what its filters do at the five bands; changing a band there
    begins with that and makes it your own.
  * **Brightness** goes from 1 to 100 % on a sheet at the foot, by the wheel or the arrows, in steps of 5 and below 10 in
    steps of 1; the screen follows at once.
    Below 10 % the light is only tried: two seconds after the last step the player asks whether to keep it, and
    without an answer the old brightness comes back after 15 s. Keeping it takes Left and then A.
    Highest volume has the same sheet.
* **Apps from the card can keep something** (since 2027-01-02), one record of up to 4,096 bytes each, such as Snake's best score
  (`munix/svc_data.h`). All of them are in one file, `.munix/APPDATA.DAT`, 288 KB, made when the first app saves; there is room for 32 apps.
  * While music plays the card isn't written to. A record of up to 1,024 bytes waits in memory and is written once the music pauses, or
    when the player switches off. If the player crashes before, it is lost; the one before it is still there.
  * A power cut at any write leaves the old record or the new one (host test, FAT32 and exFAT).
  * A card that wasn't ejected from a computer isn't written to, so nothing is saved there.
  * Another file with the same app id doesn't get the record. Asking the user whether it may isn't built yet.
  * ap30emu, FAT32: saved and there again after a restart; saved after a pause; saved when switching off, which took 0.13 s longer. With music
    playing nothing was written and the sound had the same samples. Not tried on a device yet.
* **Code that is seldom needed isn't always in memory** (since 2027-01-02): the part that saves for apps, and the look at a card that wasn't
  ejected, are read from the firmware's own files when they are used ([building.md](building.md)).
* **Switching off** with music playing: it fades out, then the mute line, the DAC's output, the amplifier and the DAC's supply go
  down in this order, and only then the power (`PLAYER_OFF`, `munix/player.h`). In ap30emu 0.14 s, about 0.8 s before the power
  goes. Before, the amplifier was still on at that moment (M-090). To be compared by ear on the device. A cut by holding Power
  for 8 s can't do this.
* **The wheel** scrolls whatever is a list and is the volume everywhere else; Settings > Buttons > Wheel makes it the volume
  only.
* **Settings on the internal flash (since 2026-12-27, after M12b passed):** everything the user sets, the volume, the
  choice of Repeat, the key actions and the place in the music are kept through a switch-off, an empty battery and an update.
  * Saved 3 s after the last change (a lowered volume or limit after about 0.5 s), the place every 60 s and on a pause
    or a track change. A save waits for a pause in key use, 0.4 s without a key and 3 s at most, because the flash is
    busy for up to 95 ms now and then.
  * Switched off by its user or by an empty battery, the player comes back **paused** at its place. After a crash or
    a sudden loss of power it is paused too; after a plain reset it goes on playing.
  * A power cut during a save leaves the old or the new settings (ap30emu, 159 cuts at 8 places). Every write stays in
    MUNIX's area, the last 1 MiB of part 1.
  * Going back to an image without this option starts with that image's defaults; the stored settings stay.
  * How: M12b's ring of slots in MUNIX's area, behind the driver's write guard, written through the internal flash's block
    server in turn with its reads (`blk_write`). The options are `"ap30-player.flash_settings"` and
    `"soc-rknanod-mshc.writes"` in `image.toml`. An invalid partition map or an unusable store falls back to a store in
    RAM: then nothing outlasts a switch-off.
  * A copy of the chosen theme's file lies behind the settings (16 sectors), written when the theme is chosen or its file
    has changed, only the sectors that differ; the file's CRCs tell a copy cut short by a power loss. With the card out
    the UI reads its chosen theme from the copy too.
* **Known limit (M-061):** uncompressed 192 kHz music on the internal volume can have a 40 ms gap during a long save.
* **FLAC uses the chip's own filter, HIFIACC** (predictors of order 3 to 32; M12a's device run compared 6,734 subframes with the
  CPU's, all equal). In ap30emu, with the filter's time fitted to that run, eight demanding 24-bit files (seven at 192 kHz, one at
  96; blocks of 8,192 samples and order 32 throughout among them) play without gaps and exact from the first sample. If the filter
  stops answering, one block (4,096 samples in the test) is silent and the CPU decodes from there on; the heaviest files can then
  drop out (M-186). The player has run on the device with the filter on
  (munix 99bdcd4 and 6493fcb); how the heaviest files do there isn't noted.
* **DSD (M-201):** DSD64 takes 58 % of core B at 100 MHz, 84 % with two bands of the EQ, and DSD128 83 %; none of them has a gap in
  ap30emu. On the device (the M12a image, 2027-01-01): 59 % and 84 to 85 %, no underrun, also with the EQ; clean to the ear (listened to with the EQ flat). With
  the filters before, DSD64 took 86 % and DSD128 dropped out.

* **Memory watch (`products/ap30-player/guard`, since 2026-12-30):** `kernel/guard` looks at the player's code, read-only data
  and vector table, 4 KiB every 100 ms, and at every task's record each time. Damage ends in a restart that goes on with
  the music. It finds a stray store after some seconds; without memory protection in the chip nothing prevents one.

## Not yet
* **USB:** writing (copying music onto the player) waits for the storage-write decision, as M13a's does.
* **Cover art:** JPEG only (PNG and other kinds show the placeholder); a picture in a very fragmented file is read
  through its first eight extents only.
* **Memory:** data and bss use 55 296 of their 57 344 bytes (2026-12-27). PMU-SRAM holds the rarely used state, USB,
  the internal volume's mount (4.4 KB) and, since 2026-12-26, the player's folder tables (13 KB: the pager's keys, one
  chunk of 128 tracks with their names, the playing file's extents; `player.own_tables` off, main.c gives them).
  **The app arena is 95 KB since then** (97 408 bytes usable; 77 KB from 2026-12-24, 66 KB before), for the themes.
  **109 KB since 2026-12-27** (111 616 bytes usable): the player's 16 KB sector buffer moved from SYSRAM0 to SYSRAM1,
  behind the code, which ends below 0x03084000 now (about 40 KB free there); 2 KB of it went to data and bss.
  ap30emu, 192 kHz / 24 bit, menus scrolling: the same samples except where the wheel moves the volume (a step lands
  up to a millisecond elsewhere), no gap; core A runs 4 % more cycles for WAV and 2 % for FLAC. Contention between the
  card's DMA and the code's fetches from SYSRAM1 is not modelled: to be watched on the device (underruns in About).
  The emulator times PMU-SRAM as SYSRAM0; T10's page 6 measures it on the device. Per 192 kHz minute the player loads
  about 24 000 times from these tables, 455 000 times for a file in 203 pieces (ap30emu), so a slower PMU-SRAM costs
  little.
  **113 KB later that day** (115 840 bytes): the main program starts at 0x03051000 instead of 0x03050000 and the arena
  runs on over the end of SYSRAM0 into the 4 KB below it. The first stage reads the address from a reserved word of the
  main image's vector table. The letters of the large sizes are no longer linked into the main program (23 KB less):
  they are read from the image's font file as they are needed, with a cache of 10 KB in the UI app. "MUNIX", the digits
  and % stay built in, and without the file the titles are drawn in a built-in size.
  **121 KB on 2026-12-28** (124 032 bytes): the main program starts at 0x03053000, and the arena takes the 8 KB more
  below it. The base keeps 200 704 bytes for its code.
  **122 KB on 2026-12-31** (124 544 bytes): the protection for apps took 3.5 KB of code; three unused gaps between the
  buffers (4.6 KB) went to the arena and the code. The main program started at 0x03052C00 and ends below 0x03084B00.
  **121 KB on 2027-01-01** (124 032 bytes): the library was switched on, whose writing to the card needed 0.4 KB more code. 0.5 KB
  that neither the UI nor its borrowed memory used went to the code, which starts at 0x03052A00.
  **126 KB later that day** (129,280 bytes), for the Bluetooth screens: the emergency store for the settings, used when the internal flash
  can't be read, needs 2 KB instead of 8, and stacks moved to PMU-SRAM. The UI app is linked with optimisation over
  its whole code (`[app] lto`, [M10b](m10b.md)).
  **125.8 KB on 2027-01-02** (128,768 bytes): half a KB went to the code, which starts at 0x03052800, for apps that keep something.
* **Letters beyond ASCII:** the image's font file also has the Latin letters with marks (é, ã, š, ł) and signs such as ’ “ €
  in the player's own letters, at each text size. Japanese and everything else comes from a font file on the card or the
  internal storage.
* **The volume, 0 to 100 (F-011):** 0 is silent; 1 to 41 are -80 to -40 dB and 81 to 100 are -20 to -1 dB in 1 dB
  steps, 41 to 81 are -40 to -20 dB in 0.5 dB steps. The wheel stops at the highest level the user allows (Settings >
  Sound > Highest volume, 81 at first; above it the setting asks). A lowered limit brings a louder volume down at once, and an app
  can only ask for steps, never for a level. A volume stored before the levels is taken over at the same loudness.
  A lowered volume or limit is stored about half a second after the last change, a raised one after 3 s, so a cut soon
  after turning it down does not bring the louder one back.
* **Key actions (F-010, UI backlog B-7):** Settings > Buttons > Keys and Long press give each key an action of the UI or the player
  (`SETK_KEYMAP`), short and long. With the screen off, Play, Left and Right keep play / pause, previous and next.
* **Favourites (F-001, UI backlog B-8):** the song's options start with Favourite, Yes or No, for the playing
  track; OK, Left and Right change it. When a change can't be made or kept, the row says why. The list of all
  favourites is one of the library's.
* **Music library (`products/ap30-player/library`), on by default:** songs, artists, albums and genres of the card, read from
  the files' tags and sorted, and its playlists. The first reading of a card takes longest; after that, a start only looks for
  changes, and the lists can be used meanwhile. After one song has changed everything is sorted again in the background.
  * Only the card's music is in it. Music on the internal volume plays from Folders.
  * The index lies on the card, in a hidden folder (`.munix`), at least 8 MB, more for more than 12,000 songs. Nothing else on
    the card is written. Deleting the folder on a computer removes it; the player makes it again at its next start.
  * It is written only while no music plays. The card can be pulled out or the power can go meanwhile: the next start reads
    again what is missing. In ap30emu that left every other file as it was; on a FAT32 card a power cut in the first
    moments can leave some space (0.5 MB seen) marked as used until a computer repairs the card.
  * A card that wasn't removed cleanly from a computer is checked first, as far as the index's own files go. If they share
    space with another file, nothing is written there, and the library says so. Lists that are there stay usable.
  * If the card is full, the home screen says so and the lists are missing. Folders and playing still work. Free 8 MB and
    choose Try again.
  * Tried in ap30emu on 2027-01-01, every other file on the card compared before and after, none changed: FAT32 and exFAT, the
    power cut after 3 to 16,450 written sectors (15 runs), full cards, damaged indexes, songs added and removed, music
    started during the first reading. Not tried on a device yet: FAT32, full or write-protected cards.
  * A folder that can't be read is left out and counted (`bad_folders`), and tried again at the next start.
  * A folder on a damaged card that holds one it lies in itself isn't gone into again (M-217).
  * Files the player can't play are listed, dimmed, with the reason.
  * One that turns out to be unplayable only when it is opened: the next one plays, and the song's screen says so for 6 s,
    with the file's name, or until a key (M-221).
  * **Apps:** Left on an app that can be opened shows beside the list what it uses (files, screen, music, settings), where it
    is stored, its version and its size. A opens it from there too, B closes it. For one that can't be opened the list says why.
  * **Japanese names** stand where their reading belongs, if the file has one: the tags for sorting of ID3 (`TSOT`, `TSOP`,
    `TSOA`, `TSO2`), Vorbis comments (`TITLESORT`, `ARTISTSORT`, `ALBUMSORT`, `ALBUMARTISTSORT`) and M4A (`sonm`, `soar`,
    `soal`, `soaa`), when they begin with kana. The first 15 kana count. Search finds such a name by its reading too. The name
    is shown as it is. Without such a tag, kanji come in the order of their character codes. An index made by an older
    version is made again once.
  * Why there are no lists: an app is told whether no card is in, a card doesn't answer, or what is on it can't be read
    (`LIB_P_SILENT`, `LIB_P_UNKNOWN`, `munix/svc_library.h`), once it has stayed so for 2 s.
* **Playlists (`products/ap30-player/playlists`):** the `.m3u` and `.m3u8` files on the card are lists of the library, by
  name. They are read when the library is, and only read. An entry is the song at its path; if
  there is none, the one song with that file name in a folder of that name. Others are left out. At most 256 lists.
  With 4,010 songs in ap30emu, three lists, one of 2,000 songs, add 3 s to the 21 s of a first reading.
  Paths an Android player wrote (`/storage/1A2B-3C4D/Music/...`) are taken from the card's top.
* **Search (`products/ap30-player/search`):** songs, artists and albums with the typed letters anywhere in their name.
  Case, accents, spaces and signs don't count, and kana are alike with and without their marks. Names with a word that begins
  with the letters come first, then those that have them further on. An app searches with `LIB_SEARCH`
  (`munix/svc_library.h`) and asks for the two groups with `LIB_S_BEGINS` and `LIB_S_WITHIN`. The screen opens with Left at
  home (UI backlog B-20). Before the groups came, in ap30emu with 4,010 songs, 12 hits took 31 to 222 ms and a search
  without any 0.2 s; each group is a search of its own. Without the part the code was 1,056 bytes smaller; the groups took
  168 more.
* **Kanji by how they are read (`products/ap30-player/kanji`, `services/library/kanjiread`), only in the image with
  Japanese (`products/ap30-player-ja`, D-054):** typed kana also find names written in kanji: なかむ finds 中村. Every
  reading of each kanji counts, so nothing is guessed, and most files need no tag for it. The more kana, the fewer names
  that only could be read that way. The order of the lists doesn't change, and the library's index on the card is the same
  in both images: a card goes from one to the other without being read anew.
  * The readings are a file of 133 KiB in the image, made from the dictionary KANJIDIC2 (EDRDG, CC BY-SA 4.0:
    `third_party/kanjidic2-readings`); the code that reads it is a piece of 1.1 KiB. Both are read into the borrowed memory
    when a search needs them, so nothing of it stays there. While the index is being made or a computer has that memory,
    the search works as it did without them.
  * Of 600 titles and 600 artists in kanji with known readings, three kana found 91 and 98 in 100, two kana 95 and 99.
    Names read in a way no dictionary has, and some that change a sound in the middle, aren't found.
  * In ap30emu a whole search took 0.24 to 0.36 s with 360 songs and 0.65 to 1.64 s with 4,000, its longest single step
    about 160 ms; the music's samples stayed the same. Not run on a player yet.
* **Bluetooth (`products/ap30-player/bluetooth`):** music on wireless headphones or a speaker. The module is a chip of its own
  that takes its sound from the DAC's analog output ([T36](t36.md)); MUNIX powers it, talks to it over UART1 and decides what plays where.
  * Settings > Bluetooth: on and off, looking for devices, connecting, forgetting. Up to 12 devices are listed.
  * While a device is connected the wired output is muted, and the other way round. Each has its own volume. Bluetooth starts at
    81 and goes no higher (the highest volume in the settings counts too, if it is lower).
  * Changing the output pauses the music and then goes on with it. If the connection is lost, the music pauses and stays paused.
  * The device's keys work: play and pause, next and previous. After its Play the module lets sound through about a second later; the
    player waits for it, 2.5 s at most, so a song starts at its beginning.
  * A known device is connected by itself only right after the player or Bluetooth is switched on, never while music plays;
    a setting turns it off.
  * After a restart without a clean end the module is off until the player has started.
  * Tried in ap30emu only: search, connecting, keys, volume, a lost connection, back to the cable. How it sounds, and
    how long a change takes, is to be seen on the device.
* **Theme files (UI backlog S-1): not in this player** since 2027-01-01. A theme file builds on the kit's dark or light
  theme, and this image has neither. The part stays in the repository for other firmwares (`products/ap30-player/themes`
  with `services/appsrv/theme`, `munix/svc_theme.h`): it lists `.mthm` files in `.munix/themes` on the internal volume
  and the card, at most 32, and reads them for the UI app, which checks their CRCs. In ap30emu, 40 files on an exFAT
  card during playback: 26 ms for the first list, then from RAM, and about 1 ms to read a theme. The player's two
  colourings are blue and pale (`products/ap30-player/ui/look`); Settings > Screen > Colours lists only them.
* **Folders:** up to 4096 playable files, 128 of them held at a time (F-005), names cut at 39 characters.

## Emulator check (2026-12-24, ap30emu v0.1.2-5)
A 16 s script:
1. boot to the menu (2.5 s);
2. Folders, the folder M8B, the first file: Now playing, 0:01 at 9 s;
3. Power at 10 s: backlight off, the panel asleep;
4. Play at 12 s with the screen off: the music pauses (the recorded tone ends at 12.0 s);
5. Power at 14 s: the screen is back, already drawn in the new state (paused at 0:04).

No emulator warnings.

**The modules from the store (same day):** the base's code went from 177 508 to 121 708 bytes (56 KB of SYSRAM freed).
A 75 s run through the M8b set (WAV, then MP3 and FLAC gapless, then a 48 kHz MP3): the recorded tone is the same as
M8b's with the modules linked in (unbroken 0.6-60.6 s, the worst residual at the known A/B join). Reads from the
flash: `wav.mmod` 0.21 ms and `flac.mmod` 0.45 ms at start-up, `mp3.mmod` (43 KB) 2.17 ms while the music plays.

**USB storage (phase 2, same day):** ap30emu with the card and internal-flash images over USB/IP
(`tools/usbip_msc.py`), the music playing from 7 s:
* both LUNs: INQUIRY, READ CAPACITY (442 368 and 2 097 152 blocks), MODE SENSE write-protected, TEST UNIT READY;
* 150 random READ(10)s of 1-256 blocks on both, equal to the images byte for byte (5.4 MiB);
* WRITE(10) refused (DATA PROTECT), the medium unchanged; a READ past the end, an unknown command, an invalid CBW
  and the Bulk-Only reset as M13a;
* the recorded tone meanwhile the same as M8b's (unbroken 0.6-60.6 s);
* the vendor command: answered, the device disconnects, the system resets with the loader marker 0x18AF.

No emulator warnings. Code 129 960 bytes.

**Resume (same day):** the resume frame in the settings, watched in ap30emu while a file plays: it moves every 0.5 s
by 22 050 frames (44.1 kHz). The boot side, checked later the same day with ap30emu's `reset` script command: playing
at 0:04, reset, the player boots into M8B and plays on from 0:04; paused, reset, Play continues at the same place
(the emulator session's run). Power-offs wait for the flash store (M12b).

**Cover art (phase 3, same day):** an MP3 with a 500 x 500 JPEG front cover (ID3v2 APIC, made with ffmpeg): Now
playing shows it in the retro theme's palette, the title and artist from the tags, no emulator warnings. The app:
31 KB of code, 24 KB of data, 6 KB of stack, in its 66 KB arena.

**UI backlog A-4..A-6 (same day):** on the emulator's FAT32 card the folder screen's root is titled with the card's
name ("AP30EMU SD", from the root's label entry), an untagged WAV plays as "01_GAPLESS_A" (no extension), and after
the kill chord ("UI RESTARTED / KILLED") the new UI app is back in the M8B folder with the same selection while the
music plays on.

**256-track folders (UI backlog A-2, same day):** a folder of 200 WAVs whose last one sorts last and has a 60-character
name: from the browser (Up wraps to it) it plays, "200 / 200", with the name cut on screen. Before, a track past the
64th or with a name of 40 characters or more played the folder's first track. The M8b gapless set records
bit-identical audio against the previous build (39 s, only the DAC's unmute ramp in the first 52 ms differs in
phase, at most 0.0007 full scale), and the cover-art frame is pixel-identical.

**EQ presets (same day):** Settings has an EQ row: Off, Bass (low shelf +6 dB at 105 Hz), Treble (high shelf +4 dB
from 6 kHz), Vocal (low shelf -2 dB at 150 Hz, +3 dB at 2.5 kHz), Loudness (+5 dB at 100 Hz, +3 dB from 10 kHz),
each with a preamp of minus its largest boost; "Custom" when the stored EQ is none of them. The UI app stores the
preset as the EQ key's block and the base applies it when the key changes. In ap30emu, the first M8B track (a test
tone) playing, Off to Bass: the level falls from -66.04 to -72.02 dBFS at the switch (the -6 dB preamp; the shelf
barely touches a tone that far above 105 Hz).

**Resume from any depth (same day):** a card with Artist/Album/Disc 1 holding three 5 s tones: Song 2 played from the
browser, a reset at its 0:02, the player boots into Disc 1 and plays Song 2 on from there, then Song 3 (the root has no
tracks: the one-level lookup before found nothing).

**Card swaps (same day):** the first M8B track playing, the card out at 0:02 (10 s) and back 3 s later: paused at 0:02
while out, then playing on from 0:02; Back from Now playing shows the M8B folder with its selection. With USB up
(ap30emu over USB/IP, the card out and in before the computer attached): LUN 1's first TEST UNIT READY reports
UNIT ATTENTION 6/28/00, then READ CAPACITY 131 072 blocks and 60 random reads equal to the image
(`tools/usbip_msc.py --changed 1`, new).

**The flash store (same day, option on, not the default image):** in ap30emu the theme changed in Settings, the store
committed (2 sectors written), then the power was cut (RAM lost): the player came back in the new theme; the default
image (RAM store) came back in the old one.

**EQ bands (same day):** Settings → EQ bands, the 1 kHz band to +6 dB while the first M8B track plays: the editor
shows +6 dB on that row and the level steps down from -66.05 to -70.62 dBFS as the presses arrive (the -6 dB preamp,
part of the boost at the test tone).

**Keys (same day):** Settings → Keys, Play set to Back: pressing Play then left the Keys list for Settings (which
reads "Remapped") and playback went on.

**The backlight (same day):** the Backlight setting drives PWM0 channel 0 (GPIO2_A4 at 15 kHz, as stock; the duty
is the off time, M4 DI-6): 5..100 % was an on-time of 10..100 % (100 % is the pin high as a GPIO, so the PWM's clock
stays off; since 2026-12-28 as below). ap30emu's frame log, with its GPIO2_A4 mux read at GRF 0x40 (the emulator read 0x00; fixed in ap30emu d529e8a):
622 per mille at 60 % (the default), 811 at 80 %, 1000 at 100 %; 0 with the screen off by Power, 811 again on
(the period counted again for the restored clock).

**Even steps and a darker low end (2026-12-28):** used on the player, 20 % was still bright, and nothing went below it. An eye sees a
quarter of the light as about half as bright, so the percentage now follows the eye (`boards/ap30/base`, `munix/backlight.h`): 60 % is
an on-time of 33 % (it was 62 %), 20 % is 5 % (it was 24 %), 0 is 1 %: the least light, not dark. At 15 kHz the light goes out
below 10 % (M4 R10), as its driver doesn't pass such short pulses. So below that the pulse keeps its 6.7 us and comes less often, down
to 1.65 kHz.

**The low end and the default, corrected (the same day):** on the device the light is there at 7 % of that scale and
gone at 6 %: on-times of 2.1 and 1.9 %, pulses of 6.7 us at 3.15 and 2.85 kHz. So a pulse has to be long
enough and the next one near enough. 1 % is an on-time of 2.5 % now, at 3.75 kHz, 0 is dark, and the scale goes from
there to 100 % with the same even steps. The default was too dim: 33 % on, after 62 % before the new scale. It is 70 %
now, which is 49 % on; the stock firmware's levels are 15 to 60 % on, with a sixth of 5 %. An app shows a brightness
on trial with `SYSI_LIGHT_TRY` (`services/light`, `munix/light.h`: for any firmware): it isn't saved, and the saved
one comes back by itself. A saved 0 isn't taken up at the next start (70 % then), so switching off and on brings the
picture back. **To be seen on the device:** the light at 1, and is anything heard from it in headphones.

**0 is never saved (2026-12-29):** the lowest brightness to set is 1 %. A dark screen could still be confirmed by somebody who doesn't
see what they confirm. The settings refuse a 0 now, and a 0 from an earlier version becomes the default. An app can still switch the light off, with
`SYSI_LIGHT_TRY`, for a minute at most. On the player's first long run on battery the light went out one step lower than on the
day before: lit at 5 % of the older scale and gone at 4 %, on-times of 1.8 and 1.7 % (2.1 and 1.9 % then). The pulses come from a
hardware counter on the crystal's clock, which stays the same while the screen is on, so the light's own driver must have changed: with the
battery (3.87 V, after a full one) or its warmth [not told apart yet]. **The same day:** most likely the voltage. With the USB cable in, the
light is weaker below about 10 % of the older scale, and at the lowest step that is lit it goes out; above that no difference is seen.
On a battery that wasn't full, with the cable in, it was lit at 5 % and gone at 4 %. Today's 1 % is an on-time of 2.5 %, more than
any of these needed. **Seen on the device the same day:** with a full battery and the cable in (4.30 V) the older scale was lit at 7 % and
dark at 6 %, as without the cable. Today's 1 % stays lit on a full battery, with the cable and without it.

**The frame buffer is lent while the screen is off (2026-12-28; ap30emu, not on the device yet):** snapshots of all memory
showed about 260 of 1,024 KiB idle with the screen off and music playing, more than half of it the frame buffer. Now the UI
releases it when the screen goes off, and it goes to a pool of the kernel (`kernel/mem`, `munix/mem.h`), 138 KiB of it; the
base takes it back when the screen comes on or when it has something to show itself. Nobody borrows it yet. Tried with a
borrower that wrote noise into it: 40 times off and on, switching off, and the UI ended twice, all while it was lent.
Pictures and sound were the same as before; the light comes on up to 20 ms later, as it waits for the first new picture
(100 ms at most).

**The interface borrows memory instead of keeping it (2026-12-29; ap30emu, not on the device yet):** what the UI app doesn't declare is a
pool behind it (`services/appmem`, app ABI 1.4), 30 KiB today. It takes 27 of them at most: 12 while a cover is decoded, 7 for
the song page's packed cover, 8 for letters from a font file. The first goes back at once; the other two are caches, given
back when somebody asks for memory and nothing on the screen needs them. Nobody asks yet. The build stops when the app
leaves less than those 27 (`arena_pool` in `image.toml`).

**No wrong picture between two songs (2026-12-29; ap30emu, not on the device yet):** a song chosen in a list opened the page of the
song before it for a moment; the page has the chosen title at once now, and the cover and the rest as soon as they are there. With
the library's files switched on, the page after a start first gave the song's place in its folder and then its place in the list
it was played from; the player says that the place is about to change (`pl_status.place_soon`, 3 s at most), and the page leaves
it out until then. While the folders are looked through, the library counts the songs found, so that the screen shows something
is happening. Next and Previous pressed before the list is there wait for it, and what is stored for the next start is
always of one song (M-097, M-098).

**The first play (same day):** the title used to appear 0.9 s after Play from a 200-track folder: the player task
waits 500 ms after the DAC's first output-on (as stock, design review A7) and named a track only once its audio
played. It now names the coming track at once: the title 0.15 s after Play. Fixed the same day (found by review): in that window a skip, seek or resume reported frame 0, not its target, so a second seek or a Previous would have started from 0 and the resume point could have been saved as 0; it now reports the target (after a reset the now-bar shows the resume time at once). A noise track showed that nothing of
the track is lost to that wait but the DAC's 37 ms ramp-in.

**Fonts beyond ASCII (same day, F-006, D-035):** at boot the base looks for the first `.mfnt` file in `MUNIX/FONTS` (since 2026-12-28 `.munix/fonts`, a hidden folder) on
the internal user volume, then on the microSD, maps it through its extents and reads it through that volume's block
server; the font service (on the browser's server task, so every volume read stays in one task) serves the UI app's
glyphs. A card holding the font file can be pulled: the service drops it and looks again when the card is back. The
font file (GNU Unifont and Noto Sans CJK JP, built with `tools/fontfile.py`) is not in the repository: it is built
from the downloaded fonts, with their licence texts beside it. ap30emu: the font file on the internal volume, an
exFAT card with Japanese folder names: the folder list and the title bar draw them (retro: Unifont).

**About (same day):** Settings → About lists the kernel's and the player's versions (both 0.1.0-dev until a
release is tagged; D-024), the uptime, the battery, the player's underruns and skipped files and the storage read
errors, read from the system and player pages (the system page gained the versions and the read errors, still
version 1), redrawn each second while it is open. The image header carries the player's version (0.1.0).

**The internal volume (same day, ap30emu 0bb27f5 with `--internal-dir`):**
* No card, the M8B set on the internal volume: Folders opens its root (no list with one volume), MUSIC, the first
  track plays (-66.0 dBFS, as from the card).
* Both (the 200-track set on the card, M8B inside): Folders shows microSD and Internal; Internal, M8B, the first
  track plays. The card pulled at 9 s and put back at 18 s: the level stays at -66.0 dBFS every second of the
  recording. After the pull the list folds to the internal root, and Back from there goes to the menu; once the
  card is back, Folders shows both again.
* Playing from the internal volume, then a reset: the player comes back on the same internal track, playing.
* (Before the arena change the image booted to a black screen: the loader refused the grown UI app.)

## Build
`SOURCE_DATE_EPOCH=1795564800 make PRODUCT=products/ap30-player/image.toml` gives `build/ap30-player/AP30PLAY.IMG`.

Image sha256 38548beed50b8a82a589007dbccf244fac6216d213a80aac79f8b32b0d6a1f57. The version before
this one is 6d2339030ea94ecd9a74e9934bd7dcaa9c3c47c46c25a197a42a20aaa5db3238.

Image with Japanese sha256 70a1b422b3732bcd40d3dcd291b560febc186201926550025373558ef19ffa76 (2027-01-02: the first one: the search
finds names in kanji by how they are read).

## Runs
2026-12-27, an earlier build with the kept settings (sha256 8f3002c9...), the same owner and card: theme, key actions and
settings stay after switching off, as far as tried.

2026-12-27, the image of this commit (sha256 4441ea05...), the same owner and card (queue row 34):
* **The key actions work;** their owner has nothing to change for now. No detail yet on how long a hold should take.
* Lowering Max volume, high sample rates while scrolling and the covers: no fault reported, nothing said about each.

2026-12-27, the image of munix 22b9836 (sha256 1809dd8e...), the same owner and card: 1 h of use with 0 underruns, 0
skipped files and 0 read errors (About).

2026-12-27, the image of this commit (sha256 08ed5128...), the same owner and card (queue row 33, its first part):
* **USB power arriving during playback (F-012, M-044):** the sound is back when the countdown ends, so the 5 s stay.
* **Play during the countdown:** the track runs on without sound until the output returns; as intended, and accepted
  by its user. (Changed the same day at the user's wish: the player now stays paused until the output is back, above.)
* The settings, the theme among them, were back at their defaults after the update: they live in RAM until the flash
  store is switched on (M12b).
* The pause and the countdown's end work with the screen off too.
* Not tried yet: ten insertions in a row.

2026-12-27, the image of munix 970e4f5 (sha256 46738a59...), the same owner and card:
* **As expected, by its user's word:** Now playing opens at once and the cover fills in line by line; the volume
  overlay shows with the wheel on volume only; several quick presses of Next; the card pulled while a cover was
  loading: the song resumes once it is back and the cover loads again from its start.
* **Found:** the underruns count rises by one at Next, Previous and a card's return without anything to hear (M-041);
  USB power silences the output for 4 to 5 s (M-044); the screen went off once by itself, which may have been the
  timeout (M-045).

2026-12-27, the image of munix de5b026 (sha256 ced58204...), further use: the card pulled during playback pauses, and
the song goes on at the same time once it is back.

2026-12-26, the image of munix de5b026 (sha256 ced58204...), used by its owner with their own card:
* **As expected:** the battery level after a start on USB power (M-033); the wheel before the first track (M-034); the
  time after a pause (M-035); Function to Now playing and back; About's values while scrolled (M-036, by the user's
  impression); track 128 into 129 without a gap, as far as heard.
* **Found:** Now playing opens about 2.4 s after the key with a cover, the screen before it standing still meanwhile;
  a theme's number is missing beside a title of two lines; the volume overlay shows only with Wheel = Volume + lists.

2027-01-02, the image of munix 6493fcb (sha256 5ce6d73f...), the same owner and card, two apps copied into a folder "Apps" on the card:
* **Snake for the virtual machine (`apps/snake_vm`) opened from the card and played**, smoothly by feel; nothing was measured.
* **The same game as plain native code was refused**, as it should be.
