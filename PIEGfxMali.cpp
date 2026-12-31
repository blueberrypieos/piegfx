/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <pie/rockchip.h>
#include "PIEGfxController.h"
#include "PIEGfxPlatform.h"

static uint32_t maliRead(IOMemoryMap *map,uint32_t offset)
{
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t value=*(volatile uint32_t *)(map->getVirtualAddress()+offset);
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
}
static void maliWrite(IOMemoryMap *map,uint32_t offset,uint32_t value)
{
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)(map->getVirtualAddress()+offset)=value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static bool maliPoll(IOMemoryMap *map,uint32_t offset,uint32_t mask,uint32_t value)
{
    uint64_t start=mach_absolute_time(), span=0;
    for (;;) {
        if ((maliRead(map,offset)&mask)==value) return true;
        absolutetime_to_nanoseconds(mach_absolute_time()-start,&span);
        if (span>=100000000ULL) return false;
        if (span<50000) IODelay(1); else IOSleep(1);
    }
}
static IOMemoryMap *maliMap(IORegistryEntry *node,uint64_t physical,uint64_t minimum)
{
    IOService *service=OSDynamicCast(IOService,node);
    if (!service) return NULL;
    service->getResources();
    IODeviceMemory *memory=service->getDeviceMemoryWithIndex(0);
    if (!memory || memory->getPhysicalAddress()!=physical || memory->getLength()<minimum) return NULL;
    IOMemoryMap *map=service->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
    if (map && (!map->getVirtualAddress() || map->getLength()<minimum)) OSSafeReleaseNULL(map);
    return map;
}

bool
PIEGfxController::discoverMali(void)
{
	fMaliRate = 0;
	fMaliPrepareError = fMaliNode == NULL ? kIOReturnNoDevice :
	    !fMaliProfileQualified ? kIOReturnUnsupported : kIOReturnSuccess;
	pie_rk_gpu_clock_info_t clock = {};
	clock.version = PIE_RK_GRAPHICS_VERSION;
	clock.size = sizeof(clock);
	if (fMaliPrepareError == kIOReturnSuccess) {
		fMaliPrepareError = pie_rk_gpu_clock_range(&clock);
		if (fMaliPrepareError == kIOReturnSuccess &&
		    (clock.version != PIE_RK_GRAPHICS_VERSION || clock.size != sizeof(clock) || clock.reserved != 0 ||
		    clock.minimum_hz == 0 || clock.maximum_hz != clock.minimum_hz || clock.step_hz != 0)) {
			fMaliPrepareError = kIOReturnNotReady;
		}
	}
	if (fMaliPrepareError == kIOReturnSuccess) {
		fMaliMapping = fSoC == kPIEGfxSoCH700 ? maliMap(fMaliNode, 0x01800000, 0x40000) :
		    fSoC == kPIEGfxSoCMT8189 ? maliMap(fMaliNode, 0x13000000, 0x4000) :
		    maliMap(fMaliNode, 0xfde60000, 0x4000);
		if (fMaliMapping == NULL) {
			fMaliPrepareError = kIOReturnNotReady;
		} else {
			fMaliRate = clock.minimum_hz;
		}
	}
	uint32_t state = kPIEGfxUnknown;
	fMaliReady = fMaliPrepareError == kIOReturnSuccess;
	fMaliRetired = maliGetPowerState(&state) == kIOReturnSuccess && state == kPIEGfxOff;
	setProperty("PIEMaliPrepared", fMaliReady);
	setProperty("PIEMaliHardwareValidated", false);
	if (!fMaliReady && fMaliPrepareError != kIOReturnBusy && fMaliNode != NULL && fMaliProfileQualified) {
		IOLog("PIEGfx: Mali preparation failed result=%#x\n", (uint32_t)fMaliPrepareError);
	}
	return true;
}

bool
PIEGfxController::prepareMali(void)
{
	if (fMaliPrepareError == kIOReturnBusy && fMaliRate == 0) {
		discoverMali();
	}
	return fMaliReady;
}

bool
PIEGfxController::maliReleaseSupported(void) const
{
	return fMaliReady;
}

IOReturn
PIEGfxController::maliGetPowerState(uint32_t *state, bool *fault, bool *inherited) const
{
	*state = kPIEGfxUnknown;
	if (fault) *fault = false;
	if (inherited) *inherited = false;
	if (!fMaliReady) {
		return fMaliPrepareError != kIOReturnSuccess ? fMaliPrepareError : kIOReturnNotReady;
	}
	pie_rk_power_domain_info_t info = {};
	bool faulted = false;
	IOReturn result = piegfxGraphicsState(PIE_RK_PD_GPU, &info, &faulted);
	if (fault) *fault = faulted;
	if (inherited) *inherited = result == kIOReturnSuccess && info.kernel_references != 0;
	if (faulted && !__c11_atomic_load(&fMaliFaultHandled, __ATOMIC_ACQUIRE)) {
		__c11_atomic_store(&fMaliFaultPending, true, __ATOMIC_RELEASE);
	}
	if (result != kIOReturnSuccess) {
		return result;
	}
	*state = info.state == PIE_RK_POWER_OFF ? kPIEGfxOff :
	    info.state == PIE_RK_POWER_ON ? kPIEGfxOn : kPIEGfxUnknown;
	return kIOReturnSuccess;
}

bool
PIEGfxController::maliClockValid(bool *fault) const
{
	if (!fMaliDomainHeld || fMaliRate == 0) {
		return false;
	}
	pie_rk_gpu_clock_info_t clock = {};
	clock.version = PIE_RK_GRAPHICS_VERSION;
	clock.size = sizeof(clock);
	IOReturn result = pie_rk_gpu_clock_get(&clock);
	uint32_t state;
	if (result == kIOReturnBusy) {
		return maliGetPowerState(&state, fault) == kIOReturnSuccess && state == kPIEGfxOn;
	}
	bool valid = result == kIOReturnSuccess &&
	    clock.version == PIE_RK_GRAPHICS_VERSION && clock.size == sizeof(clock) &&
	    clock.reserved == 0 && clock.minimum_hz == fMaliRate && clock.maximum_hz == fMaliRate && clock.step_hz == 0 &&
	    (clock.flags & PIE_RK_CLOCK_CURRENT_KNOWN) != 0 && (clock.current_hz == fMaliRate ||
	    (fSoC == kPIEGfxSoCMT8189 && clock.current_hz != 0 && clock.current_hz < fMaliRate));
	if (!valid) {
		maliGetPowerState(&state, fault);
	}
	return valid;
}

void
PIEGfxController::drainMaliFaultMappings(void)
{
	bool fault = __c11_atomic_exchange(&fMaliFaultPending, false, __ATOMIC_ACQ_REL) &&
	    !__c11_atomic_exchange(&fMaliFaultHandled, true, __ATOMIC_ACQ_REL);
	bool stuck = __c11_atomic_exchange(&fMaliStuckPending, false, __ATOMIC_ACQ_REL);
	if (fault && !fMaliRetirementFailed) {
		maskMaliInterrupts(true);
	}
	if (stuck || fault) {
		revokeMaliMappings();
	}
}

uint32_t
PIEGfxController::maliPowerState(IOReturn *status) const
{
	if (status == NULL && (!fMaliReady || __c11_atomic_load(&fMaliRetiring, __ATOMIC_ACQUIRE) ||
	    __c11_atomic_load(&fGPUSuspended, __ATOMIC_ACQUIRE))) {
		return kPIEGfxUnknown;
	}
	uint32_t state;
	IOReturn result = maliGetPowerState(&state);
	if (status) *status = result;
	if (result != kIOReturnSuccess || fMaliRetirementFailed ||
	    __c11_atomic_load(&fGPUSuspended, __ATOMIC_ACQUIRE)) {
		return kPIEGfxUnknown;
	}
	if (state == kPIEGfxOff) {
		return !fMaliDomainHeld && fMaliRetired ? kPIEGfxOff : kPIEGfxUnknown;
	}
	if (state != kPIEGfxOn || !fMaliPowered) {
		return kPIEGfxUnknown;
	}
	if (!maliClockValid()) {
		if (status) *status = kIOReturnNotReady;
		return kPIEGfxUnknown;
	}
	return kPIEGfxOn;
}

bool
PIEGfxController::maliRegistersAccessible(const Region &region) const
{
	return !region.mali || (!__c11_atomic_load(&fGPUSuspended, __ATOMIC_ACQUIRE) && maliPowerState() == kPIEGfxOn);
}

IOReturn
PIEGfxController::maliClockMethod(uint32_t selector, IOExternalMethodArguments *args)
{
	if (!prepareMali()) {
		return fMaliPrepareError != kIOReturnSuccess ? fMaliPrepareError : kIOReturnNotReady;
	}
	auto finish = [this](IOReturn result) {
		if (result != kIOReturnSuccess) {
			uint32_t state;
			bool faulted;
			maliGetPowerState(&state, &faulted);
			if (faulted) result = kIOReturnNotReady;
			drainMaliFaultMappings();
		}
		return result;
	};
	pie_rk_power_domain_info_t state = {};
	IOReturn status = piegfxGraphicsState(PIE_RK_PD_GPU, &state);
	if (status != kIOReturnSuccess) {
		return finish(status);
	}
	if (selector == kPIEGfxClockSet) {
		if (!fMaliDomainHeld || maliPowerState() != kPIEGfxOn) {
			drainMaliFaultMappings();
			return kIOReturnNotReady;
		}
		return finish(pie_rk_gpu_clock_set(this, args->scalarInput[1]));
	}
	pie_rk_gpu_clock_info_t clock = {};
	clock.version = PIE_RK_GRAPHICS_VERSION;
	clock.size = sizeof(clock);
	IOReturn result = selector == kPIEGfxClockRange ? pie_rk_gpu_clock_range(&clock) : pie_rk_gpu_clock_get(&clock);
	if (result != kIOReturnSuccess) {
		return finish(result);
	}
	if (clock.version != PIE_RK_GRAPHICS_VERSION || clock.size != sizeof(clock) || clock.reserved != 0 ||
	    clock.minimum_hz != fMaliRate || clock.maximum_hz != fMaliRate || clock.step_hz != 0 ||
	    (selector == kPIEGfxClockGet && (clock.flags & PIE_RK_CLOCK_CURRENT_KNOWN) == 0)) {
		return finish(kIOReturnNotReady);
	}
	PIEGfxClockInfo info = {kPIEGfxABIVersion, sizeof(info), kPIEGfxClockGPU, 0,
	    (clock.flags & PIE_RK_CLOCK_CURRENT_KNOWN) != 0 ? clock.current_hz : 0,
	    clock.minimum_hz, clock.maximum_hz};
	memcpy(args->structureOutput, &info, sizeof(info));
	return kIOReturnSuccess;
}

void PIEGfxController::revokeMaliMappings(void)
{
    if (!fGPUClient) return;
    for (uint32_t i = 0; i < fRegionCount; i++) {
        if (!fRegions[i].mali || !fGPUClient->fRegionMemory[i]) continue;
        fGPUClient->revokeMemory(fGPUClient->fRegionMemory[i]);
        OSSafeReleaseNULL(fGPUClient->fRegionMemory[i]);
    }
}
bool PIEGfxController::maliMemoryReferences(PIEGfxMemoryObject *object,PIEGfxScanoutFailure *failure) const
{
    if (!(object->engineMask() & (1U << kPIEGfxTargetMali))) return false;
    if (maliPowerState()==kPIEGfxOff && fMaliRetired) return false;
    failure->source="gpu"; failure->reason="mali-retirement"; failure->cause=kPIEGfxReleaseCauseMaliRetirement;
    if (maliPowerState()!=kPIEGfxOn || maliRead(fMaliMapping,0x1010)) return true;
    uint32_t present=maliRead(fMaliMapping,0x18)&0xffffU;
    for (unsigned int i=0;i<16;i++) if ((present&(1U<<i)) &&
        (maliRead(fMaliMapping,0x2400+i*64) || maliRead(fMaliMapping,0x2404+i*64) ||
        (maliRead(fMaliMapping,0x2428+i*64)&1))) return true;
    return false;
}

static int maliFlushSpace(IOMemoryMap *map,uint32_t space)
{
    uint32_t base=0x2400+space*64;
    if (!maliPoll(map,base+0x28,1,0)) return 1;
    maliWrite(map,base+0x10,63);
    maliWrite(map,base+0x14,0);
    maliWrite(map,base+0x18,2);
    bool locked=maliPoll(map,base+0x28,1,0);
    if (locked) {
        maliWrite(map,base+0x18,5);
        if (maliPoll(map,base+0x28,1,0)) return 0;
    }
    if (!maliPoll(map,base+0x28,1,0)) return -1;
    if (locked) return 1;
    maliWrite(map,base+0x18,3);
    return maliPoll(map,base+0x28,1,0) ? 1 : -1;
}
static bool maliHoldsTable(const PIEGfxMemoryObject *object,uint64_t root)
{
    if (!object->segments || !object->info.segmentCount) return true;
    for (uint32_t i=0;i<object->info.segmentCount;i++) {
        const PIEGfxSegment &segment=object->segments[i];
        if (segment.busAddress>UINT64_MAX-segment.length) return true;
        if (root<segment.busAddress+segment.length && segment.busAddress<root+4096) return true;
    }
    return false;
}
bool PIEGfxController::maliSpaceReferences(PIEGfxMemoryObject *object,uint32_t spaces,uint32_t *flushed,uint32_t *failed,PIEGfxScanoutFailure *failure)
{
    if (!(object->engineMask() & (1U << kPIEGfxTargetMali))) return false;
    uint32_t power=maliPowerState();
    if (power==kPIEGfxOff && fMaliRetired) return false;
    failure->source="gpu"; failure->reason="mali-retirement"; failure->cause=kPIEGfxReleaseCauseMaliRetirement;
    if (power!=kPIEGfxOn) return true;
    uint32_t present=maliRead(fMaliMapping,0x18)&0xffffU, programmed=0;
    uint64_t roots[16]={};
    for (unsigned int i=0;i<16;i++) {
        if (!(present&(1U<<i))) continue;
        uint32_t lo=maliRead(fMaliMapping,0x2400+i*64), hi=maliRead(fMaliMapping,0x2404+i*64);
        if (lo || hi || (maliRead(fMaliMapping,0x2428+i*64)&1)) programmed|=1U<<i;
        roots[i]=((uint64_t)hi<<32|lo)&~0xfffULL;
    }
    if (!programmed && !maliRead(fMaliMapping,0x1010)) return false;
    failure->reason="mali-table"; failure->cause=kPIEGfxReleaseCauseMaliPageTable;
    for (unsigned int i=0;i<16;i++) if ((programmed&(1U<<i)) && roots[i] && maliHoldsTable(object,roots[i])) return true;
    uint32_t wanted=spaces&programmed&~*flushed;
    if (!wanted) return false;
    uint32_t faults=maliRead(fMaliMapping,0x2000);
    failure->reason="mali-fault"; failure->cause=kPIEGfxReleaseCauseMaliFault;
    if ((faults|faults>>16)&wanted) return true;
    failure->reason="mali-flush"; failure->cause=kPIEGfxReleaseCauseMaliFlush;
    if (wanted&*failed) return true;
    for (unsigned int i=0;i<16;i++) {
        if (!(wanted&(1U<<i))) continue;
        int status=maliFlushSpace(fMaliMapping,i);
        if (status<0 && !__c11_atomic_exchange(&fMaliStuckPending, true, __ATOMIC_ACQ_REL)) {
            IOLog("PIEGfx: Mali address space %u stayed active\n", i);
        }
        if (status!=0) {
            *failed|=1U<<i;
            return true;
        }
        *flushed|=1U<<i;
    }
    return false;
}

IOReturn
PIEGfxController::maliQuiesce(void)
{
	maliWrite(fMaliMapping, 0x28, 0);
	maliWrite(fMaliMapping, 0x1008, 0);
	maliWrite(fMaliMapping, 0x2008, 0);
	maliWrite(fMaliMapping, 0x24, 1U << 8);
	maliWrite(fMaliMapping, 0x30, 1);
	if (!maliPoll(fMaliMapping, 0x20, 1U << 8, 1U << 8)) {
		return kIOReturnTimeout;
	}
	if (maliRead(fMaliMapping, 0x1010) != 0) {
		return kIOReturnBusy;
	}
	uint32_t present = maliRead(fMaliMapping, 0x18) & 0xffffU;
	for (uint32_t i = 0; i < 16; i++) {
		if ((present & (1U << i)) != 0 && (maliRead(fMaliMapping, 0x2400 + i * 64) != 0 ||
		    maliRead(fMaliMapping, 0x2404 + i * 64) != 0 || (maliRead(fMaliMapping, 0x2428 + i * 64) & 1U) != 0)) {
			return kIOReturnBusy;
		}
	}
	return kIOReturnSuccess;
}

IOReturn
PIEGfxController::maskMaliInterrupts(bool failed)
{
	__c11_atomic_store(&fMaliRetiring, true, __ATOMIC_RELEASE);
	return interruptGated(^IOReturn {
		if (failed) {
			fMaliRetirementFailed = true;
		}
		for (uint32_t i = 0; i < fInterruptCount; i++) {
			Interrupt &line = fInterrupts[i];
			if (line.node != fMaliNode) {
				continue;
			}
			__c11_atomic_store(&line.enabled, false, __ATOMIC_RELEASE);
			line.suspendEnabled = false;
			IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
			if (source != NULL) {
				source->disable();
			}
		}
		return kIOReturnSuccess;
	});
}

IOReturn
PIEGfxController::maliPowerMethod(uint32_t operation)
{
	if (operation > kPIEGfxPowerReset) {
		return kIOReturnUnsupported;
	}
	if ((operation != kPIEGfxPowerOff && __c11_atomic_load(&fGPUSuspendWindow, __ATOMIC_ACQUIRE)) ||
	    __c11_atomic_load(&fGPUSuspended, __ATOMIC_ACQUIRE)) {
		return kIOReturnBusy;
	}
	if (operation != kPIEGfxPowerOn) {
		revokeMaliMappings();
	}
	if (!prepareMali() || fMaliRetirementFailed) {
		revokeMaliMappings();
		return fMaliPrepareError != kIOReturnSuccess ? fMaliPrepareError : kIOReturnNotReady;
	}
	IOLockLock(fRegisterLock);
	uint32_t state;
	bool faulted, acquired = false, refused = false, quiesceFailed = false;
	IOReturn result = maliGetPowerState(&state, &faulted);
	if (result == kIOReturnSuccess && operation == kPIEGfxPowerOn) {
		if (!fMaliDomainHeld) {
			__c11_atomic_store(&fMaliRetiring, true, __ATOMIC_RELEASE);
			result = pie_rk_power_domain_on(PIE_RK_PD_GPU, this);
			if (result == kIOReturnSuccess) {
				fMaliDomainHeld = true;
				fMaliRetired = false;
				acquired = true;
			} else {
				refused = true;
			}
		}
		if (result == kIOReturnSuccess) {
			result = pie_rk_gpu_clock_set(this, fMaliRate);
			if (result == kIOReturnSuccess) {
				result = maliGetPowerState(&state, &faulted);
				if (result == kIOReturnSuccess && (state != kPIEGfxOn || !maliClockValid(&faulted))) {
					result = kIOReturnNotReady;
				}
			}
			if (result == kIOReturnSuccess) {
				fMaliPowered = true;
			}
		}
	} else if (result == kIOReturnSuccess && !fMaliDomainHeld) {
		if (operation != kPIEGfxPowerOff || state != kPIEGfxOff || !fMaliRetired) {
			result = kIOReturnNotReady;
		}
	} else if (result == kIOReturnSuccess) {
		result = maskMaliInterrupts(false);
		if (result == kIOReturnSuccess && fMaliPowered) {
			result = state == kPIEGfxOn && maliClockValid() ? maliQuiesce() : kIOReturnNotReady;
			quiesceFailed = result != kIOReturnSuccess;
		} else if (result == kIOReturnSuccess && operation != kPIEGfxPowerOff) {
			result = kIOReturnNotReady;
		}
		if (result == kIOReturnSuccess && operation == kPIEGfxPowerOff) {
			result = pie_rk_power_domain_off(PIE_RK_PD_GPU, this, PIE_RK_POWER_QUIESCED);
			if (result == kIOReturnSuccess) {
				fMaliDomainHeld = fMaliPowered = false;
				fMaliRetired = true;
			}
		} else if (result == kIOReturnSuccess) {
			result = pie_rk_gpu_clock_set(this, fMaliRate);
			if (result == kIOReturnSuccess && !maliClockValid()) {
				result = kIOReturnNotReady;
			}
		}
	}
	if (result != kIOReturnSuccess) {
		bool inherited = false;
		bool failed = fMaliPowered && (result != kIOReturnBusy || quiesceFailed);
		if (!failed && !faulted) {
			IOReturn current = maliGetPowerState(&state, &faulted, &inherited);
			if (acquired && current == kIOReturnSuccess && state == kPIEGfxOn) {
				if (pie_rk_power_domain_off(PIE_RK_PD_GPU, this, PIE_RK_POWER_QUIESCED) == kIOReturnSuccess) {
					fMaliDomainHeld = fMaliPowered = false;
					fMaliRetired = true;
				} else {
					maliGetPowerState(&state, &faulted);
				}
			}
		}
		if (faulted && result == kIOReturnBusy) {
			result = kIOReturnNotReady;
		}
		if (failed || faulted) {
			maskMaliInterrupts(true);
		}
		if (operation == kPIEGfxPowerOn && (result != kIOReturnBusy || !fMaliPowered || state != kPIEGfxOn)) {
			revokeMaliMappings();
		}
		if (refused && inherited) {
			fMaliPrepareError = result;
			fMaliReady = false;
		}
		IOLog("PIEGfx: Mali operation failed op=%u result=%#x held=%u used=%u\n", operation, (uint32_t)result,
		    (uint32_t)fMaliDomainHeld, (uint32_t)fMaliPowered);
	}
	__c11_atomic_store(&fMaliRetiring, fMaliRetirementFailed, __ATOMIC_RELEASE);
	IOLockUnlock(fRegisterLock);
	if (!fMaliReady) {
		setProperty("PIEMaliPrepared", false);
	}
	return result;
}

bool
PIEGfxController::retireGPU(void)
{
	if (fAdreno != NULL) {
		return retireAdreno();
	}
	if (fMaliNode == NULL) {
		return retireV3D();
	}
	return maliPowerMethod(kPIEGfxPowerOff) == kIOReturnSuccess && maliPowerState() == kPIEGfxOff;
}

void
PIEGfxController::releaseMali(void)
{
	if (fMaliDomainHeld || fMaliRetirementFailed) {
		IOLog("PIEGfx: Mali retirement unconfirmed; backing retained\n");
		return;
	}
	OSSafeReleaseNULL(fMaliMapping);
}

IOReturn
PIEGfxController::message(UInt32 type, IOService *provider, void *argument)
{
	if (fSoC == kPIEGfxSoCMT8189 && (type == PIE_RK_GPU_MESSAGE_SUSPEND || type == PIE_RK_GPU_MESSAGE_RESUME)) {
		return kIOReturnUnsupported;
	}
	if (type == PIE_RK_GPU_MESSAGE_SUSPEND) {
		return gpuSuspend();
	}
	if (type == PIE_RK_GPU_MESSAGE_RESUME) {
		return gpuResume(argument != NULL);
	}
	return IOService::message(type, provider, argument);
}

IOReturn
PIEGfxController::gpuSuspendPost(uint32_t index, uint64_t sequence, uint32_t flags)
{
	IOReturn result = interruptGated(^IOReturn {
		PIEGfxUserClient *client = fGPUClient;
		if (client == NULL || !client->fRegistered || client->fNotificationsClosed) {
			return kIOReturnNoDevice;
		}
		if ((client->fExtensions & kPIEGfxExtensionGPUSuspend) == 0) {
			return kIOReturnUnsupported;
		}
		PIEGfxEvent event = {};
		event.index = index;
		event.reserved = flags;
		event.count = sequence;
		event.timestamp = mach_absolute_time();
		return client->post(&event) ? kIOReturnSuccess : kIOReturnBusy;
	});
	if (result != kIOReturnSuccess && result != kIOReturnNoDevice) {
		IOLog("PIEGfx: GPU suspend event %#x sequence=%llu not posted result=%#x\n", index,
		    (unsigned long long)sequence, (uint32_t)result);
	}
	return result;
}

IOReturn
PIEGfxController::gpuSuspendWait(uint64_t sequence, uint64_t deadline)
{
	IOLockLock(fGPUSuspendLock);
	while (fGPUSuspendSequence == sequence && fGPUSuspendAnswer == kPIEGfxGPUSuspendWaiting) {
		if (IOLockSleepDeadline(fGPUSuspendLock, &fGPUSuspendAnswer, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
			break;
		}
	}
	uint32_t answer = fGPUSuspendSequence == sequence ? fGPUSuspendAnswer : (uint32_t)kPIEGfxGPUSuspendIdle;
	fGPUSuspendAnswer = kPIEGfxGPUSuspendIdle;
	IOLockUnlock(fGPUSuspendLock);
	return answer == kPIEGfxGPUSuspendQuiesced || answer == kPIEGfxGPUSuspendIdle ? kIOReturnSuccess :
	    answer == kPIEGfxGPUSuspendRefused ? kIOReturnBusy : kIOReturnTimeout;
}

IOReturn
PIEGfxController::gpuSuspendQuiesce(uint64_t deadline)
{
	IOReturn result = gated(^IOReturn {
		while (!fStopping && (fMethodActive || fActiveCalls != 0)) {
			if (fGate->commandSleep(fMethodActive ? (void *)&fMethodActive : (void *)&fActiveCalls,
			    deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
				return kIOReturnTimeout;
			}
		}
		if (fStopping) {
			return kIOReturnNotReady;
		}
		fMethodActive = true;
		fActiveMethod = kPIEGfxGPUSuspendMethod;
		fDisplayCallsAllowed = false;
		return kIOReturnSuccess;
	});
	if (result != kIOReturnSuccess) {
		return result;
	}
	__c11_atomic_store(&fGPUSuspended, true, __ATOMIC_RELEASE);
	revokeMaliMappings();
	IOLockLock(fRegisterLock);
	result = interruptGated(^IOReturn {
		for (uint32_t i = 0; i < fInterruptCount; i++) {
			Interrupt &line = fInterrupts[i];
			if (line.node != fMaliNode) {
				continue;
			}
			line.suspendEnabled = __c11_atomic_exchange(&line.enabled, false, __ATOMIC_ACQ_REL);
			IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
			if (source != NULL) {
				source->disable();
			}
		}
		return kIOReturnSuccess;
	});
	if (result == kIOReturnSuccess && fMaliRetirementFailed) {
		result = fMaliFaultHandled ? kIOReturnNotReady : kIOReturnBusy;
	} else if (result == kIOReturnSuccess && fMaliDomainHeld && !fMaliPowered) {
		result = kIOReturnBusy;
	} else if (result == kIOReturnSuccess && fMaliDomainHeld) {
		uint32_t state;
		if (maliGetPowerState(&state) != kIOReturnSuccess || state != kPIEGfxOn) {
			maskMaliInterrupts(true);
			result = kIOReturnNotReady;
		}
	}
	if (result == kIOReturnSuccess && fMaliDomainHeld) {
		maliWrite(fMaliMapping, 0x28, 0);
		maliWrite(fMaliMapping, 0x1008, 0);
		maliWrite(fMaliMapping, 0x2008, 0);
		uint32_t present = maliRead(fMaliMapping, 0x18) & 0xffffU;
		if (maliRead(fMaliMapping, 0x1010) != 0) {
			result = kIOReturnBusy;
		}
		for (uint32_t i = 0; result == kIOReturnSuccess && i < 16; i++) {
			if ((present & (1U << i)) != 0 && (maliRead(fMaliMapping, 0x2428 + i * 64) & 1U) != 0) {
				result = kIOReturnBusy;
			}
		}
	}
	IOLockUnlock(fRegisterLock);
	finishMethod();
	return result;
}

IOReturn
PIEGfxController::gpuSuspend(void)
{
	uint64_t start = mach_absolute_time(), ackSpan = 0, span = 0, elapsed = 0;
	nanoseconds_to_absolutetime(kPIEGfxGPUSuspendAckMS * 1000000ULL, &ackSpan);
	nanoseconds_to_absolutetime(kPIEGfxGPUSuspendMS * 1000000ULL, &span);
	IOLockLock(fGPUSuspendLock);
	__c11_atomic_store(&fGPUSuspendWindow, true, __ATOMIC_RELEASE);
	uint64_t sequence = ++fGPUSuspendSequence;
	fGPUSuspendAnswer = kPIEGfxGPUSuspendWaiting;
	IOLockUnlock(fGPUSuspendLock);
	IOReturn result = !fMaliReady || fSoC != kPIEGfxSoCRK3566 ? kIOReturnUnsupported :
	    gpuSuspendPost(kPIEGfxEventGPUSuspend, sequence, 0);
	if (result == kIOReturnNoDevice) {
		IOLockLock(fGPUSuspendLock);
		fGPUSuspendAnswer = kPIEGfxGPUSuspendIdle;
		IOLockUnlock(fGPUSuspendLock);
		result = kIOReturnSuccess;
	} else if (result == kIOReturnSuccess) {
		result = gpuSuspendWait(sequence, start + ackSpan);
	}
	if (result != kIOReturnSuccess) {
		IOLockLock(fGPUSuspendLock);
		fGPUSuspendAnswer = kPIEGfxGPUSuspendIdle;
		IOLockUnlock(fGPUSuspendLock);
	} else {
		result = gpuSuspendQuiesce(start + span);
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &elapsed);
	IOLog("PIEGfx: GPU suspend sequence=%llu result=%#x elapsed_us=%llu\n", (unsigned long long)sequence,
	    (uint32_t)result, (unsigned long long)(elapsed / 1000));
	return result;
}

IOReturn
PIEGfxController::gpuSuspendAck(PIEGfxUserClient *client, uint64_t sequence, uint64_t result)
{
	if (result > 1) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fGPUSuspendLock);
	IOReturn status = kIOReturnAborted;
	if (client == fGPUClient && fGPUSuspendSequence == sequence && fGPUSuspendAnswer == kPIEGfxGPUSuspendWaiting) {
		fGPUSuspendAnswer = result == 0 ? kPIEGfxGPUSuspendQuiesced : kPIEGfxGPUSuspendRefused;
		IOLockWakeup(fGPUSuspendLock, &fGPUSuspendAnswer, false);
		status = kIOReturnSuccess;
	}
	IOLockUnlock(fGPUSuspendLock);
	return status;
}

IOReturn
PIEGfxController::gpuResume(bool reset)
{
	IOLockLock(fGPUSuspendLock);
	uint64_t sequence = fGPUSuspendSequence;
	fGPUSuspendAnswer = kPIEGfxGPUSuspendIdle;
	IOLockWakeup(fGPUSuspendLock, &fGPUSuspendAnswer, false);
	IOLockUnlock(fGPUSuspendLock);
	bool lost = false, quiesced = __c11_atomic_load(&fGPUSuspended, __ATOMIC_ACQUIRE);
	IOLockLock(fRegisterLock);
	if (fMaliDomainHeld) {
		uint32_t state;
		lost = maliGetPowerState(&state) != kIOReturnSuccess || state != kPIEGfxOn;
		if (lost && !__c11_atomic_load(&fMaliFaultHandled, __ATOMIC_ACQUIRE)) {
			__c11_atomic_store(&fMaliFaultPending, true, __ATOMIC_RELEASE);
		}
	}
	IOLockUnlock(fRegisterLock);
	if (lost) {
		maskMaliInterrupts(true);
		if (gated(^IOReturn {
			return !fStopping && fGPUClient != NULL && claimMaliDrain() ? kIOReturnSuccess : kIOReturnNotReady;
		}) == kIOReturnSuccess) {
			finishMethod();
		}
	} else if (quiesced) {
		interruptGated(^IOReturn {
			for (uint32_t i = 0; i < fInterruptCount; i++) {
				Interrupt &line = fInterrupts[i];
				if (line.node != fMaliNode) {
					continue;
				}
				IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
				if (line.suspendEnabled && source != NULL) {
					__c11_atomic_store(&line.enabled, true, __ATOMIC_RELEASE);
					if (!__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE)) {
						source->enable();
					}
				}
				line.suspendEnabled = false;
			}
			return kIOReturnSuccess;
		});
	}
	__c11_atomic_store(&fGPUSuspended, false, __ATOMIC_RELEASE);
	__c11_atomic_store(&fGPUSuspendWindow, false, __ATOMIC_RELEASE);
	uint32_t flags = (reset ? (uint32_t)kPIEGfxResumeReset : 0U) | (lost ? (uint32_t)kPIEGfxResumeLost : 0U);
	IOReturn posted = !fMaliReady || fSoC != kPIEGfxSoCRK3566 ? kIOReturnUnsupported :
	    gpuSuspendPost(kPIEGfxEventGPUResume, sequence, flags);
	IOLog("PIEGfx: GPU resume sequence=%llu flags=%#x quiesced=%u post=%#x\n", (unsigned long long)sequence, flags,
	    (uint32_t)quiesced, (uint32_t)posted);
	return kIOReturnSuccess;
}
