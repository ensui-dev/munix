# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
#
# Top-level build. `make` builds the T0 image; `make test` runs the host tests.
# Provenance: gen.py checks origins, licences and vendored-tree hashes before
# anything is compiled; linkcheck.py checks the map after every link.
#   make PRODUCT=tests/images/t0/image.toml     (default product)
#   make check-fwtool FWTOOL=/path/to/fwtool.py (optional black-box cross-check)

PRODUCT ?= tests/images/t0/image.toml
# A firmware of its own folder builds with this file too (project.mk): then M is where MUNIX lies, with a slash at its end, and
# make runs in the firmware's folder. Names in the build never hold M: "kernel/task.c" is MUNIX's, "parts/x/x.c" the firmware's.
M       ?=
# its folder names a build; an image.toml at the top of a project is called like the project's folder
NAME    := $(or $(filter-out .,$(notdir $(patsubst %/,%,$(dir $(PRODUCT))))),$(notdir $(CURDIR)))
BUILD   := build/$(NAME)
GEN     := $(BUILD)/gen

CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
OBJDUMP := $(CROSS)objdump
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size
PYTHON  ?= python3 -I

ARCHFLAGS := -mcpu=cortex-m3 -mthumb
# Freestanding and without any C library's headers: only the compiler's own (stddef.h, stdint.h, stdbool.h, ...).
# A toolchain that ships newlib would otherwise let <string.h> through here and fail on one that does not (the CI
# runner's); memcpy and friends come from soc/rknanod/src/libc.c, reached through __builtin_*.
CC_INCLUDE := $(shell $(CC) -print-file-name=include)
CFLAGS    := $(ARCHFLAGS) -Os -g -std=c11 -ffreestanding -nostdlib -nostdinc -isystem $(CC_INCLUDE) -fno-common -fno-delete-null-pointer-checks -freorder-blocks-algorithm=stc \
             -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
             -Wno-unused-parameter
ASFLAGS   := $(ARCHFLAGS) -g
# SPARE=n: the image must leave n bytes of the code's room free. GitHub's build asks for some, so that a player that only
# just fits with one compiler is noticed before another one fails.
SPARE     ?= 0
LDFLAGS   := $(ARCHFLAGS) -nostdlib -nostartfiles -Wl,--gc-sections \
             -Wl,-Map,$(BUILD)/$(NAME).map -Wl,--no-warn-rwx-segments
LDLIBS    :=

all: image

# The compiler and its flags: with another one everything is compiled again (an object of each would still link).
CC_ID := $(shell $(CC) --version 2>/dev/null | head -n 1) $(CFLAGS)
$(BUILD)/compiler.txt: FORCE
	@mkdir -p $(dir $@)
	@echo '$(CC_ID)' | cmp -s - $@ || echo '$(CC_ID)' > $@

# Inputs of the generator: manifests, the third-party registry and the
# vendored trees it hashes, the repo NOTICE it checks.
MANIFESTS := $(shell find . $(M) -name component.toml -not -path '*/build/*' 2>/dev/null) \
             $(wildcard $(M)boards/*/board.toml $(M)soc/*/soc.toml)
VENDORED  := $(shell find $(M)third_party -type f 2>/dev/null)
# a file or folder by its name in the build: MUNIX's own, or as it is
at = $(if $(M),$(foreach p,$(1),$(if $(wildcard $(M)$(p)),$(M)$(p),$(p))),$(1))
# and where make looks for a name that the project doesn't have. Not for what the build makes: MUNIX may have a build/ of its own.
ifneq ($(M),)
$(foreach d,$(filter-out build,$(patsubst $(M)%/,%,$(wildcard $(M)*/))),$(eval vpath $(d)/% $(M)))
endif

# the image that this one is a variant of (docs/building.md), if it is one
VARIANT_OF := $(shell sed -n 's/^variant_of *= *"\([^"]*\)".*/\1/p' $(PRODUCT) 2>/dev/null)
VARIANT_OF := $(if $(VARIANT_OF),$(or $(wildcard $(VARIANT_OF)),$(M)$(VARIANT_OF)))

# Generated configuration (GNU make re-reads sources.mk once it is built)
$(GEN)/sources.mk $(GEN)/config.h $(GEN)/image.ld $(GEN)/devices.txt $(BUILD)/NOTICE.generated &: $(PRODUCT) $(VARIANT_OF) $(addprefix $(M),tools/gen.py tools/hardware.py tools/interface_debt.toml \
		NOTICE kernel/include/munix/kernel.h) $(if $(M),$(wildcard NOTICE NOTICE.txt NOTICE.md)) $(MANIFESTS) $(VENDORED)
	@mkdir -p $(GEN)
	$(PYTHON) $(M)tools/gen.py $(PRODUCT) $(if $(M),--project .) --out $(GEN) --notice $(BUILD)/NOTICE.generated

-include $(GEN)/sources.mk
# a generated file is made again when its command changes, not only when its inputs do
ifneq ($(strip $(GEN_GENERATED)),)
$(GEN_GENERATED): $(GEN)/sources.mk
endif

INCS  := -I$(GEN) -I$(M)arch/armv7m/include $(addprefix -I,$(call at,$(GEN_INCS)))
OBJS  := $(patsubst %,$(BUILD)/obj/%.o,$(GEN_SRCS))
ELF   := $(BUILD)/$(NAME).elf
IMAGE := $(BUILD)/$(GEN_IMAGE)

# Some passes of the compiler make code a little faster and larger (the player: 2 KB in all). What runs all the time keeps
# them; the rest of the base, where a few per cent more instructions don't show, goes without. Chosen by measuring each with
# gcc 16.2 and with gcc 13.2, Ubuntu 24.04's: its code is about 1 KB larger, and the player has to fit there too.
ROOM_2 := -fno-schedule-insns2 -fno-move-loop-invariants
ROOM_4 := $(ROOM_2) -fno-tree-dominator-opts -fno-if-conversion
ROOM := $(ROOM_4) -fno-inline-small-functions
room_of = $(foreach b,obj joined,$(addprefix $(BUILD)/$(b)/,$(addsuffix /%.c.o,$(1))))
# An app with lto = true goes without them too, except in the files that a part calls fast (component.toml: what draws every
# point of the screen). The player's screens: 1.1 KB smaller and as fast; with those files too 1.8 KB, but 5 to 10 % slower.
APP_ROOM := $(ROOM) -fno-tree-ch
$(call room_of,kernel arch soc): ROOM :=
$(call room_of,services/player services/eq drivers): ROOM := $(ROOM_4)
# the parts of the chip that are set up once or seldom asked
$(call room_of,$(addprefix soc/rknanod/,usb uart system adc pwm clk coreb coreclk)): ROOM := $(ROOM_4)
# the library's own files (its index comes out the same, as fast: ap30emu, 4 010 songs), and the pictures
$(call room_of,services/library/index services/appsrv/library): ROOM := $(ROOM_4) -fno-tree-sra
$(call room_of,services/image): ROOM := $(ROOM_2)

$(BUILD)/obj/%.c.o: %.c $(GEN)/config.h $(BUILD)/compiler.txt
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(ROOM) $(INCS) -MMD -MP -c $< -o $@

$(BUILD)/obj/%.S.o: %.S $(BUILD)/compiler.txt
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) $(INCS) -c $< -o $@

# [product] joined: the C files that the image always has as one ordinary object (tools/joined.py, docs/building.md). Each
# is compiled alone first, as ever: with every warning, and to know its names. Then once more behind a wrapper that marks the
# names used from outside, and all of them together. The fixed seeds make every build come out the same.
ifneq ($(strip $(GEN_JOINED_SRCS)),)
ALONE := $(patsubst %,$(BUILD)/obj/%.o,$(GEN_JOINED_SRCS))
JOINED := $(BUILD)/joined/joined.o
OTHERS := $(filter-out $(ALONE),$(OBJS))
OBJS := $(OTHERS) $(JOINED)
$(BUILD)/joined/uses.txt: FORCE
	@mkdir -p $(dir $@)
	$(PYTHON) $(M)tools/joined.py uses $(if $(M),--munix $(M)) --out $@ $(GEN_JOINED_SRCS)
$(BUILD)/joined/%.c: $(BUILD)/obj/%.c.o $(BUILD)/joined/uses.txt tools/joined.py
	@mkdir -p $(dir $@)
	$(PYTHON) $(M)tools/joined.py wrap --src $*.c --obj $< --uses $(BUILD)/joined/uses.txt --nm $(CROSS)nm --out $@
$(BUILD)/joined/%.c.o: $(BUILD)/joined/%.c $(BUILD)/obj/%.c.o
	$(CC) $(CFLAGS) $(ROOM) -iquote . $(if $(M),-iquote $(M)) $(INCS) -flto -frandom-seed=$*.c -c $< -o $@
$(JOINED): $(patsubst %,$(BUILD)/joined/%.o,$(GEN_JOINED_SRCS)) $(OTHERS)
	$(CC) $(CFLAGS) -flto=1 -flto-partition=one -fwhole-program -fno-use-linker-plugin -flinker-output=nolto-rel \
		-frandom-seed=joined -nostdlib -r -o $@ $(patsubst %,$(BUILD)/joined/%.o,$(GEN_JOINED_SRCS))
	$(PYTHON) $(M)tools/joined.py check --nm $(CROSS)nm --object $@ --alone $(ALONE) -- $(filter %.o,$(OTHERS))
$(ALONE): | $(GEN_VENDOR_STAMPS) $(GEN_GENERATED)
-include $(ALONE:.o=.d)
.SECONDARY: $(patsubst %,$(BUILD)/joined/%,$(GEN_JOINED_SRCS))
endif

# Third-party sources compile from build/<p>/vendor/<name>/ (patches applied);
# the stamp rules come from sources.mk.
$(OBJS): | $(GEN_VENDOR_STAMPS) $(GEN_GENERATED)

# Core B (optional): components with core = "b" link into their own ELF; its
# binary is embedded in the core-A image by an .incbin (coreb_exec.bin, found
# through -I$(BUILD)/coreb), so every core-A assembler object depends on it.
ifneq ($(strip $(GEN_COREB_SRCS)),)
COREB_DIR  := $(BUILD)/coreb
COREB_OBJS := $(patsubst %,$(COREB_DIR)/obj/%.o,$(GEN_COREB_SRCS))
COREB_INCS := -I$(GEN) -I$(M)arch/armv7m/include $(addprefix -I,$(call at,$(GEN_COREB_INCS)))
COREB_ELF  := $(COREB_DIR)/coreb_exec.elf
COREB_BIN  := $(COREB_DIR)/coreb_exec.bin

$(COREB_DIR)/obj/%.c.o: %.c $(GEN)/config.h $(BUILD)/compiler.txt
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DMUNIX_CORE_B $(COREB_INCS) -MMD -MP -c $< -o $@

$(COREB_DIR)/obj/%.S.o: %.S $(BUILD)/compiler.txt
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -DMUNIX_CORE_B $(COREB_INCS) -c $< -o $@

$(COREB_ELF): $(COREB_OBJS) $(GEN_COREB_LD) $(GEN)/sources.mk tools/linkcheck.py
	$(CC) $(ARCHFLAGS) -nostdlib -nostartfiles -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
		-Wl,-Map,$(COREB_DIR)/coreb_exec.map -T $(call at,$(GEN_COREB_LD)) $(COREB_OBJS) -o $@
	$(PYTHON) $(M)tools/linkcheck.py --map $(COREB_DIR)/coreb_exec.map $(COREB_OBJS)
	$(SIZE) $@
	$(OBJDUMP) -d $@ > $(COREB_DIR)/coreb_exec.lst

$(COREB_BIN): $(COREB_ELF)
	$(OBJCOPY) -O binary -j .text $< $@

ASFLAGS += -I$(COREB_DIR)
$(filter %.S.o,$(OBJS)): $(COREB_BIN)
-include $(COREB_OBJS:.o=.d)
endif

# Core-B codec modules and DSP stages: one ELF per module, linked by its ldscript with the
# relocations kept (--emit-relocs), packed by tools/mkmod.py into
# $(BUILD)/modules/<name>.mmod. Core-A assembler objects embed them with
# .incbin (found through -I$(BUILD)/modules).
MOD_DIR := $(BUILD)/modules
# Codec modules parse untrusted files: arithmetic on a damaged or crafted stream wraps (as the hardware does) instead
# of being undefined behaviour. A valid stream never overflows; the fuzzer (tools/fuzz_modules.sh) builds the same way.
MODFLAGS := -fwrapv
define MODULE_RULES
MOD_$(1)_OBJS := $$(patsubst %,$(MOD_DIR)/$(1)/obj/%.o,$$(GEN_MOD_$(1)_SRCS))
$(MOD_DIR)/$(1)/obj/%.c.o: %.c $(GEN)/config.h $(BUILD)/compiler.txt
	@mkdir -p $$(dir $$@)
	$$(CC) $$(CFLAGS) $$(MODFLAGS) -DMUNIX_CORE_B -DMUNIX_MODULE -I$(GEN) -I$(M)arch/armv7m/include \
		$$(addprefix -I,$$(call at,$$(GEN_MOD_$(1)_INCS))) -MMD -MP -c $$< -o $$@
$(MOD_DIR)/$(1).elf: $$(MOD_$(1)_OBJS) $$(GEN_MOD_$(1)_LD) $(GEN)/sources.mk tools/linkcheck.py
	$$(CC) $$(ARCHFLAGS) -nostdlib -nostartfiles -Wl,--gc-sections -Wl,--emit-relocs \
		-Wl,--no-warn-rwx-segments -Wl,-Map,$(MOD_DIR)/$(1).map -T $$(call at,$$(GEN_MOD_$(1)_LD)) $$(MOD_$(1)_OBJS) -o $$@
	$$(PYTHON) $(M)tools/linkcheck.py --map $(MOD_DIR)/$(1).map $$(MOD_$(1)_OBJS)
	$$(SIZE) $$@
	$$(OBJDUMP) -d $$@ > $(MOD_DIR)/$(1).lst
$(MOD_DIR)/$(1).mmod: $(MOD_DIR)/$(1).elf tools/mkmod.py
	$$(PYTHON) $(M)tools/mkmod.py $$< --type $$(GEN_MOD_$(1)_TYPE) --name $(1) --formats $$(GEN_MOD_$(1)_FORMATS) -o $$@
-include $$(MOD_$(1)_OBJS:.o=.d)
endef
$(foreach m,$(GEN_MODULES),$(eval $(call MODULE_RULES,$(m))))
MOD_FILES := $(patsubst %,$(MOD_DIR)/%.mmod,$(GEN_MODULES))
ifneq ($(strip $(GEN_MODULES)),)
ASFLAGS += -I$(MOD_DIR)
$(filter %.S.o,$(OBJS)): $(MOD_FILES)
endif

# Pieces ([piece], munix/piece.h): the system's own code that is read from the resource store when it is needed. Compiled with the image's
# headers, so that it doesn't matter where it lies; tools/mkpiece.py refuses what would.
PIECE_DIR := $(BUILD)/pieces
comma := ,
PIECEFLAGS := -fPIE -fvisibility=hidden -fno-jump-tables -fno-builtin -fno-tree-loop-distribute-patterns
define PIECE_RULES
PIECE_$(1)_OBJS := $$(patsubst %,$(PIECE_DIR)/$(1)/obj/%.o,$$(GEN_PIECE_$(1)_SRCS))
$(PIECE_DIR)/$(1)/obj/%.c.o: %.c $(GEN)/config.h $(BUILD)/compiler.txt
	@mkdir -p $$(dir $$@)
	$$(CC) $$(CFLAGS) $(PIECEFLAGS) $$(INCS) -MMD -MP -c $$< -o $$@
$(PIECE_DIR)/$(1).elf: $$(PIECE_$(1)_OBJS) tools/piece.ld $(GEN)/sources.mk tools/linkcheck.py
	$$(CC) $$(ARCHFLAGS) -nostdlib -nostartfiles -Wl,--gc-sections -Wl,--emit-relocs -Wl,--no-warn-rwx-segments \
		$$(patsubst %,-Wl$$(comma)-u$$(comma)%,$$(subst $$(comma), ,$$(GEN_PIECE_$(1)_ENTRIES))) \
		-Wl,-e,0 -Wl,-Map,$(PIECE_DIR)/$(1).map -T $(M)tools/piece.ld $$(PIECE_$(1)_OBJS) -o $$@
	$$(PYTHON) $(M)tools/linkcheck.py --map $(PIECE_DIR)/$(1).map $$(PIECE_$(1)_OBJS)
	$$(OBJDUMP) -d $$@ > $(PIECE_DIR)/$(1).lst
$(PIECE_DIR)/$(1).piece: $(PIECE_DIR)/$(1).elf tools/mkpiece.py tools/mkmod.py
	$$(PYTHON) $(M)tools/mkpiece.py $$< --entries $$(GEN_PIECE_$(1)_ENTRIES) -o $$@
-include $$(PIECE_$(1)_OBJS:.o=.d)
endef
$(foreach p,$(GEN_PIECES),$(eval $(call PIECE_RULES,$(p))))

# Apps: one ELF per app, compiled against the SDK only (sdk/include: MIT, no kernel or generated headers), linked by
# sdk/app.ld with the relocations kept, packed by sdk/tools/mkapp.py into $(BUILD)/apps/<file>.mapp. They are not
# part of the image: they go to the card (/APPS).
APP_DIR := $(BUILD)/apps
define APP_RULES
APP_$(1)_OBJS := $$(patsubst %,$(APP_DIR)/$(1)/obj/%.o,$$(GEN_APP_$(1)_SRCS))
# lto = true in its manifest: its files are compiled once more as one when they are linked (smaller). Not the SDK's own:
# the compiler itself calls memcpy and the like. The pieces are kept, under fixed names, for the check of the inputs.
APP_$(1)_LTO := $$(if $$(GEN_APP_$(1)_LTO),-flto)
APP_$(1)_LTO_LINK := $$(if $$(GEN_APP_$(1)_LTO),$$(CFLAGS) -flto=1 -flto-partition=one -frandom-seed=$(1) -fipa-pta -save-temps=obj -dumpdir $(APP_DIR)/$(1).)
$(APP_DIR)/$(1)/obj/%.c.o: %.c $(BUILD)/compiler.txt
	@mkdir -p $$(dir $$@)
	$$(CC) $$(CFLAGS) $$(if $$(filter sdk/src/%,$$*.c),,$$(APP_$(1)_LTO) $$(if $$(APP_$(1)_LTO),-frandom-seed=$$*.c $$(if $$(filter $$*.c,$$(GEN_APP_$(1)_FAST)),,$$(APP_ROOM)))) -DMUNIX_APP -I$(M)sdk/include $$(addprefix -I,$$(call at,$$(GEN_APP_$(1)_INCS))) -MMD -MP -c $$< -o $$@
$(APP_DIR)/$(1).elf: $$(APP_$(1)_OBJS) $$(GEN_APP_$(1)_LD) $(GEN)/sources.mk tools/linkcheck.py
	$$(CC) $$(ARCHFLAGS) $$(APP_$(1)_LTO_LINK) -nostdlib -nostartfiles -Wl,--gc-sections -Wl,--emit-relocs \
		-Wl,--no-warn-rwx-segments -Wl,-Map,$(APP_DIR)/$(1).map -T $$(call at,$$(GEN_APP_$(1)_LD)) $$(APP_$(1)_OBJS) -o $$@
	$$(PYTHON) $(M)tools/linkcheck.py --map $(APP_DIR)/$(1).map $$(if $$(GEN_APP_$(1)_LTO),--lto $(APP_DIR)/$(1).) $$(APP_$(1)_OBJS)
	$$(SIZE) $$@
	$$(OBJDUMP) -d $$@ > $(APP_DIR)/$(1).lst
$(APP_DIR)/$(1).mapp: $(APP_DIR)/$(1).elf $(GEN)/sources.mk sdk/tools/mkapp.py sdk/include/munix/sysno.h tools/stackcheck.py kernel/include/munix/kernel.h
	$$(PYTHON) $(M)sdk/tools/mkapp.py $$< $$(GEN_APP_$(1)_FLAGS) -o $$@
	$$(PYTHON) $(M)tools/stackcheck.py --lst $(APP_DIR)/$(1).lst --app $$@ $$(GEN_CALL_WORDS)
-include $$(APP_$(1)_OBJS:.o=.d)
endef
$(foreach a,$(GEN_APPS),$(eval $(call APP_RULES,$(a))))

# Apps for the VM (M11b, [app] vm = "wasm"): the same SDK headers (built for __wasm__ they declare the VM's imports),
# compiled by clang for wasm32 with the WebAssembly 1.0 (MVP) features only, linked by wasm-ld with a 64 KiB memory,
# packed by mkapp --wasm (container type 2).
WASMCC  ?= clang
WASMLD  ?= wasm-ld
WASMFLAGS := --target=wasm32 -mcpu=mvp -Os -std=c11 -ffreestanding -nostdlib -fno-common -Wall -Wextra -Werror \
             -Wno-unused-parameter
define WASM_APP_RULES
WAPP_$(1)_OBJS := $$(patsubst %,$(APP_DIR)/$(1)/wobj/%.o,$$(GEN_WAPP_$(1)_SRCS))
$(APP_DIR)/$(1)/wobj/%.c.o: %.c $(BUILD)/compiler.txt
	@mkdir -p $$(dir $$@)
	$$(WASMCC) $$(WASMFLAGS) -DMUNIX_APP -I$(M)sdk/include $$(addprefix -I,$$(call at,$$(GEN_WAPP_$(1)_INCS))) -MMD -MP -c $$< -o $$@
$(APP_DIR)/$(1).wasm: $$(WAPP_$(1)_OBJS)
	$$(WASMLD) --no-entry --export=__heap_base -z stack-size=8192 --initial-memory=65536 --max-memory=65536 \
		--gc-sections -O2 --strip-debug --compress-relocations $$(WAPP_$(1)_OBJS) -o $$@
$(APP_DIR)/$(1).mapp: $(APP_DIR)/$(1).wasm $(GEN)/sources.mk sdk/tools/mkapp.py sdk/include/munix/sysno.h
	$$(PYTHON) $(M)sdk/tools/mkapp.py $$< $$(GEN_WAPP_$(1)_FLAGS) -o $$@
-include $$(WAPP_$(1)_OBJS:.o=.d)
endef
$(foreach a,$(GEN_WASM_APPS),$(eval $(call WASM_APP_RULES,$(a))))

# Confined apps ([app] confined = true): the compiler's assembly goes through sdk/tools/confine.py, which makes code that can't
# leave its own memory; the player checks that at every start (container type 4).
CONFINE_FLAGS := $(shell $(PYTHON) $(M)sdk/tools/confine.py --flags)
define CONFINED_APP_RULES
CAPP_$(1)_OBJS := $$(patsubst %,$(APP_DIR)/$(1)/cobj/%.o,$$(GEN_CAPP_$(1)_SRCS))
$(APP_DIR)/$(1)/cobj/%.c.o: %.c sdk/tools/confine.py $(BUILD)/compiler.txt
	@mkdir -p $$(dir $$@)
	$$(CC) $(CONFINE_FLAGS) -std=c11 -ffreestanding -nostdlib -fno-common -Wall -Wextra -Werror -Wno-unused-parameter -DMUNIX_APP \
		-I$(M)sdk/include $$(addprefix -I,$$(call at,$$(GEN_CAPP_$(1)_INCS))) -MMD -MP -MT $$@ -MF $$(@:.o=.d) -S $$< -o $$(@:.o=.s)
	$$(PYTHON) $(M)sdk/tools/confine.py $$(@:.o=.s) -o $$(@:.o=.c.s) $$(GEN_CAPP_$(1)_BITS) --tool $$(patsubst %gcc,%,$$(CC))
	$$(CC) $$(ARCHFLAGS) -c $$(@:.o=.c.s) -o $$@
$(APP_DIR)/$(1).elf: $$(CAPP_$(1)_OBJS) sdk/confined.ld
	$$(CC) $$(ARCHFLAGS) -nostdlib -nostartfiles -Wl,--gc-sections -Wl,--emit-relocs -Wl,--no-warn-rwx-segments -T $(M)sdk/confined.ld $$(CAPP_$(1)_OBJS) -o $$@
	$$(OBJDUMP) -d $$@ > $(APP_DIR)/$(1).lst
$(APP_DIR)/$(1).mapp: $(APP_DIR)/$(1).elf $(GEN)/sources.mk sdk/tools/mkapp.py sdk/include/munix/sysno.h
	$$(PYTHON) $(M)sdk/tools/mkapp.py $$< $$(GEN_CAPP_$(1)_FLAGS) -o $$@
-include $$(CAPP_$(1)_OBJS:.o=.d)
endef
$(foreach a,$(GEN_CONFINED_APPS),$(eval $(call CONFINED_APP_RULES,$(a))))
APP_FILES := $(patsubst %,$(APP_DIR)/%.mapp,$(GEN_APPS) $(GEN_WASM_APPS) $(GEN_CONFINED_APPS))
# an image may embed a built app (the VM): assembler objects find it through -I$(APP_DIR)
ifneq ($(strip $(GEN_APPS)),)
ASFLAGS += -I$(APP_DIR)
$(filter %.S.o,$(OBJS)): $(patsubst %,$(APP_DIR)/%.mapp,$(GEN_APPS))
endif

# Link, then the post-link provenance check: every input in the map must be an
# object built from a declared component source (no libgcc/libc/crt pulls).
# (sources.mk too: a part left out takes its objects off the list and may change no other file)
# Then what a system call may need of its app's stack (tools/stackcheck.py; the rule: gen.py's emit_stack_rule).
$(ELF): tools/hardware.py tools/stackcheck.py kernel/include/munix/kernel.h
$(ELF): $(OBJS) $(GEN)/image.ld $(GEN)/sources.mk tools/linkcheck.py
	$(CC) $(LDFLAGS) $(if $(M),-L$(M)) -T $(GEN)/image.ld $(OBJS) $(LDLIBS) -o $@
	$(PYTHON) $(M)tools/linkcheck.py --map $(BUILD)/$(NAME).map --spare $(SPARE) $(OBJS)
	$(SIZE) $@
	$(OBJDUMP) -d $@ > $(BUILD)/$(NAME).lst
	$(PYTHON) $(M)tools/stackcheck.py --lst $(BUILD)/$(NAME).lst $(GEN_STACK_RULE)
	$(PYTHON) $(M)tools/hardware.py --elf $@ --devices $(GEN)/devices.txt --nm $(CROSS)nm

# The resource store (specs architecture.md § 8.1): built apps and modules the product lists ([[resource]] in its
# image.toml), as NAME:FILE pairs from gen.py, read by the kernel from its own slot instead of being linked in.
res_name = $(word 1,$(subst :, ,$(1)))
res_file = $(word 2,$(subst :, ,$(1)))
RES_FILES = $(foreach r,$(GEN_RES_APPS),$(APP_DIR)/$(call res_file,$(r)).mapp) \
            $(foreach r,$(GEN_RES_MODS),$(MOD_DIR)/$(call res_file,$(r)).mmod) \
            $(foreach r,$(GEN_RES_PIECES),$(PIECE_DIR)/$(call res_file,$(r)).piece) \
            $(foreach r,$(GEN_RES_GENS),$(call res_file,$(r)))
RES_ARGS = $(foreach r,$(GEN_RES_APPS),--res $(call res_name,$(r))=$(APP_DIR)/$(call res_file,$(r)).mapp) \
           $(foreach r,$(GEN_RES_MODS),--res $(call res_name,$(r))=$(MOD_DIR)/$(call res_file,$(r)).mmod) \
           $(foreach r,$(GEN_RES_PIECES),--res $(call res_name,$(r))=$(PIECE_DIR)/$(call res_file,$(r)).piece) \
           $(foreach r,$(GEN_RES_GENS),--res $(call res_name,$(r))=$(call res_file,$(r)))

# an app that names its arena ([[resource]] arena = "<buffer>"): it must fit there, or the build stops (not the boot)
res_bytes = $(word 3,$(subst :, ,$(1)))
res_pool = $(word 4,$(subst :, ,$(1)))
res_guard = $(word 5,$(subst :, ,$(1)))
RES_FIT_CMDS = $(foreach r,$(GEN_RES_FITS),$(PYTHON) $(M)tools/appfit.py $(APP_DIR)/$(call res_file,$(r)).mapp \
               $(call res_bytes,$(r)) --name $(call res_name,$(r)) \
               $(if $(call res_pool,$(r)),--pool $(call res_pool,$(r)) --guard $(call res_guard,$(r))) &&) true

# a product with first_stage: the loader copies that small program, which reads the main image from the store
ifneq ($(strip $(GEN_FIRST)),)
FIRST_ELF := build/$(notdir $(patsubst %/,%,$(dir $(GEN_FIRST))))/$(notdir $(patsubst %/,%,$(dir $(GEN_FIRST)))).elf
FIRST_ARG := --first-stage $(FIRST_ELF)
$(FIRST_ELF): FORCE
	$(MAKE) PRODUCT=$(call at,$(GEN_FIRST)) elf
$(IMAGE): $(FIRST_ELF)
endif
FORCE:

# (sources.mk too: a shorter list of stored parts changes no file the image is made from)
$(IMAGE): $(ELF) $(GEN)/sources.mk tools/mkimage.py tools/appfit.py $(RES_FILES)
	$(RES_FIT_CMDS)
	$(PYTHON) $(M)tools/mkimage.py build --elf $(ELF) $(FIRST_ARG) --out $@ --model "MUNIX $(NAME)" $(GEN_MKIMAGE_FLAGS) $(GEN_MKIMAGE_VERSION) $(RES_ARGS)
	$(PYTHON) $(M)tools/mkimage.py info $@ --elf $(ELF) $(FIRST_ARG) $(GEN_MKIMAGE_FLAGS)
	sha256sum $@ | tee $@.sha256

elf: $(ELF)

image: $(IMAGE) $(BUILD)/NOTICE.generated $(APP_FILES)

# (in a project: its own tests, tests/host/*.toml)
test:
ifeq ($(M),)
	$(PYTHON) -m unittest discover -s tools/tests -v
	$(PYTHON) -m unittest discover -s builder/tests
else
	$(PYTHON) $(M)tools/host_test.py --project .
endif

check-fwtool: $(IMAGE)
	@test -n "$(FWTOOL)" || (echo "set FWTOOL=/path/to/fwtool.py"; exit 1)
	$(PYTHON) $(FWTOOL) info $(IMAGE)

clean:
	rm -rf build

.PHONY: FORCE elf all image test check-fwtool clean
.DELETE_ON_ERROR:
-include $(OBJS:.o=.d)
