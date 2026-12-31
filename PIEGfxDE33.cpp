/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include "PIEGfxController.h"
#include "PIEGfxAdreno.h"
#include "include/PIEBootFramebuffer.h"

static uint64_t
de33Interval(uint64_t nanoseconds)
{
	uint64_t interval = 0;
	nanoseconds_to_absolutetime(nanoseconds, &interval);
	return interval;
}

bool
PIEGfxController::displayReady(void) const
{
	if (fSoC == kPIEGfxSoCRK3566) {
		return fVOP2Ready;
	}
	if (fSoC == kPIEGfxSoCH700) {
		return fDE33Ready;
	}
	if (fSoC == kPIEGfxSoCMT8189) {
		return fOVLReady;
	}
	return fHVSMapping != NULL;
}

bool
PIEGfxController::initializeDE33(void)
{
	fDE33Lock = IOSimpleLockAlloc();
	fDE33WaitLock = IOLockAlloc();
	if (fDE33Lock == NULL || fDE33WaitLock == NULL || !captureDE33()) {
		IOLog("PIEGfx: DE33 display unavailable; copy fallback remains\n");
		return false;
	}
	Interrupt &line = fInterrupts[fBootMode.interruptIndex];
	fDE33Source = IOFilterInterruptEventSource::filterInterruptEventSource(this, de33Action, de33Filter,
	    line.node, (int)line.info.interruptIndex);
	if (fDE33Source == NULL || fInterruptWorkLoop->addEventSource(fDE33Source) != kIOReturnSuccess) {
		OSSafeReleaseNULL(fDE33Source);
		IOLog("PIEGfx: DE33 LCD0 observer unavailable\n");
		return false;
	}
	fDE33SourceAdded = true;
	fDE33Source->disable();
	line.internal = true;
	fDE33Ready = true;
	IOLog("PIEGfx: DE33 boot profile captured region=%u interrupt=%u guards=%u\n",
	    fBootMode.regionIndex, fBootMode.interruptIndex, fDE33GuardCount);
	return true;
}

bool
PIEGfxController::de33Line(uint32_t *line) const
{
	uint32_t debug;
	if (!de33Raw(PIE_DE33_LCD + 0xfc, &debug)) {
		return false;
	}
	*line = (debug >> 16) & 0xfffU;
	return *line < PIE_DE33_LINES;
}

bool
PIEGfxController::de33ObserveLocked(uint64_t now, bool signal)
{
	uint32_t status, debug;
	if (!de33Raw(PIE_DE33_LCD + 4, &status) || (status & PIE_DE33_VBLANK_PENDING) == 0) {
		return false;
	}
	de33Put(PIE_DE33_LCD + 4, status & ~PIE_DE33_VBLANK_PENDING);
	pie_de33_track_vblank(&fDE33Track);
	fDE33FrameTime = now;
	fDE33SpuriousRun = 0;
	if (de33Raw(PIE_DE33_LCD + 0xfc, &debug) && (debug & PIE_DE33_UNDERFLOW) != 0) {
		de33Put(PIE_DE33_LCD + 0xfc, debug & ~PIE_DE33_UNDERFLOW);
		fDE33Underflows++;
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
	if (signal && fDE33Source != NULL && (event || __c11_atomic_load(&fDE33Waiters, __ATOMIC_ACQUIRE) != 0)) {
		fDE33Source->signalInterrupt();
	}
	return event;
}

bool
PIEGfxController::de33Filter(OSObject *owner, IOFilterInterruptEventSource *source)
{
	PIEGfxController *self = (PIEGfxController *)owner;
	IOSimpleLockLock(self->fDE33Lock);
	uint64_t frame = self->fDE33Track.frame;
	uint32_t underflows = self->fDE33Underflows;
	bool event = self->de33ObserveLocked(mach_absolute_time(), false);
	bool observed = self->fDE33Track.frame != frame;
	bool stop = false;
	if (!observed) {
		self->fDE33Spurious++;
		stop = ++self->fDE33SpuriousRun > 16;
		if (stop) {
			self->fDE33Fault = true;
		}
	}
	bool report = stop || event || self->fDE33Underflows != underflows ||
	    (observed && __c11_atomic_load(&self->fDE33Waiters, __ATOMIC_ACQUIRE) != 0);
	IOSimpleLockUnlock(self->fDE33Lock);
	if (stop) {
		source->disable();
	}
	return report;
}

void
PIEGfxController::de33Action(OSObject *owner, IOInterruptEventSource *, int)
{
	PIEGfxController *self = (PIEGfxController *)owner;
	Interrupt &line = self->fInterrupts[self->fBootMode.interruptIndex];
	if (__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE)) {
		line.ready = true;
	}
	if (__c11_atomic_load(&self->fDE33Waiters, __ATOMIC_ACQUIRE) != 0) {
		IOLockLock(self->fDE33WaitLock);
		IOLockWakeup(self->fDE33WaitLock, &self->fDE33Waiters, false);
		IOLockUnlock(self->fDE33WaitLock);
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(self->fDE33Lock);
	uint32_t underflows = self->fDE33Underflows, spurious = self->fDE33SpuriousRun;
	bool fault = self->fDE33Fault;
	IOSimpleLockUnlockEnableInterrupt(self->fDE33Lock, state);
	uint64_t now = mach_absolute_time();
	if (underflows != self->fDE33UnderflowsLogged && now - self->fDE33UnderflowLogged >= de33Interval(1000000000ULL)) {
		IOLog("PIEGfx: DE33 LCD0 underflow count=%u\n", underflows);
		self->fDE33UnderflowsLogged = underflows;
		self->fDE33UnderflowLogged = now;
	}
	if (fault && spurious > 16) {
		IOLog("PIEGfx: DE33 LCD0 interrupt without vblank cause; observer stopped\n");
	}
	self->postInterrupts();
}

IOReturn
PIEGfxController::startDE33(void)
{
	if (!fDE33Ready || fDE33Source == NULL) {
		return kIOReturnNotReady;
	}
	if (fDE33Owned || fDE33Fault) {
		IOLog("PIEGfx: DE33 open refused owned=%u fault=%u\n", (unsigned)fDE33Owned, (unsigned)fDE33Fault);
		return kIOReturnNotReady;
	}
	uint32_t owned[PIE_DE33_OWNED_WORDS], status = 0;
	if (!de33GuardsUnchanged() || !de33ReadOwned(owned) || memcmp(owned, fDE33Image, sizeof(owned)) != 0 ||
	    !de33ProfileMatches()) {
		IOLog("PIEGfx: DE33 open refused: boot profile changed\n");
		return kIOReturnNotReady;
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
	bzero(&fDE33Track, sizeof(fDE33Track));
	bzero(fDE33Planes, sizeof(fDE33Planes));
	bzero(fDE33Layers, sizeof(fDE33Layers));
	bzero(fDE33Spans, sizeof(fDE33Spans));
	memcpy(fDE33Shadow, fDE33Image, sizeof(fDE33Shadow));
	fDE33Token = 0;
	fDE33HUDRevision = 0;
	fDE33SpuriousRun = 0;
	bool ok = de33Raw(PIE_DE33_LCD + 4, &status) &&
	    de33Put(PIE_DE33_LCD + 4, status & ~(PIE_DE33_VBLANK_ENABLE | PIE_DE33_VBLANK_PENDING));
	IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
	if (!ok) {
		return kIOReturnNotReady;
	}
	fDE33Source->enable();
	state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
	ok = de33Raw(PIE_DE33_LCD + 4, &status) &&
	    de33Put(PIE_DE33_LCD + 4, (status & 0x7fffU & ~PIE_DE33_VBLANK_PENDING) | PIE_DE33_VBLANK_ENABLE);
	fDE33FrameTime = mach_absolute_time();
	fDE33Observing = ok;
	IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
	uint64_t deadline = mach_absolute_time() + de33Interval(100000000ULL);
	uint64_t frames = 0;
	while (ok && mach_absolute_time() < deadline) {
		IOSleep(5);
		state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
		frames = fDE33Track.frame;
		IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
		if (frames >= 2) {
			break;
		}
	}
	if (!ok || frames < 2) {
		stopDE33Observer();
		IOLog("PIEGfx: DE33 LCD0 vblank observer did not start frames=%llu\n", (unsigned long long)frames);
		return kIOReturnNotReady;
	}
	fDE33Ownership++;
	fDE33Owned = true;
	fDE33Restored = false;
	IOLog("PIEGfx: DE33 native ownership=%llu taken\n", (unsigned long long)fDE33Ownership);
	return kIOReturnSuccess;
}

void
PIEGfxController::stopDE33Observer(void)
{
	if (fDE33Lock == NULL) {
		return;
	}
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
	uint32_t status;
	if (de33Raw(PIE_DE33_LCD + 4, &status)) {
		de33Put(PIE_DE33_LCD + 4, status & ~(PIE_DE33_VBLANK_ENABLE | PIE_DE33_VBLANK_PENDING));
	}
	fDE33Observing = false;
	IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
	if (fDE33Source != NULL) {
		fDE33Source->disable();
	}
	de33WakeWaiters();
}

void
PIEGfxController::de33WakeWaiters(void)
{
	if (fDE33WaitLock != NULL && __c11_atomic_load(&fDE33Waiters, __ATOMIC_ACQUIRE) != 0) {
		IOLockLock(fDE33WaitLock);
		IOLockWakeup(fDE33WaitLock, &fDE33Waiters, false);
		IOLockUnlock(fDE33WaitLock);
	}
}

void
PIEGfxController::stopDE33(void)
{
	if (fDE33Owned) {
		IOLog("PIEGfx: DE33 stop while owned; scanout state left in place\n");
	}
	stopDE33Observer();
	if (fDE33Source != NULL) {
		if (fDE33SourceAdded) {
			fInterruptWorkLoop->removeEventSource(fDE33Source);
			fDE33SourceAdded = false;
		}
		OSSafeReleaseNULL(fDE33Source);
	}
	fDE33Ready = false;
}

bool
PIEGfxController::internalInterruptMethod(uint32_t selector, uint32_t index, IOReturn *result)
{
	IOSimpleLock *lock = fSoC == kPIEGfxSoCH700 ? fDE33Lock :
	    fSoC == kPIEGfxSoCMT8189 && fOVLReady ? fOVLLock : NULL;
	if (lock == NULL || index != fBootMode.interruptIndex) {
		return false;
	}
	Interrupt &line = fInterrupts[index];
	*result = kIOReturnSuccess;
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(lock);
	switch (selector) {
	case kPIEGfxEnableInterrupt:
		__c11_atomic_store(&line.enabled, true, __ATOMIC_RELEASE);
		break;
	case kPIEGfxDisableInterrupt:
		__c11_atomic_store(&line.enabled, false, __ATOMIC_RELEASE);
		break;
	case kPIEGfxAckInterrupt:
		if (!__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE) || !line.delivered) {
			*result = kIOReturnNotReady;
			break;
		}
		line.delivered = false;
		line.ready = false;
		__c11_atomic_store(&line.pending, false, __ATOMIC_RELEASE);
		break;
	default:
		*result = kIOReturnUnsupported;
		break;
	}
	IOSimpleLockUnlockEnableInterrupt(lock, state);
	postInterrupts();
	return true;
}

void
PIEGfxController::de33State(PIEGfxDE33State *state)
{
	bzero(state, sizeof(*state));
	state->version = kPIEGfxDE33Version;
	state->size = sizeof(*state);
	state->generation = fBootMode.generation;
	state->ownership = fDE33Ownership;
	state->frameNanoseconds = kPIEGfxDE33FrameNanoseconds;
	if (fDE33Lock == NULL) {
		state->flags = kPIEGfxDE33StateFault;
		return;
	}
	IOInterruptState saved = IOSimpleLockLockDisableInterrupt(fDE33Lock);
	state->armed = fDE33Track.armed;
	state->applied = fDE33Track.applied;
	state->retired = fDE33Track.retired;
	state->frame = fDE33Track.frame;
	state->frameTime = fDE33FrameTime;
	state->appliedFrame = fDE33Track.appliedFrame;
	state->hudArmed = fDE33Track.hudArmed;
	state->hudApplied = fDE33Track.hudApplied;
	state->hudRetired = fDE33Track.hudRetired;
	state->underflows = fDE33Underflows;
	state->missedWindows = fDE33Missed + fDE33Unreached;
	state->retiring = fDE33Track.count;
	state->spurious = fDE33Spurious;
	bool observing = fDE33Observing;
	uint64_t last = fDE33FrameTime;
	state->flags = (fDE33Owned ? kPIEGfxDE33StateOwned : 0) | (fDE33Track.armed != 0 ? kPIEGfxDE33StateArmed : 0) |
	    (fDE33Fault ? kPIEGfxDE33StateFault : 0) | (fDE33Restored ? kPIEGfxDE33StateRestored : 0);
	IOSimpleLockUnlockEnableInterrupt(fDE33Lock, saved);
	if (observing && mach_absolute_time() - last > de33Interval(4ULL * kPIEGfxDE33FrameNanoseconds)) {
		state->flags |= kPIEGfxDE33StateObserverStalled;
	}
}

bool
PIEGfxController::de33WaitLine(const struct pie_de33_window &window, uint32_t frames)
{
	uint64_t deadline = mach_absolute_time() + de33Interval((uint64_t)frames * kPIEGfxDE33FrameNanoseconds);
	for (;;) {
		uint32_t line;
		if (!de33Line(&line)) {
			return false;
		}
		if (pie_de33_window_admits(&window, line)) {
			return true;
		}
		if (mach_absolute_time() >= deadline) {
			return false;
		}
		uint64_t wait = (uint64_t)pie_de33_lines_until(line, window.first) * PIE_DE33_LINE_NANOSECONDS;
		if (wait > 3000000ULL) {
			IOSleep((uint32_t)(wait / 1000000ULL) - 2);
		} else {
			IODelay(20);
		}
	}
}


IOReturn
PIEGfxController::de33Write(const uint32_t *words, uint64_t token, uint32_t hud,
    const struct pie_de33_span *spans, bool full, struct pie_de33_window *window)
{
	bool same = memcmp(words, fDE33Shadow, sizeof(fDE33Shadow)) == 0;
	bool windowed = full || (!same && !pie_de33_address_only(fDE33Shadow, words));
	struct pie_de33_put puts[PIE_DE33_PUTS];
	unsigned count = pie_de33_commit_order(fDE33Shadow, words, full, puts);
	struct pie_de33_window limits = pie_de33_write_window(windowed, count);
	if (window != NULL) {
		*window = limits;
	}
	uint64_t reach = mach_absolute_time() + de33Interval((uint64_t)PIE_DE33_REACH_FRAMES * kPIEGfxDE33FrameNanoseconds);
	for (unsigned attempt = 0; attempt < 12; attempt++) {
		if (window == NULL && attempt != 0 && mach_absolute_time() >= reach) {
			break;
		}
		if (window == NULL && !de33WaitLine(limits, PIE_DE33_REACH_FRAMES)) {
			continue;
		}
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
		de33ObserveLocked(mach_absolute_time(), true);
		uint32_t before = 0, after = 0;
		if (fDE33Fault || !de33Line(&before) || !pie_de33_window_admits(&limits, before)) {
			bool fault = fDE33Fault;
			IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
			if (fault) {
				return kIOReturnIOError;
			}
			if (window != NULL) {
				return kPIEGfxDE33WindowClosed;
			}
			continue;
		}
		if (fDE33Track.count + pie_de33_track_replaced(&fDE33Track, spans) > PIE_DE33_RETIRING) {
			IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
			return kIOReturnBusy;
		}
		uint32_t sram = 0;
		if (!de33Raw(PIE_DE33_SRAM, &sram) || (sram & PIE_DE33_SRAM_CPU) != 0) {
			fDE33Fault = true;
			IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
			de33WakeWaiters();
			IOLog("PIEGfx: DE33 SRAM C left the display before a commit; fault latched\n");
			return kIOReturnIOError;
		}
		bool ok = true;
		for (unsigned i = 0; i < count; i++) {
			ok = de33Put(pie_de33_owned_address(puts[i].index), puts[i].value) && ok;
		}
		bool held = de33Line(&after) &&
		    (windowed ? pie_de33_window_held(before, after) : pie_de33_address_held(before, after));
		pie_de33_track_write(&fDE33Track, token, hud, spans, !held);
		if (!ok) {
			fDE33Fault = true;
			IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
			de33WakeWaiters();
			IOLog("PIEGfx: DE33 register write failed\n");
			return kIOReturnIOError;
		}
		bool report = false;
		if (!held) {
			fDE33Missed++;
			uint64_t now = mach_absolute_time();
			report = now - fDE33MissedLogged >= de33Interval(1000000000ULL);
			if (report) {
				fDE33MissedLogged = now;
			}
		}
		IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
		if (report) {
			IOLog("PIEGfx: DE33 commit window missed line=%u..%u words=%u count=%u; applies a frame later\n", before,
			    after, count, fDE33Missed);
		} else if (fTraceLogs) {
			IOLog("PIEGfx: DE33 commit line=%u..%u words=%u\n", before, after, count);
		}
		memcpy(fDE33Shadow, words, sizeof(fDE33Shadow));
		uint32_t check[PIE_DE33_OWNED_WORDS];
		if (!de33ReadOwned(check) || memcmp(check, words, sizeof(check)) != 0) {
			state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
			fDE33Fault = true;
			IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
			de33WakeWaiters();
			IOLog("PIEGfx: DE33 register readback differs after commit\n");
			return kIOReturnIOError;
		}
		return kIOReturnSuccess;
	}
	de33CountUnreached();
	return kIOReturnBusy;
}

void
PIEGfxController::de33CountUnreached(void)
{
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
	uint32_t count = ++fDE33Unreached;
	uint64_t now = mach_absolute_time();
	bool report = now - fDE33UnreachedLogged >= de33Interval(1000000000ULL);
	if (report) {
		fDE33UnreachedLogged = now;
	}
	IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
	if (report) {
		IOLog("PIEGfx: DE33 window not reached; busy count=%u\n", count);
	}
}

void
PIEGfxController::de33CountContended(void)
{
	IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
	uint32_t count = ++fDE33Contended;
	uint64_t now = mach_absolute_time();
	bool report = now - fDE33ContendedLogged >= de33Interval(1000000000ULL);
	if (report) {
		fDE33ContendedLogged = now;
	}
	IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
	if (report) {
		IOLog("PIEGfx: DE33 submit waited for other methods past two frames; busy count=%u\n", count);
	}
}

bool
PIEGfxController::de33SleepFrame(uint64_t frame, uint64_t deadline)
{
	IOLockLock(fDE33WaitLock);
	__c11_atomic_fetch_add(&fDE33Waiters, 1, __ATOMIC_ACQ_REL);
	bool advanced = false;
	for (;;) {
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
		advanced = fDE33Track.frame != frame;
		bool stop = fDE33Fault || !fDE33Observing;
		IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
		if (advanced || stop || mach_absolute_time() >= deadline) {
			break;
		}
		IOLockSleepDeadline(fDE33WaitLock, &fDE33Waiters, deadline, THREAD_UNINT);
	}
	__c11_atomic_fetch_sub(&fDE33Waiters, 1, __ATOMIC_ACQ_REL);
	IOLockUnlock(fDE33WaitLock);
	return advanced;
}

bool
PIEGfxController::de33WaitWindow(const struct pie_de33_window &window, uint64_t reach, uint32_t *woke)
{
	bool slept = false;
	for (;;) {
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
		uint32_t line = 0;
		bool stop = fDE33Fault || !fDE33Observing;
		bool known = !stop && de33Line(&line);
		uint64_t frame = fDE33Track.frame;
		IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
		if (slept && known && woke != NULL) {
			*woke = line;
		}
		slept = false;
		if (stop || (known && pie_de33_window_admits(&window, line))) {
			return true;
		}
		uint64_t now = mach_absolute_time();
		if (now >= reach) {
			return false;
		}
		if (!known) {
			uint64_t retry = now + de33Interval(1000000ULL);
			de33SleepFrame(frame, retry < reach ? retry : reach);
			continue;
		}
		if (line > window.last) {
			de33SleepFrame(frame, reach);
			continue;
		}
		uint64_t wait = (uint64_t)pie_de33_lines_until(line, window.first) * PIE_DE33_LINE_NANOSECONDS;
		if (wait > PIE_DE33_SPIN_NANOSECONDS + PIE_DE33_LINE_NANOSECONDS) {
			uint64_t wake = now + de33Interval(wait - PIE_DE33_SPIN_NANOSECONDS);
			de33SleepFrame(frame, wake < reach ? wake : reach);
			slept = true;
		} else {
			IODelay(20);
		}
	}
}

IOReturn
PIEGfxController::de33SubmitWindow(PIEGfxUserClient *client, const PIEGfxDE33Plan *plan, PIEGfxDE33State *state)
{
	uint64_t reach = mach_absolute_time() + de33Interval((uint64_t)PIE_DE33_REACH_FRAMES * kPIEGfxDE33FrameNanoseconds);
	bool contended = false;
	uint32_t woke = UINT32_MAX;
	struct pie_de33_window waited = {};
	for (;;) {
		struct pie_de33_window limits = {}, *window = &limits;
		uint64_t called = mach_absolute_time(), entered = called, *enteredp = &entered;
		IOReturn result = clientMethod(client, ^IOReturn {
			*enteredp = mach_absolute_time();
			return de33Submit(client, plan, state, window);
		}, kPIEGfxDE33Submit);
		if (woke != UINT32_MAX && fTraceLogs) {
			IOLog("PIEGfx: DE33 wait woke line=%u window=%u..%u result=%#x\n", woke, waited.first, waited.last,
			    (uint32_t)result);
		}
		woke = UINT32_MAX;
		if (result != kPIEGfxDE33WindowClosed) {
			return result;
		}
		contended = entered >= reach;
		waited = limits;
		if (!de33WaitWindow(limits, reach, &woke)) {
			break;
		}
	}
	if (contended) {
		de33CountContended();
	} else {
		de33CountUnreached();
	}
	de33State(state);
	return kIOReturnBusy;
}

IOReturn
PIEGfxController::de33WriteRetry(const uint32_t *words, uint64_t token, uint32_t hud, bool full)
{
	struct pie_de33_span none[kPIEGfxDE33PlaneCount] = {};
	IOReturn result = kIOReturnBusy;
	for (unsigned attempt = 0; result == kIOReturnBusy && attempt < PIE_DE33_RESTORE_TRIES; attempt++) {
		result = de33Write(words, token, hud, none, full, NULL);
	}
	return result;
}

bool
PIEGfxController::de33WaitTrack(bool settled, uint64_t token, uint32_t milliseconds)
{
	uint64_t deadline = mach_absolute_time() + de33Interval((uint64_t)milliseconds * 1000000ULL);
	for (;;) {
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
		bool done = settled ? pie_de33_track_settled(&fDE33Track) : fDE33Track.applied >= token;
		bool fault = fDE33Fault;
		IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
		if (done || fault) {
			return done && !fault;
		}
		if (mach_absolute_time() >= deadline) {
			return false;
		}
		IOSleep(5);
	}
}

IOReturn
PIEGfxController::de33Resolve(PIEGfxUserClient *client, const PIEGfxDE33Plane *plane,
    struct pie_de33_layer *layer, struct pie_de33_span *span)
{
	bzero(layer, sizeof(*layer));
	bzero(span, sizeof(*span));
	if ((plane->flags & kPIEGfxDE33PlaneEnabled) == 0) {
		return kIOReturnSuccess;
	}
	PIEGfxMemoryObject *object = client->findMemory(plane->handle);
	if (object == NULL || object->info.target != kPIEGfxTargetDE33 || object->quarantined) {
		return kIOReturnBadArgument;
	}
	if (object->segments == NULL || object->info.segmentCount != 1 ||
	    (object->info.flags & kPIEGfxMemoryContiguous) == 0) {
		return kIOReturnNotPermitted;
	}
	const PIEGfxSegment &segment = object->segments[0];
	uint64_t length = segment.length < object->info.length ? segment.length : object->info.length;
	uint64_t bus, end;
	if (pie_de33_plane_bus(plane, segment.busAddress, length, &bus, &end) != PIE_DE33_PLAN_OK) {
		return kIOReturnBadArgument;
	}
	layer->enabled = true;
	layer->format = plane->format;
	layer->width = plane->width;
	layer->height = plane->height;
	layer->x = plane->x;
	layer->y = plane->y;
	layer->pitch = plane->pitch;
	layer->bus = bus;
	span->start = bus;
	span->end = end;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxController::de33Submit(PIEGfxUserClient *client, const PIEGfxDE33Plan *request, PIEGfxDE33State *state,
    struct pie_de33_window *window)
{
	PIEGfxDE33Plan plan;
	memcpy(&plan, request, sizeof(plan));
	IOReturn result = kIOReturnSuccess;
	if (!fDE33Ready) {
		result = kIOReturnNotReady;
	} else if (client != fDisplayClient || !fDE33Owned || (client->fExtensions & kPIEGfxExtensionDE33) == 0) {
		result = kIOReturnNotPermitted;
	} else if (fDE33Fault) {
		result = kIOReturnIOError;
	} else if (plan.generation != fBootMode.generation || plan.ownership != fDE33Ownership) {
		result = (IOReturn)kPIEBootFramebufferStale;
	} else if (pie_de33_plan_check(&plan, fDE33Token) != PIE_DE33_PLAN_OK) {
		result = kIOReturnBadArgument;
	}
	bool hudOnly = (plan.flags & kPIEGfxDE33PlanHUDOnly) != 0;
	if (result == kIOReturnSuccess && hudOnly && (fDE33Planes[kPIEGfxDE33PlanePrimary].flags & kPIEGfxDE33PlaneEnabled) == 0) {
		result = kIOReturnBadArgument;
	}
	PIEGfxDE33Plane planes[kPIEGfxDE33PlaneCount];
	struct pie_de33_layer layers[kPIEGfxDE33PlaneCount];
	struct pie_de33_span spans[kPIEGfxDE33PlaneCount];
	for (unsigned i = 0; result == kIOReturnSuccess && i < kPIEGfxDE33PlaneCount; i++) {
		planes[i] = hudOnly && i != kPIEGfxDE33PlaneHUD ? fDE33Planes[i] : plan.planes[i];
		result = de33Resolve(client, &planes[i], &layers[i], &spans[i]);
	}
	if (result == kIOReturnSuccess) {
		uint32_t words[PIE_DE33_OWNED_WORDS], current[PIE_DE33_OWNED_WORDS];
		pie_de33_encode(fDE33Image, layers, words);
		if (!de33GuardsUnchanged() || !de33ReadOwned(current) || memcmp(current, fDE33Shadow, sizeof(current)) != 0) {
			IOInterruptState saved = IOSimpleLockLockDisableInterrupt(fDE33Lock);
			fDE33Fault = true;
			IOSimpleLockUnlockEnableInterrupt(fDE33Lock, saved);
			de33WakeWaiters();
			IOLog("PIEGfx: DE33 guarded state changed outside PIEGfx; fault latched\n");
			result = kIOReturnIOError;
		} else {
			result = de33Write(words, plan.token, plan.hudRevision, spans, fDE33Token == 0, window);
		}
	}
	if (result == kIOReturnSuccess) {
		for (unsigned i = 0; i < kPIEGfxDE33PlaneCount && !fDE33RetainedReplaced; i++) {
			const struct pie_de33_span &old = fDE33Spans[i];
			if (old.start >= old.end || (old.start == spans[i].start && old.end == spans[i].end)) {
				continue;
			}
			for (PIEGfxMemoryObject *object = fRetainedMemory; object != NULL && !fDE33RetainedReplaced; object = object->next) {
				for (uint32_t s = 0; object->segments != NULL && s < object->info.segmentCount; s++) {
					uint64_t end;
					if (!pie_de33_add(object->segments[s].busAddress, object->segments[s].length, &end) ||
					    pie_de33_overlap(old.start, old.end, object->segments[s].busAddress, end)) {
						fDE33RetainedReplaced = true;
						break;
					}
				}
			}
		}
		fDE33Token = plan.token;
		fDE33HUDRevision = plan.hudRevision;
		memcpy(fDE33Planes, planes, sizeof(fDE33Planes));
		memcpy(fDE33Layers, layers, sizeof(fDE33Layers));
		memcpy(fDE33Spans, spans, sizeof(fDE33Spans));
	}
	de33State(state);
	return result;
}

bool
PIEGfxController::restoreDE33(void)
{
	if (!fDE33Ready || !fDE33Owned) {
		return fDE33Restored;
	}
	if (fDE33Fault) {
		IOLog("PIEGfx: DE33 restore refused after a fault; ownership and memory retained\n");
		return false;
	}
	uint32_t words[PIE_DE33_OWNED_WORDS], check[PIE_DE33_OWNED_WORDS];
	bool ok = de33GuardsUnchanged() && de33WaitTrack(true, 0, 250);
	if (ok && memcmp(fDE33Shadow, fDE33Image, sizeof(fDE33Shadow)) != 0) {
		pie_de33_encode_console(fDE33Image, words);
		uint64_t token = fDE33Token + 1;
		ok = de33WriteRetry(words, token, fDE33HUDRevision, true) == kIOReturnSuccess &&
		    de33WaitTrack(true, 0, 250);
		if (fTraceLogs) IOLog("PIEGfx: DE33 restore phase=disable result=%u\n", (unsigned)ok);
		fDE33Token = token++;
		ok = ok && de33WriteRetry(fDE33Image, token, 0, true) == kIOReturnSuccess && de33WaitTrack(true, 0, 250);
		if (fTraceLogs) IOLog("PIEGfx: DE33 restore phase=console result=%u\n", (unsigned)ok);
		if (ok) {
			fDE33Token = token;
		}
	}
	ok = ok && de33ReadOwned(check) && memcmp(check, fDE33Image, sizeof(check)) == 0 && de33ProfileMatches() &&
	    de33GuardsUnchanged();
	if (!ok) {
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
		fDE33Fault = true;
		IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
		de33WakeWaiters();
		IOLog("PIEGfx: DE33 restore failed; ownership and memory retained\n");
		return false;
	}
	stopDE33Observer();
	fDE33Owned = false;
	fDE33Restored = true;
	bzero(fDE33Planes, sizeof(fDE33Planes));
	bzero(fDE33Layers, sizeof(fDE33Layers));
	bzero(fDE33Spans, sizeof(fDE33Spans));
	IOLog("PIEGfx: DE33 console scanout restored ownership=%llu\n", (unsigned long long)fDE33Ownership);
	return true;
}

bool
PIEGfxController::de33Restored(void) const
{
	uint32_t check[PIE_DE33_OWNED_WORDS];
	return fDE33Ready && fDE33Restored && !fDE33Owned && !fDE33Fault && de33ReadOwned(check) &&
	    memcmp(check, fDE33Image, sizeof(check)) == 0 && de33ProfileMatches() && de33GuardsUnchanged();
}

bool
PIEGfxController::de33HardwareReferences(uint64_t start, uint64_t end, bool *unknown) const
{
	static const unsigned channels[] = { 0, 6, 7, 8 };
	*unknown = false;
	for (unsigned c = 0; c < sizeof(channels) / sizeof(channels[0]); c++) {
		unsigned p = channels[c], stride = p != 0 ? 0x20U : 0x30U;
		uint64_t overlay = pie_de33_overlay(p);
		uint32_t high = 0, bottomHigh = 0;
		if (p != 0 && (!de33Raw(overlay + 0x80, &high) || !de33Raw(overlay + 0x84, &bottomHigh))) {
			*unknown = true;
			return true;
		}
		for (unsigned l = 0; l < 4; l++) {
			uint32_t attr, size, pitch, top, bottom;
			if (!de33Raw(overlay + l * stride, &attr)) {
				*unknown = true;
				return true;
			}
			if ((attr & 1U) == 0) {
				continue;
			}
			if (p == 0 || !de33Raw(overlay + l * stride + 4, &size) || !de33Raw(overlay + l * stride + 0xc, &pitch) ||
			    !de33Raw(overlay + l * stride + 0x10, &top) || !de33Raw(overlay + l * stride + 0x14, &bottom)) {
				*unknown = true;
				return true;
			}
			uint64_t first, last;
			int slot = pie_de33_slot_span(attr, size, pitch, top, bottom, high >> (8U * l), bottomHigh >> (8U * l),
			    &first, &last);
			if (slot != PIE_DE33_SLOT_SPAN) {
				*unknown = true;
				return true;
			}
			if (pie_de33_overlap(start, end, first, last)) {
				return true;
			}
		}
	}
	return false;
}

uint64_t
PIEGfxController::retireDE33Batch(PIEGfxScanoutBatch *batch)
{
	uint64_t all = UINT64_MAX >> (64U - batch->count);
	if (fDE33Lock == NULL || (!fDE33Ready && !fDE33Owned && !fDE33Fault)) {
		return all;
	}
	if (!fDE33Ready) {
		return 0;
	}
	uint64_t safe = 0;
	for (unsigned attempt = 0; attempt < 4; attempt++) {
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fDE33Lock);
		struct pie_de33_track track = fDE33Track;
		bool fault = fDE33Fault;
		IOSimpleLockUnlockEnableInterrupt(fDE33Lock, state);
		if (fault || !de33GuardsUnchanged()) {
			return 0;
		}
		bool waiting = false;
		safe = all;
		for (uint32_t i = 0; i < batch->count; i++) {
			PIEGfxMemoryObject *object = batch->objects[i];
			for (uint32_t s = 0; object->segments != NULL && s < object->info.segmentCount; s++) {
				uint64_t start = object->segments[s].busAddress, end;
				if (!pie_de33_add(start, object->segments[s].length, &end)) {
					return 0;
				}
				bool live = false, retiring = false, unknown = false;
				for (unsigned n = 0; n < kPIEGfxDE33PlaneCount; n++) {
					live = live || pie_de33_overlap(start, end, track.live[n].start, track.live[n].end);
				}
				for (unsigned n = 0; n < track.count; n++) {
					retiring = retiring || pie_de33_overlap(start, end, track.retiring[n].start, track.retiring[n].end);
				}
				bool hardware = de33HardwareReferences(start, end, &unknown);
				if (unknown) {
					return 0;
				}
				if (live || retiring || hardware) {
					safe &= ~(1ULL << i);
					waiting = waiting || (retiring && !live);
				}
			}
		}
		uint32_t sram = 0;
		if (!de33Raw(PIE_DE33_SRAM, &sram) || (sram & PIE_DE33_SRAM_CPU) != 0) {
			return 0;
		}
		if (safe == all || !waiting) {
			return safe;
		}
		IOSleep(kPIEGfxDE33FrameNanoseconds / 1000000U + 1U);
	}
	return safe;
}

void
PIEGfxController::getTargetsExtended(PIEGfxInfoExtended *info, uint32_t role) const
{
	PIEGfxInfo base = {};
	getTargets(&base, role);
	info->conditions = base.conditions;
	info->targetCount = base.targetCount;
	for (uint32_t i = 0; i < base.targetCount; i++) {
		info->targets[i] = base.targets[i];
	}
	if (fSoC == kPIEGfxSoCH700 && fDisplayNode != NULL &&
	    (role == kPIEGfxRoleMetadata || role == kPIEGfxRoleDisplay)) {
		PIEGfxTarget &target = info->targets[info->targetCount++];
		target.device = kPIEGfxTargetDE33;
		target.roles = kPIEGfxRoleDisplay;
		target.dmaAddressMask = PIE_DE33_RAM_END - 1U;
		target.coherency = kPIEGfxNoncoherent;
		target.flags = fDE33Ready ? kPIEGfxTargetAvailable | kPIEGfxTargetRetirementReady | kPIEGfxTargetReachVerified : 0;
	}
	if (fSoC == kPIEGfxSoCMT8189 && fDisplayNode != NULL &&
	    (role == kPIEGfxRoleMetadata || role == kPIEGfxRoleDisplay)) {
		PIEGfxTarget &target = info->targets[info->targetCount++];
		target.device = kPIEGfxTargetOVL;
		target.roles = kPIEGfxRoleDisplay;
		target.dmaAddressMask = PIE_OVL_RAM_END - 1U;
		target.coherency = kPIEGfxNoncoherent;
		target.flags = fOVLReady ? kPIEGfxTargetAvailable | kPIEGfxTargetRetirementReady | kPIEGfxTargetReachVerified : 0;
	}
	if (fAdreno != NULL && (role == kPIEGfxRoleMetadata || role == kPIEGfxRoleGPU)) {
		PIEGfxTarget &target = info->targets[info->targetCount++];
		target.device = kPIEGfxTargetAdreno;
		target.roles = kPIEGfxRoleGPU;
		target.dmaAddressMask = kAdrenoAddressMask;
		target.coherency = kPIEGfxNoncoherent;
		target.flags = kPIEGfxTargetReachVerified |
		    (adrenoPowerState() != kPIEGfxUnknown ? kPIEGfxTargetAvailable | kPIEGfxTargetRetirementReady : 0);
	}
	if ((fDE33Ready || fOVLReady) && fHaveBootVideo) {
		info->conditions |= kPIEGfxConditionConsoleRecovery;
	}
	info->extensions = role == kPIEGfxRoleGPU ? gpuExtensions() :
	    role == kPIEGfxRoleMetadata ? de33Extensions() | ovlExtensions() | gpuExtensions() :
	    de33Extensions() | ovlExtensions();
}
