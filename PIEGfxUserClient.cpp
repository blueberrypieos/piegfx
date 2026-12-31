/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */


#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOMultiMemoryDescriptor.h>
#include <IOSurface/IOSurfaceKernel.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <pie/console.h>
#include <pie/rpi.h>

#include "PIEGfxController.h"
#include "PIEGfxAccess.h"
#include "PIEGfxPlatform.h"
#include "PIEGfxV3D.h"
#include <sys/errno.h>

OSDefineMetaClassAndStructors(PIEGfxMemory, IOGeneralMemoryDescriptor);
OSDefineMetaClassAndStructors(PIEGfxUserClient, IOUserClient);

bool
PIEGfxMemory::initWith(IOMemoryDescriptor *backing, task_t task, IOOptionBits cache,
    OSObject *owner)
{
	if (backing == NULL || backing->getLength() == 0) {
		return false;
	}
	IOAddressRange range = {};
	range.length = backing->getLength();
	IOOptionBits flags = kIODirectionInOut | kIOMemoryThreadSafe;
	IOBufferMemoryDescriptor *buffer = OSDynamicCast(IOBufferMemoryDescriptor, backing);
	PIEGfxBuffer *pieces = OSDynamicCast(PIEGfxBuffer, owner);
	IOMemoryDescriptor *through = NULL;
	if (pieces != NULL && pieces->fPieces != NULL && pieces->fMemory == backing &&
	    OSDynamicCast(IOMultiMemoryDescriptor, backing) != NULL && cache != kIOMapDefaultCache) {
		through = backing;
	}
	if (buffer != NULL && cache != kIOMapDefaultCache) {
		range.address = (mach_vm_address_t)buffer->getBytesNoCopy();
		flags |= kIOMemoryTypeVirtual64 | kIOMemoryMapperNone | kIOMemoryPersistent;
		if (range.address == 0 ||
		    !IOGeneralMemoryDescriptor::initWithOptions(&range, 1, 0, kernel_task, flags)) {
			return false;
		}
	} else if (cache != kIOMapDefaultCache) {
		uint32_t count = 0;
		for (IOByteCount offset = 0; offset < range.length;) {
			IOByteCount length = 0;
			addr64_t address = backing->getPhysicalSegment(offset, &length, kIOMemoryMapperNone);
			length = length < range.length - offset ? length : range.length - offset;
			if (address == 0 || length == 0 || address > UINT64_MAX - length || count == UINT32_MAX) {
				return false;
			}
			offset += length;
			count++;
		}
		IOAddressRange *ranges = IONew(IOAddressRange, count);
		if (ranges == NULL) {
			return false;
		}
		IOByteCount offset = 0;
		for (uint32_t i = 0; i < count; i++) {
			IOByteCount length = 0;
			ranges[i].address = backing->getPhysicalSegment(offset, &length, kIOMemoryMapperNone);
			ranges[i].length = length < range.length - offset ? length : range.length - offset;
			if (ranges[i].address == 0 || ranges[i].length == 0 ||
			    ranges[i].address > UINT64_MAX - ranges[i].length) {
				IODelete(ranges, IOAddressRange, count);
				return false;
			}
			offset += ranges[i].length;
		}
		flags |= kIOMemoryTypePhysical64 | kIOMemoryMapperNone;
		bool okay = offset == range.length &&
		    IOGeneralMemoryDescriptor::initWithOptions(ranges, count, 0, NULL, flags);
		IODelete(ranges, IOAddressRange, count);
		if (!okay) {
			return false;
		}
	} else {
		fKernelMapping = backing->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapCopybackCache);
		if (fKernelMapping == NULL) {
			return false;
		}
		range.address = fKernelMapping->getAddress();
		flags |= kIOMemoryTypeVirtual64;
		if (!IOGeneralMemoryDescriptor::initWithOptions(&range, 1, 0, kernel_task, flags)) {
			return false;
		}
	}
	fBacking = backing;
	fBacking->retain();
	fThrough = through;
	fBackingOwner = owner;
	if (fBackingOwner != NULL) {
		fBackingOwner->retain();
	}
	fLock = IOLockAlloc();
	fTask = task;
	fCache = cache;
	return fLock != NULL;
}

void
PIEGfxMemory::free(void)
{
	IOMemoryMap *kernelMapping = fKernelMapping;
	IOMemoryDescriptor *backing = fBacking;
	OSObject *owner = fBackingOwner;
	if (fLock != NULL) {
		IOLockFree(fLock);
	}
	IOGeneralMemoryDescriptor::free();
	OSSafeReleaseNULL(kernelMapping);
	OSSafeReleaseNULL(backing);
	OSSafeReleaseNULL(owner);
}

IOMemoryMap *
PIEGfxMemory::makeMapping(IOMemoryDescriptor *owner, task_t task, IOVirtualAddress address,
    IOOptionBits options, IOByteCount offset, IOByteCount length)
{
	IOLockLock(fLock);
	if (__c11_atomic_load(&fRevoked, __ATOMIC_ACQUIRE) || task != fTask || current_task() != fTask ||
	    (options & kIOMapUnique) != 0 || fCreating ||
	    (fMappingBlocked && (options & kIOMapReference) == 0) ||
	    (fMapping != NULL && (options & kIOMapReference) == 0)) {
		IOLockUnlock(fLock);
		((IOMemoryMap *)address)->release();
		return NULL;
	}
	fCreating = true;
	IOLockUnlock(fLock);
	options = (options & ~kIOMapCacheMask) | fCache;
	bool unmapping = (options & kIOMapReference) != 0;
	IOMemoryMap *mapping = fThrough != NULL ?
	    fThrough->makeMapping(fThrough, task, address, options, offset, length) :
	    IOGeneralMemoryDescriptor::makeMapping(owner, task, address, options, offset, length);
	if (fThrough != NULL && mapping != NULL && !unmapping && mapping != (IOMemoryMap *)address) {
		mapping->release();
		mapping = NULL;
	}
	IOLockLock(fLock);
	if (fThrough != NULL && mapping != NULL && !unmapping && fMapping == NULL) {
		mapping->retain();
		fMapping = mapping;
	}
	bool revoked = __c11_atomic_load(&fRevoked, __ATOMIC_ACQUIRE);
	IOMemoryMap *held = NULL;
	if ((revoked || unmapping) && fMapping == mapping) {
		held = fMapping;
		fMapping = NULL;
	}
	IOLockUnlock(fLock);
	if ((revoked || unmapping) && mapping != NULL) {
		mapping->unmap();
	}
	OSSafeReleaseNULL(held);
	if (revoked && mapping != NULL) {
		mapping->release();
		mapping = NULL;
	}
	IOLockLock(fLock);
	fCreating = false;
	IOLockWakeup(fLock, &fCreating, false);
	IOLockUnlock(fLock);
	return mapping;
}

bool
PIEGfxMemory::setMappingAllowed(bool allowed)
{
	IOLockLock(fLock);
	fMappingBlocked = !allowed;
	bool idle = !fCreating && fMapping == NULL;
	IOLockUnlock(fLock);
	return allowed || idle;
}

IOReturn
PIEGfxMemory::doMap(vm_map_t map, IOVirtualAddress *address, IOOptionBits options,
    IOByteCount offset, IOByteCount length)
{
	if (__c11_atomic_load(&fRevoked, __ATOMIC_ACQUIRE)) {
		return kIOReturnNotOpen;
	}
	if (fThrough != NULL) {
		return kIOReturnUnsupported;
	}
	return IOGeneralMemoryDescriptor::doMap(map, address, options, offset, length);
}

IOMemoryDescriptor *
PIEGfxMemory::mappedDescriptor(void)
{
	return fThrough != NULL ? fThrough : this;
}

void
PIEGfxMemory::addMapping(IOMemoryMap *mapping)
{
	IOGeneralMemoryDescriptor::addMapping(mapping);
	IOLockLock(fLock);
	if (fMapping == NULL) {
		mapping->retain();
		fMapping = mapping;
	}
	IOLockUnlock(fLock);
}

void
PIEGfxMemory::revoke(void)
{
	if (fLock == NULL) {
		return;
	}
	if (__c11_atomic_exchange(&fRevoked, true, __ATOMIC_ACQ_REL)) {
		return;
	}
	IOLockLock(fLock);
	while (fCreating) {
		IOLockSleep(fLock, &fCreating, THREAD_UNINT);
	}
	IOMemoryMap *mapping = fMapping;
	fMapping = NULL;
	IOLockUnlock(fLock);
	redirect(NULL, true);
	if (mapping != NULL) {
		IOReturn result = mapping->unmap();
		if (result != kIOReturnSuccess) {
			IOLog("PIEGfx: mapping unmap failed: 0x%x\n", result);
		}
		mapping->release();
	}
	redirect(NULL, false);
}

const PIEGfxUserClient::Method PIEGfxUserClient::sMethods[kPIEGfxMethodCount] = {
#define PIEGFX_DISPATCH(name, roles, si, in, so, out) { { &s##name, si, in, so, out }, roles },
#define PIEGFX_EMPTY(index) {},
    PIEGFX_METHOD_TABLE(PIEGFX_DISPATCH, PIEGFX_EMPTY)
#undef PIEGFX_EMPTY
#undef PIEGFX_DISPATCH
};

bool
PIEGfxUserClient::initWith(PIEGfxController *controller, task_t task, void *securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(task, securityID, type)) {
		return false;
	}
	fController = controller;
	fController->retain();
	fTask = task;
	fReleaseResult = kIOReturnSuccess;
	fMemoryLimit = kPIEGfxClientMemoryLimit;
	__c11_atomic_store(&fReleaseComplete, false, __ATOMIC_RELAXED);
	fRole = 1U << type;
	if (type == kPIEGfxMetadataClient) return true;
	if (!setProperty(kIOUserClientDefaultLockingKey, kOSBooleanFalse) ||
	    !setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse)) {
		return false;
	}
	fQueue = IOSharedDataQueue::withEntries(kPIEGfxQueueEntries, sizeof(PIEGfxEvent));
	if (fQueue == NULL) {
		return false;
	}
	IOMemoryDescriptor *backing = fQueue->getMemoryDescriptor();
	fQueueMemory = OSTypeAlloc(PIEGfxMemory);
	bool okay = backing != NULL && fQueueMemory != NULL &&
	    fQueueMemory->initWith(backing, task, kIOMapDefaultCache);
	OSSafeReleaseNULL(backing);
	return okay;
}

IOReturn
PIEGfxUserClient::close(void)
{
	IOReturn result = kIOReturnSuccess;
	if (fController != NULL) {
		result = fController->releaseClient(this);
	}
	terminate();
	return result;
}

IOReturn
PIEGfxUserClient::clientClose(void)
{
	return close();
}

IOReturn
PIEGfxUserClient::clientDied(void)
{
	return close();
}

void
PIEGfxUserClient::revokeMemory(PIEGfxMemory *memory)
{
	if (memory == NULL) {
		return;
	}
	memory->revoke();
	IOMemoryDescriptor *mapped = memory->mappedDescriptor();
	IOMemoryMap *mapping;
	while ((mapping = removeMappingForDescriptor(mapped)) != NULL) {
		IOReturn result = mapping->unmap();
		if (result != kIOReturnSuccess) {
			IOLog("PIEGfx: mapping unmap failed: 0x%x\n", result);
		}
		mapping->release();
	}
}

void
PIEGfxUserClient::cleanupNotifications(void)
{
	IOSharedDataQueue *queue = NULL, **queuep = &queue;
	PIEGfxMemory *memory = NULL, **memoryp = &memory;
	mach_port_t port = MACH_PORT_NULL, *portp = &port;
	auto detach = ^IOReturn {
		fNotificationsClosed = true;
		if (fQueue != NULL) {
			fQueue->setNotificationPort(MACH_PORT_NULL);
		}
		*queuep = fQueue;
		fQueue = NULL;
		*memoryp = fQueueMemory;
		fQueueMemory = NULL;
		*portp = fPort;
		fPort = MACH_PORT_NULL;
		return kIOReturnSuccess;
	};
	if (fController == NULL || fController->interruptGated(detach) != kIOReturnSuccess) {
		detach();
	}
	if (port != MACH_PORT_NULL) {
		releaseNotificationPort(port);
	}
	revokeMemory(memory);
	OSSafeReleaseNULL(memory);
	OSSafeReleaseNULL(queue);
}

void
PIEGfxUserClient::cleanup(void)
{
	cleanupNotifications();
	MemoryObject *gpuOnly = NULL;
	MemoryObject **displayTail = &fClosingMemory;
	for (uint32_t i = 0; i < fHandles.capacity; i++) {
		for (MemoryObject *object = fHandles.buckets[i]; object != NULL; object = object->hashNext) {
			revokeMemory(object->memory);
			OSSafeReleaseNULL(object->memory);
			if (object->engineMask() & kPIEGfxDisplayEngines) {
				*displayTail = object;
				displayTail = &object->next;
			} else {
				object->next = gpuOnly;
				gpuOnly = object;
			}
		}
	}
	*displayTail = gpuOnly;
	for (unsigned i = 0; i < kPIEGfxMaxRegions; i++) {
		revokeMemory(fRegionMemory[i]);
		OSSafeReleaseNULL(fRegionMemory[i]);
	}
}

void
PIEGfxUserClient::free(void)
{
	if (!fClosed && fController != NULL) {
		fController->releaseClient(this);
	}
	cleanup();
	while (fClosingMemory != NULL) {
		MemoryObject *object = fClosingMemory;
		unlinkMemory(object);
		fController->retainMemory(&object, 1, "connection cleanup could not enter the controller gate");
	}
	OSSafeReleaseNULL(fController);
	IOUserClient::free();
}

IOReturn
PIEGfxUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    IOExternalMethodDispatch *, OSObject *, void *)
{
    if (current_task() != fTask) return kIOReturnNotPermitted;
    if (!args || args->structureInputDescriptor || args->structureOutputDescriptor ||
        args->asyncWakePort != MACH_PORT_NULL ||
        (args->structureInputSize && !args->structureInput) ||
        (args->structureOutputSize && !args->structureOutput)) return kIOReturnBadArgument;
	if (selector >= kPIEGfxMethodCount || sMethods[selector].roles == 0 ||
	    (selector >= kPIEGfxOVLSubmit && selector <= kPIEGfxOVLGetState &&
	        !piegfx_target_valid(fController->fSoC, kPIEGfxTargetOVL)) ||
	    (selector >= kPIEGfxAdrenoZap && selector <= kPIEGfxAdrenoGetState &&
	        !piegfx_target_valid(fController->fSoC, kPIEGfxTargetAdreno))) {
		return kIOReturnUnsupported;
	}
	if ((sMethods[selector].roles & fRole) == 0) return kIOReturnNotPermitted;
	return IOUserClient::externalMethod(selector, args,
	    (IOExternalMethodDispatch *)&sMethods[selector].dispatch, this, NULL);
}

bool
PIEGfxUserClient::resourceAllowed(uint32_t selector, IOExternalMethodArguments *args) const
{
    switch (selector) {
    case kPIEGfxAllocateBuffer:
    case kPIEGfxImportSurface: {
        uint32_t target = selector == kPIEGfxAllocateBuffer ?
            ((const PIEGfxAllocateBufferRequest *)args->structureInput)->target :
            ((const PIEGfxImportSurfaceRequest *)args->structureInput)->target;
        bool display = piegfx_target_valid(fController->fSoC, target) && piegfx_display_target(target);
        return fRole == kPIEGfxRoleGPU ? !display : display;
    }
    case kPIEGfxReadRegisters:
    case kPIEGfxWriteRegisters:
    case kPIEGfxMaskedWriteRegisters: {
        uint32_t index = *(const uint32_t *)args->structureInput;
        return index < fController->fRegionCount &&
            fRole == fController->fRegions[index].info.roles;
    }
    case kPIEGfxClockGet:
    case kPIEGfxClockRange:
        if (fRole == kPIEGfxRoleMetadata) return true;
        return fRole == (args->scalarInput[0] == kPIEGfxClockGPU ? kPIEGfxRoleGPU : kPIEGfxRoleDisplay);
    case kPIEGfxClockSet:
    case kPIEGfxClockSetState:
        return fRole == (args->scalarInput[0] == kPIEGfxClockGPU ? kPIEGfxRoleGPU : kPIEGfxRoleDisplay);
    default: return true;
    }
}

IOReturn
PIEGfxUserClient::displayStatus(void) const
{
	if (fRole != kPIEGfxRoleDisplay || fController->fSoC != kPIEGfxSoCRK3566) {
		return kIOReturnSuccess;
	}
	pie_rk_power_domain_info_t info = {};
	IOReturn result = piegfxGraphicsState(PIE_RK_PD_VO, &info);
	if (result != kIOReturnSuccess) {
		return result;
	}
	return info.state == PIE_RK_POWER_ON && info.references != 0 ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn
PIEGfxUserClient::dispatch(uint32_t selector, IOExternalMethodArguments *args)
{
    if (!resourceAllowed(selector, args)) return kIOReturnNotPermitted;
	if (selector == kPIEGfxReleaseDisplay) {
		return fRole == kPIEGfxRoleDisplay ? fController->releaseClient(this) : kIOReturnNotPermitted;
	}
	if (selector == kPIEGfxEnableInterrupt || selector == kPIEGfxDisableInterrupt ||
	    selector == kPIEGfxAckInterrupt) {
		if (args->scalarInput[0] > UINT32_MAX) {
			return kIOReturnBadArgument;
		}
		return fController->interruptCall(this, selector, (uint32_t)args->scalarInput[0]);
	}
	if (selector == kPIEGfxGPUSuspendAck) {
		return fController->gpuSuspendAck(this, args->scalarInput[0], args->scalarInput[1]);
	}
	IOReturn status = displayStatus();
	if (status != kIOReturnSuccess) {
		return status;
	}
	if (selector == kPIEGfxReadRegisters || selector == kPIEGfxWriteRegisters ||
	    selector == kPIEGfxMaskedWriteRegisters) {
		return fController->activeCall(this, ^IOReturn {
			auto access = ^IOReturn {
				IOLockLock(fController->fRegisterLock);
				IOReturn result = selector == kPIEGfxReadRegisters ? fController->readRegisters(args) :
				    fController->writeRegisters(args, selector == kPIEGfxMaskedWriteRegisters);
				IOLockUnlock(fController->fRegisterLock);
				return result;
			};
			return fRole == kPIEGfxRoleDisplay && fController->fSoC == kPIEGfxSoCRK3566 ?
			    fController->interruptGated(access) : access();
		}, selector);
	}
	if (selector == kPIEGfxDE33Submit) {
		return fController->de33SubmitWindow(this, (const PIEGfxDE33Plan *)args->structureInput,
		    (PIEGfxDE33State *)args->structureOutput);
	}
	if (selector == kPIEGfxGPUPower && args->scalarInput[0] == kPIEGfxTargetV3D &&
	    args->scalarInput[1] == kPIEGfxPowerOn) {
		fController->waitV3DSettle();
	}
	return fController->clientMethod(this, ^IOReturn {
		PIEGfxScanoutFailure failure = {};
		IOReturn result = dispatchSlow(selector, args, &failure);
		if (result == kIOReturnBusy && (selector == kPIEGfxFreeBuffer ||
		    selector == kPIEGfxReleaseSurface || selector == kPIEGfxSetConsoleMode ||
		    selector == kPIEGfxConsoleShown)) {
			uint32_t handle = selector == kPIEGfxSetConsoleMode || selector == kPIEGfxConsoleShown ?
			    fConsoleHandle : (uint32_t)args->scalarInput[0];
			fController->logBusy(selector, handle, failure);
		}
		return result;
	}, selector);
}

IOReturn
PIEGfxUserClient::dispatchSlow(uint32_t selector, IOExternalMethodArguments *args,
    PIEGfxScanoutFailure *failure)
{
	if (selector == kPIEGfxGetInfo || selector == kPIEGfxGetInfoExtended) {
		if (fRole != kPIEGfxRoleDisplay && fController->fMaliNode) {
			fController->prepareMali();
		}
		uint32_t regions = 0, interrupts = 0;
		for (uint32_t i = 0; i < fController->fRegionCount; i++) {
            uint32_t role = fController->fRegions[i].info.roles;
            if (fRole == kPIEGfxRoleMetadata || fRole == role) regions++;
        }
        for (uint32_t i = 0; i < fController->fInterruptCount; i++) {
            uint32_t role = fController->fInterrupts[i].info.roles;
            if (fRole == kPIEGfxRoleMetadata || fRole == role) interrupts++;
        }
		if (selector == kPIEGfxGetInfoExtended) {
			PIEGfxInfoExtended *info = (PIEGfxInfoExtended *)args->structureOutput;
			bzero(info, sizeof(*info));
			info->version = kPIEGfxInfoExtendedVersion;
			info->size = sizeof(*info);
			info->soc = fController->fSoC;
			info->regionCount = regions;
			info->interruptCount = interrupts;
			fController->getTargetsExtended(info, fRole);
			return kIOReturnSuccess;
		}
		PIEGfxInfo *info = (PIEGfxInfo *)args->structureOutput;
		bzero(info, sizeof(*info));
		info->version = kPIEGfxABIVersion;
		info->size = sizeof(*info);
		info->soc = fController->fSoC;
		info->regionCount = regions;
		info->interruptCount = interrupts;
        fController->getTargets(info, fRole);
		return kIOReturnSuccess;
	}
	switch (selector) {
    case kPIEGfxGetBootMode: {
        PIEGfxBootMode mode = fController->fBootMode;
        bool full = fController->fSoC == kPIEGfxSoCRK3566 ||
            ((fController->fSoC == kPIEGfxSoCH700 || fController->fSoC == kPIEGfxSoCMT8189) &&
            fController->fBootDisplayReady);
        if (!full) {
            if (!fController->fHaveBootVideo) return kIOReturnNotReady;
            const PE_Video &video = fController->fBootVideo;
            mode.version = kPIEGfxABIVersion; mode.size = sizeof(mode);
            mode.width = video.v_width; mode.height = video.v_height;
            mode.stride = video.v_rowBytes; mode.format = video.v_depth;
        } else if (!fController->fBootDisplayReady) return kIOReturnNotReady;
        memcpy(args->structureOutput, &mode, sizeof(mode));
        return kIOReturnSuccess;
    }
	case kPIEGfxAllocateBuffer:
		return allocateBuffer(args);
	case kPIEGfxImportSurface:
		return importSurface(args);
	case kPIEGfxMemoryLimit:
		return memoryLimit(args);
	case kPIEGfxSyncBuffer:
        return syncBuffer(args);
	case kPIEGfxGetSegments:
		return getSegments(args);
	case kPIEGfxReleaseMemoryBatch:
		return releaseMemoryBatch(args);
	case kPIEGfxReleaseMaliMemoryBatch:
		return releaseMaliMemoryBatch(args);
    case kPIEGfxGPUPower:
        if (args->scalarInput[0] > UINT32_MAX || args->scalarInput[1] > kPIEGfxPowerReset) return kIOReturnBadArgument;
        return fController->gpuPower((uint32_t)args->scalarInput[0], (uint32_t)args->scalarInput[1]);
    case kPIEGfxGPUPowerState:
        if (args->scalarInput[0] != kPIEGfxTargetV3D && args->scalarInput[0] != kPIEGfxTargetMali &&
            (args->scalarInput[0] != kPIEGfxTargetAdreno || !fController->fAdreno)) return kIOReturnBadArgument;
        if (!fController->targetNode((uint32_t)args->scalarInput[0])) return kIOReturnNotFound;
        if (args->scalarInput[0] == kPIEGfxTargetMali) {
            uint32_t state = kPIEGfxUnknown;
            if (fController->prepareMali()) {
                IOReturn result;
                state = fController->maliPowerState(&result);
                if (result != kIOReturnSuccess) return result;
            }
            args->scalarOutput[0] = state;
        } else if (args->scalarInput[0] == kPIEGfxTargetAdreno) {
            args->scalarOutput[0] = fController->adrenoPowerState();
        } else args->scalarOutput[0] = fController->v3dPowerStateExclusive();
        return kIOReturnSuccess;
    case kPIEGfxClockGet:
    case kPIEGfxClockSet:
    case kPIEGfxClockRange:
    case kPIEGfxClockSetState:
        return fController->clockMethod(selector, args);
    case kPIEGfxNotifyDisplayDone:
        if (fController->fSoC != kPIEGfxSoCBCM2711 && fController->fSoC != kPIEGfxSoCBCM2712) return kIOReturnUnsupported;
        return fController->firmwareProperty(kPIEGfxFirmwareNotifyDisplayDone, NULL, 0);
	case kPIEGfxSetConsoleMode:
		return setConsoleMode(args, failure);
	case kPIEGfxSetGraphics:
		if (args->scalarInput[0] > 1) {
			return kIOReturnBadArgument;
		}
		pie_console_set_graphics(args->scalarInput[0] != 0);
		return kIOReturnSuccess;
	case kPIEGfxNegotiateExtensions: {
		if (fRole == kPIEGfxRoleGPU && fController->fMaliNode) {
			fController->prepareMali();
		}
		uint32_t offered = fRole == kPIEGfxRoleGPU ? fController->gpuExtensions() : fController->displayExtensions();
		uint32_t granted = (uint32_t)(args->scalarInput[0] & kPIEGfxExtensionsKnown) & offered;
		fExtensions = granted;
		args->scalarOutput[0] = granted;
		return kIOReturnSuccess;
	}
	case kPIEGfxAdrenoZap:
	case kPIEGfxAdrenoTable:
	case kPIEGfxAdrenoFlush:
	case kPIEGfxAdrenoGetState:
		return adrenoMethod(selector, args);
	case kPIEGfxDE33GetState:
		if (!fController->fDE33Ready && fController->fDE33Lock == NULL) return kIOReturnUnsupported;
		fController->de33State((PIEGfxDE33State *)args->structureOutput);
		return kIOReturnSuccess;
	case kPIEGfxOVLSubmit:
		return fController->ovlSubmit(this, (const PIEGfxOVLPlan *)args->structureInput,
		    (PIEGfxOVLState *)args->structureOutput);
	case kPIEGfxOVLGetState:
		if (!fController->fOVLReady) return kIOReturnUnsupported;
		fController->ovlState((PIEGfxOVLState *)args->structureOutput);
		return kIOReturnSuccess;
	case kPIEGfxConsoleShown:
		if (fController->fSoC == kPIEGfxSoCH700 || fController->fSoC == kPIEGfxSoCMT8189) return kIOReturnUnsupported;
		if (!fController->fVOP2Ready) return fController->consoleShown(args, failure);
        if (!fController->restoreVOP2(true)) return kIOReturnNotReady;
        *static_cast<PIEGfxConsoleSnapshotInfo *>(args->structureOutput) =
            { kPIEGfxABIVersion, sizeof(PIEGfxConsoleSnapshotInfo), 1, 0 };
        pie_console_set_graphics(false);
        return kIOReturnSuccess;
	case kPIEGfxConsoleHidden:
		fController->consoleHidden();
		return kIOReturnSuccess;
	default:
		break;
	}
	if (args->scalarInput[0] > UINT32_MAX) {
		return kIOReturnBadArgument;
	}
	uint32_t index = (uint32_t)args->scalarInput[0];
	switch (selector) {
	case kPIEGfxGetRegion:
        for (uint32_t i = 0, ordinal = 0; i < fController->fRegionCount; i++) {
            uint32_t role = fController->fRegions[i].info.roles;
            if (fRole != kPIEGfxRoleMetadata && fRole != role) continue;
            if (ordinal++ == index) {
                memcpy(args->structureOutput, &fController->fRegions[i].info, sizeof(PIEGfxRegion));
                return kIOReturnSuccess;
            }
        }
        return kIOReturnBadArgument;
	case kPIEGfxGetInterrupt:
        for (uint32_t i = 0, ordinal = 0; i < fController->fInterruptCount; i++) {
            uint32_t role = fController->fInterrupts[i].info.roles;
            if (fRole != kPIEGfxRoleMetadata && fRole != role) continue;
            if (ordinal++ == index) {
                memcpy(args->structureOutput, &fController->fInterrupts[i].info, sizeof(PIEGfxInterrupt));
                return kIOReturnSuccess;
            }
        }
        return kIOReturnBadArgument;
	case kPIEGfxFreeBuffer:
		return freeMemory(index, false, failure);
	case kPIEGfxReleaseSurface:
		return freeMemory(index, true, failure);
	default:
		return kIOReturnUnsupported;
	}
}

#define PIEGFX_WRAPPER(name, roles, si, in, so, out) \
IOReturn PIEGfxUserClient::s##name(OSObject *target, void *, IOExternalMethodArguments *args) \
{ return ((PIEGfxUserClient *)target)->dispatch(kPIEGfx##name, args); }
PIEGFX_METHODS(PIEGFX_WRAPPER)
#undef PIEGFX_WRAPPER

IOReturn
PIEGfxUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
    IOMemoryDescriptor **memory)
{
	if (options == NULL || memory == NULL) {
		return kIOReturnBadArgument;
	}
	*memory = NULL;
	*options = 0;
	if (current_task() != fTask) {
		return kIOReturnNotPermitted;
	}
    if (fRole == kPIEGfxRoleMetadata) return kIOReturnNotPermitted;
    if (type >= kPIEGfxRegionBase && type < kPIEGfxBufferBase) {
        uint32_t index = type - kPIEGfxRegionBase;
        if (index >= fController->fRegionCount) return kIOReturnBadArgument;
        if (fRole != fController->fRegions[index].info.roles) return kIOReturnNotPermitted;
    }
	return fController->clientMethod(this, ^IOReturn {
		PIEGfxMemory *descriptor;
		if (type == kPIEGfxEventQueue) {
			descriptor = fQueueMemory;
		} else if (type >= kPIEGfxBufferBase) {
			MemoryObject *object = findMemory(type - kPIEGfxBufferBase);
			if (object == NULL || object->surface != NULL) {
				return kIOReturnBadArgument;
			}
			if (object->memory == NULL) {
				PIEGfxMemory *buffer = OSTypeAlloc(PIEGfxMemory);
				bool okay = buffer != NULL && buffer->initWith(object->backing, fTask,
				    object->buffer->fCache, object->buffer);
				if (!okay) {
					OSSafeReleaseNULL(buffer);
					return kIOReturnNoMemory;
				}
				object->memory = buffer;
			}
			descriptor = object->memory;
			*options = object->buffer->fCache;
		} else {
			if (type < kPIEGfxRegionBase || type - kPIEGfxRegionBase >= fController->fRegionCount) {
				return kIOReturnBadArgument;
			}
			uint32_t index = type - kPIEGfxRegionBase;
			IOReturn status = displayStatus();
			if (status != kIOReturnSuccess) {
				return status;
			}
			const PIEGfxRegion &info = fController->fRegions[index].info;
            if (fController->fRegions[index].mali && (__c11_atomic_load(&fController->fGPUSuspended, __ATOMIC_ACQUIRE) ||
                fController->maliPowerState() != kPIEGfxOn)) return kIOReturnNotReady;
			if (fController->fRegions[index].adreno && fController->adrenoPowerState() != kPIEGfxOn) {
				return kIOReturnNotReady;
			}
			if (fController->fRegions[index].v3d &&
			    (fController->fV3DRetirementFailed || fController->v3dPowerStateExclusive() != kPIEGfxOn)) {
				if (fRegionMemory[index] == NULL || fRegionMemory[index]->setMappingAllowed(false)) {
					return kIOReturnNotReady;
				}
			}
			if ((info.flags & kPIEGfxRegionMappable) == 0) {
				return kIOReturnNotPermitted;
			}
			if (fRegionMemory[index] == NULL) {
				IODeviceMemory *backing = IODeviceMemory::withRange(
				    info.physicalBase - info.mappingOffset, info.mappingLength);
				PIEGfxMemory *region = OSTypeAlloc(PIEGfxMemory);
				bool okay = backing != NULL && region != NULL &&
				    region->initWith(backing, fTask, kIOMapInhibitCache);
				OSSafeReleaseNULL(backing);
				if (!okay) {
					OSSafeReleaseNULL(region);
					return kIOReturnNoMemory;
				}
				fRegionMemory[index] = region;
			}
			descriptor = fRegionMemory[index];
			*options = kIOMapInhibitCache;
		}
		if (descriptor == NULL) {
			return kIOReturnNotReady;
		}
		descriptor->retain();
		*memory = descriptor;
		return kIOReturnSuccess;
	});
}

IOReturn
PIEGfxUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t)
{
	if (current_task() != fTask) {
		return kIOReturnNotPermitted;
	}
	if (type != kPIEGfxEventQueue) {
		return kIOReturnBadArgument;
	}
    if (fRole == kPIEGfxRoleMetadata) return kIOReturnNotPermitted;
	mach_port_t old = MACH_PORT_NULL, *oldp = &old;
	IOReturn result = fController->interruptGated(^IOReturn {
		if (fNotificationsClosed || !fRegistered || fQueue == NULL) {
			return kIOReturnNotOpen;
		}
		*oldp = fPort;
		fPort = port;
		fQueue->setNotificationPort(port);
		return kIOReturnSuccess;
	});
	if (old != MACH_PORT_NULL) {
		releaseNotificationPort(old);
	}
	return result;
}

bool
PIEGfxUserClient::post(const PIEGfxEvent *event)
{
	return fQueue != NULL && fQueue->enqueue((void *)event, sizeof(*event));
}
