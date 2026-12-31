# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 The Blueberry Pie OS Authors
#
# Usage: make [KERNEL_DEV=DIR] [PIE_SDK=DIR] [O=DIR] [KEXT_LIBDIRS=DIR]
#        make install DESTDIR=DIR [O=DIR]

PIETOOLCHAIN ?= /usr/lib/pietoolchain
PIE_SDK ?= $(PIETOOLCHAIN)/toolchain/sdk/MacOSX.platform/Developer/SDKs/MacOSX.sdk
KERNEL_DEV ?= /var/lib/pietoolchain/cross-root
O ?= build
override O := $(abspath $(O))
override KERNEL_DEV := $(abspath $(KERNEL_DEV))
override PIE_SDK := $(abspath $(PIE_SDK))

TARGET := -arch arm64 -mcpu=generic -mmacosx-version-min=26.5
CFLAGS ?= $(TARGET) -Os -g
LDFLAGS ?= $(TARGET)
SDKDIR := $(O)/sdk
KEXT_SOURCES := PIEGfxVOP2.cpp PIEBootFramebuffer.cpp PIEGfxController.cpp PIEGfxDevices.cpp PIEGfxUserClient.cpp PIEGfxBuffers.cpp PIEGfxPower.cpp PIEGfxConsole.cpp PIEGfxScanout.cpp PIEGfxRecovery.cpp PIEGfxMali.cpp PIEGfxAdreno.cpp PIEGfxDE33.cpp PIEGfxDE33Capture.cpp PIEGfxOVL.cpp PIEGfxMedia.cpp
KEXT_CXXFLAGS ?= -Wall -Wextra -Werror -I$(CURDIR)/include
KEXT_LDFLAGS ?= -Wl,-oso_prefix,$(CURDIR)/
KEXT_OBJ ?= $(O)/kext
KEXT_SDK ?= $(SDKDIR)
KEXT_SYSTEM_DIR ?= $(KERNEL_DEV)/usr/lib/blueberry-pie-os/kernel
KEXT_LIBDIRS ?= $(KERNEL_DEV)/Library/Extensions
KEXT_SOCS ?= bcm2711 bcm2712 rk3566 h700 sm8250 mt8189

all: kext tools

$(SDKDIR)/.stamp: Makefile
	rm -rf $(SDKDIR)
	mkdir -p $(SDKDIR)
	cp -a $(PIE_SDK)/. $(SDKDIR)/
	set -e; for d in System usr/include usr/lib; do \
		[ -d $(KERNEL_DEV)/$$d ] || continue; \
		mkdir -p $(SDKDIR)/$$d; \
		cp -a $(KERNEL_DEV)/$$d/. $(SDKDIR)/$$d/; \
	done
	touch $@

kext: | $(SDKDIR)/.stamp
	$(MAKE) -f $(PIETOOLCHAIN)/toolchain/kernel/kext.mk KEXT=PIEGfx \
		KEXT_SOURCES='$(KEXT_SOURCES)' KEXT_OBJ=$(KEXT_OBJ) KEXT_SDK=$(KEXT_SDK) \
		KEXT_SYSTEM_DIR=$(KEXT_SYSTEM_DIR) KEXT_LIBDIRS='$(KEXT_LIBDIRS)' \
		KEXT_SOCS='$(KEXT_SOCS)' KEXT_CXXFLAGS='$(KEXT_CXXFLAGS)' \
		KEXT_LDFLAGS='$(KEXT_LDFLAGS)' all

tools: | $(SDKDIR)/.stamp
	$(MAKE) -C tools PIETOOLCHAIN=$(PIETOOLCHAIN) PIE_SDK=$(SDKDIR) \
		CFLAGS='$(CFLAGS)' LDFLAGS='$(LDFLAGS)' O=$(O)/tools all

install: all
	install -d $(DESTDIR)/Library/Extensions $(DESTDIR)/usr/sbin $(DESTDIR)/usr/include/PIEGfx
	rm -rf $(DESTDIR)/Library/Extensions/PIEGfx.kext
	cp -R $(KEXT_OBJ)/PIEGfx.kext $(DESTDIR)/Library/Extensions/
	install -m 755 $(O)/tools/piegfxctl $(DESTDIR)/usr/sbin/
	install -m 644 include/PIEGfx.h include/PIEVOP2.h include/PIEBootFramebuffer.h include/PIEGfxHVS.h include/PIEGfxMedia.h $(DESTDIR)/usr/include/PIEGfx/

clean:
	rm -rf $(O)

.PHONY: all kext tools install clean
