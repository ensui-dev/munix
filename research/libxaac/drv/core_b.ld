/* SPDX-License-Identifier: Apache-2.0
 * Copyright (c) the MUNIX contributors
 * Size-measurement layout only: one big code region, one big data region (no fit check here). */
MEMORY { CODE (rx) : ORIGIN = 0x01005000, LENGTH = 16M  DATA (rw) : ORIGIN = 0x20000000, LENGTH = 64M }
SECTIONS {
  .text   : { *(.text*) } > CODE
  .rodata : { *(.rodata*) } > CODE
  .data   : { *(.data*) } > DATA
  .bss    : { *(.bss*) *(COMMON) } > DATA
  PROVIDE(end = .);
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) }
}
