# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
#
# A firmware in a folder of its own, built with MUNIX. Its Makefile is this one line (MUNIX in the folder munix/):
#   include munix/project.mk
# `make` builds image.toml, `make PRODUCT=tests/images/x/image.toml` a test image of the firmware's.

M := $(dir $(lastword $(MAKEFILE_LIST)))
PRODUCT ?= image.toml
include $(M)Makefile
