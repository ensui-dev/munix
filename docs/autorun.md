<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# Tests that need nobody

Some tests need a person: to listen, press a key, pull the cable or judge the screen. The others can run one after another from a computer. Those use `tests/common/autorun`. Such an image

* starts by itself when it is switched on,
* saves its log on the internal flash ([testlog.md](testlog.md)),
* and then goes into the USB boot loader (`2207:262d`), where the computer reads the log and installs the next image.

It does so also when the test fails, hangs or crashes. Only with USB power in: without it the boot loader would just switch the player off, so the log's pages stay on the screen instead.

## How a run ends
| What happens | What the log says |
|---|---|
| the test reaches its end | `DONE: PASS` or `DONE: FAIL` at the top |
| it takes longer than its limit | last entry `HUNG AT STEP n: TIME IS UP` |
| it loops with interrupts off, or the bus stands still | `HUNG AT STEP n: A RESET NOBODY ASKED FOR` (the watchdog's) |
| the kernel's own tasks are late | `HUNG AT STEP n: THE WATCHDOG WARNED` |
| a fault | `HUNG AT STEP n: A FAULT`, below it the address |
| it hangs while it saves the log | `HUNG AT STEP n: STUCK WHILE SAVING`, below it the result the test had reached; its entries are kept |
| it hangs there a second time | no log; the boot loader all the same, after 15 s more |

A run that hangs is never continued. The image notes the reason in a memory that outlives the reset, restarts, and the fresh start saves the log and leaves. So nothing is written while the chip is in an unknown state. At
most two starts follow a hang.

A program that loops with interrupts on doesn't wake the watchdog: the kernel keeps feeding it as long as its own tasks are on time. The time limit ends that one.

**Not covered:** a hang before the start has looked at that memory; a power cut (the memory is lost, the test begins anew); a chip state that outlives the watchdog's reset.

## The first entry
`BATTERY 3945 MV, CHARGE PIN 0, USB POWER`: read at the start of a run, and again by the start that reports a hang. While it charges, the voltage reads higher than the cell's own.

## Writing one
[munix/autorun.h](../tests/common/autorun/include/munix/autorun.h) has the calls in order. A restart that belongs to the test is announced with `autorun_planned()`; the time limit counts from each start. The image needs a fault
handler that calls `autorun_fail()`, and its own memory for results that must outlive a restart. [T41](t41.md) hangs or fails on purpose, in six ways.

**An automated image runs for at least 4 s before it goes into the boot loader.** The loader comes back once by itself after a button entry, and whatever runs the images on the computer tells that from the end of a test by the time.
