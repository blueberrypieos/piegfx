/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <libkern/libkern.h>

#include "PIEGfxController.h"
#include "include/PIEBootFramebuffer.h"
#include <kern/task.h>
#include <sys/errno.h>
#include <mach/vm_param.h>
#include <vm/pmap.h>

extern "C" ppnum_t pmap_find_phys(pmap_t map, addr64_t va);

bool
PIEGfxController::snapshotCoversRunning(const ConsoleSnapshot *snapshot, PIEGfxScanoutFailure *failure) const
{
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	if (snapshot == NULL || !snapshot->verified || !snapshotStorageCurrent(snapshot) ||
	    !scanoutLayout(&layout, &listWords)) {
		return false;
	}
	auto refuse = [&](uint32_t channel, uint32_t control) {
		if (failure != NULL) {
			failure->reason = "coverage";
			failure->channel = channel;
			failure->nextControl = control;
			failure->nextActive = scanoutRead(layout.activeBase + channel * layout.activeStride) & layout.headMask;
			failure->nextPending = scanoutRead(layout.headBase + channel * layout.headStride) & layout.headMask;
		}
		return false;
	};
	uint32_t covered = 0;
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		uint32_t control = scanoutRead(layout.controlBase + saved.channel * layout.controlStride);
		if (control != saved.control) {
			return refuse(saved.channel, control);
		}
		covered |= 1U << saved.channel;
	}
	for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
		uint32_t control = scanoutRead(layout.controlBase + channel * layout.controlStride);
		bool running = (control & kHVSChannelEnabled) != 0;
		if (running != ((covered & (1U << channel)) != 0) || (running && (control & kHVSChannelReset) != 0)) {
			return refuse(channel, control);
		}
	}
	return true;
}

bool
PIEGfxController::isBootDisplay(const ConsoleSnapshot *snapshot) const
{
	return snapshot == &fBootSnapshot || (snapshot == &fRetargetSnapshot && fRetargetBoot);
}

bool
PIEGfxController::snapshotStorageCurrent(const ConsoleSnapshot *snapshot) const
{
	return snapshot != NULL && piegfxHVSStorageCurrent(isBootDisplay(snapshot), snapshot->consoleGeneration,
	    __c11_atomic_load(&fConsoleGeneration, __ATOMIC_ACQUIRE));
}

const PIEGfxController::ConsoleSnapshot *
PIEGfxController::recoverDisplay(bool boot, PIEGfxMemoryObject *objects)
{
	const ConsoleSnapshot *console = __c11_atomic_load(&fConsoleSnapshot, __ATOMIC_ACQUIRE);
	bool targetBoot = boot || fConsoleBuffer == NULL;
	const ConsoleSnapshot *preferred = targetBoot ? &fBootSnapshot : console;
	if (snapshotCoversRunning(preferred) && !stateReferences(preferred, objects, false) &&
	    !stateReferences(preferred, fRetainedMemory, false) && restoreDisplaySnapshot(preferred, false)) {
		return preferred;
	}
	if (retargetDisplay(targetBoot, objects)) {
		return &fRetargetSnapshot;
	}
	const ConsoleSnapshot *candidates[2] = { preferred, &fBootSnapshot };
	for (unsigned i = 0; i < 2; i++) {
		const ConsoleSnapshot *snapshot = candidates[i];
		if (snapshotCoversRunning(snapshot) && !stateReferences(snapshot, objects, false) &&
		    !stateReferences(snapshot, fRetainedMemory, false) && restoreDisplaySnapshot(snapshot, true)) {
			return snapshot;
		}
	}
	bool clientStorage = hasClientMemory(objects, false);
	bool retainedStorage = hasClientMemory(fRetainedMemory, false);
	if (clientStorage || retainedStorage) {
		PIEGfxHVSLayout layout;
		uint32_t listWords, unstable = 0;
		bool unsafe = !scanoutLayout(&layout, &listWords);
		if (!unsafe && clientStorage) {
			unsafe = scanoutReferences(layout, listWords, objects, false, &unstable) != 0 || unstable != 0;
		}
		if (!unsafe && retainedStorage) {
			unsafe = scanoutReferences(layout, listWords, fRetainedMemory, false, &unstable) != 0 || unstable != 0;
		}
		if (unsafe && blankDisplay()) {
			IOLog("PIEGfx: no display recovery storage; running HVS channels now show their background\n");
		} else if (unsafe) {
			IOLog("PIEGfx: no safe display recovery; unsafe channels require retirement or retained storage\n");
		}
	}
	return NULL;
}

bool
PIEGfxController::blankDisplay(void)
{
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	bool gen6 = fSoC == kPIEGfxSoCBCM2712;
	if ((!gen6 && fSoC != kPIEGfxSoCBCM2711) || !scanoutLayout(&layout, &listWords)) {
		return false;
	}
	uint32_t version = gen6 ? scanoutRead(kHVS6Version) : 0;
	ConsoleSnapshot *snapshot = &fRetargetSnapshot;
	if (__c11_atomic_load(&fPanicSnapshot, __ATOMIC_ACQUIRE) == snapshot) {
		__c11_atomic_store(&fPanicSnapshot,
		    __c11_atomic_load(&fConsoleSnapshot, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
	}
	bool boot = fConsoleBuffer == NULL;
	fRetargetReady = false;
	fRetargetBoot = boot;
	uint32_t frames[kPIEGfxMaxConsoleChannels];
	PIEGfxHVSFrameWait wait;
	startFrameWait(layout, &wait, frames);
	for (;;) {
		bzero(snapshot, sizeof(*snapshot));
		snapshot->consoleGeneration = boot ? 0 : __c11_atomic_load(&fConsoleGeneration, __ATOMIC_ACQUIRE);
		uint32_t unstable = 0;
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			uint32_t control = scanoutRead(layout.controlBase + channel * layout.controlStride);
			if ((control & kHVSChannelEnabled) == 0) {
				continue;
			}
			uint32_t head = scanoutRead(layout.headBase + channel * layout.headStride) & layout.headMask;
			if ((control & kHVSChannelReset) != 0 || head >= listWords) {
				IOLog("PIEGfx: blank refuses channel %u control %08x head %u\n", channel, control, head);
				return false;
			}
			if ((scanoutRead(layout.activeBase + channel * layout.activeStride) & layout.headMask) != head) {
				unstable |= 1U << channel;
				continue;
			}
			ConsoleChannel &saved = snapshot->channels[snapshot->channelCount++];
			saved.channel = channel;
			saved.control = control;
			saved.head = head;
		}
		if (unstable == 0) {
			break;
		}
		uint64_t now = mach_absolute_time();
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			piegfxHVSObserveFrame(&wait.channels[channel], scanoutFrame(layout, channel), now);
			if ((unstable & (1U << channel)) != 0 && piegfxHVSFrameExpired(&wait, channel, now)) {
				IOLog("PIEGfx: blank capture timed out, unstable mask 0x%x\n", unstable);
				return false;
			}
		}
		IOSleep(1);
	}
	if (snapshot->channelCount == 0) {
		return true;
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		ConsoleChannel &saved = snapshot->channels[i];
		if (gen6) {
			uint32_t base = layout.controlBase + saved.channel * layout.controlStride;
			scanoutWrite(base + 4, scanoutRead(base + 4) | (1U << 8));
			scanoutWrite(base + 8, (version & kHVS6VersionMask) == kHVS6VersionC0 ? 0xff000000U : 0U);
			if ((version & kHVS6VersionMask) == kHVS6VersionD0) scanoutWrite(base + 12, 0xfff00000U);
		} else {
			uint32_t offset = kHVS5BackgroundBase + saved.channel * kHVS5ControlStride;
			uint32_t background = scanoutRead(offset);
			scanoutWrite(offset, (background & ~(uint32_t)kHVS5BackgroundColorMask) | kHVS5BackgroundFill);
		}
		scanoutWrite(kHVSListOffset + saved.head * sizeof(uint32_t), kHVSListEnd);
		saved.list = (volatile uint32_t *)(fHVSMapping->getVirtualAddress() + kHVSListOffset) + saved.head;
		saved.headRegister = (volatile uint32_t *)(fHVSMapping->getVirtualAddress() +
		    layout.headBase + saved.channel * layout.headStride);
		saved.words[0] = kHVSListEnd;
		saved.count = 1;
		scanoutWrite(layout.headBase + saved.channel * layout.headStride, saved.head);
	}
	snapshot->wordCount = snapshot->channelCount;
	snapshot->verified = true;
	bool blanked = waitDisplaySnapshot(snapshot);
	snapshot->verified = false;
	if (!blanked) {
		IOLog("PIEGfx: blank lists did not latch; client storage stays retained\n");
	}
	return blanked;
}

bool
PIEGfxController::videoConsoleAbsent(void) const
{
	return !fHaveBootVideo && fConsoleBuffer == NULL && !fVOP2Ready && !fDE33Ready && !fOVLReady;
}

bool
PIEGfxController::retargetSafe(PIEGfxMemoryObject *objects, bool boot) const
{
	uint64_t physical, length, bus;
	const PE_Video &video = boot ? fBootVideo : fConsoleVideo;
	if ((boot ? !fHaveBootVideo : fConsoleBuffer == NULL) ||
	    !framebufferRange(video, &physical, &length) || !framebufferBus(physical, length, &bus)) {
		return false;
	}
	PIEGfxMemoryObject *lists[2] = { objects, fRetainedMemory };
	for (unsigned i = 0; i < 2; i++) {
		for (PIEGfxMemoryObject *object = lists[i]; object != NULL; object = object->next) {
			if (!object->console && memoryOverlaps(object, bus, length)) {
				return false;
			}
		}
	}
	if (!boot || fConsoleBuffer == NULL) {
		return true;
	}
	PIEGfxSegment segment = { fConsoleBusAddress, fConsoleVideo.v_length };
	PIEGfxMemoryObject console = {};
	console.info.target = displayTarget();
	console.info.length = segment.length;
	console.info.segmentCount = 1;
	console.segments = &segment;
	console.backing = fConsoleBuffer->fMemory;
	return !memoryOverlaps(&console, bus, length);
}

bool
PIEGfxController::retargetDisplay(bool boot, PIEGfxMemoryObject *objects)
{
	PIEGfxHVSLayout layout;
	uint32_t listWords;
	uint64_t physical, length, bus;
	const PE_Video &video = boot ? fBootVideo : fConsoleVideo;
    bool gen6 = fSoC == kPIEGfxSoCBCM2712;
    if (!gen6 && fSoC != kPIEGfxSoCBCM2711) return false;
    uint32_t version = gen6 ? scanoutRead(kHVS6Version) : 0;
	if (!scanoutLayout(&layout, &listWords) ||
	    (boot ? !fHaveBootVideo : fConsoleBuffer == NULL) ||
	    !framebufferRange(video, &physical, &length) || !framebufferBus(physical, length, &bus) ||
	    (!boot && bus != fConsoleBusAddress) || !retargetSafe(objects, boot)) {
		IOLog("PIEGfx: %.8s retarget storage unavailable or overlaps storage awaiting release\n",
		    boot ? "boot" : "console");
		return false;
	}
	ConsoleSnapshot *snapshot = &fRetargetSnapshot;
	if (fRetargetReady && fRetargetBoot == boot && snapshotCoversRunning(snapshot) &&
	    displaySnapshotRunning(snapshot)) {
		return prepareDisplayConsole(boot, snapshot, boot);
	}
	if (__c11_atomic_load(&fPanicSnapshot, __ATOMIC_ACQUIRE) == snapshot) {
		__c11_atomic_store(&fPanicSnapshot,
		    __c11_atomic_load(&fConsoleSnapshot, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
	}
	fRetargetReady = false;
	fRetargetBoot = boot;
	uint32_t frames[kPIEGfxMaxConsoleChannels];
	PIEGfxHVSFrameWait wait;
	startFrameWait(layout, &wait, frames);
	for (;;) {
		bzero(snapshot, sizeof(*snapshot));
		snapshot->consoleGeneration = boot ? 0 : __c11_atomic_load(&fConsoleGeneration, __ATOMIC_ACQUIRE);
		snapshot->drawingWidth = (uint32_t)video.v_width;
		snapshot->drawingHeight = (uint32_t)video.v_height;
		uint32_t unstable = 0;
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			uint32_t control = scanoutRead(layout.controlBase + channel * layout.controlStride);
			if ((control & kHVSChannelEnabled) == 0) {
				if (!scanoutIdle(layout, channel)) {
					IOLog("PIEGfx: retarget refuses disabled channel %u with unconfirmed idle\n", channel);
					return false;
				}
				continue;
			}
			ConsoleChannel &saved = snapshot->channels[snapshot->channelCount];
			saved.channel = channel;
			saved.control = control;
			saved.head = scanoutRead(layout.headBase + channel * layout.headStride) & layout.headMask;
			if ((control & kHVSChannelReset) != 0 || saved.head >= listWords) {
				IOLog("PIEGfx: retarget refuses channel %u control %08x head %u\n", channel, control, saved.head);
				return false;
			}
			if ((scanoutRead(layout.activeBase + channel * layout.activeStride) & layout.headMask) != saved.head) {
				unstable |= 1U << channel;
				continue;
			}
			saved.list = (volatile uint32_t *)(fHVSMapping->getVirtualAddress() + kHVSListOffset) + saved.head;
			saved.headRegister = (volatile uint32_t *)(fHVSMapping->getVirtualAddress() +
			    layout.headBase + channel * layout.headStride);
			PIEGfxHVSListCapture capture;
			PIEGfxHVSListStatus status = captureList(&saved, listWords, &capture);
			if (status != kHVSListCaptured) {
				if (status == kHVSListChanged) {
					unstable |= 1U << channel;
					continue;
				}
				IOLog("PIEGfx: retarget cannot capture channel %u status=%u word=%u control=%08x\n",
				    channel, (unsigned)status, capture.word, capture.control);
				return false;
			}
			uint32_t width = (control >> kHVSPlaneHeightShift) & kHVSPlaneSizeMask;
			uint32_t height = control & kHVSPlaneSizeMask;
			if (width < snapshot->drawingWidth) {
				snapshot->drawingWidth = width;
			}
			if (height < snapshot->drawingHeight) {
				snapshot->drawingHeight = height;
			}
			snapshot->wordCount += saved.count;
			snapshot->channelCount++;
		}
		snapshot->verified = true;
		uint32_t covered = 0;
		for (uint32_t i = 0; i < snapshot->channelCount; i++) {
			const ConsoleChannel &saved = snapshot->channels[i];
			covered |= 1U << saved.channel;
			if (scanoutRead(layout.controlBase + saved.channel * layout.controlStride) != saved.control ||
			    (scanoutRead(layout.activeBase + saved.channel * layout.activeStride) & layout.headMask) != saved.head ||
			    (scanoutRead(layout.headBase + saved.channel * layout.headStride) & layout.headMask) != saved.head ||
			    !consoleListMatches(saved, listWords)) {
				unstable |= 1U << saved.channel;
			}
		}
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			if ((covered & (1U << channel)) == 0 &&
			    (scanoutRead(layout.controlBase + channel * layout.controlStride) & kHVSChannelEnabled) != 0) {
				unstable |= 1U << channel;
			}
		}
		if (unstable == 0 && snapshotCoversRunning(snapshot) && displaySnapshotRunning(snapshot)) {
			break;
		}
		if (unstable == 0) {
			unstable = (1U << kPIEGfxMaxConsoleChannels) - 1;
		}
		uint64_t now = mach_absolute_time();
		for (uint32_t channel = 0; channel < kPIEGfxMaxConsoleChannels; channel++) {
			piegfxHVSObserveFrame(&wait.channels[channel], scanoutFrame(layout, channel), now);
			if ((unstable & (1U << channel)) != 0 && piegfxHVSFrameExpired(&wait, channel, now)) {
				IOLog("PIEGfx: retarget capture timed out, unstable mask 0x%x\n", unstable);
				return false;
			}
		}
		IOSleep(1);
	}
    uint32_t native[kPIEGfxMaxConsoleChannels][kHVS5RecoveryWords] = {};
    const uint32_t *sources[kPIEGfxMaxConsoleChannels] = {};
    uint32_t sourceCounts[kPIEGfxMaxConsoleChannels] = {};
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		if (saved.count < kHVS5RecoveryWords || saved.head >= listWords || saved.count > listWords - saved.head) {
			IOLog("PIEGfx: retarget channel %u list has no room for one plane and END\n", saved.channel);
			return false;
		}
		for (uint32_t j = 0; j < i; j++) {
			const ConsoleChannel &other = snapshot->channels[j];
			if (!piegfxHVSRecoverySlots(saved.head, saved.count, other.head, other.count, listWords)) {
				IOLog("PIEGfx: retarget refuses overlapping lists on channels %u and %u\n", saved.channel, other.channel);
				return false;
			}
		}
		for (uint32_t index = 0; index < saved.count && (saved.words[index] & kHVSListEnd) == 0;) {
			uint64_t contexts;
            uint32_t step;
            if (piegfxHVSRecordStep(saved.words[index], gen6, saved.count - index, &step) != kHVSListCaptured) return false;
            if (gen6 && !(saved.words[index] & kHVSPlaneValid)) { index += step; continue; }
			if (!piegfxHVSContextMask(saved.words + index, saved.count - index, gen6, version, &contexts)) {
				IOLog("PIEGfx: retarget cannot replace channel %u unsupported plane at word %u\n", saved.channel, index);
				return false;
			}
            if (gen6 && !sources[i]) {
                PIEGfxHVSPlane plane;
                if (!piegfxHVSDecodeReference(saved.words + index, step, true, version, &plane)) return false;
                sources[i] = saved.words + index; sourceCounts[i] = step;
                uint32_t width = plane.width * (plane.format / 8U) / (uint32_t)(video.v_depth / 8U);
                if (width > plane.width) width = plane.width;
                if (width < snapshot->drawingWidth) snapshot->drawingWidth = width;
                if (plane.height < snapshot->drawingHeight) snapshot->drawingHeight = plane.height;
            }
            index += step;
        }
        if (gen6 && !sources[i]) return false;
    }
    if (snapshot->drawingWidth < 8 || snapshot->drawingHeight < 16) return false;
    for (uint32_t i = 0; i < snapshot->channelCount; i++) {
        bool valid = gen6 ? piegfxHVS6RecoveryPlane(sources[i], sourceCounts[i], version,
            snapshot->drawingWidth, snapshot->drawingHeight, (uint32_t)video.v_depth,
            video.v_rowBytes, length, bus, native[i]) :
            piegfxHVSRecoveryPlane(snapshot->drawingWidth, snapshot->drawingHeight,
            (uint32_t)video.v_depth, video.v_rowBytes, length, bus, native[i]);
        if (!valid) return false;
    }
	if (!prepareDisplayConsole(boot, snapshot, true)) {
		return false;
	}
	if (!snapshotCoversRunning(snapshot) || !displaySnapshotRunning(snapshot)) {
		IOLog("PIEGfx: retarget programming changed before list retirement\n");
		return false;
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		ConsoleChannel &saved = snapshot->channels[i];
        if (gen6) {
            uint32_t base = layout.controlBase + saved.channel * layout.controlStride;
            scanoutWrite(base + 4, scanoutRead(base + 4) | (1U << 8));
            scanoutWrite(base + 8, (version & kHVS6VersionMask) == kHVS6VersionC0 ? 0xff000000U : 0U);
            if ((version & kHVS6VersionMask) == kHVS6VersionD0) scanoutWrite(base + 12, 0xfff00000U);
        } else {
            uint32_t offset = kHVS5BackgroundBase + saved.channel * kHVS5ControlStride;
            uint32_t background = scanoutRead(offset);
            scanoutWrite(offset, (background & ~(uint32_t)kHVS5BackgroundColorMask) | kHVS5BackgroundFill);
        }
		scanoutWrite(kHVSListOffset + saved.head * sizeof(uint32_t), kHVSListEnd);
		saved.words[0] = kHVSListEnd;
		saved.count = 1;
		scanoutWrite(layout.headBase + saved.channel * layout.headStride, saved.head);
	}
	snapshot->wordCount = snapshot->channelCount;
	if (!waitDisplaySnapshot(snapshot)) {
		IOLog("PIEGfx: retarget old list did not retire; replacement left unwritten\n");
		return false;
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		ConsoleChannel &saved = snapshot->channels[i];
		memcpy(saved.words, native[i], sizeof(native[i]));
		saved.count = kHVS5RecoveryWords;
		for (uint32_t word = 1; word < saved.count; word++) {
			scanoutWrite(kHVSListOffset + (saved.head + word) * sizeof(uint32_t), saved.words[word]);
		}
	}
	if (!snapshotCoversRunning(snapshot)) {
		IOLog("PIEGfx: retarget controls changed while preparing replacement\n");
		return false;
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		if ((scanoutRead(layout.activeBase + saved.channel * layout.activeStride) & layout.headMask) != saved.head ||
		    (scanoutRead(layout.headBase + saved.channel * layout.headStride) & layout.headMask) != saved.head ||
		    scanoutRead(kHVSListOffset + saved.head * sizeof(uint32_t)) != kHVSListEnd) {
			IOLog("PIEGfx: retarget channel %u changed before replacement publication\n", saved.channel);
			return false;
		}
		for (uint32_t word = 1; word < saved.count; word++) {
			if (scanoutRead(kHVSListOffset + (saved.head + word) * sizeof(uint32_t)) != saved.words[word]) {
				IOLog("PIEGfx: retarget channel %u replacement readback failed at word %u\n", saved.channel, word);
				return false;
			}
		}
	}
	for (uint32_t i = 0; i < snapshot->channelCount; i++) {
		const ConsoleChannel &saved = snapshot->channels[i];
		scanoutWrite(kHVSListOffset + saved.head * sizeof(uint32_t), saved.words[0]);
		scanoutWrite(layout.headBase + saved.channel * layout.headStride, saved.head);
	}
	snapshot->wordCount = snapshot->channelCount * kHVS5RecoveryWords;
	fRetargetReady = waitDisplaySnapshot(snapshot) && snapshotCoversRunning(snapshot);
	if (fRetargetReady) {
		IOLog("PIEGfx: retargeted %u HVS channels to bounded %.8s storage at current timing, viewport %ux%u\n",
		    snapshot->channelCount, boot ? "boot" : "console", snapshot->drawingWidth, snapshot->drawingHeight);
	}
	return fRetargetReady;
}

int
PIEGfxController::verifyNativeConsole(const pie_console_copy_geometry_t *binding, uintptr_t base, void *context)
{
	PIEGfxController *self = (PIEGfxController *)context;
	const ConsoleSnapshot *snapshot = self->fRestoreSnapshot;
	bool retained = self->fVOP2Ready || self->fDE33Ready || self->fOVLReady;
	bool boot = retained || (snapshot != NULL && self->isBootDisplay(snapshot));
	const PE_Video &video = boot ? self->fBootVideo : self->fConsoleVideo;
	uint32_t width = retained ? (uint32_t)video.v_width : snapshot != NULL ? snapshot->drawingWidth : 0;
	uint32_t height = retained ? (uint32_t)video.v_height : snapshot != NULL ? snapshot->drawingHeight : 0;
	uint64_t physical = 0, storage = 0;
	if (binding == NULL || base == 0) {
		IOLog("PIEGfx: native verify missing console binding or address\n");
		return ENXIO;
	}
	if (!retained && (snapshot == NULL || snapshot->channelCount == 0)) {
		IOLog("PIEGfx: native verify HVS snapshot missing\n");
		return EIO;
	}
	if (width == 0 || height == 0 || binding->width != width || binding->height != height ||
	    binding->row_bytes != video.v_rowBytes || binding->depth != video.v_depth) {
		IOLog("PIEGfx: native verify console geometry mismatch\n");
		return ENXIO;
	}
	if (!self->framebufferRange(video, &physical, &storage)) {
		IOLog("PIEGfx: native verify retained framebuffer unavailable\n");
		return ENXIO;
	}
	if (!boot && self->fConsoleBuffer == NULL) {
		IOLog("PIEGfx: native verify console buffer missing\n");
		return ENXIO;
	}
	uint64_t length = (uint64_t)binding->row_bytes * binding->height;
	if (length == 0 || length > storage) {
		IOLog("PIEGfx: native verify console span exceeds retained storage\n");
		return ENXIO;
	}
	if (base > UINTPTR_MAX - length || physical > UINT64_MAX - length) {
		IOLog("PIEGfx: native verify console address range overflow\n");
		return ENXIO;
	}
	if (self->fTraceLogs) IOLog("PIEGfx: native phase=translations\n");
	for (uint64_t offset = 0; offset < length;) {
		uintptr_t virtualAddress = base + offset;
		ppnum_t page = pmap_find_phys(kernel_pmap, virtualAddress);
		if (page == 0) {
			IOLog("PIEGfx: native verify console page missing offset=%llu\n", (unsigned long long)offset);
			return ENXIO;
		}
		uint64_t address = ptoa_64(page) | (virtualAddress & PAGE_MASK);
		if (address != physical + offset) {
			IOLog("PIEGfx: native verify console physical span mismatch offset=%llu expected=%llx actual=%llx\n",
			    (unsigned long long)offset, (unsigned long long)(physical + offset), (unsigned long long)address);
			return ENXIO;
		}
		uint64_t run = PAGE_SIZE - (virtualAddress & PAGE_MASK);
		offset += run < length - offset ? run : length - offset;
	}
	if (self->fDE33Ready) {
		if (self->fTraceLogs) IOLog("PIEGfx: native phase=de33\n");
		if (!self->de33Restored()) {
			IOLog("PIEGfx: native verify DE33 restoration failed\n");
			return EIO;
		}
		return 0;
	}
	if (self->fOVLReady) {
		if (!self->ovlRestored()) {
			IOLog("PIEGfx: native verify OVL restoration failed\n");
			return EIO;
		}
		return 0;
	}
	if (self->fVOP2Ready) {
		if (self->fTraceLogs) IOLog("PIEGfx: native phase=vop2\n");
		bool restored = self->fVOP2Restored ? self->vop2Restored() : self->restoreVOP2(true);
		self->fVOP2Restored = false;
		if (!restored) {
			IOLog("PIEGfx: native verify VOP2 restoration failed\n");
			return EIO;
		}
		return 0;
	}
	if (!self->snapshotStorageCurrent(snapshot)) {
		IOLog("PIEGfx: native verify HVS snapshot storage changed\n");
		return EIO;
	}
	if (!self->snapshotHolds(snapshot)) {
		IOLog("PIEGfx: native verify HVS snapshot not running\n");
		return EIO;
	}
	if (self->fTraceLogs) IOLog("PIEGfx: native phase=hvs-wait\n");
	if (!self->waitDisplaySnapshot(snapshot)) {
		IOLog("PIEGfx: native verify HVS frame wait failed\n");
		return EIO;
	}
	if (!self->snapshotHolds(snapshot)) {
		IOLog("PIEGfx: native verify HVS snapshot changed after wait\n");
		return EIO;
	}
	return 0;
}

IOReturn
PIEGfxController::restoreNative(const ConsoleSnapshot *snapshot)
{
	if (!fNativeHeld) {
		return kIOReturnSuccess;
	}
	if (videoConsoleAbsent()) {
		IOLog("PIEGfx: no video console since boot; native ownership released without restoration\n");
		pie_console_native_release();
		fNativeHeld = false;
		if (fNativePinned) {
			fNativePinned = false;
			release();
		}
		return kIOReturnSuccess;
	}
	fRestoreSnapshot = snapshot;
	pie_console_copy_geometry_t binding = {}, restored = {};
	if (fTraceLogs) IOLog("PIEGfx: native phase=binding\n");
	pie_console_binding_get(&binding);
	if (fTraceLogs) IOLog("PIEGfx: native phase=restore\n");
	int error = binding.generation != 0 ? pie_console_native_restore(binding.generation,
	    verifyNativeConsole, this, &restored) : ENXIO;
	fRestoreSnapshot = NULL;
	if (error != 0) {
		if (!fNativePinned) {
			retain();
			fNativePinned = true;
		}
		IOLog("PIEGfx: native console restoration failed: %d; ownership retained\n", error);
		return error == ESTALE ? (IOReturn)kPIEBootFramebufferStale : error == ENOMEM ? kIOReturnNoMemory : kIOReturnNotReady;
	}
	if (fTraceLogs) IOLog("PIEGfx: native phase=done\n");
	fNativeHeld = false;
	if (fNativePinned) {
		fNativePinned = false;
		release();
	}
	return kIOReturnSuccess;
}
