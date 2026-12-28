<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Writing a firmware with MUNIX

A firmware is a folder with three files. The smallest complete one in this repository is
[products/stopwatch](../products/stopwatch/): a stopwatch with its screen, keys, battery level and switching off, in
about 120 lines of its own. It has no storage, no sound, no USB and no apps, and nothing of them is in its image.

| File | Says |
|---|---|
| `image.toml` | the board, the components in the image, the image's name, options |
| `component.toml` | what your code needs (`requires`), your sources, your large buffers |
| `main.c` | your firmware, from `firmware_start()` on |

## What you write
```c
#include "munix/system.h"

void firmware_start(uint32_t core_hz)
{
    k_task_create(&t_main, &main_def);                        /* your first task */
    input_init(core_hz, 24, &timing, &t_main, BIT_INPUT);     /* a service that starts before the scheduler */
}
```
The components `system` and `board` do the rest: the supply is held, the pins are safe, the clocks run, the kernel and
the watchdog are started. A crash restarts the device. So does a hang of a task that has signed up with
`k_wd_register()` and then doesn't call `k_wd_checkin()` in time; a task that hasn't can hang unnoticed.
`system_last()` says how the last run ended.

| Call | For |
|---|---|
| `board_backlight(percent)`, `board_usb_power()` | the same on every board ([munix/board.h](../boards/ap30/base/include/munix/board.h)) |
| `system_power_off(...)` | switching off, also with a cable in ([munix/system.h](../soc/rknanod/system/include/munix/system.h)) |
| `system_phase(n)` | a note in the crash record |

## Build it
```
make PRODUCT=products/stopwatch/image.toml
```
The build stops with a reason when a part is missing, two parts want the same pin, interrupt or memory, or the image
doesn't fit ([building.md](building.md)).

## Not good enough yet
Found by writing the stopwatch; each is work on MUNIX, not something a firmware should have to live with.
* **Fonts and themes come as one set.** 53 of the stopwatch's 81 KB are letters, for sizes and themes it never shows.
* The largest size has only the characters the AP30 player needs: no colon.
* Starting the panel, the order of the first picture and the light, and the battery and power handling are still a
  dozen lines that every firmware repeats.
* `main.c` includes headers of the chip's display and DMA drivers only to start them.

## State
The stopwatch runs in ap30emu; it has not been run on a device.
