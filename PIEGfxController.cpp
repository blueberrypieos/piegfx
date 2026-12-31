/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */


#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/OSByteOrder.h>
#include <pie/rpi.h>
#include <pie/console.h>
#include <sys/errno.h>

#include "PIEGfxController.h"
#include "PIEGfxMedia.h"
#include "PIEGfxV3D.h"
#include "PIEGfxPlatform.h"

OSDefineMetaClassAndStructors(PIEGfxController, IOService);

IOReturn
PIEGfxController::gated(IOReturn (^work)(void))
{
	return fGate != NULL && fGateAdded ? fGate->runActionBlock(work) : kIOReturnNotReady;
}

IOReturn
PIEGfxController::clientMethod(PIEGfxUserClient *client, IOReturn (^work)(void), uint32_t selector)
{
	IOReturn result = gated(^IOReturn {
		while (!client->fClosed && !fStopping && client->fRegistered && (fMethodActive || fActiveCalls != 0)) {
			fGate->commandSleep(fMethodActive ? (void *)&fMethodActive : (void *)&fActiveCalls, THREAD_UNINT);
		}
		if (client->fClosed || fStopping || !client->fRegistered) {
			return kIOReturnNotOpen;
		}
		fMethodActive = true;
		fActiveMethod = selector;
		fDisplayCallsAllowed = false;
		return kIOReturnSuccess;
	});
	if (result != kIOReturnSuccess) {
		return result;
	}
	drainMaliFaultMappings();
	gated(^IOReturn {
		fDisplayCallsAllowed = client->fRole == kPIEGfxRoleDisplay && piegfx_display_wait(selector);
		if (fDisplayCallsAllowed) fGate->commandWakeup(&fMethodActive, false);
		return kIOReturnSuccess;
	});
	result = work();
	gated(^IOReturn {
		fDisplayCallsAllowed = false;
		while (fActiveCalls != 0) {
			fGate->commandSleep(&fActiveCalls, THREAD_UNINT);
		}
		if (selector == kPIEGfxFreeBuffer || selector == kPIEGfxReleaseSurface ||
		    selector == kPIEGfxReleaseMemoryBatch || selector == kPIEGfxGPUPower ||
		    selector == kPIEGfxConsoleShown || selector == kPIEGfxConsoleHidden) {
			retainedCommit();
		} else if (selector == kPIEGfxDE33Submit && result == kIOReturnSuccess && fDE33RetainedReplaced) {
			fDE33RetainedReplaced = false;
			retainedEvent(kPIEGfxRetainedDE33MS);
		} else if ((selector == kPIEGfxDE33Submit || selector == kPIEGfxOVLSubmit) && result == kIOReturnSuccess) {
			retainedCommit(kPIEGfxRetainedDE33MS);
		}
		return kIOReturnSuccess;
	});
	finishMethod();
	return result;
}

bool
PIEGfxController::maliDrainPending(void) const
{
	return __c11_atomic_load(&fMaliFaultPending, __ATOMIC_ACQUIRE) ||
	    __c11_atomic_load(&fMaliStuckPending, __ATOMIC_ACQUIRE);
}

bool
PIEGfxController::claimMaliDrain(void)
{
	if (fMethodActive || fActiveCalls != 0 || !maliDrainPending()) {
		return false;
	}
	fMethodActive = true;
	fActiveMethod = kPIEGfxMethodCount + 1;
	fDisplayCallsAllowed = false;
	return true;
}

void
PIEGfxController::finishMethod(void)
{
	bool finished = false, *finishedp = &finished;
	while (!finished) {
		drainMaliFaultMappings();
		gated(^IOReturn {
			if (maliDrainPending()) {
				return kIOReturnSuccess;
			}
			fMethodActive = false;
			fGate->commandWakeup(&fMethodActive, false);
			*finishedp = true;
			return kIOReturnSuccess;
		});
	}
}

IOReturn
PIEGfxController::activeCall(PIEGfxUserClient *client, IOReturn (^work)(void), uint32_t selector)
{
	bool drain = false, *drainp = &drain;
	bool display = client->fRole == kPIEGfxRoleDisplay && (selector == kPIEGfxReadRegisters ||
	    selector == kPIEGfxWriteRegisters || selector == kPIEGfxMaskedWriteRegisters);
	IOReturn result = gated(^IOReturn {
		uint64_t start = 0;
		uint32_t active = kPIEGfxMethodCount + 1;
		bool waited = false;
		while (!client->fClosed && !fStopping && client->fRegistered &&
		    ((fMethodActive && !(display && fDisplayCallsAllowed)) ||
		    (fActiveCalls != 0 && maliDrainPending()))) {
			if (!waited) {
				start = mach_absolute_time();
				waited = true;
			}
			active = fMethodActive && !(display && fDisplayCallsAllowed) ? fActiveMethod : kPIEGfxMethodCount + 1;
			fGate->commandSleep(&fMethodActive, THREAD_UNINT);
		}
		if (waited) {
			uint64_t nanoseconds = 0;
			absolutetime_to_nanoseconds(mach_absolute_time() - start, &nanoseconds);
			if (nanoseconds > 1000000ULL) {
				IOLog("PIEGfx: active call selector=%u %.32s waited_ns=%llu last_active=%u %.32s\n",
				    selector, piegfx_selector_name(selector), (unsigned long long)nanoseconds,
				    active, piegfx_selector_name(active));
			}
		}
		if (client->fClosed || fStopping || !client->fRegistered) {
			return kIOReturnNotOpen;
		}
		if (fActiveCalls == UINT32_MAX) {
			return kIOReturnNoResources;
		}
		fActiveCalls++;
		return kIOReturnSuccess;
	});
	if (result != kIOReturnSuccess) {
		return result;
	}
	result = work();
	gated(^IOReturn {
		fActiveCalls--;
		if (display && selector != kPIEGfxReadRegisters) {
			retainedCommit();
		}
		if (fActiveCalls == 0) {
			*drainp = claimMaliDrain();
			fGate->commandWakeup(&fActiveCalls, false);
			fGate->commandWakeup(&fMethodActive, false);
		}
		return kIOReturnSuccess;
	});
	if (drain) {
		finishMethod();
	}
	return result;
}

IOReturn
PIEGfxController::interruptCall(PIEGfxUserClient *client, uint32_t selector, uint32_t index)
{
	bool drain = false, *drainp = &drain;
	IOReturn result = gated(^IOReturn {
		if (client->fClosed || fStopping || !client->fRegistered) {
			return kIOReturnNotOpen;
		}
		if (fInterruptCalls == UINT32_MAX) {
			return kIOReturnNoResources;
		}
		fInterruptCalls++;
		return kIOReturnSuccess;
	});
	if (result != kIOReturnSuccess) {
		return result;
	}
	result = interruptGated(^IOReturn {
		if (index >= fInterruptCount) {
			return kIOReturnBadArgument;
		}
		if (fInterrupts[index].client != client) {
			return kIOReturnNotPermitted;
		}
		if (selector != kPIEGfxDisableInterrupt) {
			IOReturn status = client->displayStatus();
			if (status != kIOReturnSuccess) {
				return status;
			}
		}
		return interruptMethod(selector, index);
	});
	gated(^IOReturn {
		if (--fInterruptCalls == 0) {
			fGate->commandWakeup(&fInterruptCalls, false);
		}
		*drainp = claimMaliDrain();
		return kIOReturnSuccess;
	});
	if (drain) {
		finishMethod();
	}
	return result;
}

IOReturn
PIEGfxController::interruptGated(IOReturn (^work)(void))
{
	return fInterruptGate != NULL && fInterruptGateAdded ?
	    fInterruptGate->runActionBlock(work) : kIOReturnNotReady;
}

IOWorkLoop *
PIEGfxController::getWorkLoop(void) const
{
	return fWorkLoop;
}

bool
PIEGfxController::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	__c11_atomic_store(&fMaliRetiring, false, __ATOMIC_RELAXED);
	__c11_atomic_store(&fMaliRetirementFailed, false, __ATOMIC_RELAXED);
	__c11_atomic_store(&fMaliFaultPending, false, __ATOMIC_RELAXED);
	__c11_atomic_store(&fMaliFaultHandled, false, __ATOMIC_RELAXED);
	__c11_atomic_store(&fMaliStuckPending, false, __ATOMIC_RELAXED);
	fStarted = true;
	fWorkLoop = IOWorkLoop::workLoop();
	fGate = IOCommandGate::commandGate(this);
	fInterruptWorkLoop = IOWorkLoop::workLoop();
	fInterruptGate = IOCommandGate::commandGate(this);
	fRegisterLock = IOLockAlloc();
	fGPUSuspendLock = IOLockAlloc();
	fFirmwareLock = IORecursiveLockAlloc();
	uint32_t dwell = 0, trace = 0;
	fTraceLogs = PE_parse_boot_argn("piegfx_trace", &trace, sizeof(trace)) && trace != 0;
	if (PE_parse_boot_argn("piegfx_v3d_dwell", &dwell, sizeof(dwell))) {
		fV3DDwellMS = dwell > kPIEGfxV3DDwellMaxMS ? (uint32_t)kPIEGfxV3DDwellMaxMS : dwell;
		fTraceLogs = true;
		IOLog("PIEGfx: V3D phase dwell %u ms\n", fV3DDwellMS);
	}
	fRetainedWorkLoop = IOWorkLoop::workLoop();
	fRetainedTimer = IOTimerEventSource::timerEventSource(this, retainedTimerFired);
	fRetainedIntervalMS = kPIEGfxRetainedRetryMinMS;
	if (fWorkLoop == NULL || fGate == NULL || fInterruptWorkLoop == NULL ||
	    fInterruptGate == NULL || fRegisterLock == NULL || fGPUSuspendLock == NULL || fFirmwareLock == NULL ||
	    fRetainedWorkLoop == NULL ||
	    fRetainedTimer == NULL) {
		return false;
	}
	if (fWorkLoop->addEventSource(fGate) != kIOReturnSuccess) {
		return false;
	}
	fGateAdded = true;
	if (fInterruptWorkLoop->addEventSource(fInterruptGate) != kIOReturnSuccess) {
		return false;
	}
	fInterruptGateAdded = true;
	if (fRetainedWorkLoop->addEventSource(fRetainedTimer) != kIOReturnSuccess) {
		return false;
	}
	fRetainedTimerAdded = true;
	publishRetainedMemory();
	if (!discoverDevices()) {
		IOLog("PIEGfx: device discovery failed\n");
		return false;
	}
	logSharedInterrupts();
	if (fSoC == kPIEGfxSoCRK3566) {
        if (!initializeVOP2()) IOLog("PIEGfx: VOP2 unavailable; GPU service remains available\n");
        else if (!startDisplayWake()) IOLog("PIEGfx: no display resume events\n");
        fMedia = PIEGfxMedia::create(this);
        if (fMedia != NULL) {
            setProperty("IOPlatformSleepAction", 200ULL, 32);
            setProperty("IOPlatformWakeAction", 200ULL, 32);
        }
    } else if (fSoC == kPIEGfxSoCH700) {
        initializeDE33();
    } else if (fSoC == kPIEGfxSoCMT8189) {
        IOPMrootDomain *root = getPMRootDomain();
        if (root == NULL) return false;
        fSleepAssertion = root->createPMAssertion(kIOPMDriverAssertionCPUBit, kIOPMDriverAssertionLevelOn,
            this, "com.blueberrypieos.driver.PIEGfx.MT8189");
        if (fSleepAssertion == kIOPMUndefinedDriverAssertionID) {
            IOLog("PIEGfx: MT8189 could not prevent sleep\n");
            return false;
        }
        if (!initializeOVL()) IOLog("PIEGfx: MT8189 display unavailable, keeping console copy\n");
    } else if (simplePicture()) {
        IOLog("PIEGfx: SoC=%u: console copy%.16s\n", fSoC, fAdreno != NULL ? " and Adreno 650" : " only");
    } else if (!initializeConsole()) return false;
	registerService();
	IOLog("PIEGfx: SoC=%u, %u regions, %u interrupts\n", fSoC, fRegionCount, fInterruptCount);
	return true;
}

void
PIEGfxController::stop(IOService *provider)
{
	if (fMedia != NULL) {
		fMedia->stop();
	}
	if (fGateAdded) {
        gated(^IOReturn {
            fStopping = true;
            fGate->commandWakeup(&fMethodActive, false);
            return kIOReturnSuccess;
        });
        if (fRetainedTimerAdded) {
            fRetainedTimer->cancelTimeout();
            fRetainedWorkLoop->removeEventSource(fRetainedTimer);
            fRetainedTimerAdded = false;
        }
        stopDisplayWake();
        while (fClients != NULL) {
            PIEGfxUserClient *client = fClients;
            client->retain();
            releaseClient(client);
            client->release();
        }
        stopDE33();
        stopOVL();
		if (fNativeTouched || fGPUTouched) {
			retireGPU();
			releaseRetainedMemory();
		}
		stopConsole();
		if (fNativeHeld) {
			IOLog("PIEGfx: native release at stop\n");
			pie_console_set_graphics(false);
			pie_console_native_release();
			fNativeHeld = false;
		}
		if (fNativePinned) {
			fNativePinned = false;
			release();
		}
		if (fDisplayPowerHeld) {
			IOReturn power = piegfxVOPowerOff(this, &fDisplayPowerHeld);
			if (power != kIOReturnSuccess) {
				IOLog("PIEGfx: VO release failed at stop: %#x\n", (uint32_t)power);
			}
		}
        detachInterrupts();
		fWorkLoop->removeEventSource(fGate);
		fGateAdded = false;
	}
	if (fInterruptGateAdded) {
		fInterruptWorkLoop->removeEventSource(fInterruptGate);
		fInterruptGateAdded = false;
	}
	if (fStarted) {
		if (fSleepAssertion != kIOPMUndefinedDriverAssertionID) {
			getPMRootDomain()->releasePMAssertion(fSleepAssertion);
			fSleepAssertion = kIOPMUndefinedDriverAssertionID;
		}
		IOService::stop(provider);
		fStarted = false;
	}
}

void
PIEGfxController::free(void)
{
	OSSafeReleaseNULL(fMedia);
	detachInterrupts();
	if (fNativeTouched || fGPUTouched) {
		retireGPU();
	}
	if (fGateAdded) {
		fWorkLoop->removeEventSource(fGate);
		fGateAdded = false;
	}
	if (fInterruptGateAdded) {
		fInterruptWorkLoop->removeEventSource(fInterruptGate);
		fInterruptGateAdded = false;
	}
	if (fRetainedTimerAdded) {
		fRetainedTimer->cancelTimeout();
		fRetainedWorkLoop->removeEventSource(fRetainedTimer);
		fRetainedTimerAdded = false;
	}
	stopDisplayWake();
	OSSafeReleaseNULL(fDisplayWakeTimer);
	stopDE33();
	if (fDE33Lock != NULL) {
		IOSimpleLockFree(fDE33Lock);
		fDE33Lock = NULL;
	}
	if (fDE33WaitLock != NULL) {
		IOLockFree(fDE33WaitLock);
		fDE33WaitLock = NULL;
	}
	freeOVL();
	stopConsole(false);
	if (fConsoleAttached && fNativeHeld) {
		restoreBootConsole();
	}
	releaseDevices();
	OSSafeReleaseNULL(fGate);
	OSSafeReleaseNULL(fWorkLoop);
	OSSafeReleaseNULL(fInterruptGate);
	OSSafeReleaseNULL(fInterruptWorkLoop);
	OSSafeReleaseNULL(fRetainedTimer);
	OSSafeReleaseNULL(fRetainedWorkLoop);
	if (fRegisterLock != NULL) {
		IOLockFree(fRegisterLock);
	}
	if (fGPUSuspendLock != NULL) {
		IOLockFree(fGPUSuspendLock);
		fGPUSuspendLock = NULL;
	}
	if (fFirmwareLock != NULL) {
		IORecursiveLockFree(fFirmwareLock);
		fFirmwareLock = NULL;
	}
	if (!fConsoleAttached && !fConsoleScanoutRetained && !fV3DRetirementFailed) {
		__c11_atomic_store(&fConsoleGeneration, 0, __ATOMIC_RELEASE);
		OSSafeReleaseNULL(fConsoleBuffer);
	} else if (fConsoleBuffer != NULL) {
		IOLog("PIEGfx: retaining console storage after unconfirmed HVS, V3D or boot drawing retirement\n");
	}
	IOService::free();
}

IOReturn
PIEGfxController::newUserClient(task_t task, void *securityID, UInt32 type,
    OSDictionary *, IOUserClient **handler)
{
	if (handler == NULL) {
		return kIOReturnBadArgument;
	}
	*handler = NULL;
	if (type > kPIEGfxGPUClient && type != kPIEGfxMediaClient) {
		return kIOReturnBadArgument;
	}
	if (IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
		return kIOReturnNotPrivileged;
	}
	if (type == kPIEGfxMediaClient) {
		return fMedia != NULL ? fMedia->open(task, securityID, type, handler) : kIOReturnUnsupported;
	}
	return gated(^IOReturn {
		for (;;) {
			if (fStopping || isInactive()) {
				return kIOReturnNotReady;
			}
			if ((type == kPIEGfxGPUClient && fGPUClient != NULL) ||
			    (type == kPIEGfxDisplayClient && fDisplayClient != NULL)) {
				return kIOReturnExclusiveAccess;
			}
			if (type == kPIEGfxMetadataClient || (!fMethodActive && fActiveCalls == 0)) {
				break;
			}
			fGate->commandSleep(fMethodActive ? (void *)&fMethodActive : (void *)&fActiveCalls, THREAD_UNINT);
		}
        if (type != kPIEGfxMetadataClient && simplePicture() && (type != kPIEGfxGPUClient || fAdreno == NULL)) {
            return kIOReturnNotReady;
        }
        if (type == kPIEGfxDisplayClient && !displayReady()) {
            return kIOReturnNotReady;
        }
		PIEGfxUserClient *client = OSTypeAlloc(PIEGfxUserClient);
		if (client == NULL) {
			return kIOReturnNoMemory;
		}
		if (!client->initWith(this, task, securityID, type)) {
			client->fClosed = true;
			client->release();
			return kIOReturnNoMemory;
		}
		if (!client->attach(this)) {
			client->fClosed = true;
			client->release();
			return kIOReturnError;
		}
		if (!client->start(this)) {
			client->fClosed = true;
			client->detach(this);
			client->release();
			return kIOReturnError;
		}
		if (type == kPIEGfxDisplayClient) {
            IOReturn power = fSoC == kPIEGfxSoCRK3566 ? piegfxVOPowerOn(this, &fDisplayPowerHeld, false) : kIOReturnSuccess;
            if (power != kIOReturnSuccess) {
                client->fClosed = true;
                client->detach(this);
                client->release();
                return power;
            }
            int error = fNativeHeld ? 0 : pie_console_native_acquire();
            if (error != 0) {
                IOReturn released = !fNativeHeld ? piegfxVOPowerOff(this, &fDisplayPowerHeld) : kIOReturnSuccess;
                client->fClosed = true;
                client->detach(this);
                client->release();
                return released != kIOReturnSuccess ? released : error == EBUSY ? kIOReturnExclusiveAccess : kIOReturnNotReady;
            }
            IOReturn started = fSoC == kPIEGfxSoCH700 ? startDE33() :
                fSoC == kPIEGfxSoCMT8189 ? startOVL() : kIOReturnSuccess;
            if (started != kIOReturnSuccess) {
                if (fSoC == kPIEGfxSoCMT8189) {
                    fNativeHeld = true;
                    restoreNative(NULL);
                } else if (!fNativeHeld) {
                    pie_console_native_release();
                }
                client->fClosed = true;
                client->detach(this);
                client->release();
                return started;
            }
            fNativeHeld = true;
            client->fNativeAccess = true;
            fVOP2Restored = false;
            fDisplayClient = client;
            fNativeTouched = true;
        } else if (type == kPIEGfxGPUClient) {
            client->fGPUAccess = true;
            fGPUClient = client;
            fGPUTouched = true;
        }
        client->fNextClient = fClients;
        fClients = client;
        client->fRegistered = true;
        IOReturn result = type == kPIEGfxMetadataClient ? kIOReturnSuccess : attachInterrupts(client);
        if (result != kIOReturnSuccess) {
            releaseClient(client);
            client->detach(this);
            client->release();
            return result;
        }
        if (type != kPIEGfxMetadataClient && fRetainedMemory != NULL) {
            retainedEvent(0);
        }
        *handler = client;
		return kIOReturnSuccess;
	});
}

IOReturn
PIEGfxController::attachInterrupts(PIEGfxUserClient *client)
{
	bool powered = false;
    if (client->fRole == kPIEGfxRoleGPU) {
        powered = !fV3DRetirementFailed && v3dPowerStateExclusive() == kPIEGfxOn;
        allowV3DRegisters(powered);
    }
	return interruptGated(^IOReturn {
		if (client->fRole == kPIEGfxRoleGPU) fV3DInterruptsAllowed = powered;
		for (unsigned i = 0; i < fInterruptCount; i++) {
			Interrupt &line = fInterrupts[i];
			if (client->fRole != line.info.roles) {
				continue;
			}
            if (line.internal) {
                IOSimpleLock *lock = fSoC == kPIEGfxSoCH700 ? fDE33Lock :
                    fSoC == kPIEGfxSoCMT8189 ? fOVLLock : NULL;
                if (lock != NULL) {
                    IOInterruptState state = IOSimpleLockLockDisableInterrupt(lock);
                    __c11_atomic_store(&line.enabled, false, __ATOMIC_RELAXED);
                    __c11_atomic_store(&line.pending, false, __ATOMIC_RELAXED);
                    __c11_atomic_store(&line.count, 0, __ATOMIC_RELAXED);
                    __c11_atomic_store(&line.timestamp, 0, __ATOMIC_RELAXED);
                    __c11_atomic_store(&line.suppressed, 0, __ATOMIC_RELAXED);
                    line.suppressionLogged = false;
                    line.ready = false;
                    line.delivered = false;
                    IOSimpleLockUnlockEnableInterrupt(lock, state);
                }
                line.client = client;
                continue;
            }
			__c11_atomic_store(&line.enabled, false, __ATOMIC_RELAXED);
			__c11_atomic_store(&line.pending, false, __ATOMIC_RELAXED);
			__c11_atomic_store(&line.count, 0, __ATOMIC_RELAXED);
			__c11_atomic_store(&line.timestamp, 0, __ATOMIC_RELAXED);
			__c11_atomic_store(&line.suppressed, 0, __ATOMIC_RELAXED);
			line.suppressionLogged = false;
			line.ready = false;
			line.delivered = false;
			IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
			if (source == NULL) {
				source = IOFilterInterruptEventSource::filterInterruptEventSource(this,
				    interruptAction, interruptFilter, line.node, (int)line.info.interruptIndex);
				if (source == NULL) {
					detachInterrupts(client);
					return kIOReturnNoResources;
				}
				line.client = client;
				__c11_atomic_store(&line.source, source, __ATOMIC_RELEASE);
				IOReturn result = fInterruptWorkLoop->addEventSource(source);
				if (result != kIOReturnSuccess) {
					__c11_atomic_store(&line.source, NULL, __ATOMIC_RELEASE);
					source->release();
					detachInterrupts(client);
					return result;
				}
			}
			line.client = client;
			source->disable();
		}
		return kIOReturnSuccess;
	});
}

void
PIEGfxController::detachInterrupts(PIEGfxUserClient *client)
{
	if (fTraceLogs) IOLog("PIEGfx: detach role=%u phase=gate\n", client != NULL ? client->fRole : 0U);
	interruptGated(^IOReturn {
		if (client == NULL || client->fRole == kPIEGfxRoleGPU) fV3DInterruptsAllowed = false;
		for (unsigned i = 0; i < fInterruptCount; i++) {
			Interrupt &line = fInterrupts[i];
			if (client != NULL && line.client != client) continue;
            line.client = NULL;
            if (client && line.internal) {
                __c11_atomic_store(&line.enabled, false, __ATOMIC_RELEASE);
                IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
                if (fTraceLogs) IOLog("PIEGfx: detach irq=%u phase=mask-private\n", i);
                if (source) source->disable();
                __c11_atomic_store(&line.pending, false, __ATOMIC_RELEASE);
                line.ready = line.delivered = false;
                continue;
            }
			__c11_atomic_store(&line.enabled, false, __ATOMIC_RELEASE);
			IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
			if (source != NULL) {
				if (fTraceLogs) IOLog("PIEGfx: detach irq=%u phase=mask\n", i);
				source->disable();
			}
			if (source != NULL && client == NULL) {
				if (fTraceLogs) IOLog("PIEGfx: detach irq=%u phase=unlink\n", i);
				fInterruptWorkLoop->removeEventSource(source);
				__c11_atomic_store(&line.source, NULL, __ATOMIC_RELEASE);
				if (fTraceLogs) IOLog("PIEGfx: detach irq=%u phase=free\n", i);
				source->release();
			}
			__c11_atomic_store(&line.pending, false, __ATOMIC_RELEASE);
			line.ready = false;
			line.delivered = false;
		}
		return kIOReturnSuccess;
	});
	if (fTraceLogs) IOLog("PIEGfx: detach role=%u phase=done\n", client != NULL ? client->fRole : 0U);
}

IOReturn
PIEGfxController::releaseClient(PIEGfxUserClient *client)
{
	if (__c11_atomic_load(&client->fReleaseComplete, __ATOMIC_ACQUIRE)) {
		return client->fReleaseResult;
	}
	if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=admit\n", client->fRole);
	bool active = false, closing = false;
	bool *activep = &active, *closingp = &closing;
	IOReturn result = gated(^IOReturn {
		if (client->fClosed) {
			while (client->fRegistered) {
				fGate->commandSleep(&client->fRegistered, THREAD_UNINT);
			}
			return client->fReleaseResult;
		}
		client->fClosed = true;
		*activep = client->fRegistered;
		*closingp = true;
		fGate->commandWakeup(&fMethodActive, false);
		return kIOReturnSuccess;
	});
	if (result != kIOReturnSuccess || !closing) {
		return result;
	}
	if (active) {
		if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=interrupts\n", client->fRole);
		detachInterrupts(client);
		if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=calls\n", client->fRole);
		gated(^IOReturn {
			while (fInterruptCalls != 0) {
				fGate->commandSleep(&fInterruptCalls, THREAD_UNINT);
			}
			while (fMethodActive || fActiveCalls != 0) {
				fGate->commandSleep(fMethodActive ? (void *)&fMethodActive : (void *)&fActiveCalls, THREAD_UNINT);
			}
			fMethodActive = true;
			fActiveMethod = kPIEGfxReleaseDisplay;
			fDisplayCallsAllowed = false;
			return kIOReturnSuccess;
		});
	}
	if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=mappings\n", client->fRole);
	client->cleanup();
	if (active) {
        if (client->fGPUAccess) {
            if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=gpu\n", client->fRole);
            retireGPU();
        }
        const ConsoleSnapshot *restored = NULL;
        if (client->fNativeAccess) {
            if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=display\n", client->fRole);
            if (fDE33Ready) restoreDE33();
            else if (fOVLReady) restoreOVL();
            else if (fVOP2Ready) fVOP2Restored = restoreVOP2(true);
            else {
                restored = recoverDisplay(false, client->fClosingMemory);
                if (!snapshotHolds(restored)) restored = NULL;
                invalidateUnsafeRecovery(client->fClosingMemory);
            }
        }
        PIEGfxScanoutBatch::Observation observation = {};
        auto cleanup = [&] {
            if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=memory\n", client->fRole);
            cleanupMemory(client, &observation);
        };
        bool afterRestore = client->fNativeAccess && fVOP2Ready;
        if (!afterRestore) cleanup();
        if (client->fNativeAccess) {
            if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=console\n", client->fRole);
            if (fVOP2Ready || fDE33Ready || fOVLReady) pie_console_set_graphics(false);
            else restoreConsole(restored);
            result = restoreNative(restored);
            if (afterRestore) cleanup();
            retryRetainedMemory("console", true, afterRestore ? &observation : NULL);
            if (result == kIOReturnSuccess && fSoC == kPIEGfxSoCRK3566) {
                if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=vo-off\n", client->fRole);
                result = piegfxVOPowerOff(this, &fDisplayPowerHeld);
            }
        } else if (client->fRole != kPIEGfxRoleMetadata) {
            retryRetainedMemory("close", true, &observation);
        }
        client->fGPUAccess = false;

		bool finished = false, *finishedp = &finished;
		if (fTraceLogs) IOLog("PIEGfx: close role=%u phase=fault-drain\n", client->fRole);
		while (!finished) {
			drainMaliFaultMappings();
			gated(^IOReturn {
				if (maliDrainPending()) {
					return kIOReturnSuccess;
				}
				client->fNativeAccess = false;
				if (fGPUClient == client) fGPUClient = NULL;
				if (fDisplayClient == client) fDisplayClient = NULL;
				PIEGfxUserClient **link = &fClients;
				while (*link != NULL && *link != client) link = &(*link)->fNextClient;
				if (*link == client) *link = client->fNextClient;
				client->fReleaseResult = result;
				client->fRegistered = false;
				fMethodActive = false;
				fGate->commandWakeup(&fMethodActive, false);
				fGate->commandWakeup(&client->fRegistered, false);
				__c11_atomic_store(&client->fReleaseComplete, true, __ATOMIC_RELEASE);
				*finishedp = true;
				return kIOReturnSuccess;
			});
		}
	} else {
		client->fReleaseResult = result;
		__c11_atomic_store(&client->fReleaseComplete, true, __ATOMIC_RELEASE);
	}
	if (client->fRole != kPIEGfxRoleMetadata || result != kIOReturnSuccess || fTraceLogs) {
		IOLog("PIEGfx: close role=%u result=%#x\n", client->fRole, (uint32_t)result);
	}
	return result;
}

bool
PIEGfxController::interruptFilter(OSObject *owner, IOFilterInterruptEventSource *source)
{
	PIEGfxController *self = (PIEGfxController *)owner;
	source->disable();
	for (unsigned i = 0; i < self->fInterruptCount; i++) {
		Interrupt &line = self->fInterrupts[i];
		if (__c11_atomic_load(&line.source, __ATOMIC_ACQUIRE) != source) {
			continue;
		}
		bool observe = line.internal && __c11_atomic_load(&self->fVOP2Waiting, __ATOMIC_ACQUIRE);
		if (!__c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE)) {
			return observe;
		}
		if (observe && !self->vop2ClientInterrupt()) {
			return true;
		}
		__c11_atomic_fetch_add(&line.count, 1, __ATOMIC_RELAXED);
		bool clear = false;
		if (!__c11_atomic_compare_exchange_strong(&line.pending, &clear, true,
		    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			__c11_atomic_fetch_add(&line.suppressed, 1, __ATOMIC_RELAXED);
			return observe;
		}
		__c11_atomic_store(&line.timestamp, mach_absolute_time(), __ATOMIC_RELEASE);
		return true;
	}
	return false;
}

void
PIEGfxController::interruptAction(OSObject *owner, IOInterruptEventSource *source, int)
{
	PIEGfxController *self = (PIEGfxController *)owner;
	source->disable();
	for (unsigned i = 0; i < self->fInterruptCount; i++) {
		Interrupt &line = self->fInterrupts[i];
		if (__c11_atomic_load(&line.source, __ATOMIC_ACQUIRE) != source) {
			continue;
		}
		if (line.internal && __c11_atomic_load(&self->fVOP2Waiting, __ATOMIC_ACQUIRE)) {
			self->vop2FrameInterrupt();
		}
		if (__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE)) {
			if (line.node == self->fV3DNode) {
				uint64_t suppressed = __c11_atomic_load(&line.suppressed, __ATOMIC_RELAXED);
				if (suppressed != 0 && !line.suppressionLogged) {
					IOLog("PIEGfx: V3D IRQ %u suppressed %llu duplicate deliveries; source kept masked\n",
					    i, (unsigned long long)suppressed);
					line.suppressionLogged = true;
				}
				self->reportV3DFault(i);
			}
			line.ready = true;
		}
		break;
	}
	self->postInterrupts();
}

void
PIEGfxController::postInterrupts(void)
{
	for (unsigned i = 0; i < fInterruptCount; i++) {
		Interrupt &line = fInterrupts[i];
		if (line.client == NULL || !line.ready || !__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE) || line.delivered) {
			continue;
		}
		PIEGfxEvent event = {};
		event.index = i;
		event.count = __c11_atomic_load(&line.count, __ATOMIC_RELAXED);
		event.timestamp = __c11_atomic_load(&line.timestamp, __ATOMIC_ACQUIRE);
		if (!line.client->post(&event)) {
			continue;
		}
		line.delivered = true;
	}
}

IOReturn
PIEGfxController::interruptMethod(uint32_t selector, uint32_t index)
{
	if (index >= fInterruptCount) {
		return kIOReturnBadArgument;
	}
	IOReturn handled;
	if (internalInterruptMethod(selector, index, &handled)) {
		return handled;
	}
	Interrupt &line = fInterrupts[index];
	bool maliAck = line.node == fMaliNode && selector == kPIEGfxAckInterrupt &&
	    (!__c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE) || __c11_atomic_load(&fGPUSuspended, __ATOMIC_ACQUIRE) ||
	    __c11_atomic_load(&fMaliRetiring, __ATOMIC_ACQUIRE));
	if (line.node == fMaliNode && selector != kPIEGfxDisableInterrupt && !maliAck &&
	    (__c11_atomic_load(&fGPUSuspended, __ATOMIC_ACQUIRE) || maliPowerState() != kPIEGfxOn ||
	    __c11_atomic_load(&fMaliRetiring, __ATOMIC_ACQUIRE))) return kIOReturnNotReady;
	if ((line.node == fAdrenoNode || line.node == fAdrenoGMUNode) && selector == kPIEGfxEnableInterrupt &&
	    adrenoPowerState() != kPIEGfxOn) {
		return kIOReturnNotReady;
	}
	IOFilterInterruptEventSource *source = __c11_atomic_load(&line.source, __ATOMIC_ACQUIRE);
	if (source == NULL) {
		return kIOReturnNotReady;
	}
	if (line.node == fV3DNode && (selector == kPIEGfxEnableInterrupt ||
	    (selector == kPIEGfxAckInterrupt && __c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE))) &&
	    !fV3DInterruptsAllowed) {
		return kIOReturnNotReady;
	}
	source->disable();
	IOReturn result = kIOReturnSuccess;
	switch (selector) {
	case kPIEGfxEnableInterrupt:
		__c11_atomic_store(&line.enabled, true, __ATOMIC_RELEASE);
		break;
	case kPIEGfxDisableInterrupt:
		__c11_atomic_store(&line.enabled, false, __ATOMIC_RELEASE);
		break;
	case kPIEGfxAckInterrupt:
		if (!__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE) || !line.delivered) {
			result = kIOReturnNotReady;
			break;
		}
		line.delivered = false;
		line.ready = false;
		__c11_atomic_store(&line.pending, false, __ATOMIC_RELEASE);
		break;
	default:
		result = kIOReturnUnsupported;
		break;
	}
	if (line.internal && __c11_atomic_load(&fVOP2Waiting, __ATOMIC_ACQUIRE)) {
		vop2UpdateInterrupts();
		source->enable();
	} else if (__c11_atomic_load(&line.enabled, __ATOMIC_ACQUIRE) &&
	    !__c11_atomic_load(&line.pending, __ATOMIC_ACQUIRE) && !maliAck) {
		source->enable();
	}
	postInterrupts();
	return result;
}

IOReturn
PIEGfxController::gpuPower(uint32_t device, uint32_t operation)
{
    if (operation > kPIEGfxPowerReset) return kIOReturnBadArgument;
    if (device == kPIEGfxTargetV3D && fV3DNode) return v3dPowerMethod(operation);
    if (device == kPIEGfxTargetMali && fMaliNode) return maliPowerMethod(operation);
    if (device == kPIEGfxTargetAdreno && fAdreno) return adrenoPowerMethod(operation);
    return kIOReturnNotFound;
}

IOReturn
PIEGfxController::clockMethod(uint32_t selector, IOExternalMethodArguments *args)
{
    uint64_t clock = args->scalarInput[0];
    if (clock >= kPIEGfxClockCount) return kIOReturnBadArgument;
    if (simplePicture()) return kIOReturnUnsupported;
    static const uint32_t ids[] = { 4, 5, 13, 14, 16 };
    if (selector == kPIEGfxClockSetState) {
        uint64_t enabled = args->scalarInput[1];
        if (enabled > kPIEGfxOn) return kIOReturnBadArgument;
        if (fSoC != kPIEGfxSoCBCM2711 && fSoC != kPIEGfxSoCBCM2712) return kIOReturnUnsupported;
        if (clock == kPIEGfxClockGPU) return kIOReturnUnsupported;
        if (clock == kPIEGfxClockDisplay && fSoC != kPIEGfxSoCBCM2712) return kIOReturnUnsupported;
        if (enabled == kPIEGfxOff) return kIOReturnNotPermitted;
        uint32_t data[2] = { ids[clock], (uint32_t)enabled };
        IOReturn result = firmwareProperty(kPIEGfxFirmwareSetClockState, data, sizeof(data));
        if (result == kIOReturnSuccess && data[0] != ids[clock]) result = kIOReturnBadMessageID;
        if (result == kIOReturnSuccess && (data[1] & ~3U) != 0) result = kIOReturnBadMessageID;
        if (result == kIOReturnSuccess && (data[1] & 2U) != 0) result = kIOReturnNoDevice;
        if (result == kIOReturnSuccess) {
            data[0] = ids[clock]; data[1] = 0;
            result = firmwareProperty(kPIEGfxFirmwareGetClockState, data, sizeof(data));
            if (result == kIOReturnSuccess && data[0] != ids[clock]) result = kIOReturnBadMessageID;
            if (result == kIOReturnSuccess && (data[1] & ~3U) != 0) result = kIOReturnBadMessageID;
            if (result == kIOReturnSuccess && (data[1] & 2U) != 0) result = kIOReturnNoDevice;
        }
        if (result == kIOReturnSuccess && (data[1] & 1U) == 0) {
            data[0] = ids[clock]; data[1] = 0;
            result = firmwareProperty(kPIEGfxFirmwareGetClockRate, data, sizeof(data));
            if (result == kIOReturnSuccess && data[0] != ids[clock]) result = kIOReturnBadMessageID;
            if (result == kIOReturnSuccess && data[1] == 0) result = kIOReturnNotResponding;
        }
        if (result == kIOReturnSuccess) args->scalarOutput[0] = kPIEGfxOn;
        return result;
    }
    bool set = selector == kPIEGfxClockSet;
    uint64_t rate = set ? args->scalarInput[1] : 0;
    if (set && (!rate || rate > UINT32_MAX)) return kIOReturnBadArgument;
    PIEGfxClockInfo info = { kPIEGfxABIVersion, sizeof(info), (uint32_t)clock, 0, 0, 0, 0 };
    if (fSoC == kPIEGfxSoCRK3566 || fSoC == kPIEGfxSoCH700 || fSoC == kPIEGfxSoCMT8189) {
        if (clock != kPIEGfxClockGPU) return kIOReturnUnsupported;
        return maliClockMethod(selector, args);
    } else {
        if (clock == kPIEGfxClockDisplay && fSoC != kPIEGfxSoCBCM2712) return kIOReturnUnsupported;
        uint32_t data[3] = { ids[clock], (uint32_t)rate, 0 };
        if (set) {
            if (clock == kPIEGfxClockGPU) allowV3DRegisters(false);
            IOReturn result = firmwareProperty(kPIEGfxFirmwareSetClockRate, data, sizeof(data));
            if (result == kIOReturnSuccess && data[0] != ids[clock]) result = kIOReturnBadMessageID;
            if (result == kIOReturnSuccess && data[1] == 0) result = kIOReturnNotResponding;
            if (clock == kPIEGfxClockGPU) allowV3DInterrupts(!fV3DRetirementFailed && v3dPowerStateExclusive() == kPIEGfxOn);
            return result;
        }
        const uint32_t tags[] = { kPIEGfxFirmwareGetClockRate, 0x00030007U, kPIEGfxFirmwareGetMaxClockRate };
        uint64_t *values[] = { &info.rateHz, &info.minimumHz, &info.maximumHz };
        for (unsigned i = 0; i < 3; i++) {
            data[0] = ids[clock]; data[1] = 0;
            IOReturn result = firmwareProperty(tags[i], data, 8);
            if (result != kIOReturnSuccess) return result;
            if (data[0] != ids[clock]) return kIOReturnBadMessageID;
            *values[i] = data[1];
        }
        if (selector == kPIEGfxClockGet) {
            data[0] = ids[clock]; data[1] = 0;
            IOReturn result = firmwareProperty(kPIEGfxFirmwareGetClockState, data, 8);
            if (result == kIOReturnSuccess && data[0] == ids[clock] && (data[1] & 2U) == 0) {
                info.flags = kPIEGfxClockStateKnown;
                if ((data[1] & 1U) != 0) info.flags |= kPIEGfxClockStateOn;
            }
        }
    }
    if (!set) memcpy(args->structureOutput, &info, sizeof(info));
    return kIOReturnSuccess;
}

void
PIEGfxController::getTargets(PIEGfxInfo *info, uint32_t role) const
{
    if ((fSoC == kPIEGfxSoCRK3566 ? fVOP2Ready : fHVSMapping != NULL) && fHaveBootVideo)
        info->conditions |= kPIEGfxConditionConsoleRecovery;
    for (uint32_t device = 0; device < kPIEGfxTargetCount; device++) {
        IORegistryEntry *node = targetNode(device);
        bool display = piegfx_display_target(device);
        uint32_t roles = display ? kPIEGfxRoleDisplay : kPIEGfxRoleGPU;
        if (!node || (role != kPIEGfxRoleMetadata && role != roles)) continue;
        PIEGfxTarget &target = info->targets[info->targetCount++];
        target.device = device; target.roles = roles;
        target.dmaAddressMask = device == kPIEGfxTargetV3D ? v3dDMAMask() :
            device == kPIEGfxTargetMali ? piegfx_mali_dma_mask(fSoC) :
            device == kPIEGfxTargetHVS && fSoC == kPIEGfxSoCBCM2712 ? (1ULL << 40) - 1 : UINT32_MAX;
        target.coherency = kPIEGfxNoncoherent;
        if ((fSoC != kPIEGfxSoCH700 && fSoC != kPIEGfxSoCMT8189) || device != kPIEGfxTargetMali) {
            for (IORegistryEntry *entry = node; entry; entry = entry->getParentEntry(gIODTPlane))
                if (entry->getProperty("dma-coherent")) { target.coherency = kPIEGfxCoherent; break; }
        }
        bool ready = device == kPIEGfxTargetMali ? maliReleaseSupported() && !fMaliRetirementFailed :
            device == kPIEGfxTargetV3D ? v3dReleaseSupported() :
            device == kPIEGfxTargetVOP2 ? fVOP2Ready : fHVSMapping != NULL;
        target.flags = ready ? kPIEGfxTargetAvailable | kPIEGfxTargetRetirementReady : 0;
        if (device != kPIEGfxTargetV3D || fV3DPAWidth) target.flags |= kPIEGfxTargetReachVerified;
        if (device == kPIEGfxTargetHVS && ready) target.flags |= kPIEGfxTargetPlaneFormats;
    }
}

static bool
validRegisterOffset(const PIEGfxRegion &info, uint64_t offset)
{
	return (offset & 3U) == 0 && info.length >= sizeof(uint32_t) &&
	    offset <= info.length - sizeof(uint32_t);
}

static void
registerBarrier(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

IOReturn
PIEGfxController::readRegisters(IOExternalMethodArguments *args)
{
	if (args->structureInputDescriptor != NULL || args->structureOutputDescriptor != NULL ||
	    args->structureInput == NULL || args->structureOutput == NULL ||
	    args->structureInputSize != sizeof(PIEGfxReadRegistersRequest) ||
	    args->structureOutputSize != sizeof(PIEGfxRegisterValues)) {
		return kIOReturnBadArgument;
	}
	PIEGfxReadRegistersRequest request;
	memcpy(&request, args->structureInput, sizeof(request));
	if (request.region >= fRegionCount || request.count == 0 || request.count > kPIEGfxMaxRegisterCount) {
		return kIOReturnBadArgument;
	}
	const Region &region = fRegions[request.region];
	if (!validRegisterOffset(region.info, request.offset) ||
	    (uint64_t)request.count * sizeof(uint32_t) > region.info.length - request.offset) {
		return kIOReturnBadArgument;
	}
	if (region.mapping == NULL || !v3dRegistersAccessible(region) || !maliRegistersAccessible(region) ||
	    (region.adreno && adrenoPowerState() != kPIEGfxOn)) {
		return kIOReturnNotReady;
	}
	PIEGfxRegisterValues output = {};
	output.version = kPIEGfxABIVersion;
	output.size = sizeof(output);
	output.count = request.count;
	volatile const uint32_t *registers = (volatile const uint32_t *)
	    (region.mapping->getVirtualAddress() + (uintptr_t)request.offset);
	registerBarrier();
	for (uint32_t i = 0; i < request.count; i++) {
		output.values[i] = vop2ClientRead(region.mapping, (uint32_t)request.offset + i * 4U, registers[i]);
		registerBarrier();
	}
	memcpy(args->structureOutput, &output, sizeof(output));
	return kIOReturnSuccess;
}

IOReturn
PIEGfxController::writeRegisters(IOExternalMethodArguments *args, bool masked)
{
	size_t want = masked ? sizeof(PIEGfxMaskedWriteRegistersRequest) : sizeof(PIEGfxWriteRegistersRequest);
	if (args->structureInputDescriptor != NULL || args->structureOutputDescriptor != NULL ||
	    args->structureInput == NULL || args->structureInputSize != want || args->structureOutputSize != 0) {
		return kIOReturnBadArgument;
	}
	union {
		PIEGfxWriteRegistersRequest write;
		PIEGfxMaskedWriteRegistersRequest maskedWrite;
	} request;
	uint32_t index, count;
	if (masked) {
		memcpy(&request.maskedWrite, args->structureInput, want);
		index = request.maskedWrite.region;
		count = request.maskedWrite.count;
	} else {
		memcpy(&request.write, args->structureInput, want);
		index = request.write.region;
		count = request.write.count;
	}
	if (index >= fRegionCount || count == 0 || count > kPIEGfxMaxRegisterCount) {
		return kIOReturnBadArgument;
	}
	const Region &region = fRegions[index];
	for (uint32_t i = 0; i < count; i++) {
		uint64_t offset = masked ? request.maskedWrite.registers[i].offset : request.write.registers[i].offset;
		if (!validRegisterOffset(region.info, offset) || (!masked && request.write.registers[i].reserved != 0)) {
			return kIOReturnBadArgument;
		}
	}
	if (region.mapping == NULL || !v3dRegistersAccessible(region) || !maliRegistersAccessible(region) ||
	    (region.adreno && adrenoPowerState() != kPIEGfxOn)) {
		return kIOReturnNotReady;
	}
	for (uint32_t i = 0; i < count; i++) {
		uint64_t offset = masked ? request.maskedWrite.registers[i].offset : request.write.registers[i].offset;
		uint32_t value = masked ? request.maskedWrite.registers[i].value : request.write.registers[i].value;
		if (!v3dRegisterWriteAllowed(region, (uint32_t)offset, value, masked)) {
			return kIOReturnNotPermitted;
		}
	}
	registerBarrier();
	for (uint32_t i = 0; i < count; i++) {
		uint64_t offset = masked ? request.maskedWrite.registers[i].offset : request.write.registers[i].offset;
		volatile uint32_t *reg = (volatile uint32_t *)(region.mapping->getVirtualAddress() + (uintptr_t)offset);
		uint32_t value;
		if (masked) {
			const PIEGfxRegisterMaskedWrite &entry = request.maskedWrite.registers[i];
			uint32_t old = vop2ClientRead(region.mapping, (uint32_t)offset, *reg);
			registerBarrier();
			value = (old & ~entry.mask) | (entry.value & entry.mask);
		} else {
			value = request.write.registers[i].value;
		}
		if (region.mapping == fSMSMapping &&
		    ((offset == kV3DSMSREE && (value & kV3DSMSStateMask) == kV3DSMSReset) ||
		    (offset == kV3DSMSTEE && (value & (kV3DSMSPowerOff | kV3DSMSPowerOn)) != 0))) {
			IOLog("PIEGfx: V3D client SMS request offset=%x value=%08x\n", (unsigned)offset, value);
		}
		if (!vop2ClientWrite(region.mapping, (uint32_t)offset, value)) *reg = value;
		registerBarrier();
		recordV3DRegisterWrite(region, (uint32_t)offset, value);
	}
	return kIOReturnSuccess;
}
