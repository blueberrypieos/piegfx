/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <libkern/libkern.h>

#include "PIEGfxController.h"

static const uint32_t kScanoutTimeoutMS = 125;
static const uint32_t kScanoutMaximumMS = 1000;
static const uint32_t kSnapshotLooksMS = 250;
static const uint32_t kAllChannels = (1U << kPIEGfxMaxConsoleChannels) - 1;

static uint32_t
readScanoutWord(volatile const uint32_t *address)
{
	__asm__ volatile("dsb sy" ::: "memory");
	uint32_t value = *address;
	__asm__ volatile("dsb sy" ::: "memory");
	return value;
}

struct HVSListReader {
	volatile const uint32_t *words;
};

static uint32_t
readListWord(void *context, uint32_t word)
{
	HVSListReader *reader = (HVSListReader *)context;
	return readScanoutWord(reader->words + word);
}

static const char *
listStatusReason(PIEGfxHVSListStatus status)
{
	switch (status) {
	case kHVSListCaptured: return NULL;
	case kHVSListInvalidControl: return "list-control";
	case kHVSListInvalidStep: return "list-step";
	case kHVSListLimit: return "list-limit";
	case kHVSListChanged: return "unstable-list";
	}
	return "list-capture";
}

bool
PIEGfxController::hasClientMemory(PIEGfxMemoryObject *objects, bool single)
{
	for (PIEGfxMemoryObject *object = objects; object != NULL; object = single ? NULL : object->next) {
		if (!object->console) {
			return true;
		}
	}
	return false;
}

uint32_t
PIEGfxController::scanoutRead(uint32_t offset) const
{
	return readScanoutWord((volatile const uint32_t *)(fHVSMapping->getVirtualAddress() + offset));
}

void
PIEGfxController::scanoutWrite(uint32_t offset, uint32_t value)
{
	__asm__ volatile("dsb sy" ::: "memory");
	*(volatile uint32_t *)(fHVSMapping->getVirtualAddress() + offset) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

bool
PIEGfxController::scanoutLayout(PIEGfxHVSLayout *layout, uint32_t *listWords) const
{
	if (fHVSMapping == NULL || fHVSMapping->getLength() <= kHVSListOffset) {
		return false;
	}
	bool gen6 = fSoC == kPIEGfxSoCBCM2712;
	if (!piegfxHVSGetLayout(gen6, gen6 ? scanoutRead(kHVS6Version) : 0, layout)) {
		return false;
	}
	*listWords = gen6 ? scanoutRead(kHVS6ListSize) : kHVS5ListWords;
	return *listWords != 0 &&
	    *listWords <= (fHVSMapping->getLength() - kHVSListOffset) / sizeof(uint32_t);
}

uint32_t
PIEGfxController::scanoutFrame(const PIEGfxHVSLayout &layout, uint32_t channel) const
{
	return (scanoutRead(layout.frameOffset[channel]) >> layout.frameShift[channel]) & kHVSFrameMask;
}

void
PIEGfxController::startFrameWait(const PIEGfxHVSLayout &layout, PIEGfxHVSFrameWait *wait, uint32_t *frames) const
{
	uint64_t minimum, maximum;
	clock_interval_to_absolutetime_interval(kScanoutTimeoutMS, kMillisecondScale, &minimum);
	clock_interval_to_absolutetime_interval(kScanoutMaximumMS, kMillisecondScale, &maximum);
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		frames[channel] = scanoutFrame(layout, channel);
	}
	piegfxHVSStartFrameWait(wait, frames, mach_absolute_time(), minimum, maximum);
}

bool
PIEGfxController::scanoutIdle(const PIEGfxHVSLayout &layout, uint32_t channel) const
{
	uint32_t control = scanoutRead(layout.controlBase + channel * layout.controlStride);
	uint32_t status = scanoutRead(layout.statusBase + channel * layout.statusStride);
	return piegfxHVSIdleStatus(&layout, control, status);
}

void
PIEGfxController::stopScanoutChannel(const PIEGfxHVSLayout &layout, uint32_t channel)
{
	uint32_t offset = layout.controlBase + channel * layout.controlStride;
	if (fSoC == kPIEGfxSoCBCM2711) {
		scanoutWrite(offset, kHVSChannelReset);
		scanoutWrite(offset, 0);
	} else {
		uint32_t control = scanoutRead(offset);
		scanoutWrite(offset, control | kHVSChannelReset);
		scanoutWrite(offset, control & ~(uint32_t)(kHVSChannelEnabled | kHVSChannelReset));
	}
}

void
PIEGfxController::captureFailureState(PIEGfxScanoutFailure *failure) const
{
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (failure == NULL || !scanoutLayout(&layout, &listWords)) {
		return;
	}
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		failure->controls[channel] = scanoutRead(layout.controlBase + channel * layout.controlStride);
		failure->active[channel] = scanoutRead(layout.activeBase + channel * layout.activeStride) & layout.headMask;
		failure->pending[channel] = scanoutRead(layout.headBase + channel * layout.headStride) & layout.headMask;
		failure->currentFrames[channel] = scanoutFrame(layout, channel);
	}
}

void
PIEGfxController::logBusy(uint32_t selector, uint32_t handle, const PIEGfxScanoutFailure &f) const
{
	const char *operation = selector == kPIEGfxFreeBuffer ? "FreeBuffer" :
	    selector == kPIEGfxReleaseSurface ? "ReleaseSurface" :
	    selector == kPIEGfxConsoleShown ? "ConsoleShown" : "SetConsoleMode";
	if (f.source != NULL && strcmp(f.source, "gpu") == 0 && f.reason != NULL && strncmp(f.reason, "mali", 4) == 0) {
		IOLog("PIEGfx: %.16s Busy handle=%u reason=%.24s\n", operation, handle, f.reason);
		return;
	}
	if (f.source != NULL && strcmp(f.source, "gpu") == 0) {
		IOLog("PIEGfx: %.16s Busy handle=%u reason=%.24s detail=%.24s V3D-bus=0x%llx\n", operation, handle,
		    f.reason != NULL ? f.reason : "v3d-state", f.detail != NULL ? f.detail : "-",
		    (unsigned long long)f.planeBus);
		return;
	}
	IOLog("PIEGfx: %.16s Busy handle=%u reason=%.32s detail=%.32s source=%.24s\n",
	    operation, handle, f.reason != NULL ? f.reason : "backend", f.detail != NULL ? f.detail : "-",
	    f.source != NULL ? f.source : "-");
	IOLog("PIEGfx: Busy handle=%u mask=0x%x unstable=0x%x channel=%u head=%u word=%u/%u retries=%u\n",
	    handle, f.channelMask, f.unstableMask, f.channel, f.head, f.word, f.listCount, f.retries);
	IOLog("PIEGfx: Busy handle=%u decode=%u plane=0x%08x prefix=%08x/%08x/%08x/%08x/%08x\n",
	    handle, f.decodeFailed ? 1U : 0U, f.planeControl,
	    f.rawPosition, f.rawDimensions, f.rawPointer[0], f.rawPointer[1], f.rawPitch);
	IOLog("PIEGfx: Busy handle=%u capture-first=%08x word=%u value=%08x reread=%08x\n",
	    handle, f.firstControl, f.captureWord, f.capturedValue, f.rereadValue);
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		IOLog("PIEGfx: Busy handle=%u channel=%u ctl=%08x active=%u pending=%u frames=%u/%u/%u\n",
		    handle, channel, f.controls[channel], f.active[channel], f.pending[channel],
		    f.startFrames[channel], f.baselineFrames[channel], f.currentFrames[channel]);
		uint64_t periodNS, budgetNS, elapsedNS, baselineAgeNS;
		absolutetime_to_nanoseconds(f.periodTicks[channel], &periodNS);
		absolutetime_to_nanoseconds(f.budgetTicks[channel], &budgetNS);
		absolutetime_to_nanoseconds(f.elapsedTicks, &elapsedNS);
		absolutetime_to_nanoseconds(f.baselineAgeTicks[channel], &baselineAgeNS);
		IOLog("PIEGfx: Busy handle=%u channel=%u period-us=%llu budget-us=%llu elapsed-us=%llu baseline-age-us=%llu cap-ms=%u\n",
		    handle, channel, (unsigned long long)(periodNS / 1000),
		    (unsigned long long)(budgetNS / 1000), (unsigned long long)(elapsedNS / 1000),
		    (unsigned long long)(baselineAgeNS / 1000), kScanoutMaximumMS);
	}
	IOLog("PIEGfx: Busy handle=%u next=%08x/%u/%u\n",
	    handle, f.nextControl, f.nextActive, f.nextPending);
	IOLog("PIEGfx: Busy handle=%u plane-bus=0x%llx+0x%llx plane-cpu=0x%llx\n", handle,
	    (unsigned long long)f.planeBus, (unsigned long long)f.planeLength, (unsigned long long)f.planePhysical);
	IOLog("PIEGfx: Busy handle=%u object-bus=0x%llx+0x%llx object-cpu=0x%llx+0x%llx range=%u target=%u\n", handle,
	    (unsigned long long)f.objectBus, (unsigned long long)f.objectBusLength,
	    (unsigned long long)f.objectPhysical, (unsigned long long)f.objectPhysicalLength, f.range, f.objectTarget);
}

bool
PIEGfxController::listReferences(const uint32_t *words, uint32_t count,
    PIEGfxMemoryObject *objects, bool single, PIEGfxScanoutFailure *failure,
    PIEGfxScanoutBatch::Observation *observation) const
{
	describeMemory(objects, failure);
	bool gen6 = fSoC == kPIEGfxSoCBCM2712;
	uint32_t version = gen6 ? scanoutRead(kHVS6Version) : 0;
	for (uint32_t index = 0; index < count;) {
		uint32_t control = words[index];
		if ((control & kHVSListEnd) != 0) {
			return false;
		}
		uint32_t step;
		PIEGfxHVSListStatus status = piegfxHVSRecordStep(control, gen6, count - index, &step);
		if (status != kHVSListCaptured) {
			if (failure != NULL) {
				failure->reason = listStatusReason(status);
				failure->word = index;
				failure->listCount = count;
				failure->planeControl = control;
			}
			return true;
		}
		if (gen6 && (control & kHVSPlaneValid) == 0) {
			index += step;
			continue;
		}
		if (failure != NULL) {
			uint32_t available = step;
			uint32_t pointer = (control & kHVSPlaneUnity) != 0 ? 5U : 6U;
			failure->word = index;
			failure->listCount = count;
			failure->planeControl = control;
			failure->rawPosition = available > 1 ? words[index + 1] : 0;
			failure->rawDimensions = available > pointer - 2 ? words[index + pointer - 2] : 0;
			failure->rawPointer[0] = available > pointer ? words[index + pointer] : 0;
			failure->rawPointer[1] = available > pointer + 1 ? words[index + pointer + 1] : 0;
			failure->rawPitch = available > pointer + 2 ? words[index + pointer + 2] : 0;
			failure->planeBus = 0;
			failure->planeLength = 0;
			failure->planePhysical = 0;
		}
        PIEGfxHVSPlane plane;
        uint64_t contexts;
        if (!piegfxHVSDecodeReference(words + index, step, gen6, version, &plane) ||
            !piegfxHVSContextMask(words + index, step, gen6, version, &contexts)) {
			if (failure != NULL) {
				failure->reason = "plane-decode";
				failure->decodeFailed = true;
			}
			return true;
		}
		for (uint32_t i = 0; i < plane.spanCount; i++) {
			const PIEGfxHVSSpan &span = plane.spans[i];
			uint64_t length = (uint64_t)span.stride * span.rows;
			if (failure != NULL) {
				failure->planeBus = span.address;
				failure->planeLength = length;
			}
			if (span.address > UINT64_MAX - length) {
				if (failure != NULL) {
					failure->reason = "plane-range-overflow";
				}
				return true;
			}
			if (observation != NULL && !observation->record(span.address, length, true)) {
				return true;
			}
			for (PIEGfxMemoryObject *object = objects; object != NULL; object = single ? NULL : object->next) {
				if (!object->console && memoryOverlaps(object, span.address, length, failure)) {
					return true;
				}
			}
		}
		index += step;
	}
	if (failure != NULL) {
		failure->reason = "missing-end";
	}
	return true;
}

bool
PIEGfxController::liveListReferences(uint32_t head, uint32_t listWords,
    PIEGfxMemoryObject *objects, bool single, bool *unstable, PIEGfxScanoutFailure *failure,
    PIEGfxScanoutBatch *batch, uint64_t *batchReferences) const
{
	if (batch != NULL) {
		*batchReferences = UINT64_MAX;
	}
	if (head >= listWords) {
		if (failure != NULL) {
			failure->reason = "head-range";
		}
		return true;
	}
	bool gen6 = fSoC == kPIEGfxSoCBCM2712;
	uint32_t version = gen6 ? scanoutRead(kHVS6Version) : 0;
	uint32_t capacity = listWords - head;
	if (!gen6 && capacity > kPIEGfxMaxConsoleWords) {
		capacity = kPIEGfxMaxConsoleWords;
	}
	uint32_t local[256];
	bool allocated = capacity > sizeof(local) / sizeof(local[0]);
	uint32_t *words = allocated ? IONew(uint32_t, capacity) : local;
	if (words == NULL) {
		if (failure != NULL) {
			failure->reason = "list-storage";
		}
		return true;
	}
	HVSListReader reader = {
		(volatile const uint32_t *)(fHVSMapping->getVirtualAddress() + kHVSListOffset) + head
	};
	PIEGfxHVSListCapture capture;
	PIEGfxHVSListStatus status = piegfxHVSCaptureList(readListWord, &reader, gen6,
	    version, capacity, words, &capture);
	if (failure != NULL) {
		failure->firstControl = capture.firstControl;
		failure->captureWord = capture.word;
		failure->capturedValue = capture.value;
		failure->rereadValue = capture.reread;
	}
	bool references = true;
	if (status != kHVSListCaptured) {
		*unstable = status == kHVSListChanged;
		if (failure != NULL) {
			failure->reason = listStatusReason(status);
			failure->detail = status == kHVSListChanged ? listStatusReason(capture.initialStatus) : NULL;
			failure->word = capture.word;
			failure->planeControl = capture.control;
			failure->listCount = capture.count;
		}
	} else {
		if (batch == NULL) {
			references = listReferences(words, capture.count, objects, single, failure);
		} else if (batch->observation != NULL) {
			references = listReferences(words, capture.count, NULL, true, NULL, batch->observation);
			*batchReferences = references ? UINT64_MAX : 0;
		} else {
			*batchReferences = 0;
			for (uint32_t i = 0; i < batch->count; i++) {
				if (listReferences(words, capture.count, batch->objects[i], true)) {
					*batchReferences |= 1ULL << i;
				}
			}
			references = *batchReferences != 0;
		}
		PIEGfxHVSListCapture difference;
		if (!piegfxHVSListMatches(readListWord, &reader, gen6, version, words, capture.count, false, &difference)) {
			*unstable = true;
			references = true;
			if (batch != NULL) {
				*batchReferences = UINT64_MAX;
			}
			if (failure != NULL) {
				failure->reason = "unstable-list";
				failure->detail = "post-range-check";
				failure->captureWord = difference.word;
				failure->capturedValue = difference.value;
				failure->rereadValue = difference.reread;
			}
		}
	}
	if (allocated) {
		IODelete(words, uint32_t, capacity);
	}
	return references;
}

PIEGfxHVSListStatus
PIEGfxController::captureList(ConsoleChannel *channel, uint32_t listWords, PIEGfxHVSListCapture *capture) const
{
	uint32_t capacity = channel->head < listWords ? listWords - channel->head : 0;
	if (capacity > kPIEGfxMaxConsoleWords) {
		capacity = kPIEGfxMaxConsoleWords;
	}
	HVSListReader reader = {
		(volatile const uint32_t *)(fHVSMapping->getVirtualAddress() + kHVSListOffset) +
		    (capacity != 0 ? channel->head : 0)
	};
	bool gen6 = fSoC == kPIEGfxSoCBCM2712;
	PIEGfxHVSListStatus status = piegfxHVSCaptureList(readListWord, &reader, gen6,
	    gen6 ? scanoutRead(kHVS6Version) : 0, capacity, channel->words, capture);
	channel->count = capture->count;
	return status;
}

bool
PIEGfxController::snapshotReferences(PIEGfxMemoryObject *objects, bool single,
    PIEGfxScanoutFailure *failure) const
{
	if (failure != NULL) {
		*failure = {};
	}
	describeMemory(objects, failure);
	if (stateReferences(__c11_atomic_load(&fConsoleSnapshot, __ATOMIC_ACQUIRE), objects, single, failure)) {
		if (failure != NULL) {
			failure->source = "console-snapshot";
		}
		captureFailureState(failure);
		return true;
	}
	if (failure != NULL) {
		*failure = {};
	}
	describeMemory(objects, failure);
	if (stateReferences(&fBootSnapshot, objects, single, failure)) {
		if (failure != NULL) {
			failure->source = "boot-snapshot";
		}
		captureFailureState(failure);
		return true;
	}
	if (stateReferences(__c11_atomic_load(&fPanicSnapshot, __ATOMIC_ACQUIRE), objects, single, failure)) {
		if (failure != NULL) {
			failure->source = "panic-snapshot";
		}
		captureFailureState(failure);
		return true;
	}
	return false;
}

bool
PIEGfxController::stateReferences(const ConsoleSnapshot *snapshot, PIEGfxMemoryObject *objects,
    bool single, PIEGfxScanoutFailure *failure) const
{
	if (!hasClientMemory(objects, single)) {
		return false;
	}
	if (snapshot != NULL && snapshot->verified && snapshotStorageCurrent(snapshot)) {
		if (fHVSMapping == NULL) {
			if (failure != NULL) {
				failure->reason = "hvs-unavailable";
			}
			return true;
		}
		for (uint32_t i = 0; i < snapshot->channelCount; i++) {
			const ConsoleChannel &saved = snapshot->channels[i];
			if (failure != NULL) {
				failure->channel = saved.channel;
				failure->head = saved.head;
			}
			if (listReferences(saved.words, saved.count, objects, single, failure)) {
				if (failure != NULL) {
					failure->channelMask = 1U << saved.channel;
				}
				return true;
			}
		}
	}
	return false;
}

uint32_t
PIEGfxController::scanoutReferences(const PIEGfxHVSLayout &layout, uint32_t listWords,
    PIEGfxMemoryObject *objects, bool single, uint32_t *unstable, PIEGfxScanoutFailure *failure,
    PIEGfxScanoutBatch *batch) const
{
	uint32_t references = 0;
	uint32_t controls[kPIEGfxMaxConsoleChannels], activeHeads[kPIEGfxMaxConsoleChannels];
	uint32_t pendingHeads[kPIEGfxMaxConsoleChannels];
	bool haveDetail = false, haveDefinite = false;
	*unstable = 0;
	if (batch != NULL) {
		bzero(batch->references, sizeof(batch->references));
	}
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		uint32_t controlOffset = layout.controlBase + channel * layout.controlStride;
		uint32_t activeOffset = layout.activeBase + channel * layout.activeStride;
		uint32_t headOffset = layout.headBase + channel * layout.headStride;
		controls[channel] = scanoutRead(controlOffset);
		activeHeads[channel] = scanoutRead(activeOffset) & layout.headMask;
		pendingHeads[channel] = scanoutRead(headOffset) & layout.headMask;
		if (scanoutIdle(layout, channel)) {
			continue;
		}
		PIEGfxScanoutFailure current = {};
		current.channel = channel;
		current.head = activeHeads[channel];
		current.source = "active";
		describeMemory(objects, failure != NULL ? &current : NULL);
		bool changing = false;
		uint64_t activeReferences = 0, pendingReferences = 0;
		bool referenced = liveListReferences(activeHeads[channel], listWords, objects, single, &changing,
		    failure != NULL ? &current : NULL, batch, batch != NULL ? &activeReferences : NULL);
		if ((!referenced || batch != NULL) && pendingHeads[channel] != activeHeads[channel]) {
			current = {};
			current.channel = channel;
			current.head = pendingHeads[channel];
			current.source = "pending";
			describeMemory(objects, failure != NULL ? &current : NULL);
			bool pendingChanging = false;
			bool pending = liveListReferences(pendingHeads[channel], listWords, objects, single, &pendingChanging,
			    failure != NULL ? &current : NULL, batch, batch != NULL ? &pendingReferences : NULL);
			referenced = referenced || pending;
			changing = changing || pendingChanging;
		}
		if (batch != NULL) {
			batch->references[channel] = activeReferences | pendingReferences;
		}
		current.nextControl = scanoutRead(controlOffset);
		current.nextActive = scanoutRead(activeOffset) & layout.headMask;
		current.nextPending = scanoutRead(headOffset) & layout.headMask;
		if (current.nextControl != controls[channel] || current.nextActive != activeHeads[channel] ||
		    current.nextPending != pendingHeads[channel]) {
			changing = true;
			current.reason = "unstable-channel";
		}
		if (changing) {
			*unstable |= 1U << channel;
		}
		if (referenced || changing) {
			references |= 1U << channel;
			if (failure != NULL && (!haveDetail || (!haveDefinite && !changing))) {
				*failure = current;
			}
			haveDetail = true;
			haveDefinite = haveDefinite || !changing;
		} else if (failure != NULL && !haveDetail) {
			*failure = current;
		}
	}
	if (failure != NULL) {
		failure->channelMask = references;
		failure->unstableMask = *unstable;
		memcpy(failure->controls, controls, sizeof(controls));
		memcpy(failure->active, activeHeads, sizeof(activeHeads));
		memcpy(failure->pending, pendingHeads, sizeof(pendingHeads));
	}
	return references;
}

uint64_t
PIEGfxController::unreferencedBuffers(const PIEGfxScanoutBatch *batch) const
{
	const PIEGfxScanoutBatch::Observation &observation = *batch->observation;
	if (!observation.valid) {
		return 0;
	}
	uint64_t safe = UINT64_MAX >> (64U - batch->count);
	for (uint32_t i = 0; i < batch->count; i++) {
		if (batch->objects[i]->console) {
			continue;
		}
		for (uint32_t j = 0; j < observation.count; j++) {
			const PIEGfxSegment &span = observation.spans[j];
			if (memoryOverlaps(batch->objects[i], span.busAddress, span.length)) {
				safe &= ~(1ULL << i);
				break;
			}
		}
	}
	return safe;
}

uint64_t
PIEGfxController::retireScanoutBatch(PIEGfxScanoutBatch *batch)
{
	if (batch->count == 0 || batch->count > kPIEGfxMaxReleaseMemoryBatch) {
		return 0;
	}
    if (fSoC == kPIEGfxSoCRK3566) return fVOP2Ready ? retireVOP2Batch(batch) : 0;
    if (fSoC == kPIEGfxSoCH700) return retireDE33Batch(batch);
    if (fSoC == kPIEGfxSoCMT8189) return retireOVLBatch(batch);
	if (batch->observation != NULL) {
		if (batch->observation->attempted) {
			return unreferencedBuffers(batch);
		}
		batch->observation->attempted = true;
	}
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (!scanoutLayout(&layout, &listWords)) {
		return 0;
	}
	uint64_t pending = UINT64_MAX >> (64U - batch->count);
	uint32_t frames[kPIEGfxMaxConsoleChannels];
	PIEGfxHVSFrameWait wait;
	startFrameWait(layout, &wait, frames);
	for (;;) {
		uint32_t unstable;
		scanoutReferences(layout, listWords, NULL, true, &unstable, NULL, batch);
		uint32_t current[kPIEGfxMaxConsoleChannels], idle = 0;
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			uint32_t bit = 1U << channel;
			current[channel] = scanoutFrame(layout, channel);
			if (scanoutIdle(layout, channel)) {
				idle |= bit;
			} else if ((unstable & bit) == 0) {
				pending &= ~batch->references[channel];
			}
		}
		uint64_t now = mach_absolute_time();
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			piegfxHVSObserveFrame(&wait.channels[channel], current[channel], now);
			if ((unstable & (1U << channel)) != 0) {
				wait.channels[channel].baselineAt = now;
			}
		}
		if (pending == 0) {
			return 0;
		}
		uint32_t safe = piegfxHVSRetirementProgress(frames, current, 0, unstable, 0, idle);
		if (safe == kAllChannels) {
			if (batch->observation == NULL) {
				return pending;
			}
			batch->observation->valid = true;
			return unreferencedBuffers(batch);
		}
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			if ((safe & (1U << channel)) == 0 && piegfxHVSFrameExpired(&wait, channel, now)) {
				return 0;
			}
		}
		IOSleep(1);
	}
}

bool
PIEGfxController::retireScanout(PIEGfxMemoryObject *objects, bool single, bool stop,
    PIEGfxScanoutFailure *failure)
{
    if (fSoC == kPIEGfxSoCRK3566) {
        PIEGfxScanoutBatch batch = {};
        for (PIEGfxMemoryObject *object = objects; object; object = single ? NULL : object->next) {
            if (object->console) continue;
            if (batch.count == kPIEGfxMaxReleaseMemoryBatch) return false;
            batch.objects[batch.count++] = object;
        }
        return !batch.count || (fVOP2Ready && retireVOP2Batch(&batch) == (UINT64_MAX >> (64U - batch.count)));
    }
	if (!hasClientMemory(objects, single)) {
		return true;
	}
	if (failure != NULL) {
		*failure = {};
	}
	describeMemory(objects, failure);
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (!scanoutLayout(&layout, &listWords)) {
		if (failure != NULL) {
			failure->reason = "hvs-layout";
		}
		return false;
	}
	uint32_t frames[kPIEGfxMaxConsoleChannels], startFrames[kPIEGfxMaxConsoleChannels];
	PIEGfxHVSFrameWait wait;
	startFrameWait(layout, &wait, frames);
	memcpy(startFrames, frames, sizeof(startFrames));
	uint32_t stopped = 0, safe = 0, retries = 0;
	for (;;) {
		PIEGfxScanoutFailure sample = {};
		uint32_t unstable;
		uint32_t references = scanoutReferences(layout, listWords, objects, single, &unstable,
		    failure != NULL ? &sample : NULL);
		uint32_t current[kPIEGfxMaxConsoleChannels], idle = 0;
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			uint32_t bit = 1U << channel;
			if (stop && (references & ~unstable & bit) != 0 && (stopped & bit) == 0) {
				stopScanoutChannel(layout, channel);
				stopped |= bit;
				IOLog("PIEGfx: requested HVS channel %u reset for memory retirement\n", channel);
			}
			current[channel] = scanoutFrame(layout, channel);
			if (scanoutIdle(layout, channel)) {
				idle |= bit;
			}
		}
		if (unstable != 0) {
			retries++;
		}
		uint64_t now = mach_absolute_time();
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			piegfxHVSObserveFrame(&wait.channels[channel], current[channel], now);
			if (((references | unstable) & (1U << channel)) != 0) {
				wait.channels[channel].baselineAt = now;
			}
		}
		if (failure != NULL) {
			*failure = sample;
			failure->retries = retries;
			memcpy(failure->startFrames, startFrames, sizeof(startFrames));
			memcpy(failure->baselineFrames, frames, sizeof(frames));
			memcpy(failure->currentFrames, current, sizeof(current));
			failure->elapsedTicks = now - wait.started;
			for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
				failure->periodTicks[channel] = wait.channels[channel].period;
				failure->budgetTicks[channel] = piegfxHVSFrameBudget(&wait, channel);
				failure->baselineAgeTicks[channel] = now - wait.channels[channel].baselineAt;
			}
		}
		if (!stop && (references & ~unstable & ~idle) != 0) {
			return false;
		}
		safe = piegfxHVSRetirementProgress(frames, current, references, unstable, stopped, idle);
		if (safe == kAllChannels) {
			return true;
		}
		bool expired = false;
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			if ((safe & (1U << channel)) == 0 && piegfxHVSFrameExpired(&wait, channel, now)) {
				expired = true;
			}
		}
		if (expired) {
			break;
		}
		IOSleep(1);
	}
	if (!stop) {
		if (failure != NULL) {
			failure->detail = failure->reason;
			failure->reason = "frame-timeout";
			if (failure->source == NULL) {
				failure->source = "retirement";
			}
		}
		return false;
	}
	uint32_t needIdle = (kAllChannels & ~safe) | stopped;
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		uint32_t bit = 1U << channel;
		if ((needIdle & bit) != 0 && (stopped & bit) == 0) {
			stopScanoutChannel(layout, channel);
			IOLog("PIEGfx: requested HVS channel %u reset after frame retirement timeout\n", channel);
		}
	}
	uint64_t deadline;
	clock_interval_to_deadline(kScanoutTimeoutMS, kMillisecondScale, &deadline);
	for (;;) {
		uint32_t pending = 0;
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			if ((needIdle & (1U << channel)) != 0 && !scanoutIdle(layout, channel)) {
				pending |= 1U << channel;
			}
		}
		if (pending == 0) {
			return true;
		}
		if (mach_absolute_time() >= deadline) {
			IOLog("PIEGfx: HVS idle timeout, channel mask 0x%x\n", pending);
			return false;
		}
		IOSleep(1);
	}
}

bool
PIEGfxController::consoleListMatches(const ConsoleChannel &saved, uint32_t listWords,
    bool ignoreAddresses, PIEGfxHVSListCapture *difference) const
{
	PIEGfxHVSListCapture comparison = {};
	if (difference == NULL) {
		difference = &comparison;
	}
	*difference = {};
	difference->count = saved.count;
	if (saved.count == 0 || saved.count > kPIEGfxMaxConsoleWords ||
	    saved.head >= listWords || saved.count > listWords - saved.head) {
		return false;
	}
	bool gen6 = fSoC == kPIEGfxSoCBCM2712;
	uint32_t version = gen6 ? scanoutRead(kHVS6Version) : 0;
	HVSListReader reader = { (volatile const uint32_t *)(fHVSMapping->getVirtualAddress() +
	    kHVSListOffset + saved.head * sizeof(uint32_t)) };
	return piegfxHVSListMatches(readListWord, &reader, gen6, version, saved.words,
	    saved.count, ignoreAddresses, difference);
}

bool
PIEGfxController::displaySnapshotRunning(const ConsoleSnapshot *snapshot, PIEGfxScanoutFailure *failure) const
{
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (snapshot == NULL || !snapshot->verified || !snapshotStorageCurrent(snapshot) ||
	    !scanoutLayout(&layout, &listWords)) {
		return false;
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		uint32_t channel = saved.channel;
		for (unsigned pass = 0; pass < 2; pass++) {
			uint32_t control = scanoutRead(layout.controlBase + channel * layout.controlStride);
			uint32_t active = scanoutRead(layout.activeBase + channel * layout.activeStride) & layout.headMask;
			uint32_t head = scanoutRead(layout.headBase + channel * layout.headStride) & layout.headMask;
			PIEGfxHVSListCapture list = {};
			bool same = control == saved.control && active == saved.head && head == saved.head;
			if (same && (pass != 0 || consoleListMatches(saved, listWords, false, &list))) {
				continue;
			}
			if (failure != NULL) {
				failure->reason = same ? "list" : "registers";
				failure->channel = channel;
				failure->nextControl = control;
				failure->nextActive = active;
				failure->nextPending = head;
				failure->word = list.word;
				failure->capturedValue = list.value;
				failure->rereadValue = list.reread;
			}
			return false;
		}
	}
	return true;
}

bool
PIEGfxController::snapshotHolds(const ConsoleSnapshot *snapshot)
{
	if (snapshot == NULL) {
		return false;
	}
	PIEGfxScanoutFailure first = {};
	first.reason = "storage";
	if (snapshotCoversRunning(snapshot, &first) && displaySnapshotRunning(snapshot, &first)) {
		return true;
	}
	uint64_t deadline;
	clock_interval_to_deadline(kSnapshotLooksMS, kMillisecondScale, &deadline);
	uint32_t looks = 1;
	bool holds = false, moving = true;
	while (!holds && moving) {
		IOSleep(1);
		uint64_t now = mach_absolute_time();
		if (now >= deadline) {
			break;
		}
		looks++;
		if (snapshotCoversRunning(snapshot) && displaySnapshotRunning(snapshot)) {
			moving = waitDisplaySnapshot(snapshot, deadline - now);
			holds = moving && snapshotCoversRunning(snapshot) && displaySnapshotRunning(snapshot);
		}
	}
	IOLog("PIEGfx: display state %.8s after %u looks; first %.12s channel=%u active=%u pending=%u\n",
	    holds ? "holds" : "lost", looks, first.reason, first.channel, first.nextActive, first.nextPending);
	IOLog("PIEGfx: first look control=%08x word=%u value=%08x reread=%08x\n",
	    first.nextControl, first.word, first.capturedValue, first.rereadValue);
	return holds;
}

bool
PIEGfxController::idleForConsoleRestore(const PIEGfxHVSLayout &layout, uint32_t *controls)
{
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		controls[channel] = scanoutRead(layout.controlBase + channel * layout.controlStride);
	}
	IOLog("PIEGfx: console list changed; waiting for HVS idle before rewrite\n");
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		if ((controls[channel] & kHVSChannelEnabled) != 0 && !scanoutIdle(layout, channel)) {
			stopScanoutChannel(layout, channel);
		}
	}
	uint64_t deadline;
	clock_interval_to_deadline(kScanoutTimeoutMS, kMillisecondScale, &deadline);
	for (;;) {
		bool idle = true;
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			if (!scanoutIdle(layout, channel)) {
				idle = false;
			}
		}
		if (idle) {
			return true;
		}
		if (mach_absolute_time() >= deadline) {
			IOLog("PIEGfx: console restore idle timed out; lists left untouched\n");
			return false;
		}
		IOSleep(1);
	}
}

bool
PIEGfxController::patchSnapshotAddresses(const ConsoleSnapshot *snapshot, const PIEGfxHVSLayout &layout,
    uint32_t listWords)
{
	if (fSoC != kPIEGfxSoCBCM2711) {
		return false;
	}
	uint32_t covered = 0;
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		uint32_t channel = saved.channel;
		if (scanoutRead(layout.controlBase + channel * layout.controlStride) != saved.control ||
		    (scanoutRead(layout.activeBase + channel * layout.activeStride) & layout.headMask) != saved.head ||
		    (scanoutRead(layout.headBase + channel * layout.headStride) & layout.headMask) != saved.head ||
		    !consoleListMatches(saved, listWords, true)) {
			return false;
		}
		covered |= 1U << channel;
	}
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		if ((covered & (1U << channel)) == 0 && !scanoutIdle(layout, channel)) {
			return false;
		}
	}
	if (!prepareDisplayConsole(isBootDisplay(snapshot), snapshot)) {
		return false;
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		for (uint32_t index = 0; index < saved.count && (saved.words[index] & kHVSListEnd) == 0;) {
			PIEGfxHVSPlane plane;
			if (!piegfxHVSDecodeReference(saved.words + index, saved.count - index, false, 0, &plane)) {
				return false;
			}
			for (uint32_t span = 0; span < plane.spanCount; span++) {
				uint32_t word = index + plane.pointerIndex + span;
				uint32_t offset = kHVSListOffset + (saved.head + word) * sizeof(uint32_t);
				if (scanoutRead(offset) != saved.words[word]) {
					scanoutWrite(offset, saved.words[word]);
				}
			}
			index += (saved.words[index] >> kHVSListStepShift) & kHVSListStepMask;
		}
	}
	return true;
}

bool
PIEGfxController::restoreDisplaySnapshot(const ConsoleSnapshot *snapshot, bool allowStop)
{
	if (snapshot == NULL || !snapshot->verified || !snapshotStorageCurrent(snapshot)) {
		return false;
	}
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (!scanoutLayout(&layout, &listWords)) {
		return false;
	}
	if (displaySnapshotRunning(snapshot)) {
		return prepareDisplayConsole(isBootDisplay(snapshot), snapshot);
	}
	bool rewrite = false;
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		if (scanoutRead(layout.controlBase + saved.channel * layout.controlStride) != saved.control) {
			return false;
		}
		if (!consoleListMatches(saved, listWords)) {
			rewrite = true;
		}
	}
	if (rewrite && patchSnapshotAddresses(snapshot, layout, listWords)) {
		rewrite = false;
	}
	if (rewrite) {
		if (!allowStop) {
			return false;
		}
		if (!prepareDisplayConsole(isBootDisplay(snapshot), snapshot)) {
			return false;
		}
		uint32_t controls[kPIEGfxMaxConsoleChannels];
		if (!idleForConsoleRestore(layout, controls)) {
			return false;
		}
		restoreSnapshot(snapshot);
		uint32_t covered = 0;
		for (uint32_t i = 0; i < snapshot->channelCount; i++) {
			covered |= 1U << snapshot->channels[i].channel;
		}
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			if ((covered & (1U << channel)) != 0 && (controls[channel] & kHVSChannelEnabled) != 0) {
				scanoutWrite(layout.controlBase + channel * layout.controlStride, controls[channel]);
			}
		}
	} else {
		if (!prepareDisplayConsole(isBootDisplay(snapshot), snapshot)) {
			return false;
		}
		for (uint32_t i = 0; i < snapshot->channelCount; i++) {
			const ConsoleChannel &saved = snapshot->channels[i];
			uint32_t offset = layout.headBase + saved.channel * layout.headStride;
			if ((scanoutRead(offset) & layout.headMask) != saved.head) {
				scanoutWrite(offset, saved.head);
			}
		}
	}
	return waitDisplaySnapshot(snapshot);
}

bool
PIEGfxController::waitDisplaySnapshot(const ConsoleSnapshot *snapshot, uint64_t limit)
{
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (!scanoutLayout(&layout, &listWords)) {
		return false;
	}
	uint32_t frames[kPIEGfxMaxConsoleChannels];
	PIEGfxHVSFrameWait wait;
	startFrameWait(layout, &wait, frames);
	if (limit != 0 && limit < wait.maximum) {
		wait.maximum = limit;
		if (wait.minimum > limit) {
			wait.minimum = limit;
		}
	}
	for (;;) {
		bool running = displaySnapshotRunning(snapshot);
		bool latched = running, expired = false;
		uint64_t now = mach_absolute_time();
		for (uint32_t i = 0; i < snapshot->channelCount; i++) {
			const ConsoleChannel &saved = snapshot->channels[i];
			uint32_t channel = saved.channel;
			uint32_t current = scanoutFrame(layout, channel);
			piegfxHVSObserveFrame(&wait.channels[channel], current, now);
			if (!running) {
				frames[channel] = current;
				wait.channels[channel].baselineAt = now;
			}
			uint32_t delta = (current - frames[channel]) & kHVSFrameMask;
			if (delta < 2 || delta >= 32) {
				latched = false;
			} else if (running) {
				frames[channel] = (current - 2U) & kHVSFrameMask;
			}
			if ((!running || delta < 2 || delta >= 32) && piegfxHVSFrameExpired(&wait, channel, now)) {
				expired = true;
			}
		}
		if (latched) {
			return true;
		}
		if (expired) {
			IOLog("PIEGfx: display state latch timed out\n");
			return false;
		}
		IOSleep(1);
	}
}

bool
PIEGfxController::retireConsoleBuffer(bool stop, PIEGfxScanoutFailure *failure)
{
	if (fConsoleBuffer == NULL) {
		return true;
	}
	PIEGfxSegment segment = { fConsoleBusAddress, fConsoleVideo.v_length };
	PIEGfxMemoryObject object = {};
	object.info.length = segment.length;
	object.info.segmentCount = 1;
	object.info.target = displayTarget();
	object.segments = &segment;
	object.backing = fConsoleBuffer->fMemory;
	return retireScanout(&object, true, stop, failure);
}

void
PIEGfxController::retainMemory(PIEGfxMemoryObject **objects, uint32_t count, const char *reason)
{
	uint64_t bytes = 0;
	for (uint32_t i = 0; i < count; i++) {
		PIEGfxMemoryObject *object = objects[i];
		if (!object->quarantined) retain();
		object->quarantined = true;
		object->next = fRetainedMemory;
		fRetainedMemory = object;
		bytes += object->info.length;
	}
	fRetainedCount += count;
	fRetainedBytes += bytes;
	IOLog("PIEGfx: retaining %u objects, %llu bytes: %.80s\n", count, (unsigned long long)bytes, reason);
	publishRetainedMemory();
	gated(^IOReturn {
		retainedEvent(kPIEGfxRetainedRetryMinMS);
		return kIOReturnSuccess;
	});
}

uint64_t
PIEGfxController::retireMemoryBatch(PIEGfxScanoutBatch *batch, PIEGfxScanoutFailure *failureOut)
{
    if (!batch->count || batch->count > kPIEGfxMaxReleaseMemoryBatch) return 0;
    uint64_t safe = UINT64_MAX >> (64U - batch->count);
    bzero(batch->causes, sizeof(batch->causes));
    PIEGfxScanoutBatch display = {};
    display.observation = batch->observation;
    uint32_t indices[kPIEGfxMaxReleaseMemoryBatch];
    for (uint32_t i = 0; i < batch->count; i++) {
        PIEGfxMemoryObject *object = batch->objects[i];
        uint32_t engines = object->engineMask();
        if (!engines || (engines & ~((1U << kPIEGfxTargetLimit) - 1U))) {
            safe &= ~(1ULL << i);
            batch->causes[i] = kPIEGfxReleaseCauseEngines;
            continue;
        }
        if (((engines & (1U << kPIEGfxTargetV3D)) && (!fV3DNode || fV3DRetirementFailed)) ||
            ((engines & (1U << kPIEGfxTargetMali)) && (!fMaliNode || fMaliRetirementFailed))) {
            safe &= ~(1ULL << i);
            bool mali = (engines & (1U << kPIEGfxTargetMali)) != 0;
            batch->causes[i] = mali ? kPIEGfxReleaseCauseMaliRetirement : kPIEGfxReleaseCauseV3DRetirement;
            if (failureOut) {
                failureOut->source = "gpu";
                failureOut->reason = mali ? "mali-retirement" : "v3d-retirement";
                failureOut->cause = batch->causes[i];
            }
            continue;
        }
        if (engines & kPIEGfxDisplayEngines) {
            if (!object->console && ((engines & (1U << kPIEGfxTargetHVS)) && snapshotReferences(object, true, failureOut))) {
                safe &= ~(1ULL << i);
                batch->causes[i] = kPIEGfxReleaseCauseDisplay;
            } else {
                indices[display.count] = i;
                display.objects[display.count++] = object;
            }
        }
    }
    if (display.count) {
        uint64_t retired = retireScanoutBatch(&display);
        for (uint32_t i = 0; i < display.count; i++) {
            if (!(retired & (1ULL << i))) {
                safe &= ~(1ULL << indices[i]);
                batch->causes[indices[i]] = kPIEGfxReleaseCauseDisplay;
            }
        }
    }
    uint32_t flushed = 0, failed = 0, adrenoFlushed = 0;
    IOLockLock(fRegisterLock);
    for (uint32_t i = 0; i < batch->count; i++) {
        if (!(safe & (1ULL << i))) continue;
        PIEGfxMemoryObject *object = batch->objects[i];
        uint32_t engines = object->engineMask();
        PIEGfxScanoutFailure failure = {};
        bool busy = false;
        if (engines & (1U << kPIEGfxTargetV3D)) {
            busy = !fV3DNode || fV3DRetirementFailed;
            if (busy) { failure.source = "gpu"; failure.reason = "v3d-retirement"; failure.cause = kPIEGfxReleaseCauseV3DRetirement; }
            else busy = v3dMemoryReferences(object, &failure);
        }
        if (!busy && (engines & (1U << kPIEGfxTargetMali))) {
            busy = !fMaliNode || fMaliRetirementFailed;
            if (busy) { failure.source = "gpu"; failure.reason = "mali-retirement"; failure.cause = kPIEGfxReleaseCauseMaliRetirement; }
            else busy = batch->named ? maliSpaceReferences(object, batch->spaces[i], &flushed, &failed, &failure) :
                maliMemoryReferences(object, &failure);
        }
        if (!busy && (engines & (1U << kPIEGfxTargetAdreno))) busy = adrenoMemoryReferences(object, &adrenoFlushed, &failure);
        if (busy) {
            safe &= ~(1ULL << i);
            batch->causes[i] = (uint8_t)failure.cause;
            if (failureOut) { *failureOut = failure; describeMemory(object, failureOut); }
        }
    }
    releaseV3DGMP();
    IOLockUnlock(fRegisterLock);
    return safe;
}

void
PIEGfxController::cleanupMemory(PIEGfxUserClient *client, PIEGfxScanoutBatch::Observation *shared)
{
    client->consolidateDisplayImports();
    while (client->fClosingMemory) {
        PIEGfxScanoutBatch batch = {};
        batch.observation = shared;
        for (PIEGfxMemoryObject *object = client->fClosingMemory;
            object && batch.count < kPIEGfxMaxReleaseMemoryBatch; object = object->next) batch.objects[batch.count++] = object;
        uint64_t safe = retireMemoryBatch(&batch);
        uint32_t held = 0;
        for (uint32_t i = 0; i < batch.count; i++) {
            PIEGfxMemoryObject *object = batch.objects[i];
            if ((safe & (1ULL << i)) || object->console) {
                client->releaseMemory(object);
            } else {
                client->unlinkMemory(object);
                batch.objects[held++] = object;
            }
        }
        if (held) retainMemory(batch.objects, held, "engine retirement unconfirmed");
    }
}

bool
PIEGfxController::retireRetainedMemory(PIEGfxScanoutBatch::Observation *shared)
{
	if (fRetainedMemory == NULL) {
		return true;
	}
	retain();
	PIEGfxScanoutBatch::Observation observation = {};
	uint32_t count = fRetainedCount;
	PIEGfxMemoryObject **link = &fRetainedMemory;
	while (*link != NULL) {
		PIEGfxScanoutBatch batch = {};
		batch.observation = shared != NULL ? shared : &observation;
		for (PIEGfxMemoryObject *object = *link;
		    object != NULL && batch.count < kPIEGfxMaxReleaseMemoryBatch; object = object->next) {
			batch.objects[batch.count++] = object;
		}
		uint64_t safe = retireMemoryBatch(&batch);
		for (uint32_t i = 0; i < batch.count; i++) {
			PIEGfxMemoryObject *object = batch.objects[i];
			if ((safe & (1ULL << i)) != 0) {
				*link = object->next;
				fRetainedCount--;
				fRetainedBytes -= object->info.length;
				bool held = object->quarantined;
				PIEGfxUserClient::destroyMemory(object);
				if (held) {
					release();
				}
			} else {
				link = &object->next;
			}
		}
	}
	bool empty = fRetainedMemory == NULL;
	if (fRetainedCount != count) {
		publishRetainedMemory();
	}
	release();
	return empty;
}

void
PIEGfxController::releaseRetainedMemory(void)
{
    retireRetainedMemory();
}

void
PIEGfxController::publishRetainedMemory(void)
{
	OSDictionary *stats = OSDictionary::withCapacity(2);
	OSNumber *count = OSNumber::withNumber(fRetainedCount, 32);
	OSNumber *bytes = OSNumber::withNumber(fRetainedBytes, 64);
	if (stats != NULL && count != NULL && bytes != NULL &&
	    stats->setObject(kPIEGfxRetainedCountKey, count) && stats->setObject(kPIEGfxRetainedBytesKey, bytes)) {
		setProperty(kPIEGfxRetainedMemoryKey, stats);
	}
	OSSafeReleaseNULL(count);
	OSSafeReleaseNULL(bytes);
	OSSafeReleaseNULL(stats);
}

void
PIEGfxController::retainedEvent(uint32_t delayMS)
{
	fRetainedIntervalMS = kPIEGfxRetainedRetryMinMS;
	fRetainedCommitRetry = true;
	armRetainedRetry(delayMS);
}

void
PIEGfxController::retainedCommit(uint32_t delayMS)
{
	if (fRetainedCommitRetry) {
		fRetainedCommitRetry = false;
		armRetainedRetry(delayMS);
	}
}

void
PIEGfxController::armRetainedRetry(uint32_t delayMS)
{
	if (fStopping || !fRetainedTimerAdded) {
		return;
	}
	uint64_t deadline;
	clock_interval_to_deadline(delayMS, kMillisecondScale, &deadline);
	if (fRetainedRetryAt != 0 && fRetainedRetryAt <= deadline) {
		return;
	}
	fRetainedRetryAt = deadline;
	fRetainedTimer->wakeAtTime(deadline);
}

void
PIEGfxController::retryRetainedMemory(const char *event, bool reset, PIEGfxScanoutBatch::Observation *shared)
{
	uint32_t count = fRetainedCount;
	uint64_t bytes = fRetainedBytes;
	bool empty = retireRetainedMemory(shared);
	bool freed = fRetainedCount != count;
	if (freed) {
		IOLog("PIEGfx: retained %.8s freed %u/%llu left %u/%llu\n", event, count - fRetainedCount,
		    (unsigned long long)(bytes - fRetainedBytes), fRetainedCount, (unsigned long long)fRetainedBytes);
	}
	gated(^IOReturn {
		if (empty) {
			fRetainedCommitRetry = false;
			fRetainedIntervalMS = kPIEGfxRetainedRetryMinMS;
			fRetainedRetryAt = 0;
			if (fRetainedTimerAdded) {
				fRetainedTimer->cancelTimeout();
			}
			return kIOReturnSuccess;
		}
		if (reset || freed) {
			retainedEvent(kPIEGfxRetainedRetryMinMS);
			return kIOReturnSuccess;
		}
		fRetainedIntervalMS = fRetainedIntervalMS < kPIEGfxRetainedRetryMaxMS / 2 ?
		    fRetainedIntervalMS * 2 : (uint32_t)kPIEGfxRetainedRetryMaxMS;
		armRetainedRetry(fRetainedIntervalMS);
		return kIOReturnSuccess;
	});
}

void
PIEGfxController::retainedRetry(void)
{
	bool owned = false, *ownedp = &owned;
	gated(^IOReturn {
		fRetainedRetryAt = 0;
		while (!fStopping && (fMethodActive || fActiveCalls != 0)) {
			fGate->commandSleep(fMethodActive ? (void *)&fMethodActive : (void *)&fActiveCalls, THREAD_UNINT);
		}
		if (fStopping) {
			return kIOReturnSuccess;
		}
		fMethodActive = true;
		fActiveMethod = kPIEGfxRetainedRetryMethod;
		fDisplayCallsAllowed = false;
		*ownedp = true;
		return kIOReturnSuccess;
	});
	if (!owned) {
		return;
	}
	drainMaliFaultMappings();
	if (fRetainedMemory != NULL) {
		retryRetainedMemory("timer", false);
	}
	finishMethod();
}

void
PIEGfxController::retainedTimerFired(OSObject *owner, IOTimerEventSource *)
{
	PIEGfxController *controller = OSDynamicCast(PIEGfxController, owner);
	if (controller != NULL) {
		controller->retainedRetry();
	}
}
