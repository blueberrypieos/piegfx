/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <pie/console.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include "PIEGfxController.h"
#include "PIEGfxMedia.h"
#include "PIEGfxPlatform.h"

static const uint32_t vop2GuardOffsets[6] = {0x24, 0x40, 0xc10, 0xd10, 0xe10, 0x2000};

uint32_t PIEGfxController::vop2Read(void *context, uint32_t offset)
{
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t value = ((volatile uint32_t *)context)[offset / 4];
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
}
void PIEGfxController::vop2Write(void *context, uint32_t offset, uint32_t value)
{
    __asm__ volatile("dsb sy" ::: "memory");
    ((volatile uint32_t *)context)[offset / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
bool
PIEGfxController::initializeVOP2(void)
{
	fVOP2Ready = fBootRecoveryValid = false;
	fVOP2BootGuardsValid = false;
	if (fDisplayNode == NULL) {
		return false;
	}
	fHaveBootVideo = PE_current_console(&fBootVideo) == 0 && fBootVideo.v_baseAddr != 0 &&
	    (fBootVideo.v_depth == 16 || fBootVideo.v_depth == 32) && fBootVideo.v_width != 0 && fBootVideo.v_height != 0;
	if (!fHaveBootVideo) {
		return false;
	}
	fBootVideo.v_baseAddr = (fBootVideo.v_baseAddr & ~3UL) | 1UL;
	if (!loadBootDisplay() || !piegfxVOPowerReady()) {
		return false;
	}
	uint32_t index = UINT32_MAX, irq = UINT32_MAX;
	for (uint32_t i = 0; i < fRegionCount; i++) {
		const Region &region = fRegions[i];
		if (region.info.regIndex != 0 || region.info.physicalBase != 0xfe040000ULL ||
		    region.info.length < 0x2004 || (region.info.flags & kPIEGfxRegionMappable) == 0) {
			continue;
		}
		if (index != UINT32_MAX) {
			return false;
		}
		index = i;
		fVOP2Mapping = region.mapping;
		fVOP2Mapping->retain();
	}
	for (uint32_t i = 0; i < fInterruptCount; i++) {
		if (fInterrupts[i].node != fDisplayNode) {
			continue;
		}
		if (irq != UINT32_MAX || fInterrupts[i].info.interruptIndex != 0) {
			return false;
		}
		irq = i;
	}
	if (fVOP2Mapping == NULL || irq == UINT32_MAX) {
		IOLog("PIEGfx: VOP2 recovery unavailable: mapped registers or interrupt missing\n");
		return false;
	}
	fBootMode.regionIndex = index;
	fBootMode.interruptIndex = irq;
	IOReturn recovery = loadBootRecovery();
	if (recovery != kIOReturnSuccess) {
		IOLog("PIEGfx: VOP2 recovery image unavailable: %#x\n", (uint32_t)recovery);
		return false;
	}
	uint64_t physical = 0, length = 0;
	if (!framebufferRange(fBootVideo, &physical, &length)) {
		return false;
	}
	IODeviceMemory *framebuffer = IODeviceMemory::withRange(physical, length);
	fBootFramebufferMapping = framebuffer != NULL ? framebuffer->map(kIOMapWriteCombineCache) : NULL;
	OSSafeReleaseNULL(framebuffer);
	if (fBootFramebufferMapping == NULL || fBootFramebufferMapping->getVirtualAddress() == 0 ||
	    fBootFramebufferMapping->getLength() < length) {
		return false;
	}
	IODeviceMemory *mmu = IODeviceMemory::withRange(0xfe043e00ULL, 0x200);
	fVOP2MMUMapping = mmu != NULL ? mmu->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(mmu);
	if (!vop2MMUsDisabled() || !captureVOP2Guards()) {
		return false;
	}
	Interrupt &line = fInterrupts[irq];
	IOFilterInterruptEventSource *source = IOFilterInterruptEventSource::filterInterruptEventSource(this,
	    interruptAction, interruptFilter, line.node, (int)line.info.interruptIndex);
	if (source == NULL) {
		return false;
	}
	if (fInterruptWorkLoop->addEventSource(source) != kIOReturnSuccess) {
		source->release();
		return false;
	}
	source->disable();
	line.internal = true;
	__c11_atomic_store(&line.source, source, __ATOMIC_RELEASE);
	PIEGfxController *expected = NULL;
	if (!__c11_atomic_compare_exchange_strong(&sConsoleController, &expected, this,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		return false;
	}
	fConsoleClaimed = fVOP2Ready = true;
	pie_panic_display_register(panicDisplay);
	fPanicRegistered = true;
	IOLog("PIEGfx: VOP2 recovery image retained generation=%llu region=%u interrupt=%u\n",
	    (unsigned long long)fVOP2Boot.generation, index, irq);
	return true;
}

bool
PIEGfxController::captureVOP2Guards(void)
{
	fVOP2BootGuardsValid = false;
	if (fVOP2Mapping == NULL || fVOP2Mapping->getLength() < 0x2004 || !fVOP2Mapping->getVirtualAddress()) return false;
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	for (uint32_t i = 0; i < 6; i++) fVOP2BootGuards[i] = vop2Read(context, vop2GuardOffsets[i]);
	fVOP2BootPort = vop2Read(context, PIE_VOP2_VP1) & PIE_VOP2_OUTPUT_BITS;
	for (uint32_t i = 0; i < 6; i++)
		if (fVOP2BootGuards[i] != vop2Read(context, vop2GuardOffsets[i])) return false;
	if (fVOP2BootPort != (vop2Read(context, PIE_VOP2_VP1) & PIE_VOP2_OUTPUT_BITS)) return false;
	fVOP2BootGuardsValid = true;
	return true;
}

bool
PIEGfxController::vop2GuardsUnchanged(void) const
{
	if (!fVOP2BootGuardsValid || fVOP2Mapping == NULL || fVOP2Mapping->getLength() < 0x2004 ||
	    !fVOP2Mapping->getVirtualAddress()) return false;
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	for (uint32_t i = 0; i < 6; i++)
		if (fVOP2BootGuards[i] != vop2Read(context, vop2GuardOffsets[i])) return false;
	return true;
}

bool PIEGfxController::vop2MMUsDisabled(void) const
{
    if (!fVOP2MMUMapping || fVOP2MMUMapping->getLength() < 0x200 || !fVOP2MMUMapping->getVirtualAddress()) return false;
    void *context = (void *)(uintptr_t)fVOP2MMUMapping->getVirtualAddress();
    return !(vop2Read(context, 4) & 7U) && !(vop2Read(context, 0x104) & 7U);
}

bool PIEGfxController::vop2MMUPoll(void *mmu, uint32_t offset, uint32_t mask, uint32_t want)
{
    for (uint32_t i = 0; i < 100; i++) {
        if ((vop2Read(mmu, offset) & mask) == want) return true;
        IODelay(10);
    }
    return (vop2Read(mmu, offset) & mask) == want;
}

bool PIEGfxController::vop2DisableMMUs(void)
{
    if (!fVOP2MMUMapping || fVOP2MMUMapping->getLength() < 0x200 || !fVOP2MMUMapping->getVirtualAddress()) return false;
    void *mmu = (void *)(uintptr_t)fVOP2MMUMapping->getVirtualAddress();
    for (uint32_t bank = 0; bank < 0x200; bank += 0x100) {
        uint32_t status = vop2Read(mmu, bank + 4);
        if (!(status & 7U)) continue;
        bool stalled = false;
        if (!(status & 2U)) {
            vop2Write(mmu, bank + 8, 2);
            stalled = vop2MMUPoll(mmu, bank + 4, 6U, 4U);
        }
        if (stalled) {
            vop2Write(mmu, bank + 8, 1);
            vop2MMUPoll(mmu, bank + 4, 1U, 0);
            vop2Write(mmu, bank + 8, 3);
            vop2MMUPoll(mmu, bank + 4, 4U, 0);
        }
        if (vop2Read(mmu, bank + 4) & 7U) {
            vop2Write(mmu, bank + 8, 6);
            vop2MMUPoll(mmu, bank + 4, 7U, 0);
        }
    }
    return vop2MMUsDisabled();
}

uint64_t PIEGfxController::observeVOP2(PIEGfxScanoutBatch *batch)
{
    if (!fVOP2Ready || !fVOP2Mapping || !vop2MMUsDisabled()) return 0;
    void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
    uint64_t safe = batch && batch->count ? UINT64_MAX >> (64U - batch->count) : UINT64_MAX;
    if ((vop2Read(context, PIE_VOP2_CFG_DONE) & 7U) || !vop2GuardsUnchanged()) return 0;
    for (uint32_t w = 0; w < 6; w++) {
        uint32_t base = w < 2 ? 0x1000U + w * 0x200U : 0x1800U + (w - 2) * 0x200U;
        bool cluster = w < 2;
        uint32_t global = cluster ? vop2Read(context, base + 0x100) : vop2Read(context, base + 4);
        if (cluster && (global & 2U)) return 0;
        for (uint32_t r = 0; r < (cluster ? 2U : 4U); r++) {
            uint32_t offset = base + (cluster ? r * 0x80U : PIE_VOP2_REGION(r));
            uint32_t control = vop2Read(context, offset);
            if (!(control & 1U)) continue;
            if (cluster) return 0;
            uint32_t format = (control >> 1) & 31U;
            if (format > 2U) return 0;
            uint32_t addressOffset = cluster ? 0x10U : 4U;
            uint32_t pitchOffset = cluster ? 0x18U : 12U;
            uint32_t dimensionsOffset = cluster ? 0x20U : 16U;
            uint64_t bus = vop2Read(context, offset + addressOffset);
            uint32_t pitchWord = vop2Read(context, offset + pitchOffset);
            uint32_t dimensions = vop2Read(context, offset + dimensionsOffset);
            uint64_t pitch = (pitchWord & 0xffffU) * 4U;
            uint32_t width = (dimensions & 0x1fffU) + 1U;
            uint32_t height = ((dimensions >> 16) & 0x1fffU) + 1U;
            uint32_t cpp = format == 0 ? 4U : format == 1 ? 3U : 2U;
            if (pitch < (uint64_t)width * cpp) return 0;
            if (!cluster && (global & (1U << 31))) {
                if (bus < pitch * (height - 1U)) return 0;
                bus -= pitch * (height - 1U);
            }
            uint64_t length = pitch * height;
            if (!length || bus + length > (1ULL << 32)) return 0;
            if (batch && batch->observation) {
                if (!batch->observation->record(bus, length)) return 0;
            } else if (batch) {
                for (uint32_t i = 0; i < batch->count; i++)
                    if (memoryOverlaps(batch->objects[i], bus, length)) safe &= ~(1ULL << i);
            }
            if (vop2Read(context, offset) != control || vop2Read(context, offset + addressOffset) != bus +
                ((!cluster && (global & (1U << 31))) ? pitch * (height - 1U) : 0) ||
                vop2Read(context, offset + pitchOffset) != pitchWord ||
                vop2Read(context, offset + dimensionsOffset) != dimensions) return 0;
        }
        if (vop2Read(context, base + (cluster ? 0x100U : 4U)) != global) return 0;
    }
    return vop2GuardsUnchanged() && vop2MMUsDisabled() ? safe : 0;
}

bool
PIEGfxController::vop2WindowsDisabled(void) const
{
	if (fVOP2Mapping == NULL || !fVOP2Mapping->getVirtualAddress()) return false;
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	for (uint32_t w = 0; w < 6; w++) {
		bool cluster = w < 2;
		uint32_t base = cluster ? 0x1000U + w * 0x200U : 0x1800U + (w - 2) * 0x200U;
		if (cluster && (vop2Read(context, base + 0x100) & 1U) != 0) {
			return false;
		}
		for (uint32_t r = 0; r < (cluster ? 2U : 4U); r++) {
			uint32_t offset = base + (cluster ? r * 0x80U : PIE_VOP2_REGION(r));
			if ((vop2Read(context, offset) & 1U) != 0) {
				return false;
			}
		}
	}
	return true;
}

bool
PIEGfxController::vop2Idle(void) const
{
	if (!fVOP2Ready || fVOP2Mapping == NULL || !vop2MMUsDisabled() || !vop2GuardsUnchanged()) return false;
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	if ((vop2Read(context, PIE_VOP2_CFG_DONE) & 7U) != 0) return false;
	for (uint32_t vp = 0; vp < 3; vp++)
		if ((vop2Read(context, PIE_VOP2_VP(vp)) & (1U << 31)) == 0) return false;
	if (!vop2WindowsDisabled()) return false;
	void *mmu = (void *)(uintptr_t)fVOP2MMUMapping->getVirtualAddress();
	for (uint32_t index = 0; index < 2; index++) {
		uint32_t status = vop2Read(mmu, 4U + index * 0x100U);
		if ((status & 7U) != 0 || ((fBootMode.flags & kPIEGfxBootModeNoIOMMU) == 0 && (status & 0x18U) != 0x18U)) {
			return false;
		}
	}
	return true;
}

bool
PIEGfxController::vop2ClientInterrupt(void) const
{
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	bool pending = __c11_atomic_load(&fInterrupts[fBootMode.interruptIndex].pending, __ATOMIC_ACQUIRE);
	for (uint32_t vp = 0; vp < 3; vp++) {
		uint32_t mask = __c11_atomic_load(&fVOP2ClientIRQs[vp], __ATOMIC_ACQUIRE);
		if (pending) mask &= PIE_VOP2_FS;
		if ((vop2Read(context, PIE_VOP2_INTR_RAW(vp)) & mask) != 0) {
			return true;
		}
	}
	return false;
}

void
PIEGfxController::vop2UpdateInterrupts(void)
{
	Interrupt &line = fInterrupts[fBootMode.interruptIndex];
	bool armed = __c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE) &&
	    !__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE);
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	for (uint32_t vp = 0; vp < 3; vp++) {
		uint32_t mask = __c11_atomic_load(&fVOP2ClientIRQs[vp], __ATOMIC_ACQUIRE);
		fVOP2KernelIRQs[vp] = PIE_VOP2_FS | (armed ? mask : 0);
		vop2Write(context, PIE_VOP2_INTR_EN(vp), (PIE_BOOT_VOP2_INTR_EN1_MASK << 16) | fVOP2KernelIRQs[vp]);
	}
}

uint32_t
PIEGfxController::vop2ClientRead(IOMemoryMap *mapping, uint32_t offset, uint32_t value) const
{
	if (mapping != fVOP2Mapping || !__c11_atomic_load(&fVOP2Waiting, __ATOMIC_ACQUIRE)) return value;
	for (uint32_t vp = 0; vp < 3; vp++)
		if (offset == PIE_VOP2_INTR_EN(vp))
			return (value & ~PIE_BOOT_VOP2_INTR_EN1_MASK) |
			    __c11_atomic_load(&fVOP2ClientIRQs[vp], __ATOMIC_ACQUIRE);
	return value;
}

bool
PIEGfxController::vop2ClientWrite(IOMemoryMap *mapping, uint32_t offset, uint32_t value)
{
	if (mapping != fVOP2Mapping || !__c11_atomic_load(&fVOP2Waiting, __ATOMIC_ACQUIRE)) return false;
	void *context = (void *)(uintptr_t)mapping->getVirtualAddress();
	for (uint32_t vp = 0; vp < 3; vp++) {
		if (offset == PIE_VOP2_INTR_EN(vp)) {
			uint32_t mask = (value >> 16) & PIE_BOOT_VOP2_INTR_EN1_MASK;
			uint32_t saved = __c11_atomic_load(&fVOP2ClientIRQs[vp], __ATOMIC_RELAXED);
			__c11_atomic_store(&fVOP2ClientIRQs[vp], (saved & ~mask) | (value & mask), __ATOMIC_RELEASE);
			__c11_atomic_fetch_or(&fVOP2ClientChanged[vp], mask, __ATOMIC_RELAXED);
			uint32_t other = (value >> 16) & ~PIE_BOOT_VOP2_INTR_EN1_MASK;
			if (other) vop2Write(context, offset, (other << 16) | (value & other));
			vop2UpdateInterrupts();
			return true;
		}
		if (offset == PIE_VOP2_INTR_CLR(vp)) {
			if ((value & ((PIE_VOP2_FS << 16) | PIE_VOP2_FS)) == ((PIE_VOP2_FS << 16) | PIE_VOP2_FS))
				vop2FrameInterrupt(true);
			vop2Write(context, offset, value);
			return true;
		}
	}
	return false;
}

void
PIEGfxController::vop2FrameInterrupt(bool registersHeld)
{
	if (!fVOP2Waiting || fVOP2Mapping == NULL) {
		return;
	}
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	Interrupt &line = fInterrupts[fBootMode.interruptIndex];
	bool pending = __c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE);
	bool configPending = (vop2Read(context, PIE_VOP2_CFG_DONE) & 7U) != 0;
	bool frame = false;
	for (uint32_t vp = 0; vp < 3; vp++) {
		if ((vop2Read(context, PIE_VOP2_INTR_STATUS(vp)) & PIE_VOP2_FS) != 0) {
			vop2Write(context, PIE_VOP2_INTR_CLR(vp), (PIE_VOP2_FS << 16) | PIE_VOP2_FS);
			if (!configPending && fVOP2Frames[vp] < 2) {
				fVOP2Frames[vp]++;
			}
			frame = true;
		}
		if (pending) {
			fVOP2KernelIRQs[vp] = PIE_VOP2_FS;
			vop2Write(context, PIE_VOP2_INTR_EN(vp), (0x2fdU << 16) | PIE_VOP2_FS);
		}
	}
	if (frame) {
		if (!registersHeld) IOLockLock(fRegisterLock);
		if (configPending) {
			for (uint32_t vp = 0; vp < 3; vp++) fVOP2Frames[vp] = 0;
			fVOP2Safe = UINT64_MAX;
			if (fVOP2Batch && fVOP2Batch->observation) fVOP2Batch->observation->count = 0;
			fVOP2ConfigFrames++;
		} else {
			fVOP2Safe &= observeVOP2(fVOP2Batch);
			fVOP2ConfigFrames = 0;
		}
		if (!registersHeld) IOLockUnlock(fRegisterLock);
		fInterruptGate->commandWakeup(&fVOP2Waiting, false);
	}
	IOFilterInterruptEventSource *source = __c11_atomic_load(
	    &line.source, __ATOMIC_ACQUIRE);
	if (source != NULL) {
		source->enable();
	}
}

bool
PIEGfxController::waitVOP2(PIEGfxScanoutBatch *batch, uint64_t *safe, bool quick)
{
	if (!fVOP2Ready || safe == NULL || !piegfxVOPowerReady()) {
		return false;
	}
	return interruptGated(^IOReturn {
		Interrupt &line = fInterrupts[fBootMode.interruptIndex];
		IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
		if (source == NULL || fVOP2Waiting) {
			return kIOReturnNotReady;
		}
		source->disable();
		void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
		bool clientPending = false;
		uint32_t sampledFrames = 0;
		for (uint32_t vp = 0; vp < 3; vp++) {
			uint32_t status = vop2Read(context, PIE_VOP2_INTR_STATUS(vp));
			if (status != 0) {
				clientPending = true;
			}
			if ((status & PIE_VOP2_FS) != 0) {
				sampledFrames |= 1U << vp;
			}
		}
		if (clientPending && __c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE) &&
		    (!__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE) || sampledFrames != 0) &&
		    interruptFilter(this, source)) {
			line.ready = true;
			postInterrupts();
		}
		fVOP2Active = 0;
		for (uint32_t vp = 0; vp < 3; vp++) {
			if ((vop2Read(context, PIE_VOP2_VP(vp)) & (1U << 31)) == 0) {
				fVOP2Active |= 1U << vp;
			}
		}
		if (fVOP2Active == 0) {
			IOLockLock(fRegisterLock);
			bool idle = vop2Idle();
			uint64_t observed = idle ? observeVOP2(batch) : 0;
			idle = idle && vop2Idle();
			IOLockUnlock(fRegisterLock);
			if (__c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE) &&
			    !__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE)) {
				source->enable();
			}
			*safe = idle ? observed : 0;
			return idle ? kIOReturnSuccess : kIOReturnNotReady;
		}
		const uint32_t mask = 0x2fdU;
		fVOP2Safe = UINT64_MAX;
		fVOP2Batch = batch;
		fVOP2ConfigFrames = 0;
		bool clientEnabled = __c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE);
		bool clientArmed = clientEnabled &&
		    !__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE);
		for (uint32_t vp = 0; vp < 3; vp++) {
			fVOP2Frames[vp] = 0;
			uint32_t saved = vop2Read(context, PIE_VOP2_INTR_EN(vp)) & mask;
			__c11_atomic_store(&fVOP2ClientIRQs[vp], saved, __ATOMIC_RELEASE);
			__c11_atomic_store(&fVOP2ClientChanged[vp], 0, __ATOMIC_RELAXED);
			if (!clientEnabled || (saved & PIE_VOP2_FS) == 0 || (sampledFrames & (1U << vp)) != 0) {
				vop2Write(context, PIE_VOP2_INTR_CLR(vp), (PIE_VOP2_FS << 16) | PIE_VOP2_FS);
			}
			fVOP2KernelIRQs[vp] = PIE_VOP2_FS | (clientArmed ? saved : 0);
			vop2Write(context, PIE_VOP2_INTR_EN(vp), (mask << 16) | fVOP2KernelIRQs[vp]);
		}
		__c11_atomic_store(&fVOP2Waiting, true, __ATOMIC_RELEASE);
		source->enable();
		uint64_t interval;
		clock_interval_to_absolutetime_interval(250, kMillisecondScale, &interval);
		uint64_t deadline = mach_absolute_time() + interval;
		bool complete = false;
		while (fVOP2Active != 0 && !complete) {
			if (mach_absolute_time() >= deadline || (quick && fVOP2ConfigFrames >= 2)) {
				break;
			}
			fInterruptGate->commandSleep(&fVOP2Waiting, deadline, THREAD_UNINT);
			complete = true;
			for (uint32_t vp = 0; vp < 3; vp++) {
				bool active = (vop2Read(context, PIE_VOP2_VP(vp)) & (1U << 31)) == 0;
				if (active != bool(fVOP2Active & (1U << vp))) {
					fVOP2Safe = 0;
					complete = false;
					break;
				}
				if (active && fVOP2Frames[vp] < 2) {
					complete = false;
				}
			}
		}
		__c11_atomic_store(&fVOP2Waiting, false, __ATOMIC_RELEASE);
		fVOP2Batch = NULL;
		source->disable();
		bool keepFrames = batch != NULL && __c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE);
		for (uint32_t vp = 0; vp < 3; vp++) {
			uint32_t hardware = vop2Read(context, PIE_VOP2_INTR_EN(vp)) & mask;
			uint32_t changed = __c11_atomic_load(&fVOP2ClientChanged[vp], __ATOMIC_ACQUIRE);
			uint32_t direct = (hardware ^ fVOP2KernelIRQs[vp]) & ~changed;
			uint32_t target = (__c11_atomic_load(&fVOP2ClientIRQs[vp], __ATOMIC_ACQUIRE) & ~direct) | (hardware & direct);
			if (keepFrames && vp == fVOP2Boot.port && ((changed | direct) & PIE_VOP2_FS) == 0) {
				target |= hardware & PIE_VOP2_FS;
			}
			uint32_t update = (target ^ hardware) & mask;
			if (update != 0) {
				vop2Write(context, PIE_VOP2_INTR_EN(vp), (update << 16) | target);
			}
		}
		if (__c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE) &&
		    !__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE)) {
			source->enable();
		}
		*safe = complete ? fVOP2Safe : 0;
		return complete ? kIOReturnSuccess : kIOReturnTimeout;
	}) == kIOReturnSuccess;
}

uint64_t PIEGfxController::retireVOP2Batch(PIEGfxScanoutBatch *batch)
{
    if (!batch || !batch->count || batch->count > kPIEGfxMaxReleaseMemoryBatch) return 0;
    uint64_t safe = 0;
    bool quick = fActiveMethod == kPIEGfxRetainedRetryMethod;
    auto *observation = batch->observation;
    if (!observation) return waitVOP2(batch, &safe, quick) ? safe : 0;
    uint64_t all = UINT64_MAX >> (64U - batch->count);
    if (!observation->attempted) {
        observation->attempted = true;
        observation->valid = waitVOP2(batch, &safe, quick) && safe == all;
    }
    return unreferencedBuffers(batch);
}

bool
PIEGfxController::restoreVOP2(bool wait)
{
	if (!fVOP2Ready || !fBootRecoveryValid || fVOP2Mapping == NULL || fBootFramebufferMapping == NULL) {
		if (wait) IOLog("PIEGfx: VOP2 restore missing resources\n");
		return false;
	}
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	if (wait && (!pie_vop2_image_valid(&fBootDisplay, &fVOP2Boot, &fVOP2Storage) ||
	    !piegfxVOPowerReady() || !fVOP2MMUMapping ||
	    (vop2Read(context, PIE_VOP2_VP(fVOP2Boot.port)) & (1U << 31)) != 0)) {
		IOLog("PIEGfx: VOP2 restore preflight failed\n");
		return false;
	}
	pie_vop2_io io = {context, vop2Read, vop2Write};
	if (wait) {
		bool paging = !vop2MMUsDisabled();
		pie_vop2_restore_step(&io, &fVOP2Boot, PIE_VOP2_STEP_DISABLE, NULL);
		vop2Write(context, PIE_VOP2_CFG_DONE, (PIE_VOP2_DONE << 16) | PIE_VOP2_DONE);
		uint64_t safe = 0;
		if (paging) {
			if (!waitVOP2(NULL, &safe) || !vop2WindowsDisabled() || !vop2GuardsUnchanged() || !vop2DisableMMUs()) {
				IOLog("PIEGfx: VOP2 restore display MMU disable failed\n");
				return false;
			}
			safe = 0;
		}
		if (!waitVOP2(NULL, &safe) || safe != UINT64_MAX || !vop2WindowsDisabled() || !vop2MMUsDisabled()) {
			IOLog("PIEGfx: VOP2 restore disable failed safe=%llx cfg=%08x\n",
			    (unsigned long long)safe, vop2Read(context, PIE_VOP2_CFG_DONE));
			return false;
		}
	}
	pie_vop2_restore(&io, &fVOP2Boot, wait ? &fVOP2BootPort : NULL);
	if (!wait) {
		if (fVOP2MMUMapping && !vop2MMUsDisabled()) {
			for (uint32_t i = 0; i < 5000 && (vop2Read(context, PIE_VOP2_CFG_DONE) & 7U) != 0; i++) IODelay(10);
			if ((vop2Read(context, PIE_VOP2_CFG_DONE) & 7U) == 0 && vop2GuardsUnchanged()) vop2DisableMMUs();
		}
		return true;
	}
	uint64_t safe = 0;
	if (!waitVOP2(NULL, &safe) || safe != UINT64_MAX) {
		IOLog("PIEGfx: VOP2 restore latch failed safe=%llx cfg=%08x\n",
		    (unsigned long long)safe, vop2Read(context, PIE_VOP2_CFG_DONE));
		return false;
	}
	uint32_t got = 0, want = 0;
	const pie_vop2_restore_entry *failed = pie_vop2_restore_verify(&io, &fVOP2Boot, fVOP2BootPort, &got, &want);
	if (failed != NULL) {
		IOLog("PIEGfx: VOP2 restore reg=%x got=%08x want=%08x\n", failed->offset, got, want);
		return false;
	}
	return vop2MMUsDisabled() && (vop2Read(context, PIE_VOP2_VP(fVOP2Boot.port)) & (1U << 31)) == 0;
}

bool
PIEGfxController::vop2Restored(void)
{
	if (!fVOP2Ready || !fBootRecoveryValid || fVOP2Mapping == NULL) {
		return false;
	}
	void *context = (void *)(uintptr_t)fVOP2Mapping->getVirtualAddress();
	if (!pie_vop2_image_valid(&fBootDisplay, &fVOP2Boot, &fVOP2Storage) || !piegfxVOPowerReady() ||
	    !vop2MMUsDisabled() || (vop2Read(context, PIE_VOP2_VP(fVOP2Boot.port)) & (1U << 31)) != 0) {
		IOLog("PIEGfx: VOP2 recheck preflight failed\n");
		return false;
	}
	pie_vop2_io io = {context, vop2Read, vop2Write};
	pie_vop2_restore_step(&io, &fVOP2Boot, PIE_VOP2_STEP_LATE, NULL);
	uint64_t safe = 0;
	if (!waitVOP2(NULL, &safe) || safe != UINT64_MAX) {
		IOLog("PIEGfx: VOP2 recheck frame wait failed cfg=%08x\n", vop2Read(context, PIE_VOP2_CFG_DONE));
		return false;
	}
	uint32_t got = 0, want = 0;
	const pie_vop2_restore_entry *failed = pie_vop2_restore_verify(&io, &fVOP2Boot, fVOP2BootPort, &got, &want);
	if (failed != NULL) {
		IOLog("PIEGfx: VOP2 recheck reg=%x got=%08x want=%08x\n", failed->offset, got, want);
		return false;
	}
	return vop2MMUsDisabled() && (vop2Read(context, PIE_VOP2_VP(fVOP2Boot.port)) & (1U << 31)) == 0;
}

bool
PIEGfxController::loadBootDisplay(void)
{
	fBootDisplayReady = false;
	fBootDisplay = {};
	fBootMode = {};
	const uint64_t required = PIE_DISPLAY_KNOWN_CONTROLLER | PIE_DISPLAY_KNOWN_PORT |
	    PIE_DISPLAY_KNOWN_CONNECTOR | PIE_DISPLAY_KNOWN_ACTIVE | PIE_DISPLAY_KNOWN_TIMING |
	    PIE_DISPLAY_KNOWN_CLOCK | PIE_DISPLAY_KNOWN_POLARITY | PIE_DISPLAY_KNOWN_FORMAT |
	    PIE_DISPLAY_KNOWN_FRAMEBUFFER | PIE_DISPLAY_CHECKED_REGISTERS;
	pie_boot_display_t selected = {};
	bool found = false, ended = false;
	uint32_t selectedOrdinal = 0;
	for (uint32_t ordinal = 0; ordinal <= PIE_BOOT_DISPLAY_MAX_OUTPUTS; ordinal++) {
		pie_boot_display_t output = {};
		output.version = PIE_BOOT_DISPLAY_VERSION;
		output.size = sizeof(output);
		int error = pie_boot_display_get(ordinal, &output);
		if (error == ENOENT) {
			ended = true;
			break;
		}
		if (error != 0 || output.version != PIE_BOOT_DISPLAY_VERSION || output.size != sizeof(output) ||
		    output.generation == 0 || output.reserved != 0) {
			return false;
		}
		bool dsi = (output.known & PIE_DISPLAY_KNOWN_CONNECTOR) != 0 && output.connector == PIE_DISPLAY_CONNECTOR_DSI;
		bool consolePort = (output.known & PIE_DISPLAY_KNOWN_CONTROLLER) != 0 &&
		    (output.known & PIE_DISPLAY_KNOWN_PORT) != 0 && output.controller == PIE_DISPLAY_CONTROLLER_VOP2 &&
		    output.controller_index == 0 && output.port == 1;
		if (!dsi && !consolePort) {
			continue;
		}
		if (found || (output.known & required) != required ||
		    output.controller != PIE_DISPLAY_CONTROLLER_VOP2 || output.controller_index != 0 || output.port != 1 ||
		    output.connector != PIE_DISPLAY_CONNECTOR_DSI ||
		    ((output.known & PIE_DISPLAY_KNOWN_PANEL) != 0 && (output.panel_type != PIE_DISPLAY_PANEL_FIXED ||
		    memchr(output.panel, 0, sizeof(output.panel)) == NULL || output.panel[0] == 0))) {
			return false;
		}
		if ((output.known & PIE_DISPLAY_KNOWN_PANEL) == 0) {
			output.panel_type = PIE_DISPLAY_PANEL_UNKNOWN;
			bzero(output.panel, sizeof(output.panel));
		}
		selected = output;
		selectedOrdinal = ordinal;
		found = true;
	}
	if (!found || !ended) {
		return false;
	}
	uint32_t depth = selected.pixel_format == PIE_DISPLAY_FORMAT_XRGB8888 ? 32U :
	    selected.pixel_format == PIE_DISPLAY_FORMAT_RGB565 ? 16U : 0;
	const pie_display_axis_t &h = selected.horizontal, &v = selected.vertical;
	uint64_t horizontal = (uint64_t)h.active + h.front_porch + h.sync + h.back_porch;
	uint64_t vertical = (uint64_t)v.active + v.front_porch + v.sync + v.back_porch;
	uint64_t length = (uint64_t)selected.stride * v.active;
	uint64_t physical = 0, retained = 0, bus = 0;
	if (depth == 0 || h.active == 0 || h.active > 4096 || v.active == 0 || v.active > 4096 ||
	    h.sync == 0 || v.sync == 0 || horizontal > 8191 || vertical > 8191 ||
	    selected.pixel_clock_hz == 0 || selected.stride < (uint64_t)h.active * (depth / 8) ||
	    selected.stride > 0x3fffcU || (selected.stride & 3U) != 0 || length == 0 ||
	    selected.framebuffer_length < length || selected.framebuffer_bus > UINT32_MAX ||
	    length - 1 > UINT32_MAX - selected.framebuffer_bus ||
	    (selected.hsync_polarity != PIE_DISPLAY_SYNC_POSITIVE && selected.hsync_polarity != PIE_DISPLAY_SYNC_NEGATIVE) ||
	    (selected.vsync_polarity != PIE_DISPLAY_SYNC_POSITIVE && selected.vsync_polarity != PIE_DISPLAY_SYNC_NEGATIVE) ||
	    !fHaveBootVideo || !framebufferRange(fBootVideo, &physical, &retained) ||
	    !framebufferBus(physical, retained, &bus) || bus != selected.framebuffer_bus || retained < length ||
	    fBootVideo.v_width != h.active || fBootVideo.v_height != v.active ||
	    fBootVideo.v_rowBytes != selected.stride || fBootVideo.v_depth != depth) {
		return false;
	}
	fBootDisplay = selected;
	fBootDisplayOrdinal = selectedOrdinal;
	fBootMode.version = kPIEGfxABIVersion;
	fBootMode.size = sizeof(fBootMode);
	fBootMode.pixelClockHz = selected.pixel_clock_hz;
	fBootMode.regionIndex = fBootMode.interruptIndex = UINT32_MAX;
	fBootMode.flags = kPIEGfxBootModeNoIOMMU | kPIEGfxBootModeCheckedTiming;
	fBootMode.width = h.active;
	fBootMode.height = v.active;
	fBootMode.stride = selected.stride;
	fBootMode.format = depth;
	fBootMode.generation = selected.generation;
	fBootMode.horizontal = {h.active, h.front_porch, h.sync, h.back_porch};
	fBootMode.vertical = {v.active, v.front_porch, v.sync, v.back_porch};
	fBootMode.port = selected.port;
	fBootMode.connector = kPIEGfxBootConnectorDSI;
	fBootMode.hsyncPolarity = selected.hsync_polarity;
	fBootMode.vsyncPolarity = selected.vsync_polarity;
	memcpy(fBootMode.panel, selected.panel, sizeof(fBootMode.panel));
	fBootDisplayReady = true;
	return true;
}

IOReturn
PIEGfxController::loadBootRecovery(void)
{
	fBootRecoveryValid = false;
	fVOP2Boot = {};
	fVOP2Storage = {};
	if (!fBootDisplayReady) {
		return kIOReturnNotReady;
	}
	pie_boot_display_recovery_t image = {};
	image.version = PIE_BOOT_DISPLAY_RECOVERY_VERSION;
	image.size = sizeof(image);
	if (pie_boot_display_recovery_get(fBootDisplayOrdinal, &image) != 0) {
		return kIOReturnNotReady;
	}
	uint64_t physical = 0, length = 0, bus = 0;
	if (!framebufferRange(fBootVideo, &physical, &length) || !framebufferBus(physical, length, &bus)) {
		return kIOReturnNotReady;
	}
	pie_vop2_storage storage = {bus, length, (uint32_t)fBootVideo.v_width, (uint32_t)fBootVideo.v_height,
	    (uint32_t)fBootVideo.v_rowBytes, (uint32_t)fBootVideo.v_depth};
	if (!pie_vop2_image_valid(&fBootDisplay, &image, &storage)) {
		return kIOReturnNotReady;
	}
	fVOP2Boot = image;
	fVOP2Storage = storage;
	fBootRecoveryValid = true;
	return kIOReturnSuccess;
}

bool
PIEGfxController::startDisplayWake(void)
{
	__c11_atomic_store(&fDisplayWakeStopping, false, __ATOMIC_RELEASE);
	fDisplayWakeTimer = IOTimerEventSource::timerEventSource(this, displayWakeFired);
	if (fDisplayWakeTimer == NULL || fRetainedWorkLoop->addEventSource(fDisplayWakeTimer) != kIOReturnSuccess) {
		OSSafeReleaseNULL(fDisplayWakeTimer);
		return false;
	}
	fDisplayWakeAdded = true;
	setProperty("IOPlatformWakeAction", 200ULL, 32);
	return true;
}

void
PIEGfxController::stopDisplayWake(void)
{
	__c11_atomic_store(&fDisplayWakeStopping, true, __ATOMIC_RELEASE);
	if (fDisplayWakeAdded) {
		fDisplayWakeTimer->cancelTimeout();
		fRetainedWorkLoop->removeEventSource(fDisplayWakeTimer);
		fDisplayWakeAdded = false;
	}
}

IOReturn
PIEGfxController::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
	if (name != NULL && name->isEqualTo("IOPlatformSleepAction")) {
		if (fMedia != NULL) {
			fMedia->suspend();
		}
		return kIOReturnSuccess;
	}
	if (name != NULL && name->isEqualTo("IOPlatformWakeAction")) {
		if (fMedia != NULL) {
			fMedia->resume();
		}
		if (fDisplayWakeAdded && !__c11_atomic_load(&fDisplayWakeStopping, __ATOMIC_ACQUIRE)) {
			fDisplayWakeTimer->setTimeoutMS(1);
		}
		return kIOReturnSuccess;
	}
	return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

void
PIEGfxController::displayWakeFired(OSObject *owner, IOTimerEventSource *sender)
{
	(void)sender;
	PIEGfxController *self = OSDynamicCast(PIEGfxController, owner);
	if (self != NULL && !__c11_atomic_load(&self->fDisplayWakeStopping, __ATOMIC_ACQUIRE)) {
		self->displayResumePost();
	}
}

IOReturn
PIEGfxController::displayResumePost(void)
{
	uint64_t sequence = ++fDisplayResumeSequence;
	IOReturn result = interruptGated(^IOReturn {
		PIEGfxUserClient *client = fDisplayClient;
		if (client == NULL || !client->fRegistered || client->fNotificationsClosed) {
			return kIOReturnNoDevice;
		}
		if ((client->fExtensions & kPIEGfxExtensionDisplayResume) == 0) {
			return kIOReturnUnsupported;
		}
		PIEGfxEvent event = {};
		event.index = kPIEGfxEventDisplayResume;
		event.count = sequence;
		event.timestamp = mach_absolute_time();
		return client->post(&event) ? kIOReturnSuccess : kIOReturnBusy;
	});
	IOLog("PIEGfx: display resume sequence=%llu result=%#x\n", (unsigned long long)sequence, (uint32_t)result);
	return result;
}
