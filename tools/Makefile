# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 The Blueberry Pie OS Authors
#
# Usage: make -C tools PIE_SDK=SDK [PIETOOLCHAIN=DIR] [O=DIR]

PIETOOLCHAIN ?= /usr/lib/pietoolchain
PIE_SDK ?= $(PIE_SDKROOT)
PIE_CC ?= $(PIETOOLCHAIN)/toolchain/bin/cc
CFLAGS ?= -O2 -g
O ?= .
override O := $(abspath $(O))

all: $(O)/piegfxctl

$(O)/piegfxctl.o: piegfxctl.c ../include/PIEGfxMedia.h ../include/PIEGfx.h ../include/PIEBootFramebuffer.h Makefile
	@test -n "$(PIE_SDK)" || { echo 'Set PIE_SDK to the PIE SDK.' >&2; exit 1; }
	@mkdir -p $(@D)
	PIE_SDKROOT=$(PIE_SDK) $(PIE_CC) -arch arm64 -mmacosx-version-min=26.5 \
		-std=c11 -Wall -Wextra -Werror -I../include $(CPPFLAGS) $(CFLAGS) -mcpu=generic -pthread \
		-isysroot "$(PIE_SDK)" -c $< -o $@

$(O)/piegfxctl: $(O)/piegfxctl.o
	@test -n "$(PIE_SDK)" || { echo 'Set PIE_SDK to the PIE SDK.' >&2; exit 1; }
	PIE_SDKROOT=$(PIE_SDK) $(PIE_CC) -arch arm64 -mmacosx-version-min=26.5 \
		-mcpu=generic -pthread $< $(LDFLAGS) -isysroot "$(PIE_SDK)" -framework IOKit $(LDLIBS) -o $@

clean:
	rm -f $(O)/piegfxctl $(O)/piegfxctl.o

.PHONY: all clean
