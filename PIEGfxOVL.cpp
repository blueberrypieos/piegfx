/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include "PIEGfxController.h"
#include "include/PIEBootFramebuffer.h"

static const uint32_t sOVLTiming[kPIEGfxOVLGuards] = {
	PIE_OVL_DVO_EN, PIE_OVL_DVO_SIZE, PIE_OVL_DVO_H0, PIE_OVL_DVO_H1, PIE_OVL_DVO_V0, PIE_OVL_DVO_V1,
};

static uint64_t
ovlInterval(uint64_t nanoseconds)
{
	uint64_t interval = 0;
	nanoseconds_to_absolutetime(nanoseconds, &interval);
	return interval;
}

static uint32_t
ovlLoad(IOMemoryMap *map, uint32_t offset)
{
	volatile uint32_t *reg = (volatile uint32_t *)(uintptr_t)(map->getVirtualAddress() + offset);
	__asm__ volatile("dsb sy" ::: "memory");
	uint32_t value = *reg;
	__asm__ volatile("dsb sy" ::: "memory");
	return value;
}

static void
ovlStore(IOMemoryMap *map, uint32_t offset, uint32_t value)
{
	volatile uint32_t *reg = (volatile uint32_t *)(uintptr_t)(map->getVirtualAddress() + offset);
	__asm__ volatile("dsb sy" ::: "memory");
	*reg = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

uint32_t
PIEGfxController::ovlLine(void) const
{
	return ovlLoad(fOVLMap, PIE_OVL_SCAN) >> 16 & 0x1fffU;
}

void
PIEGfxController::ovlReadWords(uint32_t *words) const
{
	for (unsigned i = 0; i < PIE_OVL_WORDS; i++) {
		words[i] = ovlLoad(fOVLMap, pie_ovl_register(i));
	}
}

bool
PIEGfxController::ovlProfileMatches(void) const
{
	const PIEGfxDisplayAxis &h = fBootMode.horizontal, &v = fBootMode.vertical;
	for (unsigned i = 0; i < kPIEGfxOVLGuards; i++) {
		if (ovlLoad(fOVLTimingMap, sOVLTiming[i]) != fOVLGuards[i]) {
			return false;
		}
	}
	return (ovlLoad(fOVLMap, PIE_OVL_EN) & 1U) != 0 &&
	    ovlLoad(fOVLMap, PIE_OVL_ROI_SIZE) == (v.active << 16 | h.active);
}

void
PIEGfxController::ovlReadTiming(void)
{
	uint32_t h0 = ovlLoad(fOVLTimingMap, PIE_OVL_DVO_H0), h1 = ovlLoad(fOVLTimingMap, PIE_OVL_DVO_H1);
	uint32_t v0 = ovlLoad(fOVLTimingMap, PIE_OVL_DVO_V0), v1 = ovlLoad(fOVLTimingMap, PIE_OVL_DVO_V1);
	PIEGfxDisplayAxis &h = fBootMode.horizontal, &v = fBootMode.vertical;
	h.active = (h1 >> 16) * 4U;
	h.frontPorch = (h0 & 0xffffU) * 4U;
	h.sync = (h0 >> 16) * 4U;
	h.backPorch = (h1 & 0xffffU) * 4U - h.sync;
	v.active = v1 >> 16;
	v.frontPorch = v0 & 0xffffU;
	v.sync = v0 >> 16;
	v.backPorch = (v1 & 0xffffU) - v.sync;
}

bool
PIEGfxController::captureOVL(void)
{
	fBootMode = {};
	fBootMode.regionIndex = fBootMode.interruptIndex = UINT32_MAX;
	if (fDisplayNode == NULL) {
		IOLog("PIEGfx: OVL has no device-tree node\n");
		return false;
	}
	for (uint32_t i = 0; i < fRegionCount; i++) {
		Region &region = fRegions[i];
		if (strncmp(region.info.compatible, "mediatek,mt8189-disp-ovl", sizeof(region.info.compatible)) != 0) {
			continue;
		}
		if (fBootMode.regionIndex != UINT32_MAX || region.info.physicalBase != PIE_OVL_BASE ||
		    region.info.length != PIE_OVL_LENGTH || region.mapping != NULL) {
			IOLog("PIEGfx: OVL has an unexpected resource\n");
			return false;
		}
		fBootMode.regionIndex = region.info.index;
	}
	for (uint32_t i = 0; i < fInterruptCount; i++) {
		if (fInterrupts[i].node == fDisplayNode) {
			if (fBootMode.interruptIndex != UINT32_MAX) {
				IOLog("PIEGfx: OVL interrupt is ambiguous\n");
				return false;
			}
			fBootMode.interruptIndex = i;
		}
	}
	if (fBootMode.regionIndex == UINT32_MAX || fBootMode.interruptIndex == UINT32_MAX || fOVLMap == NULL ||
	    fOVLMap->getPhysicalAddress() != PIE_OVL_BASE || fOVLMap->getLength() < PIE_OVL_LENGTH ||
	    fOVLMap->getVirtualAddress() == 0 || (fOVLMap->getVirtualAddress() & 3U) != 0) {
		IOLog("PIEGfx: OVL registers or interrupt unavailable\n");
		return false;
	}
	IODeviceMemory *timing = IODeviceMemory::withRange(PIE_OVL_DVO_BASE, PIE_OVL_DVO_LENGTH);
	fOVLTimingMap = timing != NULL ? timing->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(timing);
	if (fOVLTimingMap == NULL || fOVLTimingMap->getPhysicalAddress() != PIE_OVL_DVO_BASE ||
	    fOVLTimingMap->getVirtualAddress() == 0 || (fOVLTimingMap->getVirtualAddress() & 3U) != 0 ||
	    fOVLTimingMap->getLength() < PIE_OVL_DVO_LENGTH) {
		IOLog("PIEGfx: OVL panel timing unavailable\n");
		return false;
	}
	PE_Video video = {};
	uint64_t physical = 0, length = 0;
	if (PE_current_console(&video) != 0 || video.v_depth != 32 || video.v_rowBytes != kPIEGfxOVLWidth * 4U) {
		IOLog("PIEGfx: OVL has no boot console\n");
		return false;
	}
	video.v_baseAddr = (video.v_baseAddr & ~3UL) | 1UL;
	for (unsigned i = 0; i < kPIEGfxOVLGuards; i++) {
		fOVLGuards[i] = ovlLoad(fOVLTimingMap, sOVLTiming[i]);
	}
	ovlReadTiming();
	fBootMode.version = kPIEGfxABIVersion;
	fBootMode.size = sizeof(fBootMode);
	fBootMode.pixelClockHz = kPIEGfxOVLPixelClockHz;
	fBootMode.flags = kPIEGfxBootModeNoIOMMU | kPIEGfxBootModeCheckedTiming;
	fBootMode.width = (uint32_t)video.v_width;
	fBootMode.height = (uint32_t)video.v_height;
	fBootMode.stride = (uint32_t)video.v_rowBytes;
	fBootMode.format = kPIEGfxConsoleXRGB8888;
	fBootMode.generation = 1;
	fBootMode.connector = kPIEGfxBootConnectorEDP;
	if (!PIEGfxOVLBootModeQualified(&fBootMode)) {
		IOLog("PIEGfx: OVL unsupported boot mode %ux%u stride=%u\n",
		    fBootMode.width, fBootMode.height, fBootMode.stride);
		return false;
	}
	uint64_t bus;
	if (!framebufferRange(video, &physical, &length) || !framebufferBus(physical, length, &bus) ||
	    bus != physical || !pie_ovl_admitted(physical, length)) {
		IOLog("PIEGfx: OVL boot framebuffer outside the unit's reach\n");
		return false;
	}
	ovlReadWords(fOVLImage);
	const uint32_t *console = &fOVLImage[pie_ovl_word(0, 0)];
	uint32_t enabled = ovlLoad(fOVLMap, PIE_OVL_INTEN);
	if (!ovlProfileMatches() || fOVLImage[PIE_OVL_SOURCES] != 1U || enabled != 0 ||
	    console[PIE_OVL_CON] != PIE_OVL_CON_XRGB || console[PIE_OVL_SIZE] != (fBootMode.height << 16 | fBootMode.width) ||
	    console[PIE_OVL_OFFSET] != 0 || console[PIE_OVL_PITCH] != fBootMode.stride || console[PIE_OVL_CLIP] != 0 ||
	    (console[PIE_OVL_CTRL] & 1U) == 0 || console[PIE_OVL_ADDR] != (uint32_t)physical) {
		IOLog("PIEGfx: OVL isn't showing only the boot console: sources=%#x interrupts=%#x con=%#x size=%#x pitch=%#x "
		    "ctrl=%#x bus=%#x expected=%#llx\n", fOVLImage[PIE_OVL_SOURCES], enabled, console[PIE_OVL_CON],
		    console[PIE_OVL_SIZE], console[PIE_OVL_PITCH], console[PIE_OVL_CTRL], console[PIE_OVL_ADDR],
		    (unsigned long long)physical);
		return false;
	}
	memcpy(fOVLShadow, fOVLImage, sizeof(fOVLShadow));
	fBootVideo = video;
	fHaveBootVideo = true;
	fBootDisplayReady = true;
	return true;
}

bool
PIEGfxController::initializeOVL(void)
{
	fOVLLock = IOSimpleLockAlloc();
	if (fOVLLock == NULL || !captureOVL()) {
		return false;
	}
	Interrupt &line = fInterrupts[fBootMode.interruptIndex];
	fOVLSource = IOFilterInterruptEventSource::filterInterruptEventSource(this, ovlAction, ovlFilter,
	    line.node, (int)line.info.interruptIndex);
	if (fOVLSource == NULL || fInterruptWorkLoop->addEventSource(fOVLSource) != kIOReturnSuccess) {
		OSSafeReleaseNULL(fOVLSource);
		fHaveBootVideo = fBootDisplayReady = false;
		IOLog("PIEGfx: OVL interrupt unavailable\n");
		return false;
	}
	fOVLSourceAdded = true;
	fOVLSource->disable();
	line.internal = true;
	fOVLReady = true;
	IOLog("PIEGfx: OVL %ux%u boot console captured region=%u interrupt=%u\n", fBootMode.width, fBootMode.height,
	    fBootMode.regionIndex, fBootMode.interruptIndex);
	return true;
}

bool
PIEGfxController::ovlObserveLocked(uint64_t now, bool signal)
{
	if ((ovlLoad(fOVLMap, PIE_OVL_INTSTA) & PIE_OVL_INT_START) == 0) {
		return false;
	}
	ovlStore(fOVLMap, PIE_OVL_INTSTA, ~PIE_OVL_INT_START);
	pie_ovl_track_frame(&fOVLTrack);
	fOVLFrameTime = now;
	fOVLSpuriousRun = 0;
	if ((ovlLoad(fOVLTimingMap, PIE_OVL_DVO_INTSTA) & PIE_OVL_DVO_UNDERFLOW) != 0) {
		ovlStore(fOVLTimingMap, PIE_OVL_DVO_INTSTA, ~PIE_OVL_DVO_UNDERFLOW);
		fOVLUnderflows++;
	}
	Interrupt &line = fInterrupts[fBootMode.interruptIndex];
	bool event = false;
	if (__c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE)) {
		__c11_atomic_fetch_add(&line.count, 1, __ATOMIC_RELAXED);
		bool clear = false;
		if (__c11_atomic_compare_exchange_strong(&line.pending, &clear, true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			__c11_atomic_store(&line.timestamp, now, __ATOMIC_RELEASE);
			event = true;
		} else {
			__c11_atomic_fetch_add(&line.suppressed, 1, __ATOMIC_RELAXED);
		}
	}
	if (signal && event && fOVLSource != NULL) {
		fOVLSource->signalInterrupt();
	}
	return event;
}

bool
PIEGfxController::ovlFilter(OSObject *owner, IOFilterInterruptEventSource *source)
{
	PIEGfxController *self = (PIEGfxController *)owner;
	IOSimpleLockLock(self->fOVLLock);
	uint64_t frame = self->fOVLTrack.frame;
	uint32_t underflows = self->fOVLUnderflows;
	bool report = self->ovlObserveLocked(mach_absolute_time(), false);
	bool stop = false;
	if (self->fOVLTrack.frame == frame) {
		self->fOVLSpurious++;
		stop = ++self->fOVLSpuriousRun > 16;
		if (stop) {
			self->fOVLFault = true;
		}
	}
	report = report || stop || self->fOVLUnderflows != underflows;
	IOSimpleLockUnlock(self->fOVLLock);
	if (stop) {
		source->disable();
	}
	return report;
}

void
PIEGfxController::ovlAction(OSObject *owner, IOInterruptEventSource *, int)
{
	PIEGfxController *self = (PIEGfxController *)owner;
	Interrupt &line = self->fInterrupts[self->fBootMode.interruptIndex];
	if (__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE)) {
		line.ready = true;
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(self->fOVLLock);
	uint32_t underflows = self->fOVLUnderflows, spurious = self->fOVLSpuriousRun;
	IOSimpleLockUnlockEnableInterrupt(self->fOVLLock, state);
	uint64_t now = mach_absolute_time();
	if (underflows != self->fOVLUnderflowsLogged && now - self->fOVLUnderflowLogged >= ovlInterval(1000000000ULL)) {
		IOLog("PIEGfx: OVL panel underflow count=%u\n", underflows);
		self->fOVLUnderflowsLogged = underflows;
		self->fOVLUnderflowLogged = now;
	}
	if (spurious > 16) {
		IOLog("PIEGfx: OVL interrupt without a frame start, observer stopped\n");
	}
	self->postInterrupts();
}

void
PIEGfxController::ovlLatchFault(const char *reason)
{
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(fOVLLock);
	fOVLFault = true;
	IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
	IOLog("PIEGfx: OVL fault: %.80s\n", reason);
}

IOReturn
PIEGfxController::startOVL(void)
{
	fOVLRestored = false;
	if (!fOVLReady) {
		return kIOReturnNotReady;
	}
	uint32_t words[PIE_OVL_WORDS];
	ovlReadWords(words);
	if (fOVLOwned || fOVLFault || !ovlProfileMatches() || !pie_ovl_same(words, fOVLImage) ||
	    ovlLoad(fOVLMap, PIE_OVL_INTEN) != 0) {
		IOLog("PIEGfx: OVL open refused owned=%u fault=%u\n", (unsigned)fOVLOwned, (unsigned)fOVLFault);
		return kIOReturnNotReady;
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(fOVLLock);
	bzero(&fOVLTrack, sizeof(fOVLTrack));
	bzero(fOVLPlanes, sizeof(fOVLPlanes));
	memcpy(fOVLShadow, fOVLImage, sizeof(fOVLShadow));
	fOVLToken = 0;
	fOVLSpuriousRun = 0;
	ovlStore(fOVLMap, PIE_OVL_INTEN, 0);
	ovlStore(fOVLMap, PIE_OVL_INTSTA, 0);
	ovlStore(fOVLTimingMap, PIE_OVL_DVO_INTSTA, ~PIE_OVL_DVO_UNDERFLOW);
	IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
	fOVLSource->enable();
	state = IOSimpleLockLockDisableInterrupt(fOVLLock);
	ovlStore(fOVLMap, PIE_OVL_INTEN, PIE_OVL_INT_START);
	fOVLFrameTime = mach_absolute_time();
	fOVLObserving = true;
	IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
	uint64_t frames = 0;
	for (unsigned i = 0; i < 20 && frames < 2; i++) {
		IOSleep(5);
		state = IOSimpleLockLockDisableInterrupt(fOVLLock);
		frames = fOVLTrack.frame;
		IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
	}
	ovlReadWords(words);
	state = IOSimpleLockLockDisableInterrupt(fOVLLock);
	bool ready = frames >= 2 && !fOVLFault && ovlLoad(fOVLMap, PIE_OVL_INTEN) == PIE_OVL_INT_START &&
	    ovlProfileMatches() && pie_ovl_same(words, fOVLImage);
	if (ready) {
		fOVLOwnership++;
		fOVLOwned = true;
	}
	IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
	if (!ready) {
		stopOVLObserver();
		IOLog("PIEGfx: OVL boot scanout unconfirmed after %llu frames\n", (unsigned long long)frames);
		return kIOReturnNotReady;
	}
	IOLog("PIEGfx: OVL native ownership=%llu taken\n", (unsigned long long)fOVLOwnership);
	return kIOReturnSuccess;
}

void
PIEGfxController::stopOVLObserver(void)
{
	if (fOVLLock == NULL || fOVLMap == NULL || !fOVLObserving) {
		return;
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(fOVLLock);
	ovlStore(fOVLMap, PIE_OVL_INTEN, 0);
	ovlStore(fOVLMap, PIE_OVL_INTSTA, 0);
	fOVLObserving = false;
	IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
	if (fOVLSource != NULL) {
		fOVLSource->disable();
	}
}

void
PIEGfxController::stopOVL(void)
{
	if (fOVLReady && fOVLOwned) {
		IOLog("PIEGfx: OVL stop while owned, scanout state left in place\n");
	}
	stopOVLObserver();
	if (fOVLSource != NULL) {
		if (fOVLSourceAdded) {
			fInterruptWorkLoop->removeEventSource(fOVLSource);
			fOVLSourceAdded = false;
		}
		OSSafeReleaseNULL(fOVLSource);
	}
	fOVLReady = false;
}

void
PIEGfxController::freeOVL(void)
{
	stopOVL();
	if (fOVLLock != NULL) {
		IOSimpleLockFree(fOVLLock);
		fOVLLock = NULL;
	}
}

void
PIEGfxController::ovlState(PIEGfxOVLState *state)
{
	bzero(state, sizeof(*state));
	state->version = kPIEGfxOVLVersion;
	state->size = sizeof(*state);
	state->generation = fBootMode.generation;
	state->ownership = fOVLOwnership;
	state->frameNanoseconds = kPIEGfxOVLFrameNanoseconds;
	IOInterruptState saved = IOSimpleLockLockDisableInterrupt(fOVLLock);
	state->armed = fOVLTrack.armed;
	state->applied = state->retired = fOVLTrack.applied;
	state->frame = fOVLTrack.frame;
	state->frameTime = fOVLFrameTime;
	state->appliedFrame = fOVLTrack.appliedFrame;
	state->hudArmed = fOVLTrack.hudArmed;
	state->hudApplied = state->hudRetired = fOVLTrack.hudApplied;
	state->underflows = fOVLUnderflows;
	state->missedWindows = fOVLMissed;
	state->retiring = fOVLTrack.count;
	state->spurious = fOVLSpurious;
	bool observing = fOVLObserving;
	uint64_t last = fOVLFrameTime;
	state->flags = (fOVLOwned ? kPIEGfxOVLStateOwned : 0) | (fOVLTrack.armed != 0 ? kPIEGfxOVLStateArmed : 0) |
	    (fOVLFault ? kPIEGfxOVLStateFault : 0) | (fOVLRestored ? kPIEGfxOVLStateRestored : 0);
	IOSimpleLockUnlockEnableInterrupt(fOVLLock, saved);
	if (observing && mach_absolute_time() - last > ovlInterval(4ULL * kPIEGfxOVLFrameNanoseconds)) {
		state->flags |= kPIEGfxOVLStateObserverStalled;
	}
}

IOReturn
PIEGfxController::ovlWrite(const uint32_t *words, uint64_t token, uint32_t hud, const struct pie_ovl_span *spans)
{
	uint64_t deadline = mach_absolute_time() + ovlInterval(2ULL * kPIEGfxOVLFrameNanoseconds);
	for (;;) {
		uint32_t current[PIE_OVL_WORDS];
		ovlReadWords(current);
		if (!ovlProfileMatches() || !pie_ovl_same(current, fOVLShadow)) {
			ovlLatchFault("registers changed outside PIEGfx");
			return kIOReturnIOError;
		}
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fOVLLock);
		ovlObserveLocked(mach_absolute_time(), true);
		uint32_t before = ovlLine();
		bool fault = fOVLFault, open = pie_ovl_window(before);
		if (!fault && open) {
			if (!pie_ovl_track_write(&fOVLTrack, token, hud, spans, false)) {
				IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
				return kIOReturnBusy;
			}
			uint32_t reshaped = pie_ovl_reshaped(fOVLShadow, words);
			uint32_t kept = fOVLShadow[PIE_OVL_SOURCES] & words[PIE_OVL_SOURCES] & ~reshaped;
			if (kept != fOVLShadow[PIE_OVL_SOURCES]) {
				ovlStore(fOVLMap, PIE_OVL_SRC_CON, kept);
			}
			for (unsigned n = 0; n < PIE_OVL_LAYERS; n++) {
				if ((reshaped >> n & 1U) != 0) {
					fOVLShadow[pie_ovl_word(n, PIE_OVL_CTRL)] = 0;
					ovlStore(fOVLMap, pie_ovl_register(pie_ovl_word(n, PIE_OVL_CTRL)), 0);
				}
			}
			for (unsigned pass = 0; pass < 3; pass++) {
				for (unsigned i = 0; i < PIE_OVL_SOURCES; i++) {
					if (pie_ovl_pass(i, words[i]) == pass && ((words[i] ^ fOVLShadow[i]) & pie_ovl_mask(i)) != 0) {
						ovlStore(fOVLMap, pie_ovl_register(i), words[i] & pie_ovl_mask(i));
					}
				}
			}
			if (kept != words[PIE_OVL_SOURCES]) {
				ovlStore(fOVLMap, PIE_OVL_SRC_CON, words[PIE_OVL_SOURCES]);
			}
			uint32_t after = ovlLine();
			bool late = after < before || after >= kPIEGfxOVLHeight;
			fOVLTrack.late = late;
			fOVLMissed += late;
			bool report = late && fOVLMissed <= PIE_OVL_LATE_LOGGED;
			memcpy(fOVLShadow, words, sizeof(fOVLShadow));
			IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
			if (report || fTraceLogs) {
				IOLog("PIEGfx: OVL write token=%llu line=%u..%u%.5s\n", (unsigned long long)token, before, after,
				    late ? " late" : "");
			}
			return kIOReturnSuccess;
		}
		IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
		if (fault) {
			return kIOReturnIOError;
		}
		if (mach_absolute_time() >= deadline) {
			return kIOReturnBusy;
		}
		IOSleep(1);
	}
}

bool
PIEGfxController::ovlWaitApplied(void)
{
	uint64_t deadline = mach_absolute_time() + ovlInterval(250000000ULL);
	for (;;) {
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fOVLLock);
		bool done = fOVLTrack.armed == 0, fault = fOVLFault;
		IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
		if (done || fault || mach_absolute_time() >= deadline) {
			return done && !fault;
		}
		IOSleep(2);
	}
}

IOReturn
PIEGfxController::ovlResolve(PIEGfxUserClient *client, const PIEGfxOVLPlane *plane, struct pie_ovl_layer *layer,
    struct pie_ovl_span *span)
{
	bzero(layer, sizeof(*layer));
	bzero(span, sizeof(*span));
	if ((plane->flags & kPIEGfxOVLPlaneEnabled) == 0) {
		return kIOReturnSuccess;
	}
	PIEGfxMemoryObject *object = client->findMemory(plane->handle);
	if (object == NULL || object->info.target != kPIEGfxTargetOVL || object->quarantined) {
		return kIOReturnBadArgument;
	}
	if (object->segments == NULL || object->info.segmentCount != 1 ||
	    (object->info.flags & kPIEGfxMemoryContiguous) == 0) {
		return kIOReturnNotPermitted;
	}
	const PIEGfxSegment &segment = object->segments[0];
	uint64_t length = segment.length < object->info.length ? segment.length : object->info.length;
	if (!pie_ovl_plane_bus(plane, segment.busAddress, length, &span->start, &span->end)) {
		return kIOReturnBadArgument;
	}
	*layer = (struct pie_ovl_layer){ true, plane->format, plane->width, plane->height, plane->x, plane->y,
	    plane->pitch, span->start };
	return kIOReturnSuccess;
}

IOReturn
PIEGfxController::ovlSubmit(PIEGfxUserClient *client, const PIEGfxOVLPlan *request, PIEGfxOVLState *state)
{
	PIEGfxOVLPlan plan;
	memcpy(&plan, request, sizeof(plan));
	if (!fOVLReady) {
		return kIOReturnNotReady;
	}
	ovlState(state);
	if (client != fDisplayClient || !fOVLOwned || (client->fExtensions & kPIEGfxExtensionOVL) == 0) {
		return kIOReturnNotPermitted;
	}
	if ((state->flags & kPIEGfxOVLStateFault) != 0) {
		return kIOReturnIOError;
	}
	if (plan.generation != fBootMode.generation || plan.ownership != fOVLOwnership) {
		return (IOReturn)kPIEBootFramebufferStale;
	}
	bool hudOnly = (plan.flags & kPIEGfxOVLPlanHUDOnly) != 0;
	if (!pie_ovl_plan_check(&plan, fOVLToken) ||
	    (hudOnly && (fOVLPlanes[kPIEGfxOVLPlanePrimary].flags & kPIEGfxOVLPlaneEnabled) == 0)) {
		return kIOReturnBadArgument;
	}
	PIEGfxOVLPlane planes[PIE_OVL_LAYERS];
	struct pie_ovl_layer layers[PIE_OVL_LAYERS];
	struct pie_ovl_span spans[PIE_OVL_LAYERS];
	for (unsigned i = 0; i < PIE_OVL_LAYERS; i++) {
		planes[i] = hudOnly && i != kPIEGfxOVLPlaneHUD ? fOVLPlanes[i] : plan.planes[i];
		IOReturn result = ovlResolve(client, &planes[i], &layers[i], &spans[i]);
		if (result != kIOReturnSuccess) {
			return result;
		}
	}
	uint32_t words[PIE_OVL_WORDS];
	pie_ovl_encode(fOVLImage, fOVLShadow, layers, words);
	IOReturn result = ovlWrite(words, plan.token, plan.hudRevision, spans);
	if (result == kIOReturnSuccess) {
		fOVLToken = plan.token;
		memcpy(fOVLPlanes, planes, sizeof(fOVLPlanes));
	}
	ovlState(state);
	return result;
}

bool
PIEGfxController::restoreOVL(void)
{
	if (!fOVLReady || !fOVLOwned) {
		return fOVLRestored;
	}
	static const struct pie_ovl_span none[PIE_OVL_LAYERS] = {};
	uint32_t words[PIE_OVL_WORDS];
	memcpy(words, fOVLShadow, sizeof(words));
	memcpy(words, fOVLImage, sizeof(uint32_t) * PIE_OVL_LAYER_WORDS);
	words[PIE_OVL_SOURCES] = fOVLImage[PIE_OVL_SOURCES];
	bool ok = ovlWaitApplied();
	for (unsigned step = 0; ok && step < 2; step++) {
		if (fOVLToken != UINT64_MAX) {
			fOVLToken++;
		}
		IOReturn result = kIOReturnBusy;
		for (unsigned attempt = 0; result == kIOReturnBusy && attempt < 8; attempt++) {
			result = ovlWrite(step == 0 ? words : fOVLImage, fOVLToken, 0, none);
		}
		ok = result == kIOReturnSuccess && ovlWaitApplied();
	}
	ovlReadWords(words);
	if (!ok || !pie_ovl_same(words, fOVLImage) || !ovlProfileMatches()) {
		ovlLatchFault("console not restored, ownership and memory retained");
		return false;
	}
	stopOVLObserver();
	fOVLOwned = false;
	fOVLRestored = true;
	bzero(fOVLPlanes, sizeof(fOVLPlanes));
	IOLog("PIEGfx: OVL console scanout restored ownership=%llu\n", (unsigned long long)fOVLOwnership);
	return true;
}

bool
PIEGfxController::ovlRestored(void) const
{
	if (!fOVLReady || fOVLOwned || fOVLObserving || ovlLoad(fOVLMap, PIE_OVL_INTEN) != 0) {
		return false;
	}
	uint32_t words[PIE_OVL_WORDS];
	ovlReadWords(words);
	if (!pie_ovl_same(words, fOVLImage) || !ovlProfileMatches()) {
		return false;
	}
	if (fOVLRestored) {
		return !fOVLFault;
	}
	uint32_t previous = ovlLine();
	uint64_t last = mach_absolute_time(), deadline = last + ovlInterval(200000000ULL);
	unsigned ends = 0;
	for (uint64_t now = last; ends < 2 && now < deadline;) {
		IOSleep(1);
		now = mach_absolute_time();
		uint32_t line = ovlLine();
		if (line < previous || (line != previous && now - last >= ovlInterval(kPIEGfxOVLFrameNanoseconds))) {
			ends++;
		}
		previous = line;
		last = mach_absolute_time();
	}
	ovlReadWords(words);
	return ends == 2 && pie_ovl_same(words, fOVLImage) && ovlProfileMatches() && ovlLoad(fOVLMap, PIE_OVL_INTEN) == 0;
}

uint64_t
PIEGfxController::retireOVLBatch(PIEGfxScanoutBatch *batch)
{
	if (!fOVLReady) {
		return 0;
	}
	uint64_t all = UINT64_MAX >> (64U - batch->count);
	uint64_t safe = 0;
	for (unsigned attempt = 0; attempt < 4; attempt++) {
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fOVLLock);
		struct pie_ovl_track track = fOVLTrack;
		bool fault = fOVLFault;
		IOSimpleLockUnlockEnableInterrupt(fOVLLock, state);
		if (fault) {
			return 0;
		}
		uint32_t words[PIE_OVL_WORDS];
		ovlReadWords(words);
		if (!ovlProfileMatches() || !pie_ovl_same(words, fOVLShadow)) {
			ovlLatchFault("registers changed before retirement");
			return 0;
		}
		safe = all;
		for (uint32_t i = 0; i < batch->count; i++) {
			PIEGfxMemoryObject *object = batch->objects[i];
			bool busy = object->segments == NULL || object->info.segmentCount == 0;
			for (uint32_t s = 0; !busy && s < object->info.segmentCount; s++) {
				uint64_t start = object->segments[s].busAddress, first, last;
				if (object->segments[s].length == 0 || object->segments[s].length > UINT64_MAX - start) {
					return 0;
				}
				uint64_t end = start + object->segments[s].length;
				busy = pie_ovl_track_busy(&track, start, end);
				for (unsigned n = 0; n < PIE_OVL_LAYERS; n++) {
					busy = busy || (pie_ovl_layer_span(words, n, &first, &last) &&
					    pie_ovl_overlap(start, end, first, last));
				}
			}
			if (busy) {
				safe &= ~(1ULL << i);
			}
		}
		if (safe == all || track.count == 0) {
			return safe;
		}
		IOSleep(kPIEGfxOVLFrameNanoseconds / 1000000U + 1U);
	}
	return safe;
}
