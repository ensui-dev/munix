<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# The test images' shared log

Nobody should have to catch a value on the screen while a test runs. A test image writes what it finds into one log
(`tests/common/testlog`, `munix/testlog.h`), and the log does the rest:

* **Entries** get their time by themselves, in milliseconds since the start. When the log is full (200), the first 100
  stay and the rest are the newest; page 1 says how many were left out.
* **Metrics** keep the last, lowest, average and highest value, how often, and when the lowest and highest came.
* **Page 1** is the result: the image, a checksum of its code, how often it started, how many pages there are, and
  whether the log was saved. The other pages hold 20 lines each. Full pages don't change any more.
* **A reset doesn't lose it.** It lies in the always-on memory, so a test that hangs still shows its last entry.
* **The cost:** an entry is a few stores to memory; page 1 gives the longest time one took (18 us at 48 MHz in ap30emu).
  Drawing and saving happen only when the test asks for them, outside everything that is timed.

Older images still have logs of their own and move over when they are next changed.

## Saved on the player

With `tests/common/testlog_store`, `tl_save()` writes the log to the internal flash and reads it back. Page 1 then says
`SAVED ON THE PLAYER, RUN n`, and one photo of it is enough.

It has a place of its own in MUNIX's area (`munix/area.h`, `AREA_TEST_*`): sectors 800 to 1023 of the area, 224 sectors.
The image's write guard allows only these. Settings, themes, favourites and the library's index lie elsewhere. Seven logs
fit; the oldest is written over.

| Place in a log (32 sectors) | Content |
|---|---|
| sector 0 | the header, 56 bytes, the rest 0. Written last, so a log cut short never looks whole |
| sectors 1 to 31 | the lines of the pages as plain ASCII text, each with a newline |

| Byte | Field |
|---|---|
| 0 | `TLOG` |
| 4 | format version: 1 |
| 8 | the image's name, 12 bytes, filled with 0 |
| 20 | CRC32 of its code, as on page 1 |
| 24 | run number, counts up over all images |
| 28 | the text's length in bytes |
| 32 | CRC32 of the text |
| 36, 40 | finished, passed: 0 or 1 |
| 44 | starts |
| 48 | lines that didn't fit |
| 52 | CRC32 of bytes 0 to 51 |

Numbers are 32 bits, little-endian; the CRC32 is zlib's. To read the logs, copy the 224 sectors (or more) from the player in loader
mode into a file, then:

    python3 tools/testlog.py DUMP --last
