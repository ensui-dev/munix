# SPDX-License-Identifier: Apache-2.0
# Copyright (c) the MUNIX contributors
#
# Feasibility build of libxaac (decoder only) for core B: Cortex-M3, Thumb-2, no FPU.
# Compiles the vendored upstream tree unmodified; nothing from upstream is executed.
#   make objs      compile every decoder C file (generic C path, no armv7/NEON asm)
#   make sizes     per-object size table -> build/sizes.tsv
#   make link      LC-only link test (core LC objects + generated stubs) -> build/lc.elf, build/lc.map
#   make full      full-decoder link (all objects, gc-sections) -> build/full.elf

UP      := ../../third_party/libxaac/upstream
B       ?= build
CC      := arm-none-eabi-gcc
OPT     ?= -Os
CFLAGS  := -mcpu=cortex-m3 -mthumb -mfloat-abi=soft $(OPT) -std=gnu99 \
           -ffunction-sections -fdata-sections -fno-common -fwrapv \
           -Wno-all -w -DLOUDNESS_LEVELING_SUPPORT \
           -I$(UP)/common -I$(UP)/decoder -I$(UP)/decoder/drc_src
LDFLAGS := -mcpu=cortex-m3 -mthumb -nostartfiles -Wl,--gc-sections -Wl,-e,lc_entry

# Source list = upstream decoder/libxaacdec.cmake (C part) + common + DRC + generic C variants
DEC_SRCS := $(shell sed -n 's/.*XAAC_ROOT}\/\(decoder\/ixheaacd_[A-Za-z0-9_]*\.c\)".*/\1/p' $(UP)/decoder/libxaacdec.cmake)
DRC_SRCS := $(shell sed -n 's/.*XAAC_ROOT}\/\(decoder\/drc_src\/[A-Za-z0-9_]*\.c\)".*/\1/p' $(UP)/decoder/drc_src/libxaacdec_drc.cmake)
COM_SRCS := $(shell sed -n 's/.*XAAC_ROOT}\/\(common\/[A-Za-z0-9_]*\.c\)".*/\1/p' $(UP)/common/common.cmake)
# decoder/generic/ixheaacd_function_selector_generic.c is stale upstream (prototypes out of date, does not
# compile); the x86 selector is plain C function-pointer tables, same as the cmake x86 build uses.
GEN_SRCS := decoder/x86/ixheaacd_function_selector_x86.c decoder/generic/ixheaacd_qmf_dec_generic.c
ALL_SRCS := $(DEC_SRCS) $(DRC_SRCS) $(COM_SRCS) $(GEN_SRCS)
ALL_OBJS := $(patsubst %.c,$(B)/%.o,$(ALL_SRCS))

.PHONY: objs sizes link full clean
objs: $(ALL_OBJS)

$(B)/%.o: $(UP)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(CFLAGS) -c $< -o $@ 2> $@.log || (echo "FAIL $<"; cat $@.log | head -5; false)

sizes: objs
	python3 -I tools/sizes.py $(B) > $(B)/sizes.tsv
	@cat $(B)/sizes.tsv | tail -20

# LC-only link: object set in lc_objs.txt, every unresolved symbol stubbed (tools/mkstubs.py)
LC_OBJS := $(patsubst %,$(B)/%,$(shell grep -v '^[#]' lc_objs.txt 2>/dev/null))
$(B)/lc_stubs.c: lc_objs.txt $(LC_OBJS) $(B)/drv/lc_driver.o $(B)/drv/rt.o tools/mkstubs.py
	B=$(B) python3 -I tools/mkstubs.py $(LC_OBJS) $(B)/drv/lc_driver.o $(B)/drv/rt.o > $@
$(B)/drv/%.o: drv/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
link: $(B)/lc.elf
$(B)/lc.elf: lc_objs.txt $(LC_OBJS) $(B)/drv/lc_driver.o $(B)/drv/rt.o $(B)/lc_stubs.c
	$(CC) $(CFLAGS) -c $(B)/lc_stubs.c -o $(B)/lc_stubs.o
	$(CC) $(LDFLAGS) -T drv/core_b.ld -Wl,-Map,$(B)/lc.map $(LC_OBJS) $(B)/drv/lc_driver.o $(B)/drv/rt.o $(B)/lc_stubs.o -lgcc -o $@
	arm-none-eabi-size -A $@ | grep -E '^\.(text|rodata|data|bss)|Total'

full: $(B)/full.elf
$(B)/full.elf: $(ALL_OBJS) $(B)/drv/lc_driver.o $(B)/drv/rt.o
	$(CC) $(LDFLAGS) --specs=nano.specs -T drv/core_b.ld -Wl,-Map,$(B)/full.map $^ -lm -lc -lgcc -o $@
	arm-none-eabi-size -A $@ | grep -E '^\.(text|rodata|data|bss)|Total'

clean:
	rm -rf $(B)
