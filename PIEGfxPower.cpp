/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <libkern/OSByteOrder.h>
#include <pie/rpi.h>

#include "PIEGfxController.h"
#include "PIEGfxV3D.h"

static uint32_t
readMappedRegister(IOMemoryMap *mapping, uint32_t offset)
{
	__asm__ volatile("dsb sy" ::: "memory");
	uint32_t value = *(volatile const uint32_t *)(mapping->getVirtualAddress() + offset);
	__asm__ volatile("dsb sy" ::: "memory");
	return value;
}

static void
writePowerRegister(IOMemoryMap *mapping, uint32_t offset, uint32_t value)
{
	__asm__ volatile("dsb sy" ::: "memory");
	*(volatile uint32_t *)(mapping->getVirtualAddress() + offset) = kV3DPMPassword | (value & kV3DPMValueMask);
	__asm__ volatile("dsb sy" ::: "memory");
}

static void
writeV3DRegister(IOMemoryMap *mapping, uint32_t offset, uint32_t value)
{
	__asm__ volatile("dsb sy" ::: "memory");
	*(volatile uint32_t *)(mapping->getVirtualAddress() + offset) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

uint32_t
PIEGfxController::pmRead(uint32_t offset) const
{
	return readMappedRegister(fPMMapping, offset);
}

void
PIEGfxController::pmWrite(uint32_t offset, uint32_t value)
{
	writePowerRegister(fPMMapping, offset, value);
}

uint32_t
PIEGfxController::asbRead(uint32_t offset) const
{
	return readMappedRegister(fASBMapping, offset);
}

IOReturn
PIEGfxController::controlASB(uint32_t offset, bool stop)
{
	if (fASBMapping == NULL) {
		return kIOReturnSuccess;
	}
	uint32_t value = asbRead(offset), now = value;
	writePowerRegister(fASBMapping, offset, stop ? value | kV3DASBStop : value & ~kV3DASBStop);
	uint64_t deadline;
	clock_interval_to_deadline(100, kMicrosecondScale, &deadline);
	unsigned polls = 0;
	while ((((now = asbRead(offset)) & kV3DASBStopped) != 0) != stop) {
		if (mach_absolute_time() >= deadline) {
			IOLog("PIEGfx: V3D bridge %.8s timed out at 0x%x asb=%08x polls=%u\n",
			    stop ? "stop" : "start", offset, now, polls);
			return kIOReturnTimeout;
		}
		polls++;
		IODelay(1);
	}
	if (fTraceLogs) IOLog("PIEGfx: V3D asb 0x%x %.5s %08x>%08x polls=%u\n", offset, stop ? "stop" : "start", value, now, polls);
	return kIOReturnSuccess;
}

IOReturn
PIEGfxController::drainV3D4(void)
{
	uint32_t grafx = pmRead(kV3DPMGRAFX), master = asbRead(kV3DASBMaster), slave = asbRead(kV3DASBSlave);
	if (fTraceLogs) IOLog("PIEGfx: V3D drain grafx=%08x asb=%08x/%08x\n", grafx, master, slave);
	if (grafx == UINT32_MAX || master == UINT32_MAX || slave == UINT32_MAX) {
		return kIOReturnNotReady;
	}
	if ((grafx & kV3DPMResetReleased) == 0) {
		v3dPowerPhase("off-gmp-in-reset");
		return kIOReturnSuccess;
	}
	if ((slave & (kV3DASBStop | kV3DASBStopped)) != 0 || fV3DCoreMapping == NULL) {
		return kIOReturnNotReady;
	}
	v3dPowerPhase("off-clock-start");
	IOReturn clock = startV3DClock();
	if (clock != kIOReturnSuccess) {
		return clock;
	}
	v3dPowerPhase("off-gmp-stop");
	uint32_t config = readMappedRegister(fV3DCoreMapping, kV3D4GMPConfig);
	uint32_t status = readMappedRegister(fV3DCoreMapping, kV3D4GMPStatus);
	if (fTraceLogs) IOLog("PIEGfx: V3D gmp stop cfg=%08x status=%08x\n", config, status);
	if (config == UINT32_MAX || status == UINT32_MAX) {
		return kIOReturnNotReady;
	}
	writeV3DRegister(fV3DCoreMapping, kV3D4GMPConfig, config | kV3D7GMPStop);
	uint64_t deadline;
	clock_interval_to_deadline(100, kMillisecondScale, &deadline);
	unsigned polls = 0;
	for (;;) {
		config = readMappedRegister(fV3DCoreMapping, kV3D4GMPConfig);
		status = readMappedRegister(fV3DCoreMapping, kV3D4GMPStatus);
		if (piegfxV3D7AXIIdle(config, status)) {
			break;
		}
		if (mach_absolute_time() >= deadline) {
			IOLog("PIEGfx: V3D gmp drain timeout cfg=%08x status=%08x polls=%u\n", config, status, polls);
			return kIOReturnTimeout;
		}
		polls++;
		IODelay(10);
	}
	if (fTraceLogs) IOLog("PIEGfx: V3D gmp drained cfg=%08x status=%08x polls=%u\n", config, status, polls);
	fV3DGMPDrained = true;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxController::isolateV3D(void)
{
	if (fSoC != kPIEGfxSoCBCM2711 || fASBMapping == NULL) {
		return kIOReturnNotReady;
	}
	uint32_t held = kV3DASBStop | kV3DASBStopped;
	uint32_t grafx = pmRead(kV3DPMGRAFX), master = asbRead(kV3DASBMaster), slave = asbRead(kV3DASBSlave);
	if (grafx == UINT32_MAX || master == UINT32_MAX || slave == UINT32_MAX) {
		return kIOReturnNotReady;
	}
	bool slaveHeld = (slave & held) != 0;
	IOReturn result = kIOReturnSuccess;
	if (!slaveHeld) {
		result = drainV3D4();
		if (result != kIOReturnSuccess) {
			IOLog("PIEGfx: V3D isolation refused: AXI drain 0x%x\n", result);
			return result;
		}
	} else if ((master & held) != held && !fV3DGMPDrained && (grafx & kV3DPMResetReleased) != 0) {
		IOLog("PIEGfx: V3D isolation refused: bridges %08x/%08x without a drained GMP\n", master, slave);
		return kIOReturnNotReady;
	}
	v3dPowerPhase("off-asb-stop");
	result = controlASB(kV3DASBSlave, true);
	if (result == kIOReturnSuccess) {
		result = controlASB(kV3DASBMaster, true);
		if (result != kIOReturnSuccess && !slaveHeld) {
			controlASB(kV3DASBSlave, false);
		}
	}
	if (result == kIOReturnSuccess) {
		v3dPowerPhase("off-reset");
		uint32_t reg = kV3DPMGRAFX;
		pmWrite(reg, pmRead(reg) & ~kV3DPMResetReleased);
		uint32_t grafx = pmRead(reg), master = asbRead(kV3DASBMaster), slave = asbRead(kV3DASBSlave);
		if (fTraceLogs) IOLog("PIEGfx: V3D reset grafx=%08x asb=%08x/%08x\n", grafx, master, slave);
		if (!piegfxV3D4Isolated(grafx, master, slave)) {
			result = kIOReturnNotReady;
		}
	}
	return result;
}

IOReturn
PIEGfxController::connectV3D(void)
{
	uint32_t reg = fSoC == kPIEGfxSoCBCM2712 ? kV3DPMReset2712 : kV3DPMGRAFX;
	pmWrite(reg, pmRead(reg) | kV3DPMResetReleased);
	fV3DGMPDrained = false;
	IOReturn result = controlASB(kV3DASBMaster, false);
	if (result == kIOReturnSuccess) {
		result = controlASB(kV3DASBSlave, false);
	}
	if (result != kIOReturnSuccess && fSoC == kPIEGfxSoCBCM2711) {
		controlASB(kV3DASBSlave, true);
		controlASB(kV3DASBMaster, true);
		pmWrite(reg, pmRead(reg) & ~kV3DPMResetReleased);
		IOLog("PIEGfx: V3D bridge start failed: 0x%x; reset asserted again\n", result);
		return result;
	}
	if (result == kIOReturnSuccess && fSoC == kPIEGfxSoCBCM2711) {
		uint32_t config = fV3DCoreMapping != NULL ? readMappedRegister(fV3DCoreMapping, kV3D4GMPConfig) : UINT32_MAX;
		if (config == UINT32_MAX) {
			return kIOReturnNotReady;
		}
		if ((config & kV3D7GMPStop) != 0) {
			if (fTraceLogs) IOLog("PIEGfx: V3D gmp release cfg=%08x\n", config);
			writeV3DRegister(fV3DCoreMapping, kV3D4GMPConfig, config & ~kV3D7GMPStop);
		}
	}
	return result;
}

IOReturn
PIEGfxController::firmwareProperty(uint32_t tag, void *data, uint32_t length) const
{
	if (fFirmwareLock == NULL) {
		return kIOReturnNotReady;
	}
	uint64_t began = mach_absolute_time();
	bool waited = !IORecursiveLockTryLock(fFirmwareLock);
	if (waited) {
		IORecursiveLockLock(fFirmwareLock);
	}
	uint32_t id = data != NULL && length >= 4 ? ((const uint32_t *)data)[0] : 0;
	uint32_t in = data != NULL && length >= 8 ? ((const uint32_t *)data)[1] : 0;
	if (waited) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		if (fTraceLogs) IOLog("PIEGfx: fw tag=%x id=%u waited=%llu us\n", tag, id, (unsigned long long)(ns / 1000));
	}
	IOReturn result = RPiFirmwareProperty(tag, data, length);
	if (fV3DTransition) {
		if (fTraceLogs) IOLog("PIEGfx: V3D fw tag=%x id=%u in=%u out=%u r=%x\n", tag, id, in,
		    data != NULL && length >= 8 ? ((const uint32_t *)data)[1] : 0, result);
	}
	IORecursiveLockUnlock(fFirmwareLock);
	return result;
}

IOReturn
PIEGfxController::v3dClockProperty(uint32_t tag, uint32_t *value) const
{
	uint32_t buffer[3] = {};
	OSWriteLittleInt32(buffer, 0, 5U);
	OSWriteLittleInt32(buffer, 4, *value);
	unsigned length = tag == kPIEGfxFirmwareSetClockRate ? 12 : 8;
	IOReturn result = firmwareProperty(tag, buffer, length);
	if (result == kIOReturnSuccess) {
		if (OSReadLittleInt32(buffer, 0) != 5U) {
			return kIOReturnBadMessageID;
		}
		*value = OSReadLittleInt32(buffer, 4);
	}
	return result;
}

bool
PIEGfxController::v3dReleaseSupported(void) const
{
	return fV3DNode != NULL && fPMMapping != NULL &&
	    ((fSoC == kPIEGfxSoCBCM2711 && fASBMapping != NULL && fV3DCoreMapping != NULL) ||
	    (fSoC == kPIEGfxSoCBCM2712 && fSMSMapping != NULL && fV3DHubMapping != NULL));
}

bool
PIEGfxController::v3dRetired(void) const
{
	if (fV3DNode == NULL) {
		return true;
	}
	if (!v3dReleaseSupported()) {
		return false;
	}
	if (fSoC == kPIEGfxSoCBCM2712 && fSMSResumePending) {
		return false;
	}
	if (fSoC == kPIEGfxSoCBCM2711) {
		return piegfxV3D4Isolated(pmRead(kV3DPMGRAFX), asbRead(kV3DASBMaster), asbRead(kV3DASBSlave));
	}
	if (fSMSOffVerified) {
		return piegfxV3D7Accessible(pmRead(kV3DPMGRAFX), pmRead(kV3DPMReset2712)) &&
		    piegfxV3DSMSAt(readMappedRegister(fSMSMapping, kV3DSMSTEE), kV3DSMSOff);
	}
	uint32_t state = 0, rate = 0;
	return piegfxV3D7Accessible(pmRead(kV3DPMGRAFX), pmRead(kV3DPMReset2712)) &&
	    v3dClockProperty(kPIEGfxFirmwareGetClockState, &state) == kIOReturnSuccess && (state & 3U) == 1U &&
	    v3dClockProperty(kPIEGfxFirmwareGetClockRate, &rate) == kIOReturnSuccess && rate != 0 &&
	    piegfxV3DSMSAt(readMappedRegister(fSMSMapping, kV3DSMSTEE), kV3DSMSOff);
}

uint32_t
PIEGfxController::v3dPowerState(void)
{
	if (!v3dReleaseSupported()) {
		return kPIEGfxUnknown;
	}
	if ((fSoC == kPIEGfxSoCBCM2711 || fSMSOffVerified) && v3dRetired()) {
		return kPIEGfxOff;
	}
	uint32_t state = 0, rate = 0;
	if (v3dClockProperty(kPIEGfxFirmwareGetClockState, &state) != kIOReturnSuccess || (state & 3U) != 1U ||
	    v3dClockProperty(kPIEGfxFirmwareGetClockRate, &rate) != kIOReturnSuccess || rate == 0) {
		return kPIEGfxUnknown;
	}
	if (fSoC == kPIEGfxSoCBCM2712) {
		if (!piegfxV3D7Accessible(pmRead(kV3DPMGRAFX), pmRead(kV3DPMReset2712))) {
			return kPIEGfxUnknown;
		}
		IOLockLock(fRegisterLock);
		uint32_t tee = readMappedRegister(fSMSMapping, kV3DSMSTEE);
		uint32_t result = kPIEGfxUnknown;
		if (!fSMSResumePending && piegfxV3DSMSAt(tee, kV3DSMSOff)) {
			result = kPIEGfxOff;
		} else if (piegfxV3DSMSAt(tee, kV3DSMSIdle) &&
		    piegfxV3DSMSReady(tee, readMappedRegister(fSMSMapping, kV3DSMSREE))) {
			fSMSResumePending = false;
			if ((readMappedRegister(fV3DHubMapping, kV3D7GMPConfig) & kV3D7GMPStop) == 0) {
				result = kPIEGfxOn;
			}
		}
		IOLockUnlock(fRegisterLock);
		return result;
	} else if ((pmRead(kV3DPMGRAFX) & kV3DPMResetReleased) == 0 ||
	    (asbRead(kV3DASBMaster) & (kV3DASBStop | kV3DASBStopped)) != 0 ||
	    (asbRead(kV3DASBSlave) & (kV3DASBStop | kV3DASBStopped)) != 0) {
		return kPIEGfxUnknown;
	}
	IOLockLock(fRegisterLock);
	uint32_t config = fV3DCoreMapping != NULL ? readMappedRegister(fV3DCoreMapping, kV3D4GMPConfig) : UINT32_MAX;
	IOLockUnlock(fRegisterLock);
	return config == UINT32_MAX || (config & kV3D7GMPStop) != 0 ? kPIEGfxUnknown : kPIEGfxOn;
}

uint32_t
PIEGfxController::v3dPowerStateExclusive(void)
{
	if (fFirmwareLock == NULL) {
		return kPIEGfxUnknown;
	}
	IORecursiveLockLock(fFirmwareLock);
	uint32_t state = v3dPowerState();
	IORecursiveLockUnlock(fFirmwareLock);
	return state;
}

IOReturn
PIEGfxController::startV3DClock(void)
{
	uint32_t state = 1;
	IOReturn result = v3dClockProperty(kPIEGfxFirmwareSetClockState, &state);
	if (result != kIOReturnSuccess || (state & 3U) != 1U) {
		return result != kIOReturnSuccess ? result : kIOReturnNotReady;
	}
	uint32_t rate = 0, maximum = 0;
	result = v3dClockProperty(kPIEGfxFirmwareGetClockRate, &rate);
	if (result != kIOReturnSuccess || rate == 0) {
		return result != kIOReturnSuccess ? result : kIOReturnNotReady;
	}
	if (!fV3DClockHeld) {
		fV3DSavedClockRate = rate;
		fV3DClockHeld = true;
	}
	result = v3dClockProperty(kPIEGfxFirmwareGetMaxClockRate, &maximum);
	if (result == kIOReturnSuccess && maximum > rate) {
		result = v3dClockProperty(kPIEGfxFirmwareSetClockRate, &maximum);
	}
	return result;
}

IOReturn
PIEGfxController::releaseV3DClock(void)
{
	if (!fV3DClockHeld) {
		return kIOReturnSuccess;
	}
	uint32_t rate = fV3DSavedClockRate;
	IOReturn result = v3dClockProperty(kPIEGfxFirmwareSetClockRate, &rate);
	if (result == kIOReturnSuccess) {
		fV3DClockHeld = false;
		fV3DSavedClockRate = 0;
	}
	return result;
}

IOReturn
PIEGfxController::v3dResetDelay(void) const
{
	uint32_t rate = 0;
	IOReturn result = v3dClockProperty(kPIEGfxFirmwareGetClockRate, &rate);
	if (result != kIOReturnSuccess || rate == 0) {
		return result != kIOReturnSuccess ? result : kIOReturnNotReady;
	}
	uint64_t microseconds = (32000000ULL + rate - 1) / rate;
	if (microseconds > 100000) {
		return kIOReturnNotReady;
	}
	IODelay((unsigned)microseconds);
	return kIOReturnSuccess;
}

bool
PIEGfxController::setV3DMappingAllowed(bool allowed)
{
	bool idle = true;
	if (fGPUClient != NULL) {
		for (uint32_t i = 0; i < fRegionCount; i++) {
			if (fRegions[i].v3d && fGPUClient->fRegionMemory[i] != NULL &&
			    !fGPUClient->fRegionMemory[i]->setMappingAllowed(allowed)) {
				idle = false;
			}
		}
	}
	return idle;
}

void
PIEGfxController::disableV3DInterrupts(void)
{
	allowV3DInterrupts(false);
}

void
PIEGfxController::allowV3DRegisters(bool allowed)
{
	IOLockLock(fRegisterLock);
	if (allowed && !fV3DRegistersAllowed) {
		fV3DMMIOBlockedLogged = false;
		fV3DAddressRejectedLogged = false;
		fV3DFaultLogged = false;
	}
	fV3DRegistersAllowed = allowed;
	IOLockUnlock(fRegisterLock);
}

bool
PIEGfxController::v3dEngineAccessible(void)
{
	if (fSoC != kPIEGfxSoCBCM2712) {
		return true;
	}
	if (fSMSMapping == NULL) {
		return false;
	}
	uint32_t tee = readMappedRegister(fSMSMapping, kV3DSMSTEE);
	uint32_t ree = piegfxV3DSMSAt(tee, kV3DSMSIdle) ?
	    readMappedRegister(fSMSMapping, kV3DSMSREE) : UINT32_MAX;
	if (piegfxV3DSMSReady(tee, ree)) {
		fSMSResumePending = false;
		fV3DMMIOBlockedLogged = false;
		return true;
	}
	if (!fV3DMMIOBlockedLogged) {
		IOLog("PIEGfx: V3D MMIO blocked by SMS state tee=%08x ree=%08x\n", tee, ree);
		fV3DMMIOBlockedLogged = true;
	}
	return false;
}

bool
PIEGfxController::v3dRegistersAccessible(const Region &region)
{
	if (!region.v3d) {
		return true;
	}
	return fV3DRegistersAllowed && (region.mapping == fSMSMapping || v3dEngineAccessible());
}

bool
PIEGfxController::v3dRegisterWriteAllowed(const Region &region, uint32_t offset, uint32_t value, bool masked)
{
	if (region.mapping != fV3DHubMapping ||
	    (offset != kV3DMMUPageTable && offset != kV3DMMUScratch) ||
	    (!masked && piegfxV3DMMUAddress(offset, value, v3dDMAMask()))) {
		return true;
	}
	if (!fV3DAddressRejectedLogged) {
		IOLog("PIEGfx: V3D MMU address write rejected offset=%x value=%08x masked=%u pa-bits=%u mask=0x%llx\n",
		    offset, value, masked ? 1U : 0U, fV3DPAWidth, (unsigned long long)v3dDMAMask());
		fV3DAddressRejectedLogged = true;
	}
	return false;
}

uint64_t
PIEGfxController::v3dDMAMask(void) const
{
	return piegfxV3DDMAMask(fV3DPAWidth);
}

void
PIEGfxController::recordV3DRegisterWrite(const Region &region, uint32_t offset, uint32_t value)
{
	if (fSoC != kPIEGfxSoCBCM2712) {
		return;
	}
	if (region.mapping == fSMSMapping &&
	    ((offset == kV3DSMSREE && (value & kV3DSMSStateMask) == kV3DSMSReset) ||
	    (offset == kV3DSMSTEE && (value & (kV3DSMSPowerOn | kV3DSMSPowerOff)) != 0))) {
		fV3DMMUKnown = 0;
		fV3DStartOff = false;
		if ((offset == kV3DSMSREE && (value & kV3DSMSStateMask) == kV3DSMSReset) ||
		    (offset == kV3DSMSTEE && (value & kV3DSMSPowerOn) != 0)) {
			fSMSResumePending = true;
		}
	}
	if (region.mapping != fV3DHubMapping) {
		return;
	}
	if (offset == kV3DMMUPageTable) {
		fV3DMMUTable = value;
		fV3DMMUKnown |= 1U;
	} else if (offset == kV3DMMUScratch) {
		fV3DMMUScratch = value;
		fV3DMMUKnown |= 2U;
	}
}

IOReturn
PIEGfxController::v3dResumeReady(void)
{
	IOLockLock(fRegisterLock);
	bool ready = fSMSOffVerified && !fSMSResumePending;
	if (!ready) {
		IOLog("PIEGfx: V3D resume refused off=%u pending=%u\n", fSMSOffVerified ? 1U : 0U,
		    fSMSResumePending ? 1U : 0U);
	}
	IOLockUnlock(fRegisterLock);
	return ready ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn
PIEGfxController::validateV3DMMUOwnership(void)
{
	IOLockLock(fRegisterLock);
	IOReturn result = kIOReturnNotReady;
	if (fV3DHubMapping != NULL && fV3DHubMapping->getLength() >= kV3DMMUScratch + sizeof(uint32_t) &&
	    v3dEngineAccessible()) {
		uint32_t control = readMappedRegister(fV3DHubMapping, kV3DMMUControl);
		uint32_t cache = readMappedRegister(fV3DHubMapping, kV3DMMUCacheControl);
		uint32_t table = readMappedRegister(fV3DHubMapping, kV3DMMUPageTable);
		uint32_t scratch = readMappedRegister(fV3DHubMapping, kV3DMMUScratch);
		fV3DMMUTable = table;
		fV3DMMUScratch = scratch;
		fV3DMMUKnown = 3U;
		bool owned = piegfxV3DMMUAddress(kV3DMMUPageTable, table, v3dDMAMask()) &&
		    piegfxV3DMMUAddress(kV3DMMUScratch, scratch, v3dDMAMask()) &&
		    (((control | cache) & kV3DMMUEnabled) == 0 || table != 0) &&
		    (table == 0 || v3dAddressOwned((uint64_t)table << 12, kV3DMMUTableBytes)) &&
		    ((scratch & kV3DMMUPFNMask) == 0 ||
		    v3dAddressOwned((uint64_t)(scratch & kV3DMMUPFNMask) << 12, 4096));
		if (control != UINT32_MAX && cache != UINT32_MAX) {
			result = owned ? kIOReturnSuccess : kIOReturnBusy;
		}
	}
	if (result != kIOReturnSuccess) {
		IOLog("PIEGfx: V3D on MMU ownership refused result=0x%x known=%u table=%08x scratch=%08x\n",
		    result, fV3DMMUKnown, fV3DMMUTable, fV3DMMUScratch);
	}
	IOLockUnlock(fRegisterLock);
	return result;
}

IOMemoryMap *
PIEGfxController::v3dGMPWindow(uint32_t *config, uint32_t *status) const
{
	bool v7 = fSoC == kPIEGfxSoCBCM2712;
	IOMemoryMap *window = v7 ? fV3DHubMapping : fV3DCoreMapping;
	*config = v7 ? kV3D7GMPConfig : kV3D4GMPConfig;
	*status = v7 ? kV3D7GMPStatus : kV3D4GMPStatus;
	return window != NULL && window->getLength() >= *config + sizeof(uint32_t) ? window : NULL;
}

bool
PIEGfxController::holdV3DGMP(void)
{
	if (fV3DGMPHold != 0) {
		return fV3DGMPHold == 1;
	}
	fV3DGMPHold = 2;
	uint32_t config, status;
	IOMemoryMap *gmp = v3dGMPWindow(&config, &status);
	if (gmp == NULL) {
		return false;
	}
	fV3DGMPConfig = readMappedRegister(gmp, config);
	if (fV3DGMPConfig == UINT32_MAX) {
		return false;
	}
	fV3DGMPHold = 3;
	writeV3DRegister(gmp, config, fV3DGMPConfig | kV3D7GMPStop);
	for (unsigned poll = 0; poll <= kV3DGMPReleasePolls; poll++) {
		uint32_t stopped = readMappedRegister(gmp, config);
		if (piegfxV3D7AXIIdle(stopped, readMappedRegister(gmp, status))) {
			fV3DGMPHold = 1;
			return true;
		}
		IODelay(10);
	}
	return false;
}

void
PIEGfxController::releaseV3DGMP(void)
{
	uint32_t config, status;
	IOMemoryMap *gmp = v3dGMPWindow(&config, &status);
	if (gmp != NULL && (fV3DGMPHold == 1 || fV3DGMPHold == 3)) {
		writeV3DRegister(gmp, config, fV3DGMPConfig);
	}
	fV3DGMPHold = 0;
}

bool
PIEGfxController::v3dMemoryReferences(PIEGfxMemoryObject *object, PIEGfxScanoutFailure *failure)
{
	if (fV3DNode == NULL || ((fSoC == kPIEGfxSoCBCM2711 || fSMSOffVerified) && v3dRetired())) {
		return false;
	}
	*failure = {};
	failure->source = "gpu";
	failure->reason = "v3d-mmu-state";
	failure->cause = kPIEGfxReleaseCauseV3DState;
	if (!fV3DRegistersAllowed || fV3DHubMapping == NULL ||
	    fV3DHubMapping->getLength() < kV3DMMUScratch + sizeof(uint32_t) || !v3dEngineAccessible()) {
		return true;
	}
	uint32_t control = readMappedRegister(fV3DHubMapping, kV3DMMUControl);
	if (control == UINT32_MAX) {
		return true;
	}
	if ((control & kV3DMMUEnabled) == 0) {
		failure->reason = "v3d-gmp-active";
		failure->cause = kPIEGfxReleaseCauseV3DGMP;
		if (!holdV3DGMP()) {
			return true;
		}
		control = readMappedRegister(fV3DHubMapping, kV3DMMUControl);
		if (control == UINT32_MAX) {
			failure->reason = "v3d-mmu-state";
			failure->cause = kPIEGfxReleaseCauseV3DState;
			return true;
		}
		if ((control & kV3DMMUEnabled) == 0) {
			return false;
		}
	}
	failure->reason = "v3d-mmu-state";
	failure->cause = kPIEGfxReleaseCauseV3DState;
	uint32_t table = readMappedRegister(fV3DHubMapping, kV3DMMUPageTable);
	uint32_t scratch = readMappedRegister(fV3DHubMapping, kV3DMMUScratch);
	if (!piegfxV3DMMUAddress(kV3DMMUPageTable, table, v3dDMAMask()) ||
	    !piegfxV3DMMUAddress(kV3DMMUScratch, scratch, v3dDMAMask())) {
		return true;
	}
	failure->reason = "v3d-mmu-table";
	failure->cause = kPIEGfxReleaseCauseV3DPageTable;
	if (table != 0 && v3dPageReferences(object, (uint64_t)table << 12, failure)) {
		return true;
	}
	failure->reason = "v3d-mmu-scratch";
	failure->cause = kPIEGfxReleaseCauseV3DScratch;
	return (scratch & kV3DMMUScratchEnabled) != 0 &&
	    v3dPageReferences(object, (uint64_t)(scratch & kV3DMMUPFNMask) << 12, failure);
}

void
PIEGfxController::v3dPowerPhase(const char *phase, bool dwell) const
{
	if (fSoC == kPIEGfxSoCBCM2711 || fSoC == kPIEGfxSoCBCM2712) {
		if (fTraceLogs) IOLog("PIEGfx: V3D BCM%u phase=%.32s\n", fSoC, phase);
	}
	if (dwell && fV3DTransition && fSoC == kPIEGfxSoCBCM2712 && fV3DDwellMS != 0) {
		IOSleep(fV3DDwellMS);
	}
}

IOReturn
PIEGfxController::captureV3DDMAReach(void)
{
	IOLockLock(fRegisterLock);
	if (fV3DPAWidth != 0) {
		IOLockUnlock(fRegisterLock);
		return kIOReturnSuccess;
	}
	if (fV3DHubMapping == NULL || fV3DHubMapping->getLength() < kV3DMMUDebug + sizeof(uint32_t) ||
	    !v3dEngineAccessible()) {
		IOLockUnlock(fRegisterLock);
		IOLog("PIEGfx: V3D MMU PA width unavailable BCM%u; power-on refused\n", fSoC);
		return kIOReturnNotReady;
	}
	uint32_t debug = readMappedRegister(fV3DHubMapping, kV3DMMUDebug);
	uint32_t reread = readMappedRegister(fV3DHubMapping, kV3DMMUDebug);
	uint32_t bits = piegfxV3DPAWidth(debug);
	if (bits == 0 || debug != reread) {
		IOLockUnlock(fRegisterLock);
		IOLog("PIEGfx: V3D MMU PA width invalid BCM%u debug=%08x reread=%08x\n", fSoC, debug, reread);
		return kIOReturnNotReady;
	}
	fV3DPAWidth = bits;
	uint64_t mask = v3dDMAMask();
	IOLockUnlock(fRegisterLock);
	if (fTraceLogs) IOLog("PIEGfx: V3D MMU reach BCM%u debug=%08x pa-bits=%u dma-mask=0x%llx\n",
	    fSoC, debug, bits, (unsigned long long)mask);
	return kIOReturnSuccess;
}

void
PIEGfxController::reportV3DFault(uint32_t interrupt)
{
	IOLockLock(fRegisterLock);
	if (fV3DRegistersAllowed && !fV3DFaultLogged && fSoC == kPIEGfxSoCBCM2712 &&
	    fV3DHubMapping != NULL && fV3DHubMapping->getLength() >= kV3DMMUDebug + sizeof(uint32_t) &&
	    v3dEngineAccessible()) {
		uint32_t status = readMappedRegister(fV3DHubMapping, kV3DHubInterruptStatus);
		if ((status & kV3D7HubFaults) != 0) {
			uint32_t control = readMappedRegister(fV3DHubMapping, kV3DMMUControl);
			uint32_t id = readMappedRegister(fV3DHubMapping, kV3DMMUViolationID);
			uint32_t address = readMappedRegister(fV3DHubMapping, kV3DMMUViolationAddress);
			IOLog("PIEGfx: V3D fault irq=%u hub=%08x mmu=%08x id=%08x vio-raw=%08x\n",
			    interrupt, status, control, id, address);
			IOLog("PIEGfx: V3D fault table-pfn=%08x scratch=%08x gmp=%08x/%08x sms=%08x/%08x width=%08x\n",
			    readMappedRegister(fV3DHubMapping, kV3DMMUPageTable),
			    readMappedRegister(fV3DHubMapping, kV3DMMUScratch),
			    readMappedRegister(fV3DHubMapping, kV3D7GMPConfig),
			    readMappedRegister(fV3DHubMapping, kV3D7GMPStatus),
			    readMappedRegister(fSMSMapping, kV3DSMSTEE), readMappedRegister(fSMSMapping, kV3DSMSREE),
			    readMappedRegister(fV3DHubMapping, kV3DMMUDebug));
			fV3DFaultLogged = true;
		}
	}
	IOLockUnlock(fRegisterLock);
}

void
PIEGfxController::allowV3DInterrupts(bool allowed)
{
	allowV3DRegisters(allowed);
	interruptGated(^IOReturn {
		fV3DInterruptsAllowed = allowed;
		if (!allowed) {
			for (uint32_t i = 0; i < fInterruptCount; i++) {
				if (fInterrupts[i].node == fV3DNode) {
					interruptMethod(kPIEGfxDisableInterrupt, i);
				}
			}
		}
		return kIOReturnSuccess;
	});
}

IOReturn
PIEGfxController::clearV3DMMU(bool resume)
{
	IOLockLock(fRegisterLock);
	fV3DMMUKnown = 0;
	if (fV3DHubMapping == NULL || fV3DHubMapping->getLength() < kV3DMMUScratch + sizeof(uint32_t) ||
	    !v3dEngineAccessible()) {
		IOLockUnlock(fRegisterLock);
		return kIOReturnNotReady;
	}
	v3dPowerPhase(resume ? "on-mmu-disable" : "off-mmu-disable", false);
	writeV3DRegister(fV3DHubMapping, kV3DMMUCacheControl, 0);
	writeV3DRegister(fV3DHubMapping, kV3DMMUControl, 0);
	v3dPowerPhase(resume ? "on-mmu-clear" : "off-mmu-clear", false);
	writeV3DRegister(fV3DHubMapping, kV3DMMUPageTable, 0);
	writeV3DRegister(fV3DHubMapping, kV3DMMUScratch, 0);
	v3dPowerPhase(resume ? "on-mmu-verify" : "off-mmu-verify", false);
	uint32_t cache = readMappedRegister(fV3DHubMapping, kV3DMMUCacheControl);
	uint32_t control = readMappedRegister(fV3DHubMapping, kV3DMMUControl);
	uint32_t table = readMappedRegister(fV3DHubMapping, kV3DMMUPageTable);
	uint32_t scratch = readMappedRegister(fV3DHubMapping, kV3DMMUScratch);
	fV3DMMUTable = table;
	fV3DMMUScratch = scratch;
	fV3DMMUKnown = 3U;
	bool cleared = control != UINT32_MAX && cache != UINT32_MAX &&
	    (control & (kV3DMMUEnabled | kV3DMMUTLBClearing)) == 0 &&
	    (cache & (kV3DMMUEnabled | kV3DMMUCacheFlushing)) == 0 && table == 0 && scratch == 0;
	if (!cleared) {
		IOLog("PIEGfx: V3D MMU clear failed control=%08x cache=%08x table=%08x scratch=%08x\n",
		    control, cache, table, scratch);
	}
	IOLockUnlock(fRegisterLock);
	return cleared ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn
PIEGfxController::waitSMS(uint32_t state)
{
	uint64_t deadline;
	clock_interval_to_deadline(100, kMillisecondScale, &deadline);
	for (;;) {
		uint32_t tee = readMappedRegister(fSMSMapping, kV3DSMSTEE);
		uint32_t ree = UINT32_MAX;
		bool ready = state == kV3DSMSOff && !fSMSResumePending && piegfxV3DSMSAt(tee, kV3DSMSOff);
		if (state == kV3DSMSIdle && piegfxV3DSMSAt(tee, kV3DSMSIdle)) {
			ree = readMappedRegister(fSMSMapping, kV3DSMSREE);
			ready = piegfxV3DSMSReady(tee, ree);
		}
		if (ready) {
			if (state == kV3DSMSIdle) {
				fSMSResumePending = false;
			}
			return kIOReturnSuccess;
		}
		if (mach_absolute_time() >= deadline) {
			IOLog("PIEGfx: V3D SMS timeout tee=%08x ree=%08x expected-state=%u\n", tee, ree, state);
			return kIOReturnTimeout;
		}
		IOSleep(1);
	}
}

IOReturn
PIEGfxController::resetSMS(void)
{
	v3dPowerPhase("on-ree-ready");
	IOReturn result = waitSMS(kV3DSMSIdle);
	if (result != kIOReturnSuccess) {
		return result;
	}
	fSMSResumePending = true;
	v3dPowerPhase("on-ree-reset");
	writeV3DRegister(fSMSMapping, kV3DSMSREE, kV3DSMSReset);
	v3dPowerPhase("on-ree-wait");
	return waitSMS(kV3DSMSIdle);
}

static IOReturn
waitV3DClear(IOMemoryMap *mapping, uint32_t offset, uint32_t mask)
{
	uint64_t deadline;
	clock_interval_to_deadline(100, kMillisecondScale, &deadline);
	for (;;) {
		uint32_t value = readMappedRegister(mapping, offset);
		if (value != UINT32_MAX && (value & mask) == 0) {
			return kIOReturnSuccess;
		}
		if (mach_absolute_time() >= deadline) {
			IOLog("PIEGfx: V3D drain timeout offset=0x%x value=%08x mask=%08x\n", offset, value, mask);
			return kIOReturnTimeout;
		}
		IOSleep(1);
	}
}

IOReturn
PIEGfxController::quiesceV3D7(void)
{
	v3dPowerPhase("off-gmp-config");
	uint32_t config = readMappedRegister(fV3DHubMapping, kV3D7GMPConfig);
	if (config == UINT32_MAX) {
		return kIOReturnNotReady;
	}
	v3dPowerPhase("off-gmp-stop");
	writeV3DRegister(fV3DHubMapping, kV3D7GMPConfig, config | kV3D7GMPStop);
	v3dPowerPhase("off-gmp-wait");
	IOReturn result = waitV3DClear(fV3DHubMapping, kV3D7GMPStatus, kV3D7GMPPending);
	v3dPowerPhase("off-gmp-verify");
	config = readMappedRegister(fV3DHubMapping, kV3D7GMPConfig);
	uint32_t status = readMappedRegister(fV3DHubMapping, kV3D7GMPStatus);
	return result == kIOReturnSuccess && !piegfxV3D7AXIIdle(config, status) ?
	    kIOReturnNotReady : result;
}

IOReturn
PIEGfxController::stopV3D(void)
{
	v3dPowerPhase("off-retirement-check");
	if (fSoC == kPIEGfxSoCBCM2712 && fSMSResumePending) {
		v3dPowerPhase("off-resume-wait");
		IOReturn settled = waitSMS(kV3DSMSIdle);
		if (settled != kIOReturnSuccess) {
			if (!piegfxV3DSMSAt(readMappedRegister(fSMSMapping, kV3DSMSTEE), kV3DSMSOff)) {
				return settled;
			}
			if (fTraceLogs) IOLog("PIEGfx: V3D SMS resume dropped; TEE still off\n");
			fSMSResumePending = false;
		}
	}
	if (!v3dRetired()) {
		IOReturn result;
		if (fSoC == kPIEGfxSoCBCM2711) {
			result = isolateV3D();
		} else {
			v3dPowerPhase("off-pm-check");
			if (!piegfxV3D7Accessible(pmRead(kV3DPMGRAFX), pmRead(kV3DPMReset2712))) {
				return kIOReturnNotReady;
			}
			v3dPowerPhase("off-clock-start");
			result = startV3DClock();
			if (result == kIOReturnSuccess) {
				v3dPowerPhase("off-sms-read");
				uint32_t tee = readMappedRegister(fSMSMapping, kV3DSMSTEE);
				if (piegfxV3DSMSAt(tee, kV3DSMSIdle)) {
					v3dPowerPhase("off-sms-ready");
					result = waitSMS(kV3DSMSIdle);
					if (result == kIOReturnSuccess) {
						v3dPowerPhase("off-ree-reset");
						fSMSResumePending = true;
						writeV3DRegister(fSMSMapping, kV3DSMSREE, kV3DSMSReset);
						v3dPowerPhase("off-ree-wait");
						result = waitSMS(kV3DSMSIdle);
					}
					if (result == kIOReturnSuccess) {
						result = quiesceV3D7();
					}
					if (result == kIOReturnSuccess) {
						result = clearV3DMMU(false);
					}
					if (result == kIOReturnSuccess) {
						v3dPowerPhase("off-sms-request");
						fSMSPowerOffPending = true;
						writeV3DRegister(fSMSMapping, kV3DSMSTEE, kV3DSMSPowerOff);
					}
				}
				if (result == kIOReturnSuccess) {
					v3dPowerPhase("off-sms-wait");
					result = waitSMS(kV3DSMSOff);
					if (result == kIOReturnSuccess) {
						recordV3DOffTime();
						fSMSOffVerified = true;
					}
				}
			}
		}
		v3dPowerPhase("off-proof");
		if (result != kIOReturnSuccess || !v3dRetired()) {
			return result != kIOReturnSuccess ? result : kIOReturnNotReady;
		}
		if (fTraceLogs) IOLog("PIEGfx: V3D DMA retired on BCM%u by %.16s\n", fSoC,
		    fSoC == kPIEGfxSoCBCM2711 ? "ASB and reset" : "SMS power-off");
	} else if (fSoC == kPIEGfxSoCBCM2712) {
		recordV3DOffTime();
	}
	if (fSoC == kPIEGfxSoCBCM2712) {
		fSMSOffVerified = true;
	}
	v3dPowerPhase("off-clock-restore");
	IOReturn result = releaseV3DClock();
	v3dPowerPhase(result == kIOReturnSuccess ? "off-complete" : "off-clock-failed");
	return result;
}

void
PIEGfxController::recordV3DOffTime(void)
{
	if (fSoC == kPIEGfxSoCBCM2712 && (fSMSPowerOffPending || !fSMSOffVerified)) {
		if (fSMSPowerOffPending || !fV3DStartOff) {
			clock_interval_to_deadline(2000, kMillisecondScale, &fV3DResumeDeadline);
		}
		fSMSPowerOffPending = false;
	}
	fV3DStartOff = false;
}

void
PIEGfxController::waitV3DOffInterval(void)
{
	if (fSoC != kPIEGfxSoCBCM2712) {
		return;
	}
	bool logged = false;
	for (;;) {
		uint64_t now = mach_absolute_time();
		if (now >= fV3DResumeDeadline) {
			if (logged) {
				v3dPowerPhase("on-settle-end");
			}
			return;
		}
		uint64_t remainingNS;
		absolutetime_to_nanoseconds(fV3DResumeDeadline - now, &remainingNS);
		unsigned delay = (unsigned)((remainingNS + 999999ULL) / 1000000ULL);
		if (delay == 0) {
			delay = 1;
		}
		if (!logged) {
			if (fTraceLogs) IOLog("PIEGfx: V3D BCM2712 settle wait=%u ms\n", delay);
			logged = true;
		}
		IOSleep(delay);
	}
}

void
PIEGfxController::waitV3DSettle(void)
{
	if (fSoC != kPIEGfxSoCBCM2712) {
		return;
	}
	for (;;) {
		uint64_t deadline = __atomic_load_n(&fV3DResumeDeadline, __ATOMIC_RELAXED), now = mach_absolute_time();
		if (now >= deadline) {
			return;
		}
		uint64_t remainingNS;
		absolutetime_to_nanoseconds(deadline - now, &remainingNS);
		IOSleep((unsigned)((remainingNS + 999999ULL) / 1000000ULL));
	}
}

IOReturn
PIEGfxController::resetV3D(bool pulsePM)
{
	fSMSOffVerified = false;
	fV3DStartOff = false;
	fV3DMMUKnown = 0;
	IOReturn result;
	if (fSoC == kPIEGfxSoCBCM2711) {
		result = isolateV3D();
	} else {
		result = resetSMS();
		if (result == kIOReturnSuccess && pulsePM) {
			fSMSResumePending = true;
			v3dPowerPhase("on-pm-reset");
			pmWrite(kV3DPMReset2712, pmRead(kV3DPMReset2712) & ~kV3DPMResetReleased);
			if ((pmRead(kV3DPMReset2712) & kV3DPMResetReleased) != 0) {
				result = kIOReturnNotReady;
			}
		}
	}
	if (result == kIOReturnSuccess && (fSoC == kPIEGfxSoCBCM2711 || pulsePM)) {
		v3dPowerPhase("on-reset-delay");
		result = v3dResetDelay();
	}
	if (result == kIOReturnSuccess && (fSoC == kPIEGfxSoCBCM2711 || pulsePM)) {
		v3dPowerPhase("on-pm-connect");
		result = connectV3D();
	}
	if (result == kIOReturnSuccess && fSoC == kPIEGfxSoCBCM2712) {
		v3dPowerPhase("on-sms-ready");
		result = waitSMS(kV3DSMSIdle);
		if (result != kIOReturnSuccess) {
			return result;
		}
		v3dPowerPhase("on-gmp-read");
		uint32_t config = readMappedRegister(fV3DHubMapping, kV3D7GMPConfig);
		if (config == UINT32_MAX) {
			return kIOReturnNotReady;
		}
		v3dPowerPhase("on-gmp-stop");
		writeV3DRegister(fV3DHubMapping, kV3D7GMPConfig, config | kV3D7GMPStop);
		v3dPowerPhase("on-gmp-wait");
		result = waitV3DClear(fV3DHubMapping, kV3D7GMPStatus, kV3D7GMPPending);
		if (result != kIOReturnSuccess ||
		    !piegfxV3D7AXIIdle(readMappedRegister(fV3DHubMapping, kV3D7GMPConfig),
		    readMappedRegister(fV3DHubMapping, kV3D7GMPStatus))) {
			return result != kIOReturnSuccess ? result : kIOReturnNotReady;
		}
		result = clearV3DMMU(true);
		if (result != kIOReturnSuccess) {
			return result;
		}
		v3dPowerPhase("on-gmp-release");
		writeV3DRegister(fV3DHubMapping, kV3D7GMPConfig, config & ~kV3D7GMPStop);
	}
	return result;
}

IOReturn
PIEGfxController::startV3D(void)
{
	if (fSoC == kPIEGfxSoCBCM2712) {
		if (!fSMSOffVerified) {
			v3dPowerPhase("on-off-verify");
			IOReturn off = stopV3D();
			if (off != kIOReturnSuccess) {
				return off;
			}
		}
		v3dPowerPhase("on-resume-guard");
		IOReturn ready = v3dResumeReady();
		if (ready != kIOReturnSuccess) {
			return ready;
		}
		waitV3DOffInterval();
		v3dPowerPhase("on-sms-off-wait");
		ready = waitSMS(kV3DSMSOff);
		if (ready != kIOReturnSuccess) {
			fSMSOffVerified = false;
			return ready;
		}
	}
	v3dPowerPhase("on-clock-start");
	IOReturn result = startV3DClock();
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (fSoC == kPIEGfxSoCBCM2712) {
		v3dPowerPhase("on-pm-check");
		if (!piegfxV3D7Accessible(pmRead(kV3DPMGRAFX), pmRead(kV3DPMReset2712))) {
			return kIOReturnNotReady;
		}
		fSMSOffVerified = false;
		fSMSResumePending = true;
		v3dPowerPhase("on-sms-request");
		writeV3DRegister(fSMSMapping, kV3DSMSTEE, kV3DSMSPowerOn);
		v3dPowerPhase("on-sms-wait");
		result = waitSMS(kV3DSMSIdle);
		return result == kIOReturnSuccess ? resetV3D(false) : result;
	}
	result = v3dResetDelay();
	return result == kIOReturnSuccess ? connectV3D() : result;
}

bool
PIEGfxController::retireV3D(void)
{
	if (fV3DNode == NULL) {
		fV3DRetirementFailed = false;
		return true;
	}
	v3dPowerPhase("retire-interrupts");
	disableV3DInterrupts();
	v3dPowerPhase("retire-mappings");
	if (!setV3DMappingAllowed(false)) {
		fV3DRetirementFailed = true;
		IOLog("PIEGfx: V3D retirement blocked by a live register mapping\n");
		return false;
	}
	v3dPowerPhase("retire-power");
	IOReturn result = v3dPowerMethod(kPIEGfxPowerOff);
	v3dPowerPhase("retire-proof");
	bool safe = v3dRetired();
	fV3DRetirementFailed = !safe;
	if (!safe || result != kIOReturnSuccess) {
		IOLog("PIEGfx: V3D retirement result=0x%x confirmed=%u BCM%u\n", result, safe ? 1U : 0U, fSoC);
	}
	v3dPowerPhase(safe ? "retire-complete" : "retire-retained");
	return safe;
}

IOReturn
PIEGfxController::v3dPowerMethod(uint32_t selector)
{
	if (fFirmwareLock == NULL) {
		return kIOReturnNotReady;
	}
	uint64_t began = mach_absolute_time();
	if (!IORecursiveLockTryLock(fFirmwareLock)) {
		IORecursiveLockLock(fFirmwareLock);
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		if (fTraceLogs) IOLog("PIEGfx: V3D request waited=%llu us for firmware\n", (unsigned long long)(ns / 1000));
	}
	bool outer = fV3DTransition;
	fV3DTransition = true;
	IOReturn result = v3dPowerRequest(selector);
	fV3DTransition = outer;
	IORecursiveLockUnlock(fFirmwareLock);
	return result;
}

IOReturn
PIEGfxController::v3dPowerRequest(uint32_t selector)
{
	if (selector != kPIEGfxPowerOn && selector != kPIEGfxPowerOff && selector != kPIEGfxPowerReset) {
		return kIOReturnUnsupported;
	}
	if (fTraceLogs) IOLog("PIEGfx: V3D request begin selector=%u BCM%u\n", selector, fSoC);
	if (!v3dReleaseSupported()) {
		if (selector == kPIEGfxPowerOff && fV3DNode != NULL) {
			fV3DRetirementFailed = true;
		}
		IOLog("PIEGfx: V3D request refused selector=%u: power controls unavailable\n", selector);
		return kIOReturnNotReady;
	}
	if (selector == kPIEGfxPowerOff) {
		v3dPowerPhase("off-state");
	} else {
		v3dPowerPhase("on-state");
	}
	uint32_t state = v3dPowerState();
	bool reused = selector == kPIEGfxPowerOn && state == kPIEGfxOn && !fV3DRetirementFailed;
	if (selector == kPIEGfxPowerReset && state != kPIEGfxOn) {
		IOLog("PIEGfx: V3D reset refused state=%u expected=%u\n", state, kPIEGfxOn);
		return kIOReturnNotReady;
	}
	IOReturn result = kIOReturnSuccess;
	if (!reused) {
		if (selector == kPIEGfxPowerOff) {
			v3dPowerPhase("off-mappings");
		} else {
			v3dPowerPhase("on-mappings");
		}
		if (!setV3DMappingAllowed(false)) {
			setV3DMappingAllowed(state == kPIEGfxOn);
			if (selector != kPIEGfxPowerOn) {
				fV3DRetirementFailed = true;
			}
			IOLog("PIEGfx: V3D request refused selector=%u: live register mapping\n", selector);
			return kIOReturnBusy;
		}
		if (selector == kPIEGfxPowerOff) {
			v3dPowerPhase("off-interrupts");
		} else {
			v3dPowerPhase("on-interrupts");
		}
		disableV3DInterrupts();
		if (fTraceLogs) IOLog("PIEGfx: V3D transition begin selector=%u state=%u BCM%u\n", selector, state, fSoC);
		if (selector == kPIEGfxPowerOff) {
			result = stopV3D();
			v3dPowerPhase("off-retirement-verify");
			fV3DRetirementFailed = !v3dRetired();
		} else if (selector == kPIEGfxPowerReset && !fV3DRetirementFailed) {
			result = resetV3D(true);
		} else {
			result = state == kPIEGfxOff ? kIOReturnSuccess : stopV3D();
			if (result == kIOReturnSuccess) {
				fV3DRetirementFailed = false;
				result = startV3D();
			}
		}
	}
	if (reused && fSoC == kPIEGfxSoCBCM2712) {
		v3dPowerPhase("on-register-hold");
		allowV3DRegisters(false);
	}
	uint32_t observed = kPIEGfxUnknown;
	if (result == kIOReturnSuccess) {
		if (selector == kPIEGfxPowerOff) {
			v3dPowerPhase("off-final-state");
		} else {
			v3dPowerPhase("on-final-state");
		}
		observed = v3dPowerState();
	}
	if (result == kIOReturnSuccess && selector != kPIEGfxPowerOff && observed != kPIEGfxOn) {
		IOLog("PIEGfx: V3D request failed selector=%u state=%u expected=%u reused=%u\n",
		    selector, observed, kPIEGfxOn, reused ? 1U : 0U);
		result = kIOReturnNotReady;
	}
	if (result == kIOReturnSuccess && selector != kPIEGfxPowerOff) {
		v3dPowerPhase("on-dma-reach");
		result = captureV3DDMAReach();
	}
	bool ownershipRefused = false;
	if (result == kIOReturnSuccess && selector != kPIEGfxPowerOff && fSoC == kPIEGfxSoCBCM2712) {
		v3dPowerPhase("on-ownership");
		result = validateV3DMMUOwnership();
		ownershipRefused = result != kIOReturnSuccess;
	}
	if (result != kIOReturnSuccess && selector != kPIEGfxPowerOff) {
		v3dPowerPhase("on-failure-retire");
		disableV3DInterrupts();
		if (reused && ownershipRefused) {
			v3dPowerPhase("on-ownership-retained");
			setV3DMappingAllowed(false);
			fV3DRetirementFailed = true;
			observed = kPIEGfxUnknown;
		} else {
			IOReturn stopped = setV3DMappingAllowed(false) ? stopV3D() : kIOReturnBusy;
			fV3DRetirementFailed = stopped == kIOReturnBusy || !v3dRetired();
			observed = fV3DRetirementFailed ? kPIEGfxUnknown : kPIEGfxOff;
			if (stopped != kIOReturnSuccess) {
				IOLog("PIEGfx: failed V3D transition could not finish shutdown: 0x%x\n", stopped);
			}
		}
	} else if (result == kIOReturnSuccess) {
		fV3DRetirementFailed = false;
	}
	bool powered = result == kIOReturnSuccess && observed == kPIEGfxOn;
	if (selector == kPIEGfxPowerOff) {
		v3dPowerPhase("off-admission");
	} else {
		v3dPowerPhase("on-admission");
	}
	setV3DMappingAllowed(powered);
	allowV3DInterrupts(powered);
	IOLog("PIEGfx: V3D request end selector=%u result=0x%x state=%u powered=%u retained=%u reused=%u\n",
	    selector, result, observed, powered ? 1U : 0U, fV3DRetirementFailed ? 1U : 0U, reused ? 1U : 0U);
	return result;
}
