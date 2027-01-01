<!-- SPDX-License-Identifier: GPL-2.0-only -->
<!-- Copyright (c) the MUNIX contributors -->
# kernel/

The MUNIX kernel (milestone **M2**, app syscalls with **M10**): what every image with tasks is built on. Portable C;
the parts that know the CPU and the chip are behind `include/munix/port.h` (`arch/`, `soc/`).

| Part | What |
|---|---|
| `src/sched.c` | tasks and the scheduler: fixed priorities, pre-emptive, one ready list per priority |
| `src/ipc.c` | endpoints: synchronous call, receive and reply, with priority inheritance |
| `src/time.c` | timers without a periodic tick: the next deadline is the only timer interrupt |
| `include/munix/kernel.h` | the interface for the base's own tasks |
| `guard/` | component `kernel-guard`: checks in the background that code and read-only data in RAM haven't changed |
| `clock/` | component `kernel-clock`: how fast core A runs, by what the parts of a firmware say they need |
| `user/` | the syscall table for apps (`sdk/include/munix/sysno.h`); everything an app passes is checked here |

Nothing is allocated at run time: tasks, stacks and endpoints are static objects of the code that uses them. Tests:
the page [m2.md](../docs/m2.md) and its image.
