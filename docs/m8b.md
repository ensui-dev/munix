<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M8b, part 1: the audio engine on two cores, with a WAV module (M8; architecture § 3.4, § 7)

M8a played WAV files on core A alone. M8b moves decoding to core B, as the architecture intends: core A reads the
files and runs the output, core B runs codec **modules** that are loaded at run time. Part 1 builds the whole path
with a WAV module; part 2 adds our own FLAC decoder (decision D-014) as a second module on the same path.

## New parts
* **Module container and ABI** (`coreb/include/munix/coreb_module.h`, module ABI 1.0). A module is linked with its
  code at 0 and its data at 0x40000000 (`coreb/modules/module.ld`), with the relocations kept. `tools/mkmod.py`
  turns the ELF into an `.mmod` file: a 64-byte header (magic, ABI, name, formats, sizes, entry offset, CRC-32),
  the code image, the data image and the relocation words. Only absolute word relocations need the loader; a
  PC-relative relocation that crosses from code to data, or any other type (e.g. MOVW / MOVT pairs), is refused
  with the section and symbol named. The module's entry table: `probe`, `open`, `decode`, `seek`, `close`. Output:
  int32 MSB-aligned samples, interleaved. The executive's service table gives the module `read`, `skip`, `pos`,
  `log`, `time_us`; nothing else.
* **Build:** components of layer `codec-module` with `core = "b"` and a `[module]` table (name, formats) build into
  their own ELF and `.mmod`; an image embeds them with `.incbin` between `rk_mod_<name>_start` / `_end`
  (`tests/images/m8b/modules.S`). mkimage's storage check skips embedded core-B binaries (their bytes are core-B
  code, not core-A literal pools).
* **Loader on core A** (`rk_coreb_module_place`, `soc/rknanod/coreb/coreb_mod.c`): checks magic, version, ABI,
  sizes against the slot and the CRC; copies the code into a HIGHRAM0 code slot and the data into the matching
  HIGHRAM1 data slot, zeroes the bss, applies the relocations; then `COREB_R_MODULE` registers it with the
  executive, which checks the entry table's magic and ABI.
* **WAV module** (`coreb/modules/wav`): 816 bytes of code, 4 KiB of bss. RIFF / WAVE, PCM or EXTENSIBLE with the
  PCM sub-format, 16 / 24 / 32 bit, mono or stereo; seek by byte arithmetic.
* **The executive's audio engine** (protocol 2.0, `coreb_proto.h`, `coreb/exec/exec.c`, 3.5 KiB):
  * core A writes each file's bytes into the **input ring** (64 KiB, HIGHRAM1) and queues it as a stream
    (`COREB_R_OPEN`: id, format, its first input position, length);
  * core B opens the stream with the module for its format and decodes 512 frames at a time into the **PCM ring**
    (8192 stereo frames of 32-bit words, 64 KiB, HIGHRAM1), which DMAC1 plays to I2S1; the free-running counters
    `in_wr` / `in_rd` and `pcm_wr` / `pcm_rd` in the control block are the only shared state (core A never trusts
    core B's indices, and the reverse);
  * events: `COREB_E_SEGMENT` (where a stream's audio starts in the PCM ring, its format), `COREB_E_END` (status,
    last frame), `COREB_E_FORMAT` (a new rate: core B waits);
  * **gapless:** a stream at the rate already playing goes right behind the previous one;
  * **rate change:** core B keeps silence behind the old rate's last frame and waits; core A lets the ring play
    out, re-clocks, restarts the DMA at a ring boundary and answers `COREB_R_GO` with the frame it restarted at;
  * `COREB_R_SKIP` drops a stream whose rate the output cannot do, without touching the queued audio;
  * `COREB_R_FLUSH` and `COREB_R_SEEK` interrupt a module call that waits for input; both put the new data 1024
    frames after the play position with silence in front of it;
  * core B is idle in WFI whenever there is nothing to do; the A→B doorbells are channel 0 (commands) and
    channel 1 (input added / PCM played).
* **Core A test program** (`tests/images/m8b`): the M8a storage and UI, the stream service, the output and the
  engine control. Skip = FLUSH + OPEN. Seek = FLUSH + OPEN + SEEK, the module turns the frame into a byte offset.
  **Pause** keeps the DMA and I2S running (so no underrun and no question of L/R alignment, audio.md A16): the
  DAC mutes and core B plays silence; resume opens the track again and seeks to the frame that was playing. The
  DAC unmutes when the play position reaches the first new frame, so stale and lead frames pass muted.

## Keys
Play: pause / resume. Right / Left: next / previous track (previous restarts the track when more than 3 s in).
Up / Down: seek +10 / -10 s. A: repeat one. B: DAC soft mute. Wheel: volume, -80 to -20 dB. Function: page.

## Screen
1 track, format, position, volume; PCM ring fill (ms) and input ring fill (KiB); **core B's decode load** (% of
its time in `decode()`), the slowest decode call, input waits; underruns seen by core A (DMA past core B's write
position while a stream plays, plus the I2S flag) and by core B (resyncs while decoding); card reads; the frame
rate over 10 s windows; the soak. 2 log. 3 the folder's files with rate / bits or the reason a file was refused.

## Test files
`python3 -I tests/images/m8a/mkwav.py OUTDIR M8B` writes the M8a test set into `OUTDIR/M8B/`: one 441 Hz tone in
three gapless files, one file per format, three files that must be refused. Copy the `M8B` folder to the card's
root and add your own WAV files.

## Procedure
Run M3b first: M8b streams the PCM ring from HIGHRAM1, which is what M3b's soak tests (risk R2).
1. **Earphones on the 3.5 mm plug, not in or on the ears.** Nothing on the 4.4 mm jack.
2. Loader mode. FW1 holds Aerogel: save the 1 MiB that M8b overwrites, then flash:
   ```
   rk tur
   rk rr 0 0x800 $T/fw1_head_before_m8b.bin
   head -c 1048576 build/m8b/M8B.IMG > $T/m8b_fw1.bin
   rk wl 0 $T/m8b_fw1.bin --yes --fw-zone && rk reset
   ```
3. Page 2: "CORE B READY, MODULE WAV 816+4116 B", the folder and the files. Listen through one loop of the test
   files (about 2 minutes): the three gapless files sound like one 60 s tone; each rate change is a short silence.
   Photograph pages 2 and 3.
4. Keys as listed, each a few times; photograph page 2.
5. Your own music for a few minutes, hi-res if you have it; photograph page 1 (decode load, PCM fill).
6. Soak: a 44.1 kHz track with A (repeat one), 30 minutes; photograph page 1 when it shows 30 MIN CLEAN.
7. Leave with the 8 s Power hold, cable in, D-pad Right held; restore FW1:
   `rk wl 0 $T/fw1_head_before_m8b.bin --yes --fw-zone && rk reset`.

## Pass criteria
* Core B starts, the module loads; every playable test file plays at its rate and pitch; the three bad files are
  refused with their reasons.
* The 60 s tone is unbroken by ear (gapless across the core boundary).
* Pause / resume continue from the same place; skip and seek work; no click louder than the music.
* No underrun on either side, no stopped ring, no ASP error bit over the 30-minute soak.

## Emulator pre-check
ap30emu, `--headless`, the test set as `--sd-dir`, 120 s unattended and a scripted key run:
* Core B READY, module placed and registered. One loop of the folder: 11 files, re-clocks at 88.2 / 96 / 192 /
  44.1 kHz, the float and the broken file refused ("FORMAT NOT SUPPORTED"), the 22.05 kHz file refused ("RATE"),
  then the folder starts again.
* The recorded output: the 441 Hz tone for 60 s with no discontinuity at the 20 s and 40 s joins.
* Core B's decode load 7 % at 44.1 kHz / 16 bit (the emulator runs core B at 48 MHz here), slowest decode call
  1.5 ms; underruns 0 + 0 on core A, 0 on core B, no stopped ring, no gap, no emulator warning.
* Keys: pause at frame 90368 and resume at frame 90368; seek +10 s, next, previous, seek -10 s, repeat one, mute;
  each jump is 80-100 ms of silence and nothing else.

Found and fixed in the pre-check, before any device run:
* The zero-fill core B wrote before a rate change could land on queued, unplayed frames when the ring was full
  (11 ms of silence near the end of a track). Core B now keeps silence only in the free part of the ring while it
  waits for GO.
* Refusing a stream at an unplayable rate used FLUSH, which also threw away the queued end of the previous track.
  New command `COREB_R_SKIP` ends only the waiting stream.
* After a skip or seek, about 9 ms of stale audio could play: core A unmuted when the segment event arrived and
  core B placed its silent lead from a play position up to a few ms old. Core A now publishes a fresh position
  before FLUSH / SEEK and unmutes only when playback reaches the segment's first frame; the lead is 1024 frames.
* Pausing by suspending the DMA let the I2S FIFO underrun mid-frame, which may swap left and right on the device
  (audio.md A16, unknown). Pause now keeps the output running (see above).
* Core A counted the drain before a rate change as an underrun; it now counts only while a started stream has not
  ended. Core B counts a resync only while decoding.

Image sha256 ca3b5ac1c3a121c13d9902f6a12c931be7994949e0894fc88236040b9e68d00c (`SOURCE_DATE_EPOCH=1795564800 make PRODUCT=tests/images/m8b/image.toml`).

## Runs
None yet.
