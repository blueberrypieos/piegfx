/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/clock.h>
#include "PIEGfxController.h"

struct DE33Window { uint64_t pa, length; };
static const DE33Window sDE33Windows[kPIEGfxDE33Windows] = {
	{ PIE_DE33_BASE + 0x8000, 0x160 }, { 0x01100000, 0x9000 }, { 0x011c0000, 0x9000 },
	{ 0x011e0000, 0x5000 }, { 0x01200000, 0x5000 }, { PIE_DE33_BLD, 0x100 }, { PIE_DE33_FMT, 0x2c },
	{ PIE_DE33_KSC, 4 }, { PIE_DE33_LCD, 0x344 }, { PIE_DE33_SRAM, 4 }, { PIE_DE33_CCU, 0xb88 },
	{ PIE_DE33_TOP, 0x24 },
};

struct DE33Clock { uint32_t offset, mask; };
static const DE33Clock sDE33Clocks[] = { { 0x40, 0xa900ff03U }, { 0x60, 0xa900ff03U }, { 0x600, 0x8100000fU },
	{ 0x60c, 0x00010001U }, { 0x7bc, 0x00010001U }, { 0xb5c, 0x00010001U }, { 0xb60, 0x87000000U }, { 0xb7c, 0x00010001U } };
static const uint32_t sDE33Timing[] = { 0, 4, 8, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38,
	0x40, 0x44, 0x48, 0x4c, 0x50, 0x54, 0x58, 0x60, 0x84, 0x88, 0x8c, 0x90, 0xf0, 0x180, 0x1f0, 0x23c, 0x240,
	0x330, 0x334, 0x338, 0x33c, 0x340 };
static const uint32_t sDE33Top[] = { 0x8000, 0x8004, 0x8008, 0x8010, 0x8014, 0x8024, 0x8028, 0x8100, 0x8108,
	0x810c, 0x8110, 0x8114, 0x8118, 0x811c };
static const uint32_t sDE33Blender[] = { 0x04, 0x08, 0x0c, 0x88, 0x8c, 0x90, 0xb0, 0xfc };
static const unsigned sDE33Channels[] = { 0, 6, 7, 8 };
static const uint32_t sDE33Recovery[] = {
#define PIE_GFX_DE33_RECOVERY_OFFSET(name, offset, mask) offset,
	PIE_BOOT_DE33_RECOVERY_REGISTERS(PIE_GFX_DE33_RECOVERY_OFFSET)
#undef PIE_GFX_DE33_RECOVERY_OFFSET
};

volatile uint32_t *
PIEGfxController::de33Register(uint64_t pa) const
{
	if ((pa & 3U) != 0) {
		return NULL;
	}
	for (unsigned i = 0; i < kPIEGfxDE33Windows; i++) {
		IOMemoryMap *map = fDE33Maps[i];
		const DE33Window &window = sDE33Windows[i];
		if (map != NULL && pa >= window.pa && pa - window.pa <= window.length - 4U) {
			return (volatile uint32_t *)(uintptr_t)(map->getVirtualAddress() + (pa - window.pa));
		}
	}
	return NULL;
}

bool
PIEGfxController::de33Raw(uint64_t pa, uint32_t *value) const
{
	volatile uint32_t *reg = de33Register(pa);
	if (reg == NULL) {
		return false;
	}
	__asm__ volatile("dsb sy" ::: "memory");
	*value = *reg;
	__asm__ volatile("dsb sy" ::: "memory");
	return true;
}

bool
PIEGfxController::de33Put(uint64_t pa, uint32_t value)
{
	volatile uint32_t *reg = de33Register(pa);
	bool display = pa >= PIE_DE33_BASE && pa < PIE_DE33_BASE + 0x400000ULL;
	if (reg == NULL || (!display && pa != PIE_DE33_LCD + 4 && pa != PIE_DE33_LCD + 0xfc)) {
		return false;
	}
	__asm__ volatile("dsb sy" ::: "memory");
	*reg = value;
	__asm__ volatile("dsb sy" ::: "memory");
	return true;
}

bool
PIEGfxController::de33LCDAccessible(void) const
{
	uint32_t top, lcd, module;
	return de33Raw(PIE_DE33_CCU + 0xb5c, &top) && de33Raw(PIE_DE33_CCU + 0xb7c, &lcd) &&
	    de33Raw(PIE_DE33_CCU + 0xb60, &module) && (top & 0x10001U) == 0x10001U &&
	    (lcd & 0x10001U) == 0x10001U && (module & PIE_DE33_VBLANK_ENABLE) != 0;
}

bool
PIEGfxController::de33Accessible(void) const
{
	uint32_t sram, clock, bus, internal, reset, mbus;
	return de33Raw(PIE_DE33_SRAM, &sram) && (sram & PIE_DE33_SRAM_CPU) == 0 &&
	    de33Raw(PIE_DE33_CCU + 0x600, &clock) && (clock & PIE_DE33_VBLANK_ENABLE) != 0 &&
	    de33Raw(PIE_DE33_CCU + 0x60c, &bus) && (bus & 0x10001U) == 0x10001U &&
	    de33Raw(PIE_DE33_BASE + 0x8000, &internal) && (internal & 1U) != 0 &&
	    de33Raw(PIE_DE33_BASE + 0x8004, &reset) && (reset & 1U) != 0 &&
	    de33Raw(PIE_DE33_BASE + 0x8008, &mbus) && mbus == 1 && de33LCDAccessible();
}

bool
PIEGfxController::de33DMAUnchanged(void) const
{
	uint32_t iommu;
	return de33Raw(PIE_DE33_CCU + 0x7bc, &iommu) && (iommu & 0x00010000U) == 0;
}

bool
PIEGfxController::de33Expect(uint64_t pa, uint32_t mask, uint32_t value) const
{
	uint32_t current;
	return de33Raw(pa, &current) && (current & mask) == value;
}

bool
PIEGfxController::de33ProfileMatches(void) const
{
	uint64_t ui6 = pie_de33_overlay(6);
	const PIEGfxDisplayAxis &h = fBootMode.horizontal, &v = fBootMode.vertical;
	uint32_t size = pie_de33_size(fBootMode.width, fBootMode.height);
	uint32_t active = ((h.active - 1U) << 16) | (v.active - 1U);
	uint32_t horizontal = ((h.active + h.frontPorch + h.sync + h.backPorch - 1U) << 16) | (h.sync + h.backPorch - 1U);
	uint32_t vertical = ((v.active + v.frontPorch + v.sync + v.backPorch) * 2U << 16) | (v.sync + v.backPorch - 1U);
	uint32_t sync = ((h.sync - 1U) << 16) | (v.sync - 1U);
	if (!fBootDisplayReady || !de33Accessible() || !de33DMAUnchanged() ||
	    !de33Expect(PIE_DE33_CCU + 0x40, 0xb900ff03U, 0xb8002f00U) ||
	    !de33Expect(PIE_DE33_CCU + 0x60, 0xb900ff03U, 0xb8001800U) ||
	    !de33Expect(PIE_DE33_CCU + 0x600, 0x8100000fU, 0x80000000U) ||
	    !de33Expect(PIE_DE33_CCU + 0xb60, 0x87000000U, 0x80000000U) ||
	    !de33Expect(PIE_DE33_CCU + 0xb00, PIE_DE33_VBLANK_ENABLE, 0) ||
	    !de33Expect(PIE_DE33_CCU + 0xb64, PIE_DE33_VBLANK_ENABLE, 0) ||
	    !de33Expect(PIE_DE33_CCU + 0xb80, PIE_DE33_VBLANK_ENABLE, 0) ||
	    !de33Expect(PIE_DE33_CCU + 0xb84, PIE_DE33_VBLANK_ENABLE, 0) ||
	    !de33Expect(PIE_DE33_BASE + 0x8014, UINT32_MAX, 0x03310000U) ||
	    !de33Expect(PIE_DE33_BASE + 0x8010, UINT32_MAX, 0xe4U) ||
	    !de33Expect(PIE_DE33_BASE + 0x8000, 3U, 1U) || !de33Expect(PIE_DE33_BASE + 0x8004, 1U, 1U) ||
	    !de33Expect(PIE_DE33_BASE + 0x8008, UINT32_MAX, 1U) ||
	    !de33Expect(PIE_DE33_BASE + 0x8024, 0x003f0003U, 0) ||
	    !de33Expect(PIE_DE33_BASE + 0x8028, UINT32_MAX, 0xa980U) ||
	    !de33Expect(PIE_DE33_BASE + 0x8100, 1U, 1U) ||
	    !de33Expect(PIE_DE33_BASE + 0x8108, UINT32_MAX, size) ||
	    !de33Expect(PIE_DE33_BASE + 0x8110, UINT32_MAX, 0) || !de33Expect(PIE_DE33_BASE + 0x8114, UINT32_MAX, 0) ||
	    !de33Expect(PIE_DE33_BASE + 0x8118, UINT32_MAX, 0) || !de33Expect(PIE_DE33_BASE + 0x811c, UINT32_MAX, 0) ||
	    !de33Expect(PIE_DE33_TOP + 0x1c, 0xfU, 0) ||
	    !de33Expect(PIE_DE33_LCD, PIE_DE33_VBLANK_ENABLE | 1U, PIE_DE33_VBLANK_ENABLE) ||
	    !de33Expect(PIE_DE33_LCD + 0x40, PIE_DE33_VBLANK_ENABLE | 7U, PIE_DE33_VBLANK_ENABLE) ||
	    !de33Expect(PIE_DE33_LCD + 0x48, UINT32_MAX, active) ||
	    !de33Expect(PIE_DE33_LCD + 0x4c, UINT32_MAX, horizontal) ||
	    !de33Expect(PIE_DE33_LCD + 0x50, UINT32_MAX, vertical) ||
	    !de33Expect(PIE_DE33_LCD + 0x54, UINT32_MAX, sync) ||
	    !de33Expect(PIE_DE33_LCD + 0x44, 0xf000007fU, 0xf000000cU) ||
	    !de33Expect(PIE_DE33_LCD + 0x88, 0x77000000U, 0x07000000U) ||
	    !de33Expect(PIE_DE33_LCD + 0x10, PIE_DE33_VBLANK_ENABLE | 0x70U, PIE_DE33_VBLANK_ENABLE) ||
	    !de33Expect(PIE_DE33_LCD + 0x8c, UINT32_MAX, 0) ||
	    !de33Expect(ui6, UINT32_MAX, PIE_DE33_ATTR_XRGB) ||
	    !de33Expect(ui6 + 0x10, UINT32_MAX, (uint32_t)fDE33ConsoleBus) ||
	    !de33Expect(ui6 + 0x14, UINT32_MAX, 0) || !de33Expect(ui6 + 8, UINT32_MAX, 0) ||
	    !de33Expect(ui6 + 0xc, UINT32_MAX, fBootMode.stride) ||
	    !de33Expect(ui6 + 4, UINT32_MAX, size) ||
	    !de33Expect(ui6 + 0x88, UINT32_MAX, size) ||
	    !de33Expect(PIE_DE33_BLD, UINT32_MAX, 0x101U) || !de33Expect(PIE_DE33_BLD + 0x80, 0xfU, 1U) ||
	    !de33Expect(PIE_DE33_FMT, UINT32_MAX, 1U) || !de33Expect(PIE_DE33_BLD + 4, UINT32_MAX, 0xff000000U) ||
	    !de33Expect(PIE_DE33_BLD + 0x88, UINT32_MAX, 0) ||
	    !de33Expect(PIE_DE33_BLD + 0x8c, UINT32_MAX, size) ||
	    !de33Expect(PIE_DE33_BLD + 0x90, UINT32_MAX, PIE_DE33_BLEND_OVER) ||
	    !de33Expect(PIE_DE33_BLD + 0xb0, UINT32_MAX, 0) || !de33Expect(PIE_DE33_BLD + 0xfc, UINT32_MAX, 0) ||
	    !de33Expect(PIE_DE33_FMT + 4, UINT32_MAX, size) ||
	    !de33Expect(PIE_DE33_FMT + 0x18, UINT32_MAX, 5U) ||
	    !de33Expect(PIE_DE33_FMT + 0x1c, UINT32_MAX, 0x00300100U) || !de33Expect(PIE_DE33_KSC, 1U, 0) ||
	    !de33Expect(pie_de33_channel(0) + 0x5000, UINT32_MAX, 0) ||
	    !de33Expect(pie_de33_channel(0) + 0x8000, UINT32_MAX, 0) ||
	    !de33Expect(pie_de33_channel(6) + 0x8000, UINT32_MAX, 0)) {
		return false;
	}
	for (unsigned c = 0; c < 4; c++) {
		unsigned p = sDE33Channels[c], stride = p != 0 ? 0x20U : 0x30U;
		if (!de33Expect(pie_de33_channel(p) + 0x4000, UINT32_MAX, 0)) {
			return false;
		}
		for (unsigned l = 0; l < 4; l++) {
			if (p == 6 && l == 0) {
				continue;
			}
			if (!de33Expect(pie_de33_overlay(p) + l * stride, 1U, 0)) {
				return false;
			}
		}
		if (p != 0 && (!de33Expect(pie_de33_overlay(p) + 0x80, UINT32_MAX, 0) ||
		    !de33Expect(pie_de33_overlay(p) + 0x84, UINT32_MAX, 0))) {
			return false;
		}
	}
	return de33Accessible() && de33DMAUnchanged();
}

bool
PIEGfxController::de33AddGuard(uint64_t pa, uint32_t mask)
{
	for (unsigned i = 0; i < PIE_DE33_OWNED_WORDS; i++) {
		if (pie_de33_owned_address(i) == pa) {
			return true;
		}
	}
	for (uint32_t i = 0; i < fDE33GuardCount; i++) {
		if (fDE33Guards[i].pa == pa) {
			return true;
		}
	}
	if (fDE33GuardCount == kPIEGfxDE33MaxGuards || de33Register(pa) == NULL) {
		return false;
	}
	fDE33Guards[fDE33GuardCount++] = { pa, mask, 0 };
	return true;
}

bool
PIEGfxController::de33BuildGuards(void)
{
	fDE33GuardCount = 0;
	bool ok = de33AddGuard(PIE_DE33_SRAM, UINT32_MAX);
	for (unsigned i = 0; i < sizeof(sDE33Clocks) / sizeof(sDE33Clocks[0]); i++) {
		ok = ok && de33AddGuard(PIE_DE33_CCU + sDE33Clocks[i].offset, sDE33Clocks[i].mask);
	}
	ok = ok && de33AddGuard(PIE_DE33_TOP, UINT32_MAX) && de33AddGuard(PIE_DE33_TOP + 0x1c, UINT32_MAX) &&
	    de33AddGuard(PIE_DE33_TOP + 0x20, UINT32_MAX);
	for (unsigned i = 0; i < sizeof(sDE33Timing) / sizeof(sDE33Timing[0]); i++) {
		ok = ok && de33AddGuard(PIE_DE33_LCD + sDE33Timing[i], sDE33Timing[i] == 4 ? 0x7fff0000U : UINT32_MAX);
	}
	for (unsigned i = 0; i < sizeof(sDE33Top) / sizeof(sDE33Top[0]); i++) {
		ok = ok && de33AddGuard(PIE_DE33_BASE + sDE33Top[i], UINT32_MAX);
	}
	for (unsigned c = 0; c < 4; c++) {
		unsigned p = sDE33Channels[c], stride = p != 0 ? 0x20U : 0x30U, words = p != 0 ? 7U : 12U;
		for (unsigned l = 0; l < 4; l++) {
			for (unsigned k = 0; k < words; k++) {
				ok = ok && de33AddGuard(pie_de33_overlay(p) + l * stride + k * 4U, UINT32_MAX);
			}
		}
		if (p == 0) {
			for (unsigned k = 0xd0; k <= 0xe4; k += 4) {
				ok = ok && de33AddGuard(pie_de33_overlay(0) + k, UINT32_MAX);
			}
		}
		for (unsigned k = 0; k <= 0x40; k += 4) {
			if (p != 0 || k == 0 || k == 0x40) {
				ok = ok && de33AddGuard(pie_de33_ccsc(p) + k, UINT32_MAX);
			}
		}
		ok = ok && de33AddGuard(pie_de33_channel(p) + 0x4000, UINT32_MAX);
	}
	ok = ok && de33AddGuard(pie_de33_channel(0) + 0x5000, UINT32_MAX) &&
	    de33AddGuard(pie_de33_channel(0) + 0x8000, UINT32_MAX) && de33AddGuard(pie_de33_channel(6) + 0x8000, UINT32_MAX);
	for (unsigned i = 0; i < sizeof(sDE33Blender) / sizeof(sDE33Blender[0]); i++) {
		ok = ok && de33AddGuard(PIE_DE33_BLD + sDE33Blender[i], UINT32_MAX);
	}
	for (unsigned i = 0; i < 11; i++) {
		ok = ok && de33AddGuard(PIE_DE33_FMT + i * 4U, UINT32_MAX);
	}
	return ok && de33AddGuard(PIE_DE33_KSC, UINT32_MAX);
}

bool
PIEGfxController::de33GuardsUnchanged(void) const
{
	if (!de33Accessible() || !de33DMAUnchanged()) {
		return false;
	}
	for (uint32_t i = 0; i < fDE33GuardCount; i++) {
		uint32_t value;
		if (!de33Raw(fDE33Guards[i].pa, &value) || ((value ^ fDE33Guards[i].value) & fDE33Guards[i].mask) != 0) {
			return false;
		}
	}
	return de33Accessible();
}

bool
PIEGfxController::de33ReadOwned(uint32_t *words) const
{
	for (unsigned i = 0; i < PIE_DE33_OWNED_WORDS; i++) {
		if (!de33Raw(pie_de33_owned_address(i), &words[i])) {
			return false;
		}
	}
	return true;
}

bool
PIEGfxController::de33TakeWindows(void)
{
	for (unsigned w = 0; w < kPIEGfxDE33Windows; w++) {
		const DE33Window &window = sDE33Windows[w];
		if (w >= kPIEGfxDE33NodeWindows) {
			IODeviceMemory *memory = IODeviceMemory::withRange(window.pa, window.length);
			fDE33Maps[w] = memory != NULL ? memory->map(kIOMapInhibitCache) : NULL;
			OSSafeReleaseNULL(memory);
		} else {
			IORegistryEntry *node = w == kPIEGfxDE33NodeWindows - 1 ? fDE33LCDNode : fDisplayNode;
			uint32_t reg = w == kPIEGfxDE33NodeWindows - 1 ? 0 : w;
			for (uint32_t i = 0; i < fRegionCount; i++) {
				Region &region = fRegions[i];
				if (strncmp(region.info.compatible, w == kPIEGfxDE33NodeWindows - 1 ?
				    "pie,sun50i-h616-tcon-lcd" : "pie,sun50i-h616-de33", sizeof(region.info.compatible)) != 0 ||
				    region.info.regIndex != reg) {
					continue;
				}
				if (fDE33Maps[w] != NULL || region.info.physicalBase != window.pa ||
				    region.info.length < window.length || region.mapping == NULL || node == NULL) {
					IOLog("PIEGfx: DE33 window %u has an unexpected resource\n", w);
					return false;
				}
				fDE33Maps[w] = region.mapping;
				region.mapping = NULL;
				region.info.flags &= ~kPIEGfxRegionMappable;
				if (w == 0) {
					fBootMode.regionIndex = region.info.index;
				}
			}
		}
		if (fDE33Maps[w] == NULL || fDE33Maps[w]->getVirtualAddress() == 0 ||
		    fDE33Maps[w]->getLength() < window.length) {
			IOLog("PIEGfx: DE33 window %u unavailable\n", w);
			return false;
		}
	}
	return true;
}

bool
PIEGfxController::loadDE33Boot(void)
{
	fBootDisplay = {};
	fDE33Boot = {};
	const uint64_t required = PIE_DISPLAY_KNOWN_CONTROLLER | PIE_DISPLAY_KNOWN_PORT |
	    PIE_DISPLAY_KNOWN_CONNECTOR | PIE_DISPLAY_KNOWN_ACTIVE | PIE_DISPLAY_KNOWN_TIMING |
	    PIE_DISPLAY_KNOWN_CLOCK | PIE_DISPLAY_KNOWN_POLARITY | PIE_DISPLAY_KNOWN_FORMAT |
	    PIE_DISPLAY_KNOWN_FRAMEBUFFER | PIE_DISPLAY_CHECKED_REGISTERS;
	pie_boot_display_t display = {};
	display.version = PIE_BOOT_DISPLAY_VERSION;
	display.size = sizeof(display);
	int error = pie_boot_display_get(0, &display);
	if (error != 0 || display.version != PIE_BOOT_DISPLAY_VERSION || display.size != sizeof(display) ||
	    display.generation == 0 || (display.known & required) != required ||
	    display.controller != PIE_DISPLAY_CONTROLLER_DE33 || display.controller_index != 0 || display.port != 0 ||
	    display.connector != PIE_DISPLAY_CONNECTOR_RGB) {
		IOLog("PIEGfx: DE33 kernel boot display refused error=%d known=%llx; copy fallback remains\n", error,
		    (unsigned long long)display.known);
		return false;
	}
	const pie_display_axis_t &h = display.horizontal, &v = display.vertical;
	PIEGfxBootMode mode = {};
	mode.version = kPIEGfxABIVersion;
	mode.size = sizeof(mode);
	mode.pixelClockHz = display.pixel_clock_hz;
	mode.flags = kPIEGfxBootModeNoIOMMU | kPIEGfxBootModeCheckedTiming;
	mode.width = h.active;
	mode.height = v.active;
	mode.stride = display.stride;
	mode.format = display.pixel_format == PIE_DISPLAY_FORMAT_XRGB8888 ? kPIEGfxConsoleXRGB8888 : 0;
	mode.generation = display.generation;
	mode.horizontal = { h.active, h.front_porch, h.sync, h.back_porch };
	mode.vertical = { v.active, v.front_porch, v.sync, v.back_porch };
	mode.port = display.port;
	mode.connector = kPIEGfxBootConnectorRGB;
	mode.hsyncPolarity = display.hsync_polarity == PIE_DISPLAY_SYNC_POSITIVE ? kPIEGfxBootSyncPositive : 0;
	mode.vsyncPolarity = display.vsync_polarity == PIE_DISPLAY_SYNC_POSITIVE ? kPIEGfxBootSyncPositive : 0;
	if (!PIEGfxDE33BootModeQualified(&mode) || display.framebuffer_length < (uint64_t)display.stride * v.active ||
	    display.framebuffer_bus > UINT32_MAX) {
		IOLog("PIEGfx: DE33 boot mode %ux%u clock=%llu h=%u/%u v=%u/%u not qualified; copy fallback remains\n",
		    h.active, v.active, (unsigned long long)display.pixel_clock_hz, h.front_porch, h.back_porch,
		    v.front_porch, v.back_porch);
		return false;
	}
	pie_boot_display_recovery_t image = {};
	image.version = PIE_BOOT_DISPLAY_RECOVERY_VERSION;
	image.size = sizeof(image);
	error = pie_boot_display_recovery_get(0, &image);
	bool valid = error == 0 && image.version == PIE_BOOT_DISPLAY_RECOVERY_VERSION && image.size == sizeof(image) &&
	    image.generation == display.generation && image.controller == PIE_DISPLAY_CONTROLLER_DE33 &&
	    image.controller_index == 0 && image.port == 0 && (image.coverage & PIE_DISPLAY_RECOVERY_DE33_FULL) != 0 &&
	    image.register_count == PIE_BOOT_DE33_RECOVERY_REGISTER_COUNT;
	for (uint32_t i = 0; valid && i < PIE_BOOT_VOP2_RECOVERY_REGISTER_COUNT; i++) {
		valid = i < PIE_BOOT_DE33_RECOVERY_REGISTER_COUNT ? image.registers[i].offset == sDE33Recovery[i] :
		    image.registers[i].offset == 0 && image.registers[i].value == 0;
	}
	if (!valid) {
		IOLog("PIEGfx: DE33 kernel recovery image refused error=%d count=%u; copy fallback remains\n", error,
		    image.register_count);
		return false;
	}
	fBootDisplay = display;
	fDE33Boot = image;
	fBootMode.version = mode.version;
	fBootMode.size = mode.size;
	fBootMode.pixelClockHz = mode.pixelClockHz;
	fBootMode.flags = mode.flags;
	fBootMode.width = mode.width;
	fBootMode.height = mode.height;
	fBootMode.stride = mode.stride;
	fBootMode.format = mode.format;
	fBootMode.generation = mode.generation;
	fBootMode.horizontal = mode.horizontal;
	fBootMode.vertical = mode.vertical;
	fBootMode.port = mode.port;
	fBootMode.connector = mode.connector;
	fBootMode.hsyncPolarity = mode.hsyncPolarity;
	fBootMode.vsyncPolarity = mode.vsyncPolarity;
	return true;
}

bool
PIEGfxController::de33RecoveryMatches(void) const
{
	for (uint32_t i = 0; i < PIE_BOOT_DE33_RECOVERY_REGISTER_COUNT; i++) {
		uint32_t value;
		if (!de33Raw(PIE_DE33_BASE + fDE33Boot.registers[i].offset, &value) || value != fDE33Boot.registers[i].value) {
			return false;
		}
	}
	return true;
}

bool
PIEGfxController::captureDE33(void)
{
	fBootDisplayReady = false;
	fBootMode = {};
	fBootMode.regionIndex = fBootMode.interruptIndex = UINT32_MAX;
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	bool board = root != NULL && hasCompatible(root, "allwinner,sun50i-h700") && hasCompatible(root, "anbernic,rg40xx-h");
	OSSafeReleaseNULL(root);
	if (!board || fDisplayNode == NULL || fDE33LCDNode == NULL) {
		IOLog("PIEGfx: DE33 board or device-tree resources missing\n");
		return false;
	}
	if (!loadDE33Boot()) {
		return false;
	}
	fHaveBootVideo = PE_current_console(&fBootVideo) == 0 && fBootVideo.v_baseAddr != 0 &&
	    fBootVideo.v_width == fBootMode.width && fBootVideo.v_height == fBootMode.height &&
	    fBootVideo.v_depth == 32 && fBootVideo.v_rowBytes == fBootMode.stride;
	if (!fHaveBootVideo) {
		IOLog("PIEGfx: DE33 boot console differs from the kernel boot display\n");
		return false;
	}
	fBootVideo.v_baseAddr = (fBootVideo.v_baseAddr & ~3UL) | 1UL;
	uint64_t physical = 0, length = 0;
	if (!framebufferRange(fBootVideo, &physical, &length) || !pie_de33_segment_admitted(physical, length) ||
	    physical != fBootDisplay.framebuffer_bus || length != (uint64_t)fBootMode.stride * fBootMode.height) {
		IOLog("PIEGfx: DE33 boot framebuffer outside the qualified aperture\n");
		return false;
	}
	fDE33ConsoleBus = physical;
	fDE33ConsoleLength = length;
	for (uint32_t i = 0; i < fInterruptCount; i++) {
		if (fInterrupts[i].node != fDE33LCDNode) {
			continue;
		}
		if (fBootMode.interruptIndex != UINT32_MAX || fInterrupts[i].info.interruptIndex != 0) {
			IOLog("PIEGfx: DE33 LCD0 interrupt is ambiguous\n");
			return false;
		}
		fBootMode.interruptIndex = i;
	}
	if (fBootMode.interruptIndex == UINT32_MAX || !de33TakeWindows() || !de33BuildGuards()) {
		return false;
	}
	fBootDisplayReady = true;
	uint32_t first[PIE_DE33_OWNED_WORDS], second[PIE_DE33_OWNED_WORDS];
	if (!de33ProfileMatches() || !de33RecoveryMatches() || !de33ReadOwned(first)) {
		fBootDisplayReady = false;
		IOLog("PIEGfx: DE33 boot state is not the qualified profile\n");
		return false;
	}
	for (uint32_t i = 0; i < fDE33GuardCount; i++) {
		if (!de33Raw(fDE33Guards[i].pa, &fDE33Guards[i].value)) {
			fBootDisplayReady = false;
			return false;
		}
	}
	uint32_t interrupts = 0, debug = 0;
	bool idle = de33Raw(PIE_DE33_LCD + 4, &interrupts) && de33Raw(PIE_DE33_LCD + 0xfc, &debug) &&
	    (interrupts & PIE_DE33_ENABLES) == 0 && (debug & PIE_DE33_UNDERFLOW) == 0;
	IOSleep(2);
	bool stable = idle && de33ReadOwned(second) && memcmp(first, second, sizeof(first)) == 0 &&
	    de33GuardsUnchanged() && de33ProfileMatches() && de33RecoveryMatches();
	if (!stable) {
		fBootDisplayReady = false;
		IOLog("PIEGfx: DE33 boot state unstable or owned interrupt=%08x debug=%08x\n", interrupts, debug);
		return false;
	}
	memcpy(fDE33Image, first, sizeof(fDE33Image));
	memcpy(fDE33Shadow, first, sizeof(fDE33Shadow));
	IODeviceMemory *framebuffer = IODeviceMemory::withRange(physical, length);
	fBootFramebufferMapping = framebuffer != NULL ? framebuffer->map(kIOMapWriteCombineCache) : NULL;
	OSSafeReleaseNULL(framebuffer);
	if (fBootFramebufferMapping == NULL || fBootFramebufferMapping->getVirtualAddress() == 0 ||
	    fBootFramebufferMapping->getLength() < length) {
		fBootDisplayReady = false;
		return false;
	}
	return true;
}
