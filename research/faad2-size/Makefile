# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
#
# Size-only comparison build of faad2 (GPL-2.0-or-later; stays in research/, never in third_party/).
# Same flags as research/libxaac: Cortex-M3, Thumb-2, -Os, gc-sections. FIXED_POINT + LC_ONLY_DECODER + DISABLE_SBR.
UP      := upstream
B       := build
CC      := arm-none-eabi-gcc
CFLAGS  := -mcpu=cortex-m3 -mthumb -mfloat-abi=soft -Os -std=gnu99 -ffunction-sections -fdata-sections -fno-common -w \
           -DFIXED_POINT -DLC_ONLY_DECODER -DDISABLE_SBR -DHAVE_STRING_H=1 -DHAVE_STDINT_H=1 -DHAVE_INTTYPES_H=1 \
           -DSTDC_HEADERS=1 -DPACKAGE_VERSION=\"2.11.4\" -I$(UP)/include -I$(UP)/libfaad
SRCS    := $(wildcard $(UP)/libfaad/*.c)
OBJS    := $(patsubst $(UP)/%.c,$(B)/%.o,$(SRCS))
all: $(B)/faad_lc.elf
$(B)/%.o: $(UP)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -c $< -o $@
$(B)/drv.o: drv.c
	$(CC) $(CFLAGS) -c $< -o $@
$(B)/faad_lc.elf: $(OBJS) $(B)/drv.o
	$(CC) -mcpu=cortex-m3 -mthumb -nostartfiles --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -Wl,-e,lc_entry \
	  -T ../libxaac/drv/core_b.ld -Wl,-Map,$(B)/faad_lc.map $^ -lc -lgcc -o $@
	arm-none-eabi-size -A $@ | grep -E '^\.(text|rodata|data|bss)|Total'
clean:
	rm -rf $(B)
