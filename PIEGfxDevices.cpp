/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <libkern/OSByteOrder.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>

#include "PIEGfxController.h"
#include "PIEGfxV3D.h"

struct PIEGfxDeviceRule {
	uint32_t soc;
	const char *compatible;
	bool ddc;
};

struct PIEGfxBoardRule { uint32_t soc; const char *compatible; bool maliProfileQualified; };
static const PIEGfxBoardRule sBoards[] = {
    { kPIEGfxSoCRK3566, "anbernic,rg353v", true },
    { kPIEGfxSoCRK3566, "miyoo,flip-v2", true },
    { kPIEGfxSoCH700, "anbernic,rg40xx-h", true },
    { kPIEGfxSoCMT8189, "lenovo,quigon", true },
};

static const PIEGfxDeviceRule sDevices[] = {
	{ kPIEGfxSoCH700, "allwinner,sun50i-h616-mali", false },
	{ kPIEGfxSoCH700, "arm,mali-bifrost", false },
	{ kPIEGfxSoCH700, "pie,sun50i-h616-de33", false },
	{ kPIEGfxSoCH700, "pie,sun50i-h616-tcon-lcd", false },
	{ kPIEGfxSoCRK3566, "rockchip,rk3566-vop", false },
	{ kPIEGfxSoCRK3566, "rockchip,rk3568-vop", false },
	{ kPIEGfxSoCRK3566, "rockchip,rk3568-mali", false },
	{ kPIEGfxSoCRK3566, "arm,mali-bifrost", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-hvs", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-pixelvalve0", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-pixelvalve1", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-pixelvalve2", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-pixelvalve3", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-pixelvalve4", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-hdmi0", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-hdmi1", false },
	{ kPIEGfxSoCBCM2711, "brcm,bcm2711-hdmi-i2c", true },
	{ kPIEGfxSoCBCM2711, "brcm,brcm2711-dvp", false },
	{ kPIEGfxSoCBCM2711, "brcm,2711-v3d", false },
	{ kPIEGfxSoCBCM2712, "brcm,bcm2712-hvs", false },
	{ kPIEGfxSoCBCM2712, "brcm,bcm2712-pixelvalve0", false },
	{ kPIEGfxSoCBCM2712, "brcm,bcm2712-pixelvalve1", false },
	{ kPIEGfxSoCBCM2712, "brcm,bcm2712-hdmi0", false },
	{ kPIEGfxSoCBCM2712, "brcm,bcm2712-hdmi1", false },
	{ kPIEGfxSoCBCM2712, "brcm,brcmstb-i2c", true },
	{ kPIEGfxSoCBCM2712, "brcm,brcm2711-dvp", false },
	{ kPIEGfxSoCBCM2712, "brcm,2712-v3d", false },
	{ kPIEGfxSoCSM8250, "qcom,adreno", false },
	{ kPIEGfxSoCSM8250, "qcom,adreno-gmu", false },
};

static bool
namedRegister(IORegistryEntry *node, const char *name, uint32_t *index)
{
	OSData *data = OSDynamicCast(OSData, node->getProperty("reg-names"));
	if (data == NULL) {
		return false;
	}
	const char *bytes = (const char *)data->getBytesNoCopy();
	size_t length = data->getLength(), offset = 0;
	bool found = false;
	for (uint32_t ordinal = 0; offset < length; ordinal++) {
		size_t count = strnlen(bytes + offset, length - offset);
		if (count == length - offset) {
			return false;
		}
		if (strcmp(bytes + offset, name) == 0) {
			if (found) {
				return false;
			}
			*index = ordinal;
			found = true;
		}
		offset += count + 1;
	}
	return found;
}

bool
PIEGfxController::hasCompatible(IORegistryEntry *node, const char *compatible)
{
	OSData *data = OSDynamicCast(OSData, node->getProperty("compatible"));
	if (data == NULL) {
		return false;
	}
	const char *bytes = (const char *)data->getBytesNoCopy();
	size_t offset = 0, length = data->getLength();
	while (offset < length) {
		size_t count = strnlen(bytes + offset, length - offset);
		if (count == length - offset) {
			return false;
		}
		if (strcmp(bytes + offset, compatible) == 0) {
			return true;
		}
		offset += count + 1;
	}
	return false;
}

bool
PIEGfxController::isEnabled(IORegistryEntry *node)
{
	for (IORegistryEntry *entry = node; entry != NULL; entry = entry->getParentEntry(gIODTPlane)) {
		OSObject *status = entry->getProperty("status");
		if (status == NULL) {
			continue;
		}
		OSString *string = OSDynamicCast(OSString, status);
		if (string != NULL) {
			if (!string->isEqualTo("okay") && !string->isEqualTo("ok")) {
				return false;
			}
			continue;
		}
		OSData *data = OSDynamicCast(OSData, status);
		if (data == NULL) {
			return false;
		}
		const char *value = (const char *)data->getBytesNoCopy();
		size_t count = data->getLength();
		bool okay = (count == 5 && memcmp(value, "okay", 5) == 0) ||
		    (count == 3 && memcmp(value, "ok", 3) == 0);
		if (!okay) {
			return false;
		}
	}
	return true;
}

static bool
getWord(IORegistryEntry *node, const char *key, uint32_t *value, bool little = false)
{
	OSData *data = OSDynamicCast(OSData, node->getProperty(key));
	if (data == NULL || data->getLength() != sizeof(uint32_t)) {
		return false;
	}
	*value = little ? OSReadLittleInt32(data->getBytesNoCopy(), 0) :
	    OSReadBigInt32(data->getBytesNoCopy(), 0);
	return true;
}

static bool
hasRegisterRange(IORegistryEntry *node)
{
	OSObject *property = node->getProperty("reg");
	OSData *reg = OSDynamicCast(OSData, property);
	if (property == NULL || (reg != NULL && reg->getLength() == 0)) {
		return false;
	}
	IORegistryEntry *parent = node->getParentEntry(gIODTPlane);
	uint32_t sizeCells;
	return parent == NULL || !getWord(parent, "#size-cells", &sizeCells, true) || sizeCells != 0;
}

static bool
cellCounts(IORegistryEntry *bus, uint32_t *addresses, uint32_t *sizes)
{
	if (bus == NULL) {
		return false;
	}
	*addresses = 2;
	*sizes = 1;
	if ((bus->getProperty("#address-cells") != NULL && !getWord(bus, "#address-cells", addresses, true)) ||
	    (bus->getProperty("#size-cells") != NULL && !getWord(bus, "#size-cells", sizes, true))) {
		return false;
	}
	return *addresses > 0 && *addresses <= 2 && *sizes <= 2;
}

static uint64_t
cellValue(const OSData *data, unsigned offset, uint32_t cells)
{
	const void *bytes = data->getBytesNoCopy();
	return cells == 2 ? OSReadLittleInt64(bytes, offset) :
	    cells == 1 ? OSReadLittleInt32(bytes, offset) : 0;
}

static bool
validRange(uint64_t base, uint64_t length)
{
	return length != 0 && base <= UINT64_MAX - length;
}

static bool
inArmIO(IORegistryEntry *node)
{
	for (; node != NULL; node = node->getParentEntry(gIODTPlane)) {
		if (strcmp(node->getName(gIODTPlane), "arm-io") == 0) {
			return true;
		}
	}
	return false;
}

static bool
translateRange(IORegistryEntry *bus, uint64_t address, uint64_t length, uint64_t *physical)
{
	if (!validRange(address, length)) {
		return false;
	}
	for (; bus != NULL; bus = bus->getParentEntry(gIODTPlane)) {
		OSObject *property = bus->getProperty("ranges");
		OSData *ranges = OSDynamicCast(OSData, property);
		if (property == NULL) {
			if (inArmIO(bus)) {
				if (strcmp(bus->getName(gIODTPlane), "arm-io") == 0) {
					return false;
				}
				continue;
			}
			*physical = address;
			return true;
		}
		if (ranges == NULL) {
			return false;
		}
		if (ranges->getLength() == 0) {
			if (strcmp(bus->getName(gIODTPlane), "arm-io") == 0) {
				return false;
			}
			continue;
		}
		uint32_t childAddresses, childSizes, parentAddresses, parentSizes;
		IORegistryEntry *parent = bus->getParentEntry(gIODTPlane);
		if (!cellCounts(bus, &childAddresses, &childSizes) || childSizes == 0 ||
		    !cellCounts(parent, &parentAddresses, &parentSizes)) {
			return false;
		}
		unsigned stride = (childAddresses + parentAddresses + childSizes) * sizeof(uint32_t);
		if (ranges->getLength() % stride != 0) {
			return false;
		}
		bool found = false;
		uint64_t translated = 0;
		for (unsigned offset = 0; offset < ranges->getLength(); offset += stride) {
			uint64_t child = cellValue(ranges, offset, childAddresses);
			uint64_t target = cellValue(ranges, offset + childAddresses * sizeof(uint32_t), parentAddresses);
			uint64_t span = cellValue(ranges, offset + (childAddresses + parentAddresses) * sizeof(uint32_t), childSizes);
			if (span == 0) {
				continue;
			}
			if (!validRange(child, span) || !validRange(target, span)) {
				return false;
			}
			if (address >= child && address - child < span && length <= span - (address - child)) {
				uint64_t candidate = target + (address - child);
				if (found && candidate != translated) {
					return false;
				}
				translated = candidate;
				found = true;
			}
		}
		if (!found) {
			return false;
		}
		address = translated;
	}
	*physical = address;
	return true;
}

static bool
registerLayout(IORegistryEntry *node, OSData **reg, uint32_t *addresses,
    uint32_t *sizes, unsigned *count)
{
	*reg = OSDynamicCast(OSData, node->getProperty("reg"));
	if (*reg == NULL || !cellCounts(node->getParentEntry(gIODTPlane), addresses, sizes) || *sizes == 0) {
		return false;
	}
	unsigned stride = (*addresses + *sizes) * sizeof(uint32_t);
	if ((*reg)->getLength() % stride != 0) {
		return false;
	}
	*count = (*reg)->getLength() / stride;
	return true;
}

static bool
outsideBusApertures(IORegistryEntry *node, uint64_t start, uint64_t length)
{
	for (IORegistryEntry *bus = node->getParentEntry(gIODTPlane); bus != NULL;
	    bus = bus->getParentEntry(gIODTPlane)) {
		OSData *ranges = OSDynamicCast(OSData, bus->getProperty("ranges"));
		uint32_t childAddresses, childSizes, parentAddresses, parentSizes;
		IORegistryEntry *parent = bus->getParentEntry(gIODTPlane);
		if (ranges == NULL || ranges->getLength() == 0 ||
		    !cellCounts(bus, &childAddresses, &childSizes) || childSizes == 0 ||
		    !cellCounts(parent, &parentAddresses, &parentSizes)) {
			continue;
		}
		unsigned stride = (childAddresses + parentAddresses + childSizes) * sizeof(uint32_t);
		if (ranges->getLength() % stride != 0) {
			continue;
		}
		bool disjoint = true, haveAperture = false;
		for (unsigned offset = 0; offset < ranges->getLength(); offset += stride) {
			uint64_t child = cellValue(ranges, offset, childAddresses);
			uint64_t address = cellValue(ranges, offset + childAddresses * sizeof(uint32_t), parentAddresses);
			uint64_t span = cellValue(ranges, offset + (childAddresses + parentAddresses) * sizeof(uint32_t), childSizes);
			if (span == 0) {
				continue;
			}
			uint64_t base;
			if (!validRange(child, span) || !translateRange(parent, address, span, &base) ||
			    (start < base + span && base < start + length)) {
				disjoint = false;
				break;
			}
			haveAperture = true;
		}
		if (disjoint && haveAperture) {
			return true;
		}
	}
	return false;
}

bool
PIEGfxController::isHDMIDDC(IORegistryEntry *node) const
{
	uint32_t handle;
	if ((!getWord(node, "phandle", &handle) &&
	    !getWord(node, "linux,phandle", &handle) &&
	    !getWord(node, "AAPL,phandle", &handle, true)) || handle == 0) {
		return false;
	}
	const char *hdmi0 = fSoC == kPIEGfxSoCBCM2711 ? "brcm,bcm2711-hdmi0" : "brcm,bcm2712-hdmi0";
	const char *hdmi1 = fSoC == kPIEGfxSoCBCM2711 ? "brcm,bcm2711-hdmi1" : "brcm,bcm2712-hdmi1";
	for (unsigned i = 0; i < fNodes->getCount(); i++) {
		IORegistryEntry *entry = (IORegistryEntry *)fNodes->getObject(i);
		uint32_t ddc;
		if (isEnabled(entry) && (hasCompatible(entry, hdmi0) || hasCompatible(entry, hdmi1)) &&
		    getWord(entry, "ddc", &ddc) && ddc == handle) {
			return true;
		}
	}
	return false;
}

IOService *
PIEGfxController::mt8189Device(const char *compatible, uint64_t base, uint64_t length, unsigned interrupts) const
{
	IOService *service = NULL;
	for (unsigned i = 0; i < fNodes->getCount(); i++) {
		IORegistryEntry *node = (IORegistryEntry *)fNodes->getObject(i);
		if (!hasCompatible(node, compatible) || !isEnabled(node)) {
			continue;
		}
		if (service != NULL || (service = OSDynamicCast(IOService, node)) == NULL) {
			return NULL;
		}
	}
	if (service == NULL) {
		return NULL;
	}
	service->getResources();
	OSArray *lines = OSDynamicCast(OSArray, service->getProperty(gIOInterruptSpecifiersKey));
	if (lines == NULL || lines->getCount() != interrupts || service->getDeviceMemoryCount() != 1) {
		return NULL;
	}
	IODeviceMemory *memory = service->getDeviceMemoryWithIndex(0);
	return memory != NULL && memory->getPhysicalAddress() == base && memory->getLength() == length ? service : NULL;
}

const char *
PIEGfxController::allowedNode(IORegistryEntry *node) const
{
	if (fSoC == kPIEGfxSoCMT8189) {
		return node == fMaliNode ? "mediatek,mt8189-mali" :
		    node == fDisplayNode ? "mediatek,mt8189-disp-ovl" : NULL;
	}
	if (!isEnabled(node)) {
		return NULL;
	}
	for (unsigned i = 0; i < sizeof(sDevices) / sizeof(sDevices[0]); i++) {
		const PIEGfxDeviceRule &rule = sDevices[i];
		if (rule.soc == fSoC && hasCompatible(node, rule.compatible) &&
		    (!rule.ddc || isHDMIDDC(node))) {
			return rule.compatible;
		}
	}
	return NULL;
}

bool
PIEGfxController::simplePicture(void) const
{
	return fSoC == kPIEGfxSoCSM8250 || (fSoC == kPIEGfxSoCMT8189 && fMaliNode == NULL);
}

void
PIEGfxController::publishDisplayRotation(IORegistryEntry *root)
{
	IORegistryIterator *iterator = IORegistryIterator::iterateOver(root, gIODTPlane, kIORegistryIterateRecursively);
	IORegistryEntry *node;
	while (iterator != NULL && (node = iterator->getNextObject()) != NULL) {
		if (!hasCompatible(node, "pie,sm8250-dpu") || !isEnabled(node)) {
			continue;
		}
		uint32_t degrees;
		if (getWord(node, "rotation", &degrees) && degrees < 360 && degrees % 90 == 0) {
			setProperty(kPIEGfxDisplayRotationKey, degrees, 32);
		}
		break;
	}
	OSSafeReleaseNULL(iterator);
}

bool
PIEGfxController::discoverDevices(void)
{
	if (discoverHardware()) {
		return true;
	}
	if (fSoC != kPIEGfxSoCSM8250) {
		return false;
	}
	releaseDevices();
	return true;
}

bool
PIEGfxController::discoverHardware(void)
{
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	if (root == NULL) {
		return false;
	}
	if (hasCompatible(root, "brcm,bcm2711")) {
		fSoC = kPIEGfxSoCBCM2711;
	} else if ((hasCompatible(root, "brcm,bcm2712") || hasCompatible(root, "brcm,bcm2712d0"))) {
		fSoC = kPIEGfxSoCBCM2712;
	} else if (hasCompatible(root, "rockchip,rk3566")) {
		fSoC = kPIEGfxSoCRK3566;
	} else if (hasCompatible(root, "allwinner,sun50i-h700")) {
		fSoC = kPIEGfxSoCH700;
	} else if (hasCompatible(root, "qcom,sm8250")) {
		fSoC = kPIEGfxSoCSM8250;
	} else if (hasCompatible(root, "mediatek,mt8189")) {
		fSoC = kPIEGfxSoCMT8189;
	}
	if (fSoC == kPIEGfxSoCSM8250) {
		publishDisplayRotation(root);
		uint32_t enabled = 1;
		if (PE_parse_boot_argn("piegfx_adreno", &enabled, sizeof(enabled)) && enabled == 0) {
			root->release();
			return true;
		}
	}
	for (unsigned i = 0; i < sizeof(sBoards) / sizeof(sBoards[0]); i++) {
		if (fSoC == sBoards[i].soc && hasCompatible(root, sBoards[i].compatible)) {
			fMaliProfileQualified = sBoards[i].maliProfileQualified;
		}
	}
	if (fSoC == kPIEGfxSoCMT8189 && !fMaliProfileQualified) {
		root->release();
		return true;
	}
	IORegistryIterator *iterator = IORegistryIterator::iterateOver(root, gIODTPlane,
	    kIORegistryIterateRecursively);
	root->release();
	fNodes = OSArray::withCapacity(128);
	fRegions = IONew(Region, kPIEGfxMaxRegions);
	fInterrupts = IONew(Interrupt, kPIEGfxMaxInterrupts);
	if (fRegions != NULL) {
		bzero(fRegions, sizeof(Region) * kPIEGfxMaxRegions);
	}
	if (fInterrupts != NULL) {
		bzero(fInterrupts, sizeof(Interrupt) * kPIEGfxMaxInterrupts);
	}
	if (fSoC == 0 || iterator == NULL || fNodes == NULL || fRegions == NULL || fInterrupts == NULL) {
		OSSafeReleaseNULL(iterator);
		return false;
	}
	IORegistryEntry *node;
	while ((node = OSDynamicCast(IORegistryEntry, iterator->getNextObject())) != NULL) {
		if (!fNodes->setObject(node)) {
			iterator->release();
			return false;
		}
	}
	bool valid = iterator->isValid();
	iterator->release();
	if (!valid) {
		return false;
	}
	if (fSoC == kPIEGfxSoCMT8189) {
		fMaliNode = mt8189Device("mediatek,mt8189-mali", 0x13000000, 0x4000, 3);
		if (fMaliNode == NULL) {
			return true;
		}
		fDisplayNode = mt8189Device("mediatek,mt8189-disp-ovl", PIE_OVL_BASE, PIE_OVL_LENGTH, 1);
		if (fDisplayNode != NULL && fDisplayNode->getProperty("iommus") != NULL) {
			fDisplayNode = NULL;
		}
	}
	for (unsigned i = 0; i < fNodes->getCount(); i++) {
		node = (IORegistryEntry *)fNodes->getObject(i);
		const char *compatible = allowedNode(node);
		if (compatible == NULL) {
			continue;
		}
		IORegistryEntry **target = NULL;
		if (strcmp(compatible, "brcm,2711-v3d") == 0 || strcmp(compatible, "brcm,2712-v3d") == 0) {
			target = &fV3DNode;
		} else if (strcmp(compatible, "brcm,bcm2711-hvs") == 0 || strcmp(compatible, "brcm,bcm2712-hvs") == 0) {
			target = &fDisplayNode;
		} else if (strcmp(compatible, "rockchip,rk3566-vop") == 0 || strcmp(compatible, "rockchip,rk3568-vop") == 0) {
			target = &fDisplayNode;
		} else if (strcmp(compatible, "pie,sun50i-h616-de33") == 0) {
			target = &fDisplayNode;
		} else if (strcmp(compatible, "pie,sun50i-h616-tcon-lcd") == 0) {
			target = &fDE33LCDNode;
		} else if (strcmp(compatible, "rockchip,rk3568-mali") == 0 || strcmp(compatible, "arm,mali-bifrost") == 0 ||
		    strcmp(compatible, "allwinner,sun50i-h616-mali") == 0) {
			target = &fMaliNode;
		} else if (strcmp(compatible, "qcom,adreno") == 0) {
			target = &fAdrenoNode;
		} else if (strcmp(compatible, "qcom,adreno-gmu") == 0) {
			target = &fAdrenoGMUNode;
		}
		if (target != NULL) {
			if (*target != NULL) {
				IOLog("PIEGfx: ambiguous DMA target\n");
				return false;
			}
			*target = node;
		}
		char path[kPIEGfxPathSize];
		int pathLength = sizeof(path);
		if (!node->getPath(path, &pathLength, gIODTPlane)) {
			IOLog("PIEGfx: device path is too long\n");
			if (fSoC == kPIEGfxSoCMT8189 && node == fDisplayNode) {
				fDisplayNode = NULL;
				continue;
			}
			return false;
		}
		IOService *service = OSDynamicCast(IOService, node);
		if (service == NULL) {
			IOLog("PIEGfx: no resource provider for %.64s\n", path);
			return false;
		}
		service->getResources();
		bool adreno = node == fAdrenoNode || node == fAdrenoGMUNode;
		uint32_t role = node == fV3DNode || node == fMaliNode || adreno ? kPIEGfxRoleGPU : kPIEGfxRoleDisplay;
		unsigned memoryCount = service->getDeviceMemoryCount();
		if (hasRegisterRange(node) && memoryCount == 0) {
			IOLog("PIEGfx: no translated registers for %.64s\n", path);
			return false;
		}
		for (unsigned reg = 0; reg < memoryCount; reg++) {
			IODeviceMemory *memory = service->getDeviceMemoryWithIndex(reg);
			if (memory == NULL || fRegionCount == kPIEGfxMaxRegions) {
				return false;
			}
			uint64_t base = memory->getPhysicalAddress(), length = memory->getLength();
			if (fSoC == kPIEGfxSoCH700 && node == fMaliNode &&
			    (memoryCount != 1 || base != 0x01800000 || length != 0x40000)) {
				return false;
			}
			const uint64_t mask = kPIEGfxMappingPageSize - 1;
			if (!validRange(base, length) || base + length > UINT64_MAX - mask || (base & 3U) != 0) {
				return false;
			}
			Region &region = fRegions[fRegionCount];
			PIEGfxRegion &info = region.info;
			info.version = kPIEGfxABIVersion;
			info.size = sizeof(info);
			info.index = fRegionCount++;
			info.regIndex = reg;
			info.physicalBase = base;
			info.length = length;
			info.mappingOffset = base & mask;
			info.mappingLength = ((base + length + mask) & ~mask) - (base & ~mask);
			strlcpy(info.nodePath, path, sizeof(info.nodePath));
			strlcpy(info.compatible, compatible, sizeof(info.compatible));
			if (fSoC == kPIEGfxSoCMT8189 && node == fDisplayNode) {
				info.roles = kPIEGfxRoleDisplay;
				fOVLMap = service->mapDeviceMemoryWithIndex(reg, kIOMapInhibitCache);
				continue;
			}
			info.flags = kPIEGfxRegionMappable;
			region.mapping = service->mapDeviceMemoryWithIndex(reg, kIOMapInhibitCache);
			region.v3d = node == fV3DNode;
			region.mali = node == fMaliNode;
			region.adreno = adreno;
			info.roles = role;
			if (region.mapping == NULL || region.mapping->getLength() < length ||
			    region.mapping->getVirtualAddress() == 0 || (region.mapping->getVirtualAddress() & 3U) != 0 ||
			    region.mapping->getVirtualAddress() > UINTPTR_MAX - length) {
				IOLog("PIEGfx: cannot map kernel registers for %.64s reg %u\n", path, reg);
				return false;
			}
		}
		OSArray *specifiers = OSDynamicCast(OSArray, service->getProperty(gIOInterruptSpecifiersKey));
		if (specifiers == NULL && (node->getProperty("interrupts") != NULL ||
		    node->getProperty("interrupts-extended") != NULL)) {
			IOLog("PIEGfx: no translated interrupts for %.64s\n", path);
			return false;
		}
		unsigned irqCount = specifiers != NULL ? specifiers->getCount() : 0;
		if (fSoC == kPIEGfxSoCH700 && node == fMaliNode && irqCount != 3) {
			return false;
		}
		for (unsigned irq = 0; irq < irqCount; irq++) {
			if (fInterruptCount == kPIEGfxMaxInterrupts) {
				return false;
			}
			Interrupt &line = fInterrupts[fInterruptCount];
			line.info.version = kPIEGfxABIVersion;
			line.info.size = sizeof(line.info);
			line.info.index = fInterruptCount++;
			line.info.interruptIndex = irq;
			strlcpy(line.info.nodePath, path, sizeof(line.info.nodePath));
			line.info.roles = role;
			line.node = service;
			line.node->retain();
		}
	}
	if (fRegionCount == 0) {
		return false;
	}
	checkPageExposure();
	return discoverPower();
}

static bool
sameInterruptVector(IOService *a, uint32_t indexA, IOService *b, uint32_t indexB)
{
	OSArray *controllersA = OSDynamicCast(OSArray, a->getProperty(gIOInterruptControllersKey));
	OSArray *controllersB = OSDynamicCast(OSArray, b->getProperty(gIOInterruptControllersKey));
	OSArray *specifiersA = OSDynamicCast(OSArray, a->getProperty(gIOInterruptSpecifiersKey));
	OSArray *specifiersB = OSDynamicCast(OSArray, b->getProperty(gIOInterruptSpecifiersKey));
	if (controllersA == NULL || controllersB == NULL || specifiersA == NULL || specifiersB == NULL) {
		return false;
	}
	OSObject *controllerA = controllersA->getObject(indexA), *controllerB = controllersB->getObject(indexB);
	OSData *specifierA = OSDynamicCast(OSData, specifiersA->getObject(indexA));
	OSData *specifierB = OSDynamicCast(OSData, specifiersB->getObject(indexB));
	return controllerA != NULL && controllerB != NULL && specifierA != NULL && specifierB != NULL &&
	    controllerA->isEqualTo(controllerB) && specifierA->isEqualTo(specifierB);
}

void
PIEGfxController::logSharedInterrupts(void)
{
	for (unsigned i = 0; i < fInterruptCount; i++) {
		for (unsigned j = i + 1; j < fInterruptCount; j++) {
			if (sameInterruptVector(fInterrupts[i].node, fInterrupts[i].info.interruptIndex,
			    fInterrupts[j].node, fInterrupts[j].info.interruptIndex)) {
				IOLog("PIEGfx: irq %u shares its vector with irq %u\n", i, j);
			}
		}
	}
}

bool
PIEGfxController::discoverPower(void)
{
	if (fSoC == kPIEGfxSoCRK3566 || fSoC == kPIEGfxSoCH700 || fSoC == kPIEGfxSoCMT8189) return discoverMali();
	if (fSoC == kPIEGfxSoCSM8250) return discoverAdreno();
	if (fV3DNode != NULL) {
		const char *names[3] = { "sms", "hub", "core0" };
		IOMemoryMap **mappings[3] = { &fSMSMapping, &fV3DHubMapping, &fV3DCoreMapping };
		uint32_t lengths[3] = { kV3DSMSTEE + sizeof(uint32_t), kV3DMMUDebug + sizeof(uint32_t),
		    (uint32_t)(fSoC == kPIEGfxSoCBCM2711 ? kV3D4GMPConfig : kV3D7GMPConfig) + (uint32_t)sizeof(uint32_t) };
		for (unsigned n = 0; n < 3; n++) {
			if ((fSoC == kPIEGfxSoCBCM2711 && n == 0) || (fSoC == kPIEGfxSoCBCM2712 && n == 2)) {
				continue;
			}
			uint32_t index;
			if (!namedRegister(fV3DNode, names[n], &index)) {
				continue;
			}
			for (uint32_t i = 0; i < fRegionCount; i++) {
				const Region &region = fRegions[i];
				if (region.v3d && region.info.regIndex == index && region.info.length >= lengths[n]) {
					*mappings[n] = region.mapping;
					(*mappings[n])->retain();
				}
			}
		}
		if (fSoC == kPIEGfxSoCBCM2712 && (fSMSMapping == NULL || fV3DHubMapping == NULL)) {
			IOLog("PIEGfx: V3D SMS or hub controls unavailable; GPU retirement capability omitted\n");
		}
		if (fSoC == kPIEGfxSoCBCM2712) {
			clock_interval_to_deadline(2000, kMillisecondScale, &fV3DResumeDeadline);
			fV3DStartOff = true;
		}
	}
	const char *compatible = fSoC == kPIEGfxSoCBCM2711 ? "brcm,bcm2711-pm" : "brcm,bcm2712-pm";
	IOService *provider = NULL;
	for (unsigned i = 0; i < fNodes->getCount(); i++) {
		IORegistryEntry *node = (IORegistryEntry *)fNodes->getObject(i);
		if (!isEnabled(node) || !hasCompatible(node, compatible)) {
			continue;
		}
		if (provider != NULL || (provider = OSDynamicCast(IOService, node)) == NULL) {
			IOLog("PIEGfx: ambiguous or unavailable PM provider\n");
			return false;
		}
	}
	if (provider == NULL) {
		IOLog("PIEGfx: V3D power controls unavailable\n");
		return true;
	}
	provider->getResources();
	fPMMapping = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fSoC == kPIEGfxSoCBCM2711) {
		fASBMapping = provider->mapDeviceMemoryWithIndex(2, kIOMapInhibitCache);
	}
	uint64_t length = fSoC == kPIEGfxSoCBCM2711 ? 0x110U : 0x308U;
	if (fPMMapping == NULL || fPMMapping->getLength() < length ||
	    fPMMapping->getVirtualAddress() == 0 || (fPMMapping->getVirtualAddress() & 3U) != 0 ||
	    fPMMapping->getVirtualAddress() > UINTPTR_MAX - length ||
	    (fSoC == kPIEGfxSoCBCM2711 && (fASBMapping == NULL || fASBMapping->getLength() < 0x10U ||
	    fASBMapping->getVirtualAddress() == 0 || (fASBMapping->getVirtualAddress() & 3U) != 0 ||
	    fASBMapping->getVirtualAddress() > UINTPTR_MAX - 0x10U))) {
		IOLog("PIEGfx: cannot map PM registers\n");
		return false;
	}
	return true;
}

void
PIEGfxController::checkPageExposure(void)
{
	for (unsigned n = 0; n < fNodes->getCount(); n++) {
		IORegistryEntry *node = (IORegistryEntry *)fNodes->getObject(n);
		if (allowedNode(node) != NULL || !hasRegisterRange(node)) {
			continue;
		}
		char path[kPIEGfxPathSize];
		int pathLength = sizeof(path);
		if (!node->getPath(path, &pathLength, gIODTPlane)) {
			strlcpy(path, node->getName(gIODTPlane), sizeof(path));
		}
		IOService *service = OSDynamicCast(IOService, node);
		if (service != NULL) {
			service->getResources();
		}
		OSData *reg;
		uint32_t addresses, sizes;
		unsigned count;
		if (!registerLayout(node, &reg, &addresses, &sizes, &count)) {
			checkRangeExposure(node, path, 0, false, 0, 0);
			continue;
		}
		unsigned memoryCount = service != NULL ? service->getDeviceMemoryCount() : 0;
		if (memoryCount != count) {
			IOLog("PIEGfx: checking %.64s registers from device-tree ranges\n", path);
		}
		for (unsigned r = 0; r < count; r++) {
			IODeviceMemory *memory = memoryCount == count ? service->getDeviceMemoryWithIndex(r) : NULL;
			uint64_t base = 0, length;
			bool translated;
			if (memory != NULL && validRange(memory->getPhysicalAddress(), memory->getLength())) {
				base = memory->getPhysicalAddress();
				length = memory->getLength();
				translated = true;
			} else {
				unsigned offset = r * (addresses + sizes) * sizeof(uint32_t);
				uint64_t address = cellValue(reg, offset, addresses);
				length = cellValue(reg, offset + addresses * sizeof(uint32_t), sizes);
				translated = length == 0 || translateRange(node->getParentEntry(gIODTPlane), address, length, &base);
			}
			checkRangeExposure(node, path, r, translated, base, length);
		}
	}
}

void
PIEGfxController::checkRangeExposure(IORegistryEntry *node, const char *path, unsigned reg,
    bool translated, uint64_t base, uint64_t length)
{
    if (translated && fSoC == kPIEGfxSoCRK3566 && fDisplayNode &&
        hasCompatible(node, "rockchip,rk3568-iommu") &&
        (base == 0xfe043e00ULL || base == 0xfe043f00ULL) && length && length <= 0xfe044000ULL - base) {
        return;
    }
	if (translated && length == 0) {
		return;
	}
	for (unsigned i = 0; i < fRegionCount; i++) {
		PIEGfxRegion &info = fRegions[i].info;
		if ((info.flags & kPIEGfxRegionMappable) == 0) {
			continue;
		}
		uint64_t start = info.physicalBase - info.mappingOffset;
		if (translated) {
			if (start >= base + length || base >= start + info.mappingLength) {
				continue;
			}
			IOLog("PIEGfx: refusing %.64s reg %u: 16K window overlaps %.64s reg %u\n",
			    info.nodePath, info.regIndex, path, reg);
		} else {
			if (outsideBusApertures(node, start, info.mappingLength)) {
				continue;
			}
			IOLog("PIEGfx: refusing %.64s reg %u: 16K window may overlap untranslated %.64s reg %u\n",
			    info.nodePath, info.regIndex, path, reg);
		}
		info.flags &= ~kPIEGfxRegionMappable;
	}
}

void
PIEGfxController::releaseDevices(void)
{
    fBootRecoveryValid = false;
    OSSafeReleaseNULL(fBootFramebufferMapping);
    OSSafeReleaseNULL(fVOP2MMUMapping);
	OSSafeReleaseNULL(fVOP2Mapping);
	releaseMali();
	releaseAdreno();
	OSSafeReleaseNULL(fSMSMapping);
	OSSafeReleaseNULL(fV3DHubMapping);
	OSSafeReleaseNULL(fV3DCoreMapping);
	OSSafeReleaseNULL(fASBMapping);
	OSSafeReleaseNULL(fPMMapping);
	for (unsigned i = 0; i < kPIEGfxDE33Windows; i++) {
		OSSafeReleaseNULL(fDE33Maps[i]);
	}
	OSSafeReleaseNULL(fOVLMap);
	OSSafeReleaseNULL(fOVLTimingMap);
	if (fInterrupts != NULL) {
		for (unsigned i = 0; i < fInterruptCount; i++) {
			OSSafeReleaseNULL(fInterrupts[i].node);
		}
		IODelete(fInterrupts, Interrupt, kPIEGfxMaxInterrupts);
		fInterrupts = NULL;
	}
	if (fRegions != NULL) {
		for (unsigned i = 0; i < fRegionCount; i++) {
			OSSafeReleaseNULL(fRegions[i].mapping);
		}
		IODelete(fRegions, Region, kPIEGfxMaxRegions);
		fRegions = NULL;
	}
	fRegionCount = fInterruptCount = 0;
	fV3DNode = fDisplayNode = fMaliNode = fDE33LCDNode = fAdrenoNode = fAdrenoGMUNode = NULL;
	OSSafeReleaseNULL(fNodes);
}

IORegistryEntry *
PIEGfxController::targetNode(uint32_t target) const
{
	switch (target) {
	case kPIEGfxTargetV3D:
		return fV3DNode;
	case kPIEGfxTargetHVS:
        return fSoC == kPIEGfxSoCBCM2711 || fSoC == kPIEGfxSoCBCM2712 ? fDisplayNode : NULL;
    case kPIEGfxTargetVOP2:
        return fSoC == kPIEGfxSoCRK3566 ? fDisplayNode : NULL;
	case kPIEGfxTargetDE33:
		return fSoC == kPIEGfxSoCH700 ? fDisplayNode : NULL;
	case kPIEGfxTargetOVL:
		return fSoC == kPIEGfxSoCMT8189 ? fDisplayNode : NULL;
	case kPIEGfxTargetMali:
		return fMaliNode;
	case kPIEGfxTargetAdreno:
		return fAdreno != NULL ? fAdrenoNode : NULL;
	default:
		return NULL;
	}
}
