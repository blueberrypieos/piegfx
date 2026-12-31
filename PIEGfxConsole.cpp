/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <pie/console.h>
#include <pie/rpi.h>
#include <sys/errno.h>

#include "PIEGfxController.h"
#include "PIEGfxHVS.h"

_Atomic(PIEGfxController *) PIEGfxController::sConsoleController;

static void
consoleBarrier(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t
consoleRead(volatile const uint32_t *address)
{
	consoleBarrier();
	uint32_t value = *address;
	consoleBarrier();
	return value;
}

static IOReturn
snapshotBusy(PIEGfxScanoutFailure *failure, const char *reason, uint32_t channel,
    uint32_t head, const PIEGfxHVSListCapture *capture = NULL)
{
	if (failure != NULL) {
		failure->reason = reason;
		failure->source = "snapshot";
		failure->channel = channel;
		failure->head = head;
		failure->channelMask = failure->unstableMask = 1U << channel;
		if (capture != NULL) {
			failure->word = failure->captureWord = capture->word;
			failure->listCount = capture->count;
			failure->planeControl = capture->control;
			failure->firstControl = capture->firstControl;
			failure->capturedValue = capture->value;
			failure->rereadValue = capture->reread;
		}
	}
	return kIOReturnBusy;
}

bool
PIEGfxController::initializeConsole(void)
{
	PIEGfxController *expected = NULL;
	if (!__c11_atomic_compare_exchange_strong(&sConsoleController, &expected, this,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		IOLog("PIEGfx: console already owned\n");
		return false;
	}
	fConsoleClaimed = true;
	fBootMode.port = UINT32_MAX;
	fHaveBootVideo = PE_current_console(&fBootVideo) == 0 && fBootVideo.v_baseAddr != 0 &&
	    (fBootVideo.v_depth == 16 || fBootVideo.v_depth == 32) &&
	    fBootVideo.v_width != 0 && fBootVideo.v_height != 0;
	if (fHaveBootVideo) {
		fBootVideo.v_baseAddr = (fBootVideo.v_baseAddr & ~3UL) | 1UL;
	}
	const char *compatible = fSoC == kPIEGfxSoCBCM2711 ? "brcm,bcm2711-hvs" : "brcm,bcm2712-hvs";
	for (uint32_t i = 0; i < fRegionCount; i++) {
		const Region &region = fRegions[i];
		if (region.info.regIndex == 0 && strcmp(region.info.compatible, compatible) == 0) {
            fBootMode.regionIndex = i;
            fBootMode.interruptIndex = UINT32_MAX;
            for (uint32_t irq = 0; irq < fInterruptCount; irq++)
                if (fInterrupts[irq].node == fDisplayNode) { fBootMode.interruptIndex = irq; break; }
			fHVSMapping = region.mapping;
			fHVSMapping->retain();
			break;
		}
	}
	IOReturn result = captureDisplaySnapshot(&fBootSnapshot, true);
	if (result != kIOReturnSuccess) {
		bzero(&fBootSnapshot, sizeof(fBootSnapshot));
		IOLog("PIEGfx: boot display state unavailable: 0x%x\n", result);
	} else {
		IOLog("PIEGfx: saved boot display state, %u channels, %u words\n",
		    fBootSnapshot.channelCount, fBootSnapshot.wordCount);
	}
	return true;
}

IOReturn
PIEGfxUserClient::setConsoleMode(IOExternalMethodArguments *args, PIEGfxScanoutFailure *failure)
{
	if (fController->fSoC == kPIEGfxSoCRK3566 || fController->fSoC == kPIEGfxSoCH700 ||
	    fController->fSoC == kPIEGfxSoCMT8189) return kIOReturnUnsupported;
	if (args->structureInputDescriptor != NULL || args->structureOutputDescriptor != NULL ||
	    args->structureInput == NULL || args->structureOutput == NULL ||
	    args->structureInputSize != sizeof(PIEGfxConsoleModeRequest) ||
	    args->structureOutputSize != sizeof(PIEGfxConsoleMode)) {
		return kIOReturnBadArgument;
	}
	PIEGfxConsoleModeRequest request;
	memcpy(&request, args->structureInput, sizeof(request));
	if (request.reserved != 0 || request.width == 0 || request.height == 0 ||
	    (request.format != kPIEGfxConsoleXRGB8888 && request.format != kPIEGfxConsoleRGB565)) {
		return kIOReturnBadArgument;
	}
	uint64_t stride = ((uint64_t)request.width * (request.format / 8U) + 63U) & ~63ULL;
	if (stride > UINT32_MAX || request.height > kPIEGfxClientMemoryLimit / stride) {
		return kIOReturnBadArgument;
	}
	MemoryObject *object;
	IOReturn result;
	const PE_Video &current = fController->fConsoleVideo;
	if (fController->fConsoleBuffer != NULL && current.v_width == request.width &&
	    current.v_height == request.height && current.v_depth == request.format) {
		result = reuseConsoleBuffer(&object);
		if (result != kIOReturnSuccess) {
			return result;
		}
	} else {
		if (!fController->fHaveBootVideo) {
			return kIOReturnNotReady;
		}
		uint64_t generation = __c11_atomic_load(&fController->fConsoleGeneration, __ATOMIC_ACQUIRE);
		if (generation == UINT64_MAX) {
			return kIOReturnNoResources;
		}

		if (!fController->retireConsoleBuffer(false, failure)) {
			return kIOReturnBusy;
		}
		PIEGfxAllocateBufferRequest allocation = {};
		allocation.length = stride * request.height;
		allocation.target = fController->displayTarget();
		allocation.flags = kPIEGfxBufferContiguous | kPIEGfxBufferWriteCombined;
		result = createBuffer(&allocation, &object);
		if (result != kIOReturnSuccess) {
			if (result == kIOReturnBusy) {
				*failure = {};
				failure->reason = "allocation-prepare";
			}
			return result;
		}
		IOByteCount run = 0;
		uint64_t physical = object->backing->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
		if (physical == 0 || (physical & (kPIEGfxMappingPageSize - 1)) != 0 ||
		    run == 0 || physical > UINTPTR_MAX - object->info.length) {
			destroyMemory(object);
			return kIOReturnNotPermitted;
		}
		object->console = true;
		result = publishMemory(object);
		if (result != kIOReturnSuccess) {
			destroyMemory(object);
			return result;
		}
		PE_Video video = {};
		video.v_baseAddr = (unsigned long)physical | 1UL;
		video.v_width = request.width;
		video.v_height = request.height;
		video.v_rowBytes = (unsigned long)stride;
		video.v_depth = request.format;
		video.v_display = kPETextMode;
		video.v_length = (unsigned long)object->info.length;
		const PIEGfxController::ConsoleSnapshot *previous = __c11_atomic_exchange(
		    &fController->fConsoleSnapshot, NULL, __ATOMIC_ACQ_REL);
		const PIEGfxController::ConsoleSnapshot *panic = __c11_atomic_exchange(
		    &fController->fPanicSnapshot, NULL, __ATOMIC_ACQ_REL);
		bool visible = fController->fConsoleVisible;
		fController->fConsoleVisible = false;
		int error = pie_console_takeover(&video, true);
		if (error != 0) {
			__c11_atomic_store(&fController->fConsoleSnapshot, previous, __ATOMIC_RELEASE);
			__c11_atomic_store(&fController->fPanicSnapshot, panic, __ATOMIC_RELEASE);
			fController->fConsoleVisible = visible;
			releaseMemory(object);
			return error == ENOMEM ? kIOReturnNoMemory : kIOReturnBadArgument;
		}
		PIEGfxBuffer *old = fController->fConsoleBuffer;
		fController->fConsoleBuffer = object->buffer;
		object->buffer->retain();
		fController->fConsoleVideo = video;
		fController->fConsoleBusAddress = object->info.busAddress;
		__c11_atomic_store(&fController->fConsoleGeneration, generation + 1, __ATOMIC_RELEASE);
		fController->fConsoleAttached = true;
		fController->fDrawingWidth = request.width;
		fController->fDrawingHeight = request.height;
		fController->fRetargetReady = false;
		MemoryObject *oldObject = findMemory(fConsoleHandle);
		if (oldObject != NULL) {
			releaseMemory(oldObject);
		}
		fConsoleHandle = object->info.handle;
		OSSafeReleaseNULL(old);
	}
	PIEGfxConsoleMode output = {};
	output.version = kPIEGfxABIVersion;
	output.size = sizeof(output);
	output.width = request.width;
	output.height = request.height;
	output.stride = (uint32_t)stride;
	output.format = request.format;
	output.memory = object->info;
	memcpy(args->structureOutput, &output, sizeof(output));
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::reuseConsoleBuffer(MemoryObject **output)
{
	MemoryObject *existing = findMemory(fConsoleHandle);
	if (existing != NULL) {
		if (!existing->console || existing->buffer != fController->fConsoleBuffer) {
			return kIOReturnNotReady;
		}
		*output = existing;
		return kIOReturnSuccess;
	}
	uint64_t length = fController->fConsoleVideo.v_length;
	IOReturn result = checkMemoryLimit(length);
	if (result != kIOReturnSuccess) {
		return result;
	}
	IORegistryEntry *target = fController->targetNode(fController->displayTarget());
	if (target == NULL) {
		return kIOReturnNotFound;
	}
	MemoryObject *object = IONewZero(MemoryObject, 1);
	if (object == NULL) {
		return kIOReturnNoMemory;
	}
	object->buffer = fController->fConsoleBuffer;
	object->buffer->retain();
	object->backing = object->buffer->fMemory;
	if (object->backing != NULL) {
		object->backing->retain();
	}
	object->info.length = length;
    object->info.cachePolicy = kPIEGfxCacheWriteCombined;
	object->info.target = fController->displayTarget();
	object->console = true;
	result = collectSegments(object, target);
	if (result != kIOReturnSuccess || (object->info.flags & kPIEGfxMemoryContiguous) == 0 ||
	    object->info.busAddress != fController->fConsoleBusAddress) {
		destroyMemory(object);
		return result != kIOReturnSuccess ? result : kIOReturnNotPermitted;
	}
	result = publishMemory(object);
	if (result != kIOReturnSuccess) {
		destroyMemory(object);
		return result;
	}
	fConsoleHandle = object->info.handle;
	*output = object;
	return kIOReturnSuccess;
}

void
PIEGfxController::consoleHidden(void)
{
	fConsoleVisible = false;
	if (fConsoleBuffer != NULL && !prepareDisplayConsole(false)) {
		IOLog("PIEGfx: hidden console drawing attachment failed; recovery state retained\n");
	}
	if (pie_console_graphics()) {
		pie_console_set_graphics(false);
	}
}

void
PIEGfxController::invalidateRecovery(void)
{
	const ConsoleSnapshot *previous = __c11_atomic_exchange(&fConsoleSnapshot, NULL, __ATOMIC_ACQ_REL);
	if (__c11_atomic_load(&fPanicSnapshot, __ATOMIC_ACQUIRE) == previous) {
		__c11_atomic_store(&fPanicSnapshot, NULL, __ATOMIC_RELEASE);
	}
}

void
PIEGfxController::invalidateUnsafeRecovery(PIEGfxMemoryObject *objects)
{
	const ConsoleSnapshot *recovery = __c11_atomic_load(&fConsoleSnapshot, __ATOMIC_ACQUIRE);
	if (stateReferences(recovery, objects, false) || stateReferences(recovery, fRetainedMemory, false)) {
		invalidateRecovery();
	}
	const ConsoleSnapshot *panic = __c11_atomic_load(&fPanicSnapshot, __ATOMIC_ACQUIRE);
	if (stateReferences(panic, objects, false) || stateReferences(panic, fRetainedMemory, false)) {
		__c11_atomic_store(&fPanicSnapshot, NULL, __ATOMIC_RELEASE);
	}
}

IOReturn
PIEGfxController::captureConsoleSnapshot(ConsoleSnapshot *snapshot, PIEGfxScanoutFailure *failure)
{
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (!scanoutLayout(&layout, &listWords)) {
		return captureDisplaySnapshot(snapshot, false, failure);
	}
	uint32_t frames[kPIEGfxMaxConsoleChannels];
	PIEGfxHVSFrameWait wait;
	startFrameWait(layout, &wait, frames);
	uint32_t retries = 0;
	for (;;) {
		IOReturn result = captureDisplaySnapshot(snapshot, false, failure);
		if (result != kIOReturnBusy) {
			return result;
		}
		captureFailureState(failure);
		uint64_t now = mach_absolute_time();
		bool expired = piegfxHVSSnapshotRetryExpired(&wait, failure->unstableMask,
		    failure->currentFrames, now);
		failure->retries = retries;
		failure->elapsedTicks = now - wait.started;
		memcpy(failure->startFrames, frames, sizeof(frames));
		memcpy(failure->baselineFrames, frames, sizeof(frames));
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			failure->periodTicks[channel] = wait.channels[channel].period;
			failure->budgetTicks[channel] = piegfxHVSFrameBudget(&wait, channel);
			failure->baselineAgeTicks[channel] = now - wait.started;
		}
		if (expired) {
			failure->detail = failure->reason;
			failure->reason = "snapshot-timeout";
			return kIOReturnBusy;
		}
		retries++;
		IOSleep(1);
	}
}

IOReturn
PIEGfxController::consoleShown(IOExternalMethodArguments *args, PIEGfxScanoutFailure *failure)
{
	if (args->structureInputDescriptor != NULL || args->structureOutputDescriptor != NULL ||
	    args->structureInputSize != 0 || args->structureOutput == NULL ||
	    args->structureOutputSize != sizeof(PIEGfxConsoleSnapshotInfo)) {
		return kIOReturnBadArgument;
	}
	if (fConsoleBuffer == NULL) {
		IOLog("PIEGfx: ConsoleShown not verified: console buffer unavailable\n");
		return kIOReturnNotReady;
	}
	const ConsoleSnapshot *old = __c11_atomic_load(&fConsoleSnapshot, __ATOMIC_ACQUIRE);
	ConsoleSnapshot *snapshot = old == &fConsoleSnapshots[0] ? &fConsoleSnapshots[1] : &fConsoleSnapshots[0];
	IOReturn result = captureConsoleSnapshot(snapshot, failure);
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (!prepareDisplayConsole(false, snapshot)) {
		return kIOReturnNoMemory;
	}
	__c11_atomic_store(&fConsoleSnapshot, snapshot, __ATOMIC_RELEASE);
	__c11_atomic_store(&fPanicSnapshot, snapshot, __ATOMIC_RELEASE);
	fConsoleVisible = true;
	if (!fPanicRegistered) {
		pie_panic_display_register(panicDisplay);
		fPanicRegistered = true;
	}
	PIEGfxConsoleSnapshotInfo output = {};
	output.version = kPIEGfxABIVersion;
	output.size = sizeof(output);
	output.channelCount = snapshot->channelCount;
	output.wordCount = snapshot->wordCount;
	memcpy(args->structureOutput, &output, sizeof(output));
	return kIOReturnSuccess;
}

bool
PIEGfxController::bootFramebufferRange(uint64_t *physical, uint64_t *length) const
{
	return fHaveBootVideo && framebufferRange(fBootVideo, physical, length);
}

bool
PIEGfxController::framebufferRange(const PE_Video &video, uint64_t *physical, uint64_t *length) const
{
	if (fDisplayNode == NULL || video.v_baseAddr == 0 || video.v_width == 0 ||
	    video.v_width > UINT32_MAX || video.v_height == 0 ||
	    video.v_height > UINT32_MAX || video.v_rowBytes == 0 ||
	    (video.v_depth != 16 && video.v_depth != 32) ||
	    (video.v_offset != 0 && video.v_length == 0) ||
	    video.v_rowBytes < (uint64_t)video.v_width * (video.v_depth / 8U) ||
	    video.v_height > UINT64_MAX / video.v_rowBytes) {
		return false;
	}
	*length = (uint64_t)video.v_height * video.v_rowBytes;
	*physical = video.v_baseAddr & ~3ULL;
	if (video.v_offset > UINT64_MAX - *physical ||
	    *physical + video.v_offset > UINT64_MAX - *length ||
	    (video.v_length != 0 && (video.v_offset > video.v_length ||
	    *length > video.v_length - video.v_offset))) {
		return false;
	}
	*physical += video.v_offset;
	return true;
}

IOReturn
PIEGfxController::captureDisplaySnapshot(ConsoleSnapshot *snapshot, bool boot,
    PIEGfxScanoutFailure *failure)
{
	if (failure != NULL) {
		*failure = {};
	}
	const char *kind = boot ? "boot" : "console";
	uint64_t bootBase = 0, bootLength = 0;
	if (boot && !bootFramebufferRange(&bootBase, &bootLength)) {
		return kIOReturnNotReady;
	}
	if (fHVSMapping == NULL || fHVSMapping->getLength() <= kHVSListOffset) {
		IOLog("PIEGfx: %.8s state not verified: HVS mapping unavailable\n", kind);
		return kIOReturnNotReady;
	}
	volatile uint32_t *registers = (volatile uint32_t *)fHVSMapping->getVirtualAddress();
	bool gen6 = fSoC == kPIEGfxSoCBCM2712;
	uint32_t version = gen6 ? consoleRead(registers + kHVS6Version / sizeof(uint32_t)) : 0;
	PIEGfxHVSLayout layout;
	if (!piegfxHVSGetLayout(gen6, version, &layout)) {
		IOLog("PIEGfx: %.8s state not verified: unknown HVS revision 0x%x\n", kind, version);
		return kIOReturnNotReady;
	}
	uint32_t listWords = gen6 ? consoleRead(registers + kHVS6ListSize / sizeof(uint32_t)) : kHVS5ListWords;
	uint64_t available = (fHVSMapping->getLength() - kHVSListOffset) / sizeof(uint32_t);
	if (listWords == 0 || listWords > available) {
		return kIOReturnBadArgument;
	}
	bzero(snapshot, sizeof(*snapshot));
	snapshot->consoleGeneration = boot ? 0 : __c11_atomic_load(&fConsoleGeneration, __ATOMIC_ACQUIRE);
	snapshot->drawingWidth = (uint32_t)(boot ? fBootVideo.v_width : fConsoleVideo.v_width);
	snapshot->drawingHeight = (uint32_t)(boot ? fBootVideo.v_height : fConsoleVideo.v_height);
	uint32_t heads[kPIEGfxMaxConsoleChannels] = {};
	uint32_t controls[kPIEGfxMaxConsoleChannels] = {};
	PIEGfxHVSPlane observed = {};
	uint32_t observedChannel = 0;
	bool haveObserved = false;
	bool allBoot = true;
	bool allConsole = true;
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		volatile uint32_t *control = registers + (layout.controlBase + channel * layout.controlStride) / sizeof(uint32_t);
		if ((consoleRead(control) & kHVSChannelEnabled) == 0) {
			continue;
		}
		if (snapshot->channelCount == 0) {
			observedChannel = channel;
		}
		ConsoleChannel &saved = snapshot->channels[snapshot->channelCount];
		saved.channel = channel;
		saved.control = consoleRead(control);
		if ((saved.control & (kHVSChannelEnabled | kHVSChannelReset)) != kHVSChannelEnabled) {
			if (failure != NULL) {
				failure->capturedValue = kHVSChannelEnabled;
				failure->rereadValue = saved.control;
			}
			return snapshotBusy(failure, "channel-control", channel, 0);
		}
		controls[channel] = saved.control;
		saved.headRegister = registers + (layout.headBase + channel * layout.headStride) / sizeof(uint32_t);
		saved.head = consoleRead(saved.headRegister) & layout.headMask;
		heads[channel] = saved.head;
		uint32_t active = consoleRead(registers +
		    (layout.activeBase + channel * layout.activeStride) / sizeof(uint32_t)) & layout.headMask;
		if (active != saved.head) {
			if (failure != NULL) {
				failure->nextControl = saved.control;
				failure->nextActive = active;
				failure->nextPending = saved.head;
			}
			return snapshotBusy(failure, "pending-head", channel, saved.head);
		}
		if (saved.head >= listWords) {
			return kIOReturnBadArgument;
		}
		saved.list = registers + kHVSListOffset / sizeof(uint32_t) + saved.head;
		PIEGfxHVSListCapture capture;
		PIEGfxHVSListStatus status = captureList(&saved, listWords, &capture);
		if (status != kHVSListCaptured) {
			IOLog("PIEGfx: %.8s list capture failed channel=%u head=%u status=%u count=%u first=%08x control=%08x word=%u\n",
			    kind, channel, saved.head, (unsigned)status, capture.count, capture.firstControl, capture.control, capture.word);
			if (status == kHVSListChanged) {
				return snapshotBusy(failure, "unstable-list", channel, saved.head, &capture);
			}
			uint32_t step = (capture.control >> kHVSListStepShift) & kHVSListStepMask;
			bool tooLarge = status == kHVSListInvalidStep && step != 0 &&
			    step <= listWords - saved.head - capture.word;
			bool atLimit = status == kHVSListLimit && capture.count == kPIEGfxMaxConsoleWords;
			return atLimit || tooLarge ? kIOReturnNoSpace : kIOReturnBadArgument;
		}
		uint32_t planes = 0;
		bool channelConsole = false;
		for (uint32_t start = 0; start < saved.count && (saved.words[start] & kHVSListEnd) == 0;) {
			uint32_t step = (saved.words[start] >> kHVSListStepShift) & kHVSListStepMask;
			if (gen6 && (saved.words[start] & kHVSPlaneValid) == 0) {
				start += step;
				continue;
			}
			planes++;
			PIEGfxHVSPlane plane;
			if (piegfxHVSDecodePlane(saved.words + start, step, gen6, &plane)) {
				if (!haveObserved) {
					observed = plane;
					observedChannel = channel;
					haveObserved = true;
				}
				if (boot) {
					uint64_t physical = 0, last = 0;
					uint64_t length = (uint64_t)plane.stride * plane.height;
					bool inBoot = plane.console && piegfxHVSDecodeReference(saved.words + start, step, gen6, version, &plane) &&
					    plane.address <= UINT64_MAX - length &&
					    RPiCPUAddress(fDisplayNode, plane.address, &physical) &&
					    RPiCPUAddress(fDisplayNode, plane.address + length - 1, &last) &&
					    physical >= bootBase && physical - bootBase < bootLength &&
					    length <= bootLength - (physical - bootBase) && last == physical + length - 1;
					allBoot = allBoot && inBoot;
					if (inBoot && physical == bootBase && plane.width == fBootVideo.v_width &&
					    plane.height == fBootVideo.v_height && plane.stride == fBootVideo.v_rowBytes &&
					    plane.format == fBootVideo.v_depth) {
						snapshot->verified = true;
					}
				} else if (plane.console && plane.address == fConsoleBusAddress && plane.width == fConsoleVideo.v_width &&
				    plane.height == fConsoleVideo.v_height && plane.stride == fConsoleVideo.v_rowBytes &&
				    plane.format == fConsoleVideo.v_depth) {
					snapshot->verified = true;
					uint64_t contexts;
					channelConsole = piegfxHVSContextMask(saved.words + start, step, gen6, version, &contexts);
				}
			} else if (boot) {
				allBoot = false;
			}
			start += step;
		}
		allConsole = allConsole && channelConsole && planes == 1;
		snapshot->wordCount += saved.count;
		snapshot->channelCount++;
	}
	if (snapshot->channelCount == 0) {
		IOLog("PIEGfx: %.8s state not verified: no running HVS channel\n", kind);
		return kIOReturnNotReady;
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		PIEGfxHVSListCapture difference;
		const ConsoleChannel &saved = snapshot->channels[i];
		if (!consoleListMatches(saved, listWords, false, &difference)) {
			return snapshotBusy(failure, "list-programming-changed", saved.channel, saved.head, &difference);
		}
	}
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		uint32_t control = consoleRead(registers + (layout.controlBase + channel * layout.controlStride) / sizeof(uint32_t));
		uint32_t head = consoleRead(registers + (layout.headBase + channel * layout.headStride) / sizeof(uint32_t)) & layout.headMask;
		uint32_t active = consoleRead(registers + (layout.activeBase + channel * layout.activeStride) / sizeof(uint32_t)) & layout.headMask;
		if (!piegfxHVSSnapshotChannelMatches(control, active, head, controls[channel], heads[channel])) {
			if (failure != NULL) {
				failure->capturedValue = controls[channel];
				failure->rereadValue = control;
				failure->nextControl = control;
				failure->nextActive = active;
				failure->nextPending = head;
			}
			return snapshotBusy(failure, "channel-state-changed", channel, heads[channel]);
		}
	}
	if (boot && !allBoot) {
		snapshot->verified = false;
	}
	if (!boot && fSoC == kPIEGfxSoCBCM2711 && !allConsole) {
		snapshot->verified = false;
		IOLog("PIEGfx: console state not verified: every running channel needs one console plane\n");
	}
	if (!snapshot->verified) {
		if (haveObserved) {
			IOLog("PIEGfx: %.8s state not verified: channel %u head %u scans bus 0x%llx %ux%u stride %u depth %u\n",
			    kind, observedChannel, heads[observedChannel], (unsigned long long)observed.address,
			    observed.width, observed.height, observed.stride, observed.format);
			IOLog("PIEGfx: %.8s expected console bus 0x%llx %lux%lu\n", kind,
			    (unsigned long long)fConsoleBusAddress, (unsigned long)fConsoleVideo.v_width,
			    (unsigned long)fConsoleVideo.v_height);
		} else {
			IOLog("PIEGfx: %.8s state not verified: channel %u head %u has an unknown plane layout, control 0x%x\n",
			    kind, observedChannel, heads[observedChannel], snapshot->channels[0].words[0]);
		}
		return kIOReturnNotReady;
	}
	return kIOReturnSuccess;
}

void
PIEGfxController::restoreSnapshot(const ConsoleSnapshot *snapshot)
{
	consoleBarrier();
	for (uint32_t channel = 0; channel < snapshot->channelCount; channel++) {
		const ConsoleChannel &saved = snapshot->channels[channel];
		for (uint32_t i = 0; i < saved.count; i++) {
			saved.list[i] = saved.words[i];
		}
	}
	consoleBarrier();
	for (uint32_t channel = 0; channel < snapshot->channelCount; channel++) {
		const ConsoleChannel &saved = snapshot->channels[channel];
		*saved.headRegister = saved.head;
		consoleBarrier();
	}
}

void
PIEGfxController::panicDisplay(void)
{
	PIEGfxController *controller = __c11_atomic_load(&sConsoleController, __ATOMIC_ACQUIRE);
	if (controller != NULL) {
		if (controller->fVOP2Ready) { controller->restoreVOP2(false); return; }
		const ConsoleSnapshot *snapshot = __c11_atomic_load(&controller->fPanicSnapshot, __ATOMIC_ACQUIRE);
		if (snapshot != NULL && snapshot->verified && controller->snapshotStorageCurrent(snapshot)) {
			restoreSnapshot(snapshot);
		}
	}
}

bool
PIEGfxController::prepareDisplayConsole(bool boot, const ConsoleSnapshot *snapshot, bool forceCopy)
{
	if ((boot && !fHaveBootVideo) || (!boot && fConsoleBuffer == NULL) ||
	    (snapshot != NULL && (!snapshotStorageCurrent(snapshot) || boot != isBootDisplay(snapshot)))) {
		return false;
	}
	bool attachConsole = !boot;
	PE_Video video = boot ? fBootVideo : fConsoleVideo;
	if (snapshot != NULL && snapshot->drawingWidth != 0 && snapshot->drawingHeight != 0) {
		if (snapshot->drawingWidth > video.v_width || snapshot->drawingHeight > video.v_height) {
			return false;
		}
		video.v_width = snapshot->drawingWidth;
		video.v_height = snapshot->drawingHeight;
	}
	if (forceCopy || fConsoleAttached != attachConsole ||
	    fDrawingWidth != video.v_width || fDrawingHeight != video.v_height) {
		int error = pie_console_takeover(&video, true);
		if (error != 0) {
			IOLog("PIEGfx: %.8s console takeover failed: %d\n", boot ? "boot" : "retained", error);
			return false;
		}
		fConsoleAttached = attachConsole;
		fDrawingWidth = (uint32_t)video.v_width;
		fDrawingHeight = (uint32_t)video.v_height;
	}
	if (pie_console_graphics()) {
		pie_console_set_graphics(false);
	}
	consoleBarrier();
	if (snapshot != NULL && snapshot->verified && fPanicRegistered &&
	    (snapshot != &fRetargetSnapshot || fRetargetReady)) {
		__c11_atomic_store(&fPanicSnapshot, snapshot, __ATOMIC_RELEASE);
	}
	return true;
}

bool
PIEGfxController::restoreBootConsole(void)
{
	return prepareDisplayConsole(true);
}

void
PIEGfxController::restoreConsole(const ConsoleSnapshot *snapshot)
{
	bool boot = snapshot != NULL ? isBootDisplay(snapshot) : fConsoleBuffer == NULL;
	bool ready = prepareDisplayConsole(boot, snapshot);
	if (pie_console_graphics()) {
		pie_console_set_graphics(false);
	}
	fConsoleVisible = ready && !boot && snapshot != NULL && snapshot->channelCount != 0;
	if (ready && snapshot != NULL) {
		__c11_atomic_store(&fPanicSnapshot, snapshot, __ATOMIC_RELEASE);
		if (!boot && !fPanicRegistered) {
			pie_panic_display_register(panicDisplay);
			fPanicRegistered = true;
		}
	}
}

void
PIEGfxController::stopConsole(bool reclaim)
{
	if (!fConsoleClaimed) {
		return;
	}
	fConsoleVisible = false;
	if (fVOP2Ready) {
		if (fNativeHeld && !restoreVOP2(true)) {
			IOLog("PIEGfx: VOP2 restore failed at service stop; console may stay dark\n");
		}
		pie_panic_display_register(NULL);
		fPanicRegistered = false;
		__c11_atomic_store(&sConsoleController, NULL, __ATOMIC_RELEASE);
		fConsoleClaimed = false;
		return;
	}
	if (fNativeHeld) {
		const ConsoleSnapshot *boot = recoverDisplay(true, fRetainedMemory);
		if (reclaim) {
			retireRetainedMemory();
		}
		fConsoleScanoutRetained = !retireConsoleBuffer(true);
		if (!snapshotHolds(boot)) {
			boot = NULL;
		}
		if (!prepareDisplayConsole(true, boot)) {
			IOLog("PIEGfx: boot drawing takeover failed at service stop\n");
		}
		if (pie_console_graphics()) {
			pie_console_set_graphics(false);
		}
	}
	if (fPanicRegistered) {
		pie_panic_display_register(NULL);
		fPanicRegistered = false;
	}
	invalidateRecovery();
	__c11_atomic_store(&fPanicSnapshot, NULL, __ATOMIC_RELEASE);
	fRetargetReady = false;
	__c11_atomic_store(&sConsoleController, NULL, __ATOMIC_RELEASE);
	fConsoleClaimed = false;
	OSSafeReleaseNULL(fHVSMapping);
}
