<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# M8b: the audio engine on two cores, WAV, FLAC and MP3 modules (M8; architecture § 3.4, § 7; D-014, D-015)

M8a played WAV files on core A alone. M8b moves decoding to core B, as the architecture intends: core A reads the
files and runs the output, core B runs codec **modules** that are loaded at run time. Part 1 builds the whole path
with a WAV module; part 2 adds our own FLAC decoder (decision D-014) as a second module on the same path; part 3
adds our own MP3 decoder (decision D-015) as a third. Two module slots hold any two of them: WAV and FLAC to start
with; a track in a third format loads its module into the slot whose module is not decoding. A switch between
resident modules costs nothing: a WAV, an MP3 and a FLAC file at the same rate follow each other without a gap.

**Since M10b part 2 (2026-12-20)** the engine's core-A side is the player service (`services/player`), unchanged in
behaviour; this image is that service under the test page below, with the card read directly (it is the only
reader). Checked in ap30emu against the image before the move: the same log and counters on the same key script.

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
  * `COREB_R_FLUSH` and `COREB_R_SEEK` interrupt a module call that waits for input; both put the new data after
    the play position with silence in front of it: rate / 32 frames (31 ms, at least 1024) after a flush, 6144
    frames after a seek (part 3: the input ring starts empty and a module may decode a few frames before the
    target);
  * core B is idle in WFI whenever there is nothing to do; the A→B doorbells are channel 0 (commands) and
    channel 1 (input added / PCM played).
* **FLAC module** (`coreb/modules/flac`, part 2): our own decoder, written from the FLAC format specification
  (IETF RFC 9639), no code from any other decoder. 6.0 KiB of code, 41 KiB of buffers in its data slot and 32 KiB
  (the second channel's samples) behind its code.
  * 1-2 channels, 4-24 bits, blocks up to 8192 samples (every size the reference encoder uses by default, the
    streamable subset at <= 48 kHz, and what ffmpeg writes up to 96 kHz; M-049); fixed and variable block sizes; every
    subframe type, both residual codings, escaped partitions, wasted bits, all stereo modes; an ID3v2 tag in front is
    skipped. Larger blocks and 32-bit files are refused with a reason.
  * Frames are found by their sync code and checked with the header CRC-8 and the frame CRC-16; a damaged frame
    plays as silence, decoding goes on at the next one.
  * Speed: the input is a byte buffer read through unaligned big-endian word loads at a bit position, Rice codes
    with CLZ and one load per residual in the common case, samples decoded in place, 32-bit LPC sums whenever the
    precision allows (64-bit SMLAL otherwise), the hot loops at -O2.
  * Seek: the target is bracketed by SEEKTABLE points (or the first frame and the end of the stream), the byte
    position interpolated and moved two maximal frames earlier; whole frames before the target are then skipped
    by their headers without decoding, and the samples before the target are dropped in its frame. Frame-exact.
  * Executive services: module ABI 1.1 adds `svc->size()` (the stream's byte size, for seeking without an index);
    1.2 (2026-12-20) adds `svc->hifi_lpc()` and `svc->accel()`: the LPC filter on HIFIACC for orders 3-32, used when
    core A chooses it (executive protocol 2.3, `accel_mode`; a device experiment, [design_review.md](design_review.md)
    A3, run in M12a). The CPU path stays the default.
* **MP3 module** (`coreb/modules/mp3`, part 3): our own decoder for MPEG-1 and MPEG-2 Layer III and the MPEG 2.5
  extension (8 to 48 kHz, mono and stereo, CBR and VBR), written from the standards (ISO/IEC 11172-3, 13818-3) and
  the MPEG 2.5 syntax description, no code from any other decoder. 41 KiB of code, 42 KiB of buffers.
  * Tables: the standards' data tables (Huffman codes, scale factor bands, the synthesis window, pretab, the
    scale-factor lengths) are parsed from the standard documents by `tools/gen_mp3_std.py`, which checks every code
    table (lengths, prefix-free, the Kraft sum) and records the documents' SHA-256; every computed table (x^4/3,
    cosines, windows, stereo factors) comes from `tools/gen_mp3_tables.py`. The documents themselves are not in the
    repository.
  * Integer only: the spectrum in Q26, Huffman decoding by multi-level lookup tables (6-bit root, 4-bit
    sub-tables), requantisation by a 1024-entry x^4/3 table with interpolation for escape values; joint stereo (M/S
    and intensity, MPEG-1 and MPEG-2 rules), alias reduction, the IMDCT through an 18-point DCT-IV (a 9-point FFT
    split 3 x 3 between two rotations, then the 36-point unfolding), subbands above the last nonzero line skipped,
    the synthesis matrixing as a fast 32-point DCT-II (Lee's even / odd split) read with its symmetries, then the
    window. About 1/10 of the multiplications of the direct transforms. The window keeps its 16-tap sums in
    registers (V stored by output index, outputs j and 32 - j sharing their loads; a Thumb-2 kernel, the same exact
    sums as the C code the host runs), the bit reader loads whole words, requantisation works per band.
  * The bit reservoir across frames; a frame whose reservoir data is missing (after a seek or damage) plays as
    silence. Frames are found by their header and confirmed by the next one; CRC-protected frames are accepted
    (the CRC is not checked); a damaged frame is silence, decoding goes on at the next one. An ID3v2 tag in front
    is skipped.
  * **Gapless:** the encoder's delay and padding from the LAME tag in the Xing / Info frame (plus the decoder delay
    of 529 samples) are cut, so an MP3 joins the next track like a WAV or FLAC file.
  * Seek: CBR files by arithmetic, frame-exact (the decode starts a few frames earlier to refill the reservoir and
    drops the samples before the target); VBR files through the Xing table of contents (the position is approximate,
    as with every TOC-based seek).
* **Core A test program** (`tests/images/m8b`): the M8a storage and UI, the stream service, the output and the
  engine control. Part 3: the system clock is switched to 200 MHz at boot (the M4D / M4N setting, before any task
  starts), so core B runs at 100 MHz; the screen shows both clocks.
* **Re-clock** (part 3; M9 item "rate changes"): M7b measured 137-146 ms per rate change. The DAC's rules are fixed
  (DS1156F2 § 4.1.7: the serial port, and so `ASP_SPRATE`, may change only after `PDN_HP` and PDN_DONE; § 5.6.1:
  12 ms after power-up). What the old sequence added: a 30 ms wait for a soft-ramped mute, then PDN_DONE about
  50 ms later. M7c saw PDN_DONE at once after a 150 ms mute wait, so the PDN_DONE time looks like the mute ramp
  finishing [inferred]. At a re-clock the ring has played out and the DAC gets silence, so M8b now mutes
  **immediately** (`PCM_SZC` = 00, allowed with the output on, § 4.1.7), polls PDN_DONE every 0.5 ms, waits 1 ms
  instead of 20 for the I2S FIFO to fill, and runs the I2C bus at 400 kHz as stock does (was 100 kHz). Soft ramping
  comes back after the output is on. Each phase is timed: the log shows `RECLOCK n MS: OFF a (PDN k POLLS) START b
  ON c`, page 1 `RECLOCK LAST n MAX m MS OFF a MS`. Expected on the device: about 20-25 ms if PDN_DONE follows the
  immediate mute at once, about 70 ms if it takes its 50 ms anyway. Skip = FLUSH + OPEN. Seek = FLUSH + OPEN + SEEK, the module turns the frame into a byte offset.
  **Pause** keeps the DMA and I2S running (so no underrun and no question of L/R alignment, audio.md A16): the
  DAC mutes and core B plays silence; resume opens the track again and seeks to the frame that was playing. The
  DAC unmutes when the play position reaches the first new frame, so stale and lead frames pass muted.

## Keys
Play: pause / resume. Right / Left: next / previous track (previous restarts the track when more than 3 s in).
Up / Down: seek +10 / -10 s. A: what repeats: the folder (at the start), the song, nothing (it stops after the last song). B: DAC soft mute. Wheel: volume, level 0 (silent) to 81 (-80 to -20 dB; it starts at 41, -40 dB). Function: page.

## Screen
1 track, format, position, volume; PCM ring fill (ms) and input ring fill (KiB); **core B's decode load** (% of
its time in `decode()`), the slowest decode call, input waits; underruns seen by core A (DMA past core B's write
position while a stream plays, plus the I2S flag) and by core B (resyncs while decoding); card reads; the frame
rate over 10 s windows; the soak; the last and the longest re-clock. 2 log. 3 the folder's files with rate / bits or the reason a file was refused.

## Test files
`python3 -I tests/images/m8a/mkwav.py OUTDIR M8B` writes the M8a test set into `OUTDIR/M8B/`: one 441 Hz tone in
three gapless files, one file per format, three files that must be refused. Then turn some of them into FLAC with
the reference encoder, so codecs alternate (for example `flac -8 -o 02_GAPLESS_B.FLAC 02_GAPLESS_B.WAV`, then
delete the WAV; the same for 04, 06, 07, 08), so the 60 s tone runs WAV -> FLAC -> WAV. Copy the `M8B` folder to
the card's root and add your own WAV and FLAC files (CD rips at -5 or -8, hi-res FLAC if you have any).
For part 3, encode one gapless file as MP3 with LAME (`lame -b 320 02_GAPLESS_B.WAV 02_GAPLESS_B.MP3`, then delete
the WAV), so the tone runs WAV -> MP3 -> FLAC, and add a few of your own MP3 files (CBR and VBR).

**To do (from M11a R1, 2026-12-21):** a test file whose playback position can be heard, for example a tone that
steps up a semitone every second or a counted beep pattern, so a listener can tell whether a resume (M11a) or a seek
lands where it should. The gapless tone files cannot show it: every position sounds the same.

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
3. Page 2: "200/100 MHZ CORE B OK" and "MODULES WAV 0K, FLAC 5K, MP3 34K", the folder and the files. Listen through one loop of the test
   files (about 2 minutes): the three gapless files sound like one 60 s tone; each rate change is a short silence.
   Photograph pages 2 and 3.
4. Keys as listed, each a few times; photograph page 2.
5. Your own music for a few minutes, WAV, FLAC and MP3, hi-res if you have it; photograph page 1 at a 44.1 kHz
   FLAC, a 96 kHz and a 192 kHz one, and at a 320 kbit/s MP3 (core B's decode load, the slowest decode call, PCM
   fill). Seek and skip inside a FLAC track and inside an MP3 track.
   **Re-clock:** let the test folder loop once more (it changes rate five times); photograph page 2 (the `RECLOCK`
   lines) and page 1 (`RECLOCK LAST / MAX`). Listen at each rate change for a click.
6. Soak: a 44.1 kHz track with A (repeat one), 30 minutes; photograph page 1 when it shows 30 MIN CLEAN.
7. Leave with the 8 s Power hold, cable in, D-pad Right held; restore FW1:
   `rk wl 0 $T/fw1_head_before_m8b.bin --yes --fw-zone && rk reset`.

## Pass criteria
* Core B starts, the modules load; every playable test file, WAV, FLAC and MP3, plays at its rate and pitch; the
  bad files are refused with their reasons.
* The 60 s tone is unbroken by ear (gapless across the core boundary and across the WAV / MP3 / FLAC switches).
* No underrun at the start of a hi-res FLAC track, after a seek or after a skip.
* Re-clock: no click, no `LATE` in the `RECLOCK` lines; the time is a measurement (target < 30 ms, M9), not a pass
  condition for this run.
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

Part 2 (FLAC), host and emulator:
* Host (`tools/tests/test_flac_host.py`, `tests/host/test_flac.c`, AddressSanitizer and UBSan): the module decodes
  bit-exact (the MD5 of the decoded audio equals the one the encoder stored) for 22 reference-encoder settings
  (`-0` .. `-8`, `-e -p`, independent / adaptive stereo, block sizes 192, 4608 and 8192, LPC order 32 with `--lax`,
  quantisation precision 15, Rice partition order 8; 8, 16 and 24 bit; mono and stereo; 22.05 to 192 kHz), wasted
  bits, streams of 1 / 7 / 191 / 4097 frames, and ffmpeg's independent encoder (three settings). Seeks with and
  without a SEEKTABLE return the same samples as a straight decode from the requested frame. 32-bit files are
  refused; damaged and truncated files decode without a fault.
* Emulator: the 60 s tone across WAV -> FLAC -> WAV without a discontinuity; seek, skip and pause inside a FLAC track
  with no underrun, each jump 80-100 ms of silence; pause resumed on the exact frame. Core B's decode load (48 MHz
  in the emulator; the device runs core B at up to 100 MHz): 24-bit / 96 kHz FLAC (-8) 32 %, 24-bit / 192 kHz FLAC
  (-5) 46 %, the slowest decode call 14 ms (a whole 4096-frame block).
* Found and fixed: the decoder's need() read a wrapped (unsigned) byte count once the position passed the end of the
  buffer; its sanity bound on a Rice unary run was far too low for a square wave; the last frame of a stream could
  not be decoded because the decoder asked for more lookahead than the stream had left; a seek decoded and threw
  away up to 10 s of audio in one call (the ring ran dry): now interpolated plus header-only skipping; the first
  block of a hi-res stream took longer to decode than the 1024-frame lead lasted: the lead after a flush or a
  re-clock is now rate / 32 frames (31 ms). In the executive, the input copy (28 % of core B's time, byte by byte)
  and the PCM packing were rewritten (word copies, contiguous runs, -O2): 53 % -> 46 % at 192 kHz.
* Left for the device: the emulator's cycle costs are approximate (T10 will calibrate them); further speed work
  (hand-written kernels, the HIFI accelerator for the LPC filter) waits for real timings.

Part 3 (MP3), host and emulator:
* Host (`tools/tests/test_mp3_host.py`, `tests/host/test_module.c`, AddressSanitizer and UBSan), against ffmpeg's
  floating-point decoder: 16 LAME encodings (CBR 32 to 320 kbit/s, VBR, mono, joint and plain stereo, no
  reservoir, CRC, MPEG-2 at 24 / 22.05 / 16 kHz, MPEG 2.5 at 12 / 11.025 / 8 kHz) are within the standard's full
  accuracy limits (ISO/IEC 11172-4: RMS error below 2^-15 / sqrt(12), no sample off by more than 2^-14); an ID3v2
  tag in front; the gapless length equals ffmpeg's; CBR seeks return the same samples as a straight decode from the
  requested frame (0, 1, 1151, 1152, 5000, 44100, 100000, 200000); VBR seeks and damaged or truncated files run
  without a fault.
* Emulator, core B at 100 MHz: the 60 s tone across WAV -> MP3 -> FLAC without a discontinuity; seek and skip inside
  an MP3 track with no underrun; the 24 kHz MP3 refused ("RATE"). Core B's decode load: MP3 320 kbit/s 44.1 kHz
  65 % (slowest call 19.8 ms; 31 % after the speed work below), MP3 VBR 48 kHz 58 %, FLAC 24-bit / 96 kHz 15 %, FLAC 24-bit / 192 kHz 22 %.
* FLAC again, 2027-01-01 (M-186): those shares came from simple test tones. With music-like signals and noise, `flac -8`,
  24-bit / 192 kHz took 73-93 % of core B at 100 MHz and two of four files ran dry; in blocks of 8192 samples a block took
  44-53 ms to decode and lasts 42.7, so all four dropped out. The prediction filters are now written in Thumb-2 (four products at
  a time by load-multiple, no counting inside a sum) and the frame's CRC takes four bytes at a time: 65-84 %, none of the four
  ran dry; blocks of 8192 samples with orders up to 12 take 35-38 ms and play complete. Order 32 in such blocks (44 ms) still
  drops out. CD quality: 10 % -> 8 %. The module grows by 360 bytes of code and 1.5 KB of tables. ap30emu; not measured on
  the device. `tools/tests/test_flac_arm.py` runs the module's Thumb-2 build against the C form for every order from 1 to 32.
* One EQ band on top of such a file ran it dry, so the EQ stays off for stereo FLAC with more than 16 bits above 96 kHz
  (M-187), and the player says so, as for DSD.
* Found and fixed: escape values above 8191 overflowed the x^4/3 table (now interpolated and clamped at the format's
  maximum, 8206); the requantisation product overflowed 64 bits for large global gains (now pre-shifted); a cut last
  frame read past the buffer; CBR seeks landed one frame off (offsets now from the bitrate, and frames that cannot
  be decoded for lack of reservoir data count as output). The first version used the direct transforms: 97 % load
  with core B at 48 MHz and underruns; the fast IMDCT and synthesis, skipping silent subbands and the 100 MHz
  clock brought it to 65 %. After a seek, an MP3 needed longer than the 31 ms lead (an empty input ring, then the
  frames that refill the reservoir): the seek lead is now 6144 frames.
* Speed (2026-12-20), emulator, core B at 100 MHz, a 40 s 320 kbit/s joint-stereo MP3 of pink and white noise with
  two tones (the hardest kind of file for the Huffman and synthesis stages): core B's decode load **77 % -> 37 %**,
  slowest decode call 21.3 -> 11.8 ms, underruns 2 -> 0. Where the time went before (PC samples): synthesis 48 %
  (window 34 %, its DCT 14 %), the bit reader 13 % (not inlined, four bounds checks per read), IMDCT 13 %,
  Huffman 7 %, requantisation 6 %. Changes: the synthesis window stored by output index with each value at two
  ring positions, so the 16 taps of an output lie at fixed offsets and the sums stay in registers, using
  V[32 - j] = -V[j] and V[64 - j] = V[32 + j] to share every load between two outputs (a Thumb-2 kernel; GCC
  spilled the shared values); the 32-point DCT unrolled; the bit reader as one unaligned word load and REV, with
  32 zero bytes after the reservoir and the Huffman loops stopping at the part's end (memory-safe on damaged data
  without a check per byte); IMDCT rotations as one SMULL + SMLAL with a single rounding; requantisation's
  exponent work once per band; the alias butterflies only up to the last nonzero subband; SSAT for the output
  clamp. The synthesis, bit reader, alias and output changes give bit-identical output; the IMDCT and
  requantisation changes round once instead of twice, and every host case moved slightly closer to the reference
  (320 kbit/s: RMS error 0.215 -> 0.208 of the limit, maximum 0.267 -> 0.237). Checked: the 16 host accuracy cases,
  `tools/tests/test_mp3_arm.py` (new: the Thumb-2 build run under qemu-arm gives the host build's output exactly;
  skipped without qemu-arm, path in `QEMU_ARM`), 10 min of libFuzzer (168,096 inputs, clean), and the 60 s tone
  across WAV -> MP3 -> FLAC in the emulator (0 underruns, no gap; the joins unchanged, the residual there comes
  from the encoder's edges). Left: the 32-point DCT still spills (about 1/3 of the synthesis time); the device
  run gives the real figures. An iterative DCT on two ping-pong arrays (2026-12-21, bit-identical) measured slower in
  ap30emu (synthesis 428k → 565k profile samples, its copies became memcpy calls): the unrolled form stays.
* Re-clock, emulator: 70 ms (OFF 50 with 69 PDN polls, START 6, the remaining ~14 ms the output-on step) with the
  emulator's first DAC model, which raised PDN_DONE a fixed 48 ms after `PDN_HP`. Since ap30emu 3a10cc3 the model
  follows M7b / M7c (PDN_DONE when the mute ramp has finished; an immediate mute has none): **22 ms** (OFF 2). The
  device run decides which holds.
* The draft of ISO/IEC 11172-3 used for the tables says that the short blocks of a mixed block start at scale
  factor band 4; the published syntax and every encoder use band 3. The decoder follows band 3.

Found and fixed in the part 1 pre-check, before any device run:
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

Image sha256 13c8b5c6007b8cf548ce792d5c5530f0c13f58540c083a4e2682135f6a4923d0 (2027-01-02: shared code only: the table for checksums is smaller, and they stay the same; 2027-01-02: shared code only: the card driver can keep a read open for the next one; 2027-01-02, later: shared code only: the tags for sorting are recognised, which only the music library uses; 2027-01-02: shared code only: a failed read of the DAC is tried again the same way (M-214); a folder whose chain is a ring ends with an error (M-216); 2027-01-02: shared code only: the watchdog's start takes a warning from before a restart back (M-213); 2027-01-02: shared code only: the player can switch the amplifier on again after a warning that ended well (M-210); a PLL that doesn't lock is powered down again (M-211); 2027-01-01, last: shared code only: the DSD decoder's faster filters, and the player leaves the EQ on beside DSD64 (M-201); before: shared code only: the panel gets its 120 ms after a reset, and the reset comes 90 ms earlier; the kick reads the warning flag (M-204); 176.4 kHz at its right speed (M-202); the player can switch between two outputs, each with its own volume; 2027-01-01, with HIFIACC in the player: shared code only: a FLAC decoder that goes on by itself if HIFIACC fails, and the EQ beside 24-bit FLAC above 96 kHz while HIFIACC works (M-187); 2027-01-01, last: shared code only: the chip's set-up code is smaller through other compiler settings; a longer wait for the DAC to go down (T22); switching off waits for the DAC (M-200); a place for test logs in the area; core B: no lost signal before it sleeps (M-189), an empty sound buffer after a crash (M-194), no lost samples at a song's start (M-199); 2027-01-01, later: shared code only: the same code, made smaller by other compiler settings; FLAC is decoded faster (M-186); the EQ goes off for stereo FLAC with more than 16 bits above 96 kHz (M-187); 2027-01-01: shared code only: a new task's code is run only after all of it has arrived (M-174); a late fault counts for the task that caused it (M-163); hooks bound when linked (M-152); the rights of a request are kept by the kernel (M-126); pins that share a register change without a gap (M-175); a handler ends only when its last store has arrived (M-164); the converter is reset at start (M-185); keys: the wheel timer stops (M-159), releases are never dropped (M-179), a silent converter is started again (M-185); the setting for 176.4 kHz (M-162); DMA: a channel that won't stop stays suspended (M-122), which masters may write (M-147), shorter bursts (M-178); card and flash: the writable area is checked at the register (M-143), no reset during a write (M-154), a slow write is waited for (M-155); the block server runs only its own steps (M-149); damaged volumes: sums that wrap (M-129), rings (M-132); GPIO1_0 is left as it is (M-168); core B's memory timing at 150 MHz (M-178); the DAC is switched off in the order of its data sheet (M-161); player: modules that can't be read (M-135), the DAC's clocks and fades (M-166, M-167); the screen gets the pauses its data sheet asks for around sleep; I2C's pins and interrupt end (M-164, M-175); writing to a volume ends at rings too (M-132); core B: files with more than 2 GiB of sound (M-165), dropouts at a start (M-188); after a failure the FLAC accelerator stays off (M-169); FLAC files that end in a header (M-137); MP3 info tags are read only within their frame (M-138), and every interrupt has the priority its manifest states; 2026-12-31: shared code only: the player goes on feeding its song while it waits for a list (M-125); 2026-12-30: shared code only: a task's record has one word more (M-113), the block server answers no app (M-113), core B's test commands are left out (M-113), a folder without an end is given up (M-115); 2026-12-30: shared code only: a song's first notes are no longer cut off (M-109), Pause before a change of sample rate no longer leaves the wrong speed (M-110); core B can give back a stream it hasn't begun, Repeat has three choices (M-107); the player waits for work under way on the card before it starts, and says more exactly how long its sound lasts (M-106); reads without DMA from the card or the flash take less time (M-103); the player can say how long the sound in hand lasts (for T33); 2026-12-29: shared code only: the kept list goes on after a longer reading of the card (M-101), and a short one stays whole (M-102); 2026-12-29: shared code only: lengths of Opus songs and tags of M4A files (M-099); Next pressed right after a start waits for the library's list; 2026-12-29: shared code only: a fault on the main stack is reported with its right address (M-096); a slow short read from the card no longer keeps the CPU (M-095); the player reads the next song's tags ahead of its turn; 2026-12-28: shared code only: a volume without a name no longer shows question marks (M-080), and files marked as hidden can be told apart; 2026-12-28: shared code only: the player and the storage
inside the device changed for the music library; 2026-12-28: shared code only: the player can also play a list of songs, not only a folder; 2026-12-28: shared code only: a codec that isn't in an image is left out; 2026-12-27: the kernel finds a task below its stack at the next task switch; 2026-12-27: shared code only: an exFAT folder is read on past an entry that was cut off, M-071; 2026-12-27: shared code only: a folder's entry also gives the file's time of change; 2026-12-27: shared code only: one file system view per volume, mounted by the image; 2026-12-27: shared code only: the file system keeps the volume's serial number; 2026-12-27: the player: a place the card has no data for is read once, not three times (M-065), and an underrun during a slow read is counted too, so a run that hid one before can show it now; a place where the card goes silent is remembered and left out (M-064), which this image does not use; 2026-12-27: shared code only: the flash driver lets other tasks run during a long write, a sector that can't be read no longer blocks the card (M-063), and a read that fails while the card still answers has its own error (M-065); 2026-12-27: after Pause and then Next or Previous, a track not played yet has its rate and length at once, read from the file's header (M-060); the player can also open a folder at a given song and place (M-059), which this image does not use; 2026-12-27: a seek in a FLAC without a seek table lands right also with much foreign data behind the audio, quick seek presses add up, and one right after a skip waits for the new track (M-056); an ID3v2.4 tag with plain sizes and a frame full of zeros is read right (M-054); 2026-12-27: no gap either after a FLAC or MP3 with much foreign data behind its audio, or before one with two ID3v2 tags; ffmpeg's gapless values in an MP3 are used (M-054); 2026-12-27: large covers are left out of the feed, so the next track follows without a gap (M-052), and playback goes on after a file with much data behind its audio (M-053); 2026-12-27: FLAC blocks of up to 8192 samples (M-049); 2026-12-27: no short gap after a restart into a hi-res FLAC (M-046), and the time stays right while a file with a large cover opens after a card swap (M-047); 2026-12-27: the volume has levels from 0 to 100 (F-011), and the underrun count stays the same at skips and resumes without a gap (M-041); 2026-12-27: after a card swap the time is right from the card's return on, no 0:00 until a file with a large cover has opened; 2026-12-26: a large folder plays on without a gap from one part of 128 tracks to the next, the time stays right after a pause (M-035), a card pulled during a skip keeps the place (M-037), and the wheel works before the first track (M-034); 2026-12-26: the player finds a track in a large folder in one pass over it (M-026), and its position never counts the silence after core B runs dry (M-029); 2026-12-26: in a folder of more than 128 tracks, playback goes on with the right track from one chunk to the next (M-024); 2026-12-26: the player's own track tables hold one chunk of a folder, 128 tracks, which is all it ever used (5 KB less RAM); 2026-12-26: folders list faster (F-004): a large folder's top after two passes over the directory instead of five, full chunks anchored where the reader moves, the next chunk by key when scrolling, the file system leaving other files out before their names are built; 2026-12-26: the file system reads directory records in place and can leave out files by extension before their names are built (fs_dir_filter); 2026-12-26: the EQ runs on Opus again, with a smaller share of core B than for the PCM formats, and the player says why bands are left out (pl_status.dsp_off); 2026-12-26: the player's statistics end with one more byte (why the EQ runs fewer bands); 2026-12-26: the player takes the play position from the output DMA's block interrupt and its loop wakes every 10 ms instead of 2 ms; a module that cannot be placed is left out and playback goes on past tracks that cannot be opened (M-017); the EQ is off for Opus as for DSD (M-019), and its budget follows the measured cost; its status page copies core B's figures in one go; 2026-12-25: core B posts a new segment after a resync, so the play position stays right (M-018); the module placer uses the shared CRC-32; 2026-12-25: the kernel reads the clock once per kernel entry (design review K8) and core-B modules are placed faster (K9); 2026-12-25: the player answers core B's read_at requests at once instead of after its 2 ms sleep; it restarts core B when it hangs, faults or stops answering (the track is marked "CAN'T PLAY THIS FILE" and skipped; a second restart within 10 s stops playback, and a restart that fails keeps it stopped until playback is started again); it knows .opus files (played where the image has the Opus module, not this one) and the browser lists them; 2026-12-25: M-014 on core B: a decode() slow enough for the DMA to pass the write position resyncs before its chunk is written, so the chunk plays a lead late and never after newer sound; nothing else changes in what this image does; 2026-12-25: M-014 on core B: a slow open() leaves silence instead of older audio (its SysTick clears the played part of the PCM ring every 16 ms); nothing else changes in what this image does; 2026-12-25: design review I4 and M-014 (the I2C data phase sleeps on the controller's interrupt; core B keeps the PCM ring silent behind the DMA, so a late core B leaves a gap instead of replaying old audio; an ADC conversion without its flag returns its code again); nothing else changes in what this image does; 2026-12-25: design review I3 (the input service's ADC reads sleep through each conversion on its interrupt instead of polling; the battery every 50 ms); nothing else changes in what this image does; 2026-12-25: the player answers core B's read_at requests (module ABI 1.5: a module's open or seek can read its stream at an offset; no module in this image uses it yet); 2026-12-25: design review K6 and D10 (the kernel checks a task's seal when it is switched in, and a user task's as it leaves; the display's FIFO drains count from its DMA's end); nothing else changes in what this image does; 2026-12-25: the base round of design review D8, D9, S4, S5 (the display's and the storage's DMA waits end on their completion interrupts through the kernel's new k_park; card reads retry CRC and data errors; a card gone silent is initialised again; core-B read_at, protocol 3.1); nothing else changes in what this image does; 2026-12-25: a failed card read of the playing track is tried twice more, a piece still unreadable plays as silence, and a second one in a row skips the track (M-011); 2026-12-24: tag text in UTF-8 is checked whole (overlong forms, surrogates, past U+10FFFF: U+FFFD), so titles are always valid UTF-8; 2026-12-24: the player lists a folder a chunk at a time through the folder pager (up to 4096 tracks; feature F-005); unused here past 128 tracks; 2026-12-24: long file names are read as UTF-8 (they were ASCII with ?); 2026-12-24: player_head's early answer gives a pending seek's or resume's target (not frame 0) and the latest segment; 2026-12-24: player_head names the track about to play before its first sample is heard (the status page shows it at once); 2026-12-24: the player can play from a second volume (player_cfg.read2, player_open_on; unused here) and the browser answers BRS_VOLS; 2026-12-24: the settings keep the resume folder's path (SET_K_RES_PATH) and the player can start in a folder given by its entry (player_cfg.folder_dir); this image uses neither; 2026-12-24: the player keeps 256 tracks (a 16-byte entry each, the names in a pool, the tags of the tracks in use read as they open; UI backlog A-2) and names a track by its full name's hash; 2026-12-24: the file system reads the volume's name from the root's label entry (UI backlog A-5); 2026-12-24: the player keeps where each track's embedded picture is (for the UI app's cover, BRS_PIC); unused here; 2026-12-24: Play with nothing played yet starts at the paused place (before, it did nothing until a folder was opened); a resume point can come back paused (player_cfg.resume_paused); not used by this image; 2026-12-24: the player can read a codec module from the slot's resource store on demand, straight into its core-B code slot (player_cfg.mod_read, the AP30 player); this image keeps its modules linked in; 2026-12-24: memset, memcpy and memmove move words instead of bytes (soc/rknanod/src/libc.c, design review K5); the same bytes, fewer accesses; 2026-12-24: the storage driver gives each controller its own DMA channel and descriptor chain (mshc_use_dma_for), so the card and the internal flash can be read from two tasks at once; nothing changes in what this image does; 2026-12-24: the idle player sleeps until a command, core B or the card needs it, instead of polling every 2 ms (design review P5); the player server answers PL_DSP_INFO / PL_DSP_SET; 2026-12-24: core-B executive protocol 3.0 and module ABI 1.4: DSP stages (specs services.md § 10); this image runs no stages: decoded samples go to the ring as before; 2026-12-23: the player can open another folder while it runs (player_open) and can start idle (start_idle); this image uses neither; 2026-12-22: the log page shows each task's unused stack, `STACK FREE`, design review D2; the shared player lists DSF / DFF files and takes a fourth codec module, EQ off while core B decodes DSD (no DSD module in this image: such files show NO DECODER); the FAT read 8 sectors at a time (storage.fat_window); the core-B executive tells a module when a stream continues the previous one (module ABI 1.3); the tag readers note the embedded cover picture; the player copies into core B's input ring by words; input low-wake by default (T12 passed); tags read in 16-sector groups; directories read 8 sectors at a time; the core-B executive stamps its start (T10 split); the player handles card swaps when the image gives it the card callbacks (not this image); DMA channels keep their reset priorities (design review C7)) (`SOURCE_DATE_EPOCH=1795564800 make PRODUCT=tests/images/m8b/image.toml`).

## Runs
None yet.
