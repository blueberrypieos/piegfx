/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <libkern/OSByteOrder.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>

#include "PIEGfxController.h"
#include "PIEGfxAdreno.h"

static_assert((uint32_t)kPIEGfxAdrenoSpaceDriver == (uint32_t)kAdrenoSpaceDriver &&
    (uint32_t)kPIEGfxAdrenoSpaceClient == (uint32_t)kAdrenoSpaceClient &&
    (uint32_t)kPIEGfxAdrenoSpaceGMU == (uint32_t)kAdrenoSpaceGMU, "Adreno spaces");

enum {
	kAdrenoFaultsLogged = 8,
	kAdrenoFaultsTaken = 256,
	kAdrenoBankInterrupt = 2,
	kAdrenoSecureTries = 20,
	kAdrenoSecureTimeoutMS = 2000,
};

struct PIEGfxAdrenoBus {
	volatile uint32_t *block[kAdrenoBlockCount];

	uint32_t
	read(uint32_t index, uint32_t offset)
	{
		uint32_t value = block[index][offset / 4];
		__asm__ volatile("dsb sy" ::: "memory");
		return value;
	}
	void
	write(uint32_t index, uint32_t offset, uint32_t value)
	{
		__asm__ volatile("dsb sy" ::: "memory");
		block[index][offset / 4] = value;
	}
	void
	write64(uint32_t index, uint32_t offset, uint64_t value)
	{
		__asm__ volatile("dsb sy" ::: "memory");
		*(volatile uint64_t *)&block[index][offset / 4] = value;
	}
	void delay(uint32_t microseconds) { IODelay(microseconds); }
};

struct PIEGfxAdrenoDevice {
	PIEGfxAdrenoUnit<PIEGfxAdrenoBus> unit;
	PIEGfxAdrenoBus bus;
	IOMemoryMap *maps[kAdrenoBlockCount];
	IOService *translation;
	_Atomic bool powered;
	bool retired;
	bool keptOff;
	uint32_t step;
	uint32_t zap;
	int32_t zapResult;
	bool apertureLogged, apertureFailureLogged, zapListed;
	uint32_t startsLogged, stopsLogged, straysLogged, offsLogged, cutsLogged;

	IOSimpleLock *faultLock;
	IOFilterInterruptEventSource *faultSources[kAdrenoBankCount];
	bool faultAccess;
	PIEGfxAdrenoFault fault;
	uint32_t faultSource, faultCount, faultsNow;
	uint32_t lastFaultLogged, faultReports;
	uint64_t faultTable;
};

static const char kAdrenoZapActive[] = "pie,adreno-zap-active";
static const char kAdrenoKeptOff[] = "pie,adreno-kept-off";

#pragma mark Discovery

static volatile uint32_t *
adrenoMap(IOMemoryMap **slot, uint64_t base, uint64_t size)
{
	IODeviceMemory *range = IODeviceMemory::withRange(base, size);
	*slot = range != NULL ? range->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(range);
	return *slot != NULL ? (volatile uint32_t *)(*slot)->getVirtualAddress() : NULL;
}

static bool
adrenoInRAM(uint64_t base, uint64_t size)
{
	IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
	OSData *start = chosen != NULL ? OSDynamicCast(OSData, chosen->getProperty("dram-base")) : NULL;
	OSData *length = chosen != NULL ? OSDynamicCast(OSData, chosen->getProperty("dram-size")) : NULL;
	bool inside = true;
	if (start != NULL && length != NULL && start->getLength() == 8 && length->getLength() == 8) {
		uint64_t ram = OSReadLittleInt64(start->getBytesNoCopy(), 0);
		uint64_t ramSize = OSReadLittleInt64(length->getBytesNoCopy(), 0);
		inside = ram == 0 || ramSize == 0 || ramSize > UINT64_MAX - ram || size > UINT64_MAX - base ||
		    (base < ram + ramSize && ram < base + size);
	}
	OSSafeReleaseNULL(chosen);
	return inside;
}

const char *
PIEGfxController::publishAdrenoResources(void)
{
	static const char *const names[] = { "SH0", "MC0", "ACV", "CN0", "cx.lvl", "mx.lvl", "gfx.lvl" };
	enum { kCount = sizeof(names) / sizeof(names[0]) };
	IOMemoryMap *map;
	volatile uint32_t *database = adrenoMap(&map, kAdrenoDatabaseBase, kAdrenoDatabaseSize);
	if (database == NULL) {
		return "the command database does not map";
	}
	char list[kCount * 9];
	uint32_t listSize = 0, addresses[kCount];
	bool complete = true;
	for (uint32_t i = 0; complete && i < kCount; i++) {
		PIEGfxAdrenoResource resource = {};
		complete = piegfxAdrenoFindResource([database](uint32_t offset) { return database[offset / 4]; },
		    names[i], &resource);
		if (!complete) {
			IOLog("PIEGfx: Adreno: the command database has no usable %.16s\n", names[i]);
			break;
		}
		addresses[i] = OSSwapHostToBigInt32(resource.address);
		uint32_t nameSize = (uint32_t)strlen(names[i]) + 1;
		memcpy(list + listSize, names[i], nameSize);
		listSize += nameSize;
		if (resource.dataSize == 0) {
			continue;
		}
		uint8_t data[kAdrenoDatabaseData];
		for (uint32_t n = 0; n < resource.dataSize; n++) {
			uint32_t offset = resource.data + n;
			data[n] = (uint8_t)(database[offset / 4] >> 8 * (offset & 3));
		}
		char property[32];
		snprintf(property, sizeof(property), "pie,cmd-db-%s", names[i]);
		OSData *value = OSData::withBytes(data, resource.dataSize);
		complete = value != NULL && fAdrenoNode->setProperty(property, value);
		OSSafeReleaseNULL(value);
	}
	map->release();
	OSData *value = complete ? OSData::withBytes(list, listSize) : NULL;
	complete = value != NULL && fAdrenoNode->setProperty("pie,cmd-db-names", value);
	OSSafeReleaseNULL(value);
	value = complete ? OSData::withBytes(addresses, sizeof(addresses)) : NULL;
	complete = value != NULL && fAdrenoNode->setProperty("pie,cmd-db-addresses", value);
	OSSafeReleaseNULL(value);
	return complete ? NULL : "the command database is incomplete";
}

const char *
PIEGfxController::prepareAdreno(void)
{
	const Region *gpu = NULL, *gmu = NULL, *votes = NULL;
	for (uint32_t i = 0; i < fRegionCount; i++) {
		const PIEGfxRegion &info = fRegions[i].info;
		if ((info.flags & kPIEGfxRegionMappable) == 0) {
			return "its registers share a page with another device's";
		}
		if (info.physicalBase == kAdrenoGPUBase) {
			gpu = &fRegions[i];
		} else if (info.physicalBase == kAdrenoGMUBase) {
			gmu = &fRegions[i];
		} else if (info.physicalBase == kAdrenoVotesBase) {
			votes = &fRegions[i];
		}
	}
	if (gpu == NULL || gmu == NULL || votes == NULL || gmu->info.length > kAdrenoGMUSize ||
	    gmu->info.length < kGMUFenceClear + sizeof(uint32_t) || gpu->info.length < kGPUSize ||
	    votes->info.length < kVotesFirst + kVotesGroups * kVotesStride) {
		return "the device tree's registers are not this SoC's";
	}
	for (unsigned i = 0; i < fNodes->getCount(); i++) {
		IORegistryEntry *node = (IORegistryEntry *)fNodes->getObject(i);
		if (isEnabled(node) && hasCompatible(node, "qcom,adreno-smmu")) {
			fAdreno->translation = OSDynamicCast(IOService, node);
		}
	}
	if (fAdreno->translation == NULL) {
		return "the device tree has no translation unit";
	}
	if (adrenoInRAM(kAdrenoZapBase, kAdrenoZapSize)) {
		return "the zap shader's memory is not set aside";
	}
	volatile uint32_t **block = fAdreno->bus.block;
	block[kAdrenoBlockGCC] = adrenoMap(&fAdreno->maps[kAdrenoBlockGCC], kAdrenoGCCBase, kAdrenoGCCSize);
	block[kAdrenoBlockGPUCC] = adrenoMap(&fAdreno->maps[kAdrenoBlockGPUCC], kAdrenoGPUCCBase, kAdrenoGPUCCSize);
	block[kAdrenoBlockSMMU] = adrenoMap(&fAdreno->maps[kAdrenoBlockSMMU], kAdrenoSMMUBase, kAdrenoSMMUSize);
	const struct { uint32_t block; const Region *region; } shared[] = {
		{ kAdrenoBlockGMU, gmu }, { kAdrenoBlockGPU, gpu }, { kAdrenoBlockVotes, votes },
	};
	for (const auto &one : shared) {
		one.region->mapping->retain();
		fAdreno->maps[one.block] = one.region->mapping;
		block[one.block] = (volatile uint32_t *)one.region->mapping->getVirtualAddress();
	}
	for (uint32_t i = 0; i < kAdrenoBlockCount; i++) {
		if (block[i] == NULL) {
			return "its registers do not map";
		}
	}
	const char *problem = publishAdrenoResources();
	if (problem != NULL) {
		return problem;
	}

	fAdreno->keptOff = fAdrenoNode->getProperty(kAdrenoKeptOff) != NULL;
	if (fAdreno->keptOff) {
		fAdreno->step = kAdrenoStepKeptOff;
		IOLog("PIEGfx: Adreno: kept off until the system starts again\n");
	}
	OSObject *active = fAdrenoNode->getProperty(kAdrenoZapActive);
	if (active != NULL) {
		fAdreno->zap = active == kOSBooleanTrue ? kPIEGfxAdrenoZapActive : kPIEGfxAdrenoZapFailed;
	}
	fAdreno->translation->getResources();
	fAdreno->faultLock = IOSimpleLockAlloc();
	if (fAdreno->faultLock == NULL) {
		return "no memory";
	}
	for (uint32_t i = 0; i < kAdrenoBankCount; i++) {
		IOFilterInterruptEventSource *source = IOFilterInterruptEventSource::filterInterruptEventSource(this,
		    adrenoFaultAction, adrenoFaultFilter, fAdreno->translation, (int)(kAdrenoBankInterrupt + i));
		if (source == NULL) {
			return "the translation unit has no fault interrupts";
		}
		if (fInterruptWorkLoop->addEventSource(source) != kIOReturnSuccess) {
			source->release();
			return "the translation unit's fault interrupts are taken";
		}
		source->disable();
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fAdreno->faultLock);
		fAdreno->faultSources[i] = source;
		IOSimpleLockUnlockEnableInterrupt(fAdreno->faultLock, state);
	}
	return NULL;
}

bool
PIEGfxController::discoverAdreno(void)
{
	const char *problem = "the device tree has no GPU or no management unit";
	if (fAdrenoNode != NULL && fAdrenoGMUNode != NULL) {
		fAdreno = IONewZero(PIEGfxAdrenoDevice, 1);
		problem = "no memory";
		if (fAdreno != NULL) {
			fAdreno->retired = true;
			problem = prepareAdreno();
		}
	}
	if (problem != NULL) {
		IOLog("PIEGfx: Adreno unavailable: %.64s\n", problem);
	}
	return problem == NULL;
}

void
PIEGfxController::releaseAdreno(void)
{
	if (fAdreno == NULL) {
		return;
	}
	if (!fAdreno->retired) {
		IOLog("PIEGfx: Adreno retirement unconfirmed; its state is kept\n");
		fAdreno = NULL;
		return;
	}
	for (uint32_t i = 0; i < kAdrenoBankCount; i++) {
		if (fAdreno->faultSources[i] != NULL) {
			fAdreno->faultSources[i]->disable();
			fInterruptWorkLoop->removeEventSource(fAdreno->faultSources[i]);
			OSSafeReleaseNULL(fAdreno->faultSources[i]);
		}
	}
	for (uint32_t i = 0; i < kAdrenoBlockCount; i++) {
		OSSafeReleaseNULL(fAdreno->maps[i]);
	}
	if (fAdreno->faultLock != NULL) {
		IOSimpleLockFree(fAdreno->faultLock);
	}
	IODelete(fAdreno, PIEGfxAdrenoDevice, 1);
	fAdreno = NULL;
}

#pragma mark Faults

static bool
adrenoRecordFault(PIEGfxAdrenoDevice *device, uint32_t bank)
{
	PIEGfxAdrenoFault fault;
	if (!device->faultAccess || device->faultsNow >= kAdrenoFaultsTaken ||
	    !(bank < kAdrenoBankCount ? device->unit.takeFault(device->bus, bank, &fault) :
	    device->unit.takeGlobalFault(device->bus, &fault))) {
		return false;
	}
	device->fault = fault;
	device->faultSource = bank == kAdrenoBankGPU ? (uint32_t)kPIEGfxAdrenoFaultGPU :
	    bank == kAdrenoBankGMU ? (uint32_t)kPIEGfxAdrenoFaultGMU : (uint32_t)kPIEGfxAdrenoFaultUnknown;
	device->faultTable = bank == kAdrenoBankGPU ? device->unit.currentClientTable(device->bus) : 0;
	device->faultCount++;
	device->faultsNow++;
	return true;
}

bool
PIEGfxController::adrenoFaultFilter(OSObject *owner, IOFilterInterruptEventSource *source)
{
	PIEGfxAdrenoDevice *device = ((PIEGfxController *)owner)->fAdreno;
	bool recorded = false, off = true;
	if (device == NULL) {
		source->disable();
		return false;
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(device->faultLock);
	for (uint32_t bank = 0; bank < kAdrenoBankCount; bank++) {
		if (device->faultSources[bank] == source) {
			recorded = adrenoRecordFault(device, bank);
			off = !device->faultAccess || device->faultsNow >= kAdrenoFaultsTaken;
		}
	}
	IOSimpleLockUnlockEnableInterrupt(device->faultLock, state);
	if (off) {
		source->disable();
	}
	return recorded;
}

void
PIEGfxController::adrenoFaultAction(OSObject *owner, IOInterruptEventSource *, int)
{
	PIEGfxAdrenoDevice *device = ((PIEGfxController *)owner)->fAdreno;
	if (device == NULL) {
		return;
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(device->faultLock);
	PIEGfxAdrenoFault fault = device->fault;
	uint32_t source = device->faultSource, count = device->faultsNow;
	bool report = count > device->lastFaultLogged && device->faultReports < kAdrenoFaultsTaken &&
	    (count <= kAdrenoFaultsLogged || count == kAdrenoFaultsTaken);
	if (report) {
		device->lastFaultLogged = count;
		device->faultReports++;
	}
	IOSimpleLockUnlockEnableInterrupt(device->faultLock, state);
	if (report) {
		IOLog("PIEGfx: Adreno %.24s fault %u at %llx: status %08x, syndrome %08x, stream %x%.24s\n",
		    source == kPIEGfxAdrenoFaultGPU ? "GPU" : source == kPIEGfxAdrenoFaultGMU ? "GMU" : "unknown",
		    count, (unsigned long long)fault.address,
		    fault.status, fault.syndrome, fault.stream, count >= kAdrenoFaultsTaken ? "; no more are taken" : "");
	}
}

#pragma mark Power

uint32_t
PIEGfxController::adrenoPowerState(void) const
{
	return fAdreno == NULL ? kPIEGfxUnknown : __c11_atomic_load(&fAdreno->powered, __ATOMIC_ACQUIRE) ? kPIEGfxOn :
	    fAdreno->retired ? kPIEGfxOff : kPIEGfxUnknown;
}

static int32_t
adrenoSecureCall(uint32_t function, uint32_t kinds, const uint64_t arguments[4], uint64_t *result)
{
	uint64_t first = piegfxAdrenoSecureCall(function), session = 0;
	uint64_t deadline;
	clock_interval_to_deadline(kAdrenoSecureTimeoutMS, kMillisecondScale, &deadline);
	int32_t status = kAdrenoSecureBusy;
	for (uint32_t tries = 0; tries < kAdrenoSecureTries && status == kAdrenoSecureBusy; tries++) {
		if (tries != 0) {
			IOSleep(30);
		}
		uint64_t start = first;
		session = 0;
		do {
			if (mach_absolute_time() >= deadline) {
				return kIOReturnTimeout;
			}
			register uint64_t x0 __asm__("x0") = start;
			register uint64_t x1 __asm__("x1") = kinds;
			register uint64_t x2 __asm__("x2") = arguments[0];
			register uint64_t x3 __asm__("x3") = arguments[1];
			register uint64_t x4 __asm__("x4") = arguments[2];
			register uint64_t x5 __asm__("x5") = arguments[3];
			register uint64_t x6 __asm__("x6") = session;
			register uint64_t x7 __asm__("x7") = 0;
			__asm__ volatile("dsb sy\n\tsmc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5),
			    "+r"(x6), "+r"(x7) :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
			    "cc", "memory");
			status = (int32_t)x0;
			session = x6;
			*result = x1;
			start = x0;
		} while (status == kAdrenoSecureInterrupted);
	}
	return status;
}

static bool
adrenoSecureAvailable(uint32_t function, int32_t *status)
{
	const uint64_t arguments[4] = { 2U << 24 | function, 0, 0, 0 };
	uint64_t result = 0;
	*status = adrenoSecureCall(kAdrenoSecureAvailable, 1, arguments, &result);
	return *status == 0 && result != 0;
}

static bool
adrenoSetAperture(PIEGfxAdrenoDevice *device)
{
	const uint64_t arguments[4] = { 0xFFFF0000U | kAdrenoBankGPU, UINT32_MAX, UINT32_MAX, UINT32_MAX };
	uint64_t result = 0;
	int32_t status;
	bool available = adrenoSecureAvailable(kAdrenoSecureAperture, &status);
	if (available) {
		status = adrenoSecureCall(kAdrenoSecureAperture, 4, arguments, &result);
	}
	if (status == kIOReturnTimeout) {
		IOLog("PIEGfx: Adreno aperture timed out. Kept off until the system starts again\n");
		return false;
	}
	if (!device->apertureLogged || (status != 0 && !device->apertureFailureLogged)) {
		IOLog("PIEGfx: Adreno aperture: %.24s, %d\n", available ? "set" : "left to the firmware", status);
		device->apertureLogged = true;
		device->apertureFailureLogged = status != 0;
	}
	return true;
}

static void
adrenoLogLook(const PIEGfxAdrenoLook &look)
{
	if (!look.valid) {
		return;
	}
	IOLog("PIEGfx: SMMU before: ID0 %08x ID1 %08x ID7 %08x CX %08x\n", look.id0, look.id1, look.id7, look.domain);
	IOLog("PIEGfx: SMMU before: control %08x auxiliary %08x fault %08x\n", look.control, look.auxiliary, look.fault);
	for (uint32_t i = 0; i < look.groups; i += 4) {
		uint32_t match[4] = {}, route[4] = {};
		for (uint32_t n = 0; n < 4 && i + n < look.groups; n++) {
			match[n] = look.match[i + n];
			route[n] = look.route[i + n];
		}
		IOLog("PIEGfx: SMMU match %u: %08x %08x %08x %08x\n", i, match[0], match[1], match[2], match[3]);
		IOLog("PIEGfx: SMMU route %u: %08x %08x %08x %08x\n", i, route[0], route[1], route[2], route[3]);
	}
	for (uint32_t i = 0; i < look.noteCount; i++) {
		const PIEGfxAdrenoNote &note = look.notes[i];
		IOLog("PIEGfx: SMMU %.16s %.16s %u: wrote %08x read %08x\n", note.failed ? "FAILED" : "set",
		    piegfxAdrenoNoteName(note.kind), note.index, note.wrote, note.read);
	}
	if (look.notesLost != 0) {
		IOLog("PIEGfx: SMMU: %u notes lost\n", look.notesLost);
	}
}

IOReturn
PIEGfxController::adrenoPowerOn(void)
{
	PIEGfxAdrenoDevice *device = fAdreno;
	if (__c11_atomic_load(&device->powered, __ATOMIC_ACQUIRE)) {
		return kIOReturnSuccess;
	}
	if (device->keptOff) {
		return kIOReturnNotPermitted;
	}
	if (!device->retired) {
		return kIOReturnNotReady;
	}
	if (!fAdrenoNode->setProperty(kAdrenoKeptOff, true)) {
		return kIOReturnNoMemory;
	}
	device->retired = false;
	device->step = device->unit.powerOn(device->bus);
	if (device->step == kAdrenoDone && !adrenoSetAperture(device)) {
		device->step = kAdrenoStepKeptOff;
		device->keptOff = true;
	}
	if (device->step != kAdrenoDone) {
		uint32_t isolated = device->unit.isolate(device->bus);
		uint32_t off = device->unit.powerOff(device->bus);
		device->retired = isolated == kAdrenoDone || off == kAdrenoDone;
		if (device->retired && !device->keptOff) {
			fAdrenoNode->removeProperty(kAdrenoKeptOff);
		}
		if (!(device->startsLogged & (1U << device->step))) {
			device->startsLogged |= 1U << device->step;
			IOLog("PIEGfx: Adreno did not start: %.16s; then %.16s, %.16s\n", piegfxAdrenoStepName(device->step),
			    piegfxAdrenoStepName(isolated), piegfxAdrenoStepName(off));
			adrenoLogLook(device->unit.look());
		}
		return kIOReturnTimeout;
	}
	if (!(device->startsLogged & (1U << kAdrenoDone))) {
		device->startsLogged |= 1U << kAdrenoDone;
		adrenoLogLook(device->unit.look());
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(device->faultLock);
	device->faultAccess = true;
	device->faultsNow = device->lastFaultLogged = 0;
	IOSimpleLockUnlockEnableInterrupt(device->faultLock, state);
	for (IOFilterInterruptEventSource *source : device->faultSources) {
		source->enable();
	}
	__c11_atomic_store(&device->powered, true, __ATOMIC_RELEASE);
	return kIOReturnSuccess;
}

static void
adrenoLogCut(const PIEGfxAdrenoCut &cut, bool ended)
{
	IOLog("PIEGfx: Adreno: %.32s: cores %u, state %x %x, busy %x, votes %x\n",
	    ended ? "its service ended with power on" : "switched off with its cores on", cut.cores,
	    cut.state, cut.voteState, cut.busy, cut.votes);
	IOLog("PIEGfx: Adreno: halted: cores %u us, clients %u us, requests %u us; missing %x\n", cut.coresTime,
	    cut.clientsTime, cut.requestsTime, cut.missing);
}

IOReturn
PIEGfxController::adrenoCutOff(bool ended)
{
	PIEGfxAdrenoDevice *device = fAdreno;
	PIEGfxAdrenoCut cut;
	uint32_t step = device->unit.cutOff(device->bus, &cut);
	device->keptOff = device->keptOff || cut.keepsOff(ended);
	device->retired = cut.retired();
	device->step = step == kAdrenoDone && device->keptOff ? (uint32_t)kAdrenoStepKeptOff : step;
	if (device->keptOff || device->cutsLogged < kAdrenoFaultsLogged) {
		device->cutsLogged++;
		adrenoLogCut(cut, ended);
	}
	if (device->keptOff) {
		IOLog("PIEGfx: Adreno: kept off until the system starts again\n");
	} else {
		fAdrenoNode->removeProperty(kAdrenoKeptOff);
	}
	if (step != kAdrenoDone) {
		IOLog("PIEGfx: Adreno did not stop cleanly: %.16s; memory %.16s\n", piegfxAdrenoStepName(step),
		    device->retired ? "is cut off" : "is kept");
	}
	return !device->retired ? kIOReturnNotReady : device->keptOff ? kIOReturnNotPermitted : kIOReturnSuccess;
}

IOReturn
PIEGfxController::adrenoPowerOff(bool ended)
{
	PIEGfxAdrenoDevice *device = fAdreno;
	if (!__c11_atomic_load(&device->powered, __ATOMIC_ACQUIRE)) {
		return device->retired ? kIOReturnSuccess : kIOReturnNotReady;
	}
	__c11_atomic_store(&device->powered, false, __ATOMIC_RELEASE);
	for (IOFilterInterruptEventSource *source : device->faultSources) {
		source->disable();
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(device->faultLock);
	bool stray = adrenoRecordFault(device, kAdrenoBankCount);
	PIEGfxAdrenoFault fault = device->fault;
	device->faultAccess = false;
	IOSimpleLockUnlockEnableInterrupt(device->faultLock, state);
	if (stray && device->straysLogged < kAdrenoFaultsLogged) {
		device->straysLogged++;
		IOLog("PIEGfx: Adreno: an access matched no space: status %08x, stream %x, at %llx\n", fault.status,
		    fault.stream, (unsigned long long)fault.address);
	}
	uint32_t wait = 0;
	if (ended || !device->unit.coresLeave(device->bus, &wait)) {
		return adrenoCutOff(ended);
	}
	if (device->offsLogged < kAdrenoFaultsLogged) {
		device->offsLogged++;
		PIEGfxAdrenoCut cut = {};
		device->unit.observe(device->bus, &cut);
		IOLog("PIEGfx: Adreno: switched off after %u us: cores 0, state %x %x, busy %x, votes %x\n", wait,
		    cut.state, cut.voteState, cut.busy, cut.votes);
	}
	uint32_t isolated = device->unit.isolate(device->bus);
	uint32_t off = device->unit.powerOff(device->bus);
	device->step = isolated != kAdrenoDone ? isolated : off;
	device->retired = isolated == kAdrenoDone || off == kAdrenoDone;
	if (device->retired && !device->keptOff) {
		fAdrenoNode->removeProperty(kAdrenoKeptOff);
	}
	if (device->step != kAdrenoDone && !(device->stopsLogged & (1U << device->step))) {
		device->stopsLogged |= 1U << device->step;
		IOLog("PIEGfx: Adreno did not stop cleanly: %.16s, %.16s; memory %.16s\n", piegfxAdrenoStepName(isolated),
		    piegfxAdrenoStepName(off), device->retired ? "is cut off" : "is kept");
	}
	if (device->step == kAdrenoDone && device->keptOff) {
		device->step = kAdrenoStepKeptOff;
	}
	return !device->retired ? kIOReturnNotReady : device->keptOff ? kIOReturnNotPermitted :
	    off != kAdrenoDone ? kIOReturnTimeout : kIOReturnSuccess;
}

IOReturn
PIEGfxController::adrenoPowerMethod(uint32_t operation, bool ended)
{
	if (operation == kPIEGfxPowerReset) {
		return kIOReturnUnsupported;
	}
	if (operation == kPIEGfxPowerOff) {
		maskAdrenoInterrupts();
		revokeAdrenoMappings();
	}
	IOLockLock(fRegisterLock);
	IOReturn result = operation == kPIEGfxPowerOn ? adrenoPowerOn() : adrenoPowerOff(ended);
	IOLockUnlock(fRegisterLock);
	return result;
}

bool
PIEGfxController::retireAdreno(void)
{
	adrenoPowerMethod(kPIEGfxPowerOff, true);
	IOLockLock(fRegisterLock);
	bool retired = fAdreno->retired;
	if (retired) {
		fAdreno->unit.forgetTables();
	}
	IOLockUnlock(fRegisterLock);
	return retired;
}

void
PIEGfxController::maskAdrenoInterrupts(void)
{
	interruptGated(^IOReturn {
		for (uint32_t i = 0; i < fInterruptCount; i++) {
			Interrupt &line = fInterrupts[i];
			if (line.node != fAdrenoNode && line.node != fAdrenoGMUNode) {
				continue;
			}
			__c11_atomic_store(&line.enabled, false, __ATOMIC_RELEASE);
			IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
			if (source != NULL) {
				source->disable();
			}
		}
		return kIOReturnSuccess;
	});
}

void
PIEGfxController::revokeAdrenoMappings(void)
{
	if (fGPUClient == NULL) {
		return;
	}
	for (uint32_t i = 0; i < fRegionCount; i++) {
		if (fRegions[i].adreno && fGPUClient->fRegionMemory[i] != NULL) {
			fGPUClient->revokeMemory(fGPUClient->fRegionMemory[i]);
			OSSafeReleaseNULL(fGPUClient->fRegionMemory[i]);
		}
	}
}

#pragma mark Memory

static bool
adrenoHolds(const PIEGfxMemoryObject *object, uint64_t table)
{
	for (uint32_t i = 0; object->segments != NULL && i < object->info.segmentCount; i++) {
		const PIEGfxSegment &segment = object->segments[i];
		if (table >= segment.busAddress && table - segment.busAddress < segment.length) {
			return true;
		}
	}
	return false;
}

bool
PIEGfxController::adrenoTableOwned(uint64_t table) const
{
	if (fGPUClient == NULL || fGPUClient->fClosed) {
		return false;
	}
	for (uint32_t i = 0; i < fGPUClient->fHandles.capacity; i++) {
		for (PIEGfxMemoryObject *object = fGPUClient->fHandles.buckets[i]; object != NULL; object = object->hashNext) {
			if (object->info.target == kPIEGfxTargetAdreno && object->buffer != NULL && adrenoHolds(object, table)) {
				return true;
			}
		}
	}
	return false;
}

bool
PIEGfxController::adrenoMemoryReferences(PIEGfxMemoryObject *object, uint32_t *flushed, PIEGfxScanoutFailure *failure)
{
	failure->source = "gpu";
	failure->reason = "adreno-retirement";
	failure->cause = kPIEGfxReleaseCauseAdrenoRetirement;
	if (fAdreno == NULL) {
		return true;
	}
	bool powered = __c11_atomic_load(&fAdreno->powered, __ATOMIC_ACQUIRE);
	if (!powered && !fAdreno->retired) {
		return true;
	}
	failure->reason = "adreno-table";
	failure->cause = kPIEGfxReleaseCauseAdrenoPageTable;
	for (uint32_t space = 0; space < kAdrenoSpaceCount; space++) {
		uint64_t table = fAdreno->unit.table(space);
		if (table != 0 && adrenoHolds(object, table)) {
			return true;
		}
	}
	if (powered) {
		if (fAdreno->unit.table(kAdrenoSpaceClient) != 0 &&
		    adrenoHolds(object, fAdreno->unit.currentClientTable(fAdreno->bus))) {
			return true;
		}
		failure->reason = "adreno-flush";
		failure->cause = kPIEGfxReleaseCauseAdrenoFlush;
		if (*flushed == 0) {
			*flushed = fAdreno->unit.flush(fAdreno->bus) == kAdrenoDone ? 1 : 2;
		}
		if (*flushed != 1) {
			return true;
		}
	}
	*failure = {};
	return false;
}

IOReturn
PIEGfxController::adrenoTable(uint64_t space, uint64_t table)
{
	if (space >= kAdrenoSpaceCount || (table & (kAdrenoTableAlignment - 1)) != 0 || table > kAdrenoAddressMask) {
		return kIOReturnBadArgument;
	}
	if (table != 0 && !adrenoTableOwned(table)) {
		return kIOReturnNotPermitted;
	}
	IOLockLock(fRegisterLock);
	bool powered = __c11_atomic_load(&fAdreno->powered, __ATOMIC_ACQUIRE);
	IOReturn result = !powered && !fAdreno->retired ? kIOReturnNotReady :
	    fAdreno->unit.tableSet(fAdreno->bus, (uint32_t)space, table, powered) == kAdrenoDone ?
	    kIOReturnSuccess : kIOReturnTimeout;
	IOLockUnlock(fRegisterLock);
	return result;
}

IOReturn
PIEGfxController::adrenoFlush(uint64_t space)
{
	if (space >= kAdrenoSpaceCount) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fRegisterLock);
	IOReturn result = __c11_atomic_load(&fAdreno->powered, __ATOMIC_ACQUIRE) ?
	    (fAdreno->unit.flush(fAdreno->bus) == kAdrenoDone ? kIOReturnSuccess : kIOReturnTimeout) :
	    fAdreno->retired ? kIOReturnSuccess : kIOReturnNotReady;
	IOLockUnlock(fRegisterLock);
	return result;
}

#pragma mark The zap shader

static void
adrenoCopyOut(volatile uint32_t *to, uint32_t offset, const uint8_t *from, uint32_t size, uint32_t whole)
{
	for (uint32_t n = 0; n < whole; n += 4) {
		uint32_t word = 0;
		for (uint32_t i = 0; i < 4 && n + i < size; i++) {
			word |= (uint32_t)from[n + i] << 8 * i;
		}
		to[(offset + n) / 4] = word;
	}
}

static bool
adrenoCopied(volatile uint32_t *to, uint32_t offset, const uint8_t *from, uint32_t size)
{
	for (uint32_t n = 0; n < size; n++) {
		if ((uint8_t)(to[(offset + n) / 4] >> 8 * ((offset + n) & 3)) != from[n]) {
			return false;
		}
	}
	return true;
}

IOReturn
PIEGfxController::adrenoStartZap(const uint8_t *file, const PIEGfxAdrenoZap *zap)
{
	const uint64_t identity[4] = { kAdrenoZapID, 0, 0, 0 };
	uint64_t result = 0;
	const char *stage = "support";
	fAdreno->zapResult = -1;
	if (!adrenoSecureAvailable(kAdrenoSecureInitImage, &fAdreno->zapResult) ||
	    !adrenoSecureAvailable(kAdrenoSecureMemory, &fAdreno->zapResult) ||
	    !adrenoSecureAvailable(kAdrenoSecureStart, &fAdreno->zapResult)) {
		if (fAdreno->zapResult == kIOReturnTimeout) {
			return kIOReturnNotPermitted;
		}
		if (fAdreno->zapResult == 0) {
			fAdreno->zapResult = -1;
		}
		IOLog("PIEGfx: Adreno zap shader: the secure firmware does not know the calls\n");
		return kIOReturnUnsupported;
	}

	fAdreno->zapResult = adrenoSecureCall(kAdrenoSecureSupported, 1, identity, &result);
	if (!fAdreno->zapListed) {
		fAdreno->zapListed = true;
		IOLog("PIEGfx: Adreno zap shader: listed %d, %llx\n", fAdreno->zapResult, (unsigned long long)result);
	}
	if (fAdreno->zapResult == kIOReturnTimeout) {
		return kIOReturnNotPermitted;
	}

	uint32_t hashesAt = (zap->headerSize + 3) & ~3U, size = hashesAt + ((zap->hashesSize + 3) & ~3U);
	IOBufferMemoryDescriptor *header = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone | kIOMapInhibitCache, size,
	    UINT32_MAX & ~(uint64_t)(kPIEGfxMappingPageSize - 1));
	IOMemoryMap *map = NULL;
	volatile uint32_t *memory = adrenoMap(&map, kAdrenoZapBase, kAdrenoZapSize);
	if (header == NULL || header->prepare() != kIOReturnSuccess) {
		OSSafeReleaseNULL(header);
		OSSafeReleaseNULL(map);
		return kIOReturnNoMemory;
	}
	IOByteCount run = 0;
	uint64_t physical = header->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
	volatile uint32_t *words = (volatile uint32_t *)header->getBytesNoCopy();
	IOReturn answer = kIOReturnNoMemory;
	if (memory != NULL && words != NULL && physical != 0 && run >= size) {
		adrenoCopyOut(words, 0, file, zap->headerSize, hashesAt);
		adrenoCopyOut(words, hashesAt, file + zap->hashes, zap->hashesSize, size - hashesAt);
		const uint64_t image[4] = { kAdrenoZapID, physical, 0, 0 };
		const uint64_t place[4] = { kAdrenoZapID, kAdrenoZapBase, zap->memorySize, 0 };
		result = 0;
		stage = "header";
		fAdreno->zapResult = adrenoSecureCall(kAdrenoSecureInitImage, 0x82, image, &result);
		if (fAdreno->zapResult == 0 && result == 0) {
			stage = "memory";
			fAdreno->zapResult = adrenoSecureCall(kAdrenoSecureMemory, 3, place, &result);
		}
		bool written = fAdreno->zapResult == 0 && result == 0;
		if (written) {
			stage = "copy";
			for (uint32_t n = 0; n < zap->memorySize; n += 4) {
				memory[n / 4] = 0;
			}
			for (uint32_t i = 0; i < zap->count; i++) {
				const PIEGfxAdrenoZapSegment &segment = zap->segments[i];
				adrenoCopyOut(memory, segment.memory, file + segment.file, segment.fileSize,
				    (segment.fileSize + 3) & ~3U);
				written = written && adrenoCopied(memory, segment.memory, file + segment.file, segment.fileSize);
			}
		}

		__asm__ volatile("dsb sy" ::: "memory");
		OSSafeReleaseNULL(map);
		if (written) {
			stage = "check";
			fAdreno->zapResult = adrenoSecureCall(kAdrenoSecureStart, 1, identity, &result);
			answer = fAdreno->zapResult == 0 && result == 0 ? kIOReturnSuccess : kIOReturnNotPermitted;
		} else {
			answer = kIOReturnNotPermitted;
		}
		IOLog("PIEGfx: Adreno zap shader: %.16s (%.16s: %d, %llx)\n", answer == kIOReturnSuccess ? "started" : "refused",
		    stage, fAdreno->zapResult, (unsigned long long)result);
		if (fAdreno->zapResult == 0 && result != 0) {
			fAdreno->zapResult = (int32_t)result;
		}
	}
	OSSafeReleaseNULL(map);
	if (fAdreno->zapResult == kIOReturnTimeout) {
		IOLog("PIEGfx: Adreno zap shader: keeping the header buffer until the system starts again\n");
	} else {
		header->complete();
		header->release();
	}
	return answer;
}

IOReturn
PIEGfxController::adrenoZap(const PIEGfxMemoryObject *object, uint64_t length)
{
	if (object == NULL || object->buffer == NULL || object->info.target != kPIEGfxTargetAdreno ||
	    object->info.cachePolicy != kPIEGfxCacheCached || length == 0 || length > object->info.length ||
	    length > kAdrenoZapMaximum) {
		return kIOReturnBadArgument;
	}
	if (fAdreno->zap != kPIEGfxAdrenoZapNone) {
		return fAdreno->zap == kPIEGfxAdrenoZapActive ? kIOReturnSuccess : kIOReturnNotPermitted;
	}

	uint8_t *file = (uint8_t *)IOMallocData((vm_size_t)length);
	if (file == NULL) {
		return kIOReturnNoMemory;
	}
	PIEGfxAdrenoZap zap;
	IOReturn result = kIOReturnBadArgument;
	if (object->backing->readBytes(0, file, (IOByteCount)length) == length &&
	    piegfxAdrenoZapParse(file, (uint32_t)length, &zap)) {
		IOLockLock(fRegisterLock);
		if (!__c11_atomic_load(&fAdreno->powered, __ATOMIC_ACQUIRE) || !fAdreno->unit.coresPowered(fAdreno->bus)) {
			result = kIOReturnNotReady;
		} else if (!fAdrenoNode->setProperty(kAdrenoZapActive, false)) {
			result = kIOReturnNoMemory;
		} else {
			result = adrenoStartZap(file, &zap);
			if (result == kIOReturnNoMemory) {
				fAdrenoNode->removeProperty(kAdrenoZapActive);
			} else if (result == kIOReturnSuccess) {
				fAdreno->zap = kPIEGfxAdrenoZapActive;
				if (!fAdrenoNode->setProperty(kAdrenoZapActive, true)) {
					fAdreno->keptOff = true;
				}
			} else {
				fAdreno->zap = kPIEGfxAdrenoZapFailed;
				if (fAdreno->zapResult == kIOReturnTimeout) {
					fAdreno->keptOff = true;
					IOLog("PIEGfx: Adreno zap shader timed out. No more secure calls until restart\n");
				}
			}
		}
		IOLockUnlock(fRegisterLock);
	}
	IOFreeData(file, (vm_size_t)length);
	return result;
}

#pragma mark Methods

void
PIEGfxController::adrenoGetState(PIEGfxAdrenoState *state)
{
	bzero(state, sizeof(*state));
	state->version = kPIEGfxABIVersion;
	state->size = sizeof(*state);
	IOLockLock(fRegisterLock);
	state->power = adrenoPowerState();
	state->zap = fAdreno->zap;
	state->zapResult = fAdreno->zapResult;
	state->powerStep = fAdreno->step;
	IOInterruptState interrupts = IOSimpleLockLockDisableInterrupt(fAdreno->faultLock);
	adrenoRecordFault(fAdreno, kAdrenoBankCount);
	state->faultCount = fAdreno->faultCount;
	state->faultSource = fAdreno->faultSource;
	state->faultStatus = fAdreno->fault.status;
	state->faultSyndrome = fAdreno->fault.syndrome;
	state->faultStream = fAdreno->fault.stream;
	state->faultAddress = fAdreno->fault.address;
	state->faultTable = fAdreno->faultTable;
	IOSimpleLockUnlockEnableInterrupt(fAdreno->faultLock, interrupts);
	IOLockUnlock(fRegisterLock);
}

IOReturn
PIEGfxUserClient::adrenoMethod(uint32_t selector, IOExternalMethodArguments *args)
{
	if (fController->fAdreno == NULL || (fExtensions & kPIEGfxExtensionAdreno) == 0) {
		return kIOReturnUnsupported;
	}
	switch (selector) {
	case kPIEGfxAdrenoZap:
		return args->scalarInput[0] > UINT32_MAX ? kIOReturnBadArgument :
		    fController->adrenoZap(findMemory((uint32_t)args->scalarInput[0]), args->scalarInput[1]);
	case kPIEGfxAdrenoTable:
		return fController->adrenoTable(args->scalarInput[0], args->scalarInput[1]);
	case kPIEGfxAdrenoFlush:
		return fController->adrenoFlush(args->scalarInput[0]);
	case kPIEGfxAdrenoGetState:
		fController->adrenoGetState((PIEGfxAdrenoState *)args->structureOutput);
		return kIOReturnSuccess;
	default:
		return kIOReturnUnsupported;
	}
}
