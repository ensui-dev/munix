<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Writing a firmware with MUNIX

A firmware is a folder with three files. The smallest complete one in this repository is
[products/stopwatch](../products/stopwatch/): a stopwatch with a settings page, keys, battery level and switching off, in
about 160 lines of its own. It has no storage, no sound, no USB and no apps, and nothing of them is in its image.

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
the watchdog are started. A crash restarts the device, and so does a store through a null pointer, which the chip itself would ignore (D-049). So does a hang of a task that has signed up with
`k_wd_register()` and then doesn't call `k_wd_checkin()` in time; a task that hasn't can hang unnoticed.
`system_last()` says how the last run ended.

| Call | For |
|---|---|
| `board_backlight(percent)`, `board_usb_power()` | the same on every board ([munix/board.h](../boards/ap30/base/include/munix/board.h)) |
| `light_*()` | the display's brightness: the setting, one shown on trial that goes back by itself, the screen on and off ([munix/light.h](../services/light/include/munix/light.h)); apps ask for it with `SYSI_POLICY` and `SYSI_LIGHT_TRY` ([munix/svc_system.h](../sdk/include/munix/svc_system.h)) |
| `mem_*()` | memory that changes hands while the firmware runs: who holds which KiB, asking for it, giving it back, an area with an owner who always gets it back ([munix/mem.h](../kernel/mem/include/munix/mem.h)). A firmware whose parts keep their memory for good leaves it out |
| `appmem_*()` | the same for the running app: what its arena has left is a pool it gets pieces from and gives them back to; the firmware can borrow there too ([munix/appmem.h](../services/appmem/include/munix/appmem.h)). Without it apps are told that there is none |
| `system_power_off(...)` | switching off, also with a cable in ([munix/system.h](../soc/rknanod/system/include/munix/system.h)) |
| `system_phase(n)` | a note in the crash record |
| `screen_start(...)`, `board_screen_init()` | the screen, black, with its light still off ([munix/screen.h](../boards/ap30/screen/include/munix/screen.h)) |
| `power_start(...)`, `power_step(...)` | the battery, Power held, the screen's idle time, in one call per round of your loop ([munix/power.h](../services/powerloop/include/munix/power.h)) |
| `k_clock_need(...)` | how much of the chip's speed your own work takes; the kernel adds the shares of all up and takes the slowest speed that is enough, for `pm_ops.clock_low` ([munix/clock.h](../kernel/clock/include/munix/clock.h)) |

## Take only what you show
Without a word about it, an image has every theme, both lettering styles and every size. `[ui]` in `image.toml` says
what your firmware needs:
```toml
[ui]
name = "Stopwatch"            # the name on screen
themes = ["dark"]
styles = ["smooth"]           # smooth, pixel
large_text = false            # the sizes for Settings > Text size
chars = { hero = "0123456789:.", heading = "" }   # per text role: only these characters; "" = none
scene = { nodes = 16, arena = 512 }                 # RAM for what is on the screen (without it: 48, 1536)
```
The roles are caption, body, label, title, heading and hero; one that isn't named has every character. A character that
isn't there shows as an empty box. The first theme named is the one a new player starts with. For the stopwatch this section saves 37 KB.

## The folder on the card
A firmware with storage has one hidden folder on the card, `.munix`. `"storage.folder" = ".myplayer"` under `[options]` in
`image.toml` gives it a name of its own ([building.md](building.md) says when to share it).

## Screens
A page is a constant table: what it shows, what its keys do, or the rows of a list or of settings. The component
`ui-pages` ([munix/ui_pages.h](../ui/pages/include/munix/ui_pages.h)) keeps the way back, moves through lists, writes
what the keys do at the bottom, and draws and sends only what changed. Your loop waits, passes the keys on and sends
the rectangles; the header's first comment has it. In the stopwatch it takes about 14 KB of flash and 4 KB of RAM.
With a `scene` that is too small the picture stays right, but the whole screen is drawn each time; `scene.overflow` is
1 then.

## Services that need a regular look
A service with work in your main loop adds a `struct svc_hook` ([munix/hooks.h](../services/hooks/include/munix/hooks.h));
your loop calls `hooks_run()`, and before switching off `hooks_stopping()` and `hooks_busy()`. The loop names no service,
so one that you leave out leaves nothing behind.

A part can also start itself: with `SVC_PART(name, stage, start)` in one of its files, `parts_start(stage)` calls it
when its component is in the image. The AP30 player's USB storage mode is such a part ([usb.c](../products/ap30-player/usb/usb.c)):
without its lines in `image.toml` the player is 9 KB of code and 19 KB of fixed memory smaller, and nothing else changes.

## Build it
```
make PRODUCT=products/stopwatch/image.toml
```
The build stops with a reason when a part is missing, two parts want the same pin, interrupt or memory, or the image
doesn't fit ([building.md](building.md)).

## Not good enough yet
Found by writing the stopwatch; each is work on MUNIX, not something a firmware should have to live with.
* The order of the first picture and the light is still the firmware's: draw, wait `SCREEN_SHOWN_MS`, then the light.
* The settings of the stopwatch are lost when it is switched off: keeping them needs storage, which it leaves out.

## State
The stopwatch runs in ap30emu; it has not been run on a device.
