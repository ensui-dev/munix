<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Writing a firmware with MUNIX

Your firmware lives in a folder, and a repository, of its own. MUNIX lies inside it, at one exact commit:
```
mkdir myfirmware && cd myfirmware && git init
git submodule add https://github.com/ensui-dev/munix munix
python3 munix/tools/new_project.py .
make
```
That is a complete firmware: it starts, shows a number and counts up with A. `make` writes `build/myfirmware/MYFIRMWA.IMG`.
It needs `arm-none-eabi-gcc`, `make` and Python 3.11 or newer.

| File or folder | Holds |
|---|---|
| `Makefile` | one line: `include munix/project.mk` |
| `image.toml` | the board, the parts in the image, its name, options; `munix`, the oldest MUNIX it works with; `main`, the part that is its own program |
| `parts/<name>/` | your own parts, each with a `component.toml`: what it needs (`requires`), its sources, its large buffers |
| `parts/<name>/main.c` | your program, from `firmware_start()` on |
| `apps/<name>/` | your own apps, if you have any ([sdk/README.md](../sdk/README.md)) |
| `tests/host/` | tests that run on a PC: `make test` |
| `munix/` | MUNIX. You change nothing in it |

**Names.** A path in a manifest starts at your folder or at MUNIX's: `parts/clock` is yours, `services/input` is MUNIX's, and
nobody writes `munix/` or `../`. The same path in both is an error, so a name means one thing. Parts name other parts, never
files of theirs. What you may use of MUNIX's parts stands in their `include` folders, in `sdk/` and in the format of the manifests.

Your firmware carries a driver for everything its board has, used or not; the new project lists them.

A longer example in this repository is [products/stopwatch](../products/stopwatch/): a settings page, keys, battery level and
switching off, in about 160 lines of its own. It is older than this layout and lies in MUNIX's own folder.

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

## Your own letters, icons and colours
`ui_tokens` in `image.toml` names the file with your look: colours, sizes, distances, and the drawings it is made from.
Start from a copy of [ui/theme/tokens.toml](../ui/theme/tokens.toml). The drawings are text files in your own folder:
```toml
[font]
source = "look/letters.strokes"   # every size and both styles are made from it
marks = "look/letters.marks"      # letters with marks (é, ã); optional

[icons]
source = "look/icons.strokes"     # the smooth icons
sprites = "look/icons.txt"        # the 8 x 8 ones
```
What you leave out is MUNIX's, and so is a file that only MUNIX has. Start from
[munix-sans.strokes](../ui/fonts/munix-sans.strokes), [munix-icons.strokes](../ui/fonts/munix-icons.strokes) and
[sprites.txt](../ui/theme/sprites.txt): each says at its top how it is written. A font needs at least a `?`, which stands
for every character it doesn't have; icons have to be complete. The build says what is missing, and makes everything again
when a drawing changes.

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

## Tests on the PC
A test is a C program whose `main()` returns 0, and a small file beside it that names the parts it uses. `make test` builds
and runs them all, with every warning and with the compiler's checks for bad memory use:
```toml
# tests/host/clock.toml
[test]
sources = ["clock.c"]
parts = ["parts/clock", "services/settings", "services/cfgstore", "soc/rknanod"]
```
`kit = ["app"]` stands in for the device's answers to an app. What else the file can say is at the top of
[tools/host_test.py](../tools/host_test.py).

## Version numbers
This is the rule for everything built on MUNIX: firmwares, apps, libraries and tools, ours and yours. **Please use
[SemVer](https://semver.org):** `major.minor.patch`. Major goes up when something that worked before no longer does, minor for
something new, patch for a repair. It is a recommendation: the build looks at the form, not at what the numbers mean.

| You write | It is kept and shown as | |
|---|---|---|
| `"1.2"` | 1.2.0 | a third number that isn't there is 0 |
| `"1.2-beta"` | 1.2.0-beta | `-beta`, `-rc.1` and, for a build, `+7` may follow |
| `"2027.1.2"`, `"1.0.20270102"` | as written | a date is fine, and a number may be as large as you like |
| `"2027.01.02"` | as written | counts the same as 2027.1.2. Strict SemVer has no zeros in front |

It applies to `version` in `[product]` and in an app's `[app]`, and to `munix`, the oldest MUNIX a firmware works with. Three
things are errors:
* no quotes: without them TOML takes 1.10 for the number 1.1;
* one number alone, or more than three;
* more than 31 characters in all.

The header of an `.IMG` has room for numbers up to 9999. That format comes with the boot loader. A larger number is written there
as 9999, with a note from the build; nothing in MUNIX reads it. Your code has the whole version as
`MUNIX_PRODUCT_VERSION`, and apps get it from the system service (`product_version` in `munix/svc_system.h`).

## Whose work it is
`build/<name>/NOTICE.generated` names the authors and licences of everything in the image; hand it on together with the image. Your own parts stand first,
under the text of a file `NOTICE` in your folder, or under "Copyright (c) the <name> contributors" if there is none. MUNIX's parts and those of others follow.

A part's licence is the one its `component.toml` names. Parts linked into the firmware itself are one program with MUNIX's kernel, and the build takes
GPL-2.0-only for them. Apps and codec modules are programs of their own and may also be MIT or Apache-2.0.

Code by others (`origin = "third-party"`) is looked for only in MUNIX's own `third_party/` so far, not in your folder.

## Build it
`make` in your folder; `make PRODUCT=tests/images/x/image.toml` builds another image of yours. In MUNIX's own folder it is
`make PRODUCT=products/stopwatch/image.toml`. The build stops with a reason when a part is missing, two parts want the same pin, interrupt or memory, or the image
doesn't fit ([building.md](building.md)).

## Not good enough yet
Found by writing the stopwatch; each is work on MUNIX, not something a firmware should have to live with.
* The order of the first picture and the light is still the firmware's: draw, wait `SCREEN_SHOWN_MS`, then the light.
* The settings of the stopwatch are lost when it is switched off: keeping them needs storage, which it leaves out.

## State
The new project and the stopwatch run in ap30emu; neither has been run on a device. A test makes a new project, and builds it,
at every change of MUNIX.
