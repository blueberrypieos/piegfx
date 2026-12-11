/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOSurface/IOSurfaceKernel.h>
#include <IOSurface/IOSurfaceUserClientABI.h>
#include <libkern/libkern.h>
#include <kern/task.h>
#include <mach/mach_time.h>
#include "PIEGfxController.h"
#include "PIEGfxPlatform.h"
#include <libkern/c++/OSData.h>
#include <sys/errno.h>
#include "PIEBootFramebufferController.h"
#include "PIEBootFramebufferHelpers.h"

static_assert((uint32_t)kPIEBootSourceWriteThrough == kIOSurfaceABICacheWriteThru, "source cache mode");
static_assert((uint32_t)kPIEBootSourceCopyback == kIOSurfaceABICacheCopyback, "source cache mode");
static_assert((uint32_t)kPIEBootSourceCopybackInner == kIOSurfaceABICacheCopybackInner, "source cache mode");
static_assert((uint32_t)kPIEBootSourceModeCount == kIOSurfaceABICacheCopybackInner + 1, "source cache mode");

OSDefineMetaClassAndStructors(PIEBootFramebufferController, IOService);
OSDefineMetaClassAndStructors(PIEBootFramebufferUserClient, IOUserClient);

static int
cleanSource(IOSurface *surface, uint64_t length)
{
	IOMemoryDescriptor *memory = surface->getMemoryDescriptor();
	if (memory == NULL || memory->getLength() < length) {
		return EINVAL;
	}
	for (IOByteCount offset = 0; offset < length;) {
		IOByteCount run = 0;
		uint64_t physical = memory->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
		run = run < length - offset ? run : length - offset;
		if (physical == 0 || run == 0 || physical > UINT64_MAX - run) {
			return EINVAL;
		}
		for (IOByteCount done = 0; done < run;) {
			unsigned chunk = (unsigned)(run - done < (1U << 30) ? run - done : (1U << 30));
			flush_dcache64(physical + done, chunk, TRUE);
			done += chunk;
		}
		offset += run;
	}
	OSMemoryBarrier();
	return 0;
}

static IOReturn copyResult(int error)
{
    switch (error) {
    case 0: return kIOReturnSuccess;
    case ESTALE: return (IOReturn)kPIEBootFramebufferStale;
    case EBUSY: return kIOReturnExclusiveAccess;
    case ENXIO: return kIOReturnNotReady;
    case ENOMEM: return kIOReturnNoMemory;
    case EPERM: case EACCES: return kIOReturnNotPermitted;
    case EINVAL: return kIOReturnBadArgument;
    default: return kIOReturnError;
    }
}


bool PIEBootFramebufferController::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    fLoop = IOWorkLoop::workLoop();
    fGate = IOCommandGate::commandGate(this);
    if (!fLoop || !fGate || fLoop->addEventSource(fGate) != kIOReturnSuccess) return false;
    fGateAdded = true;
    registerService();
    return true;
}
IOWorkLoop *PIEBootFramebufferController::getWorkLoop(void) const { return fLoop; }
IOReturn PIEBootFramebufferController::gated(IOReturn (^work)(void))
{
    return fGateAdded ? fGate->runActionBlock(work) : kIOReturnNotReady;
}
IOReturn PIEBootFramebufferController::releaseClaim(void)
{
    if (fClaim) {
        pie_console_copy_release(fClaim);
        fClaim = NULL;
    }
    fGraphics = false;
    return piegfxVOPowerOff(this, &fPowerHeld);
}
IOReturn PIEBootFramebufferController::newUserClient(task_t task, void *security, UInt32 type,
    OSDictionary *, IOUserClient **output)
{
    if (!output || type != kPIEGfxCopyClient) return kIOReturnBadArgument;
    *output = NULL;
    if (IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return kIOReturnNotPrivileged;
    return gated(^IOReturn {
        if (fStopping || isInactive()) return kIOReturnNotReady;
        if (fClient) return kIOReturnExclusiveAccess;
        PIEBootFramebufferUserClient *client = OSTypeAlloc(PIEBootFramebufferUserClient);
        if (!client) {
            return kIOReturnNoMemory;
        }
        if (!client->initWith(this, task, security, type)) {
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
        bzero(&fInfo, sizeof(fInfo));
        fHaveEvent = false;
        fSequence = 0;
        fClient = client;
        *output = client;
        return kIOReturnSuccess;
    });
}
IOReturn PIEBootFramebufferController::closeClient(PIEBootFramebufferUserClient *client)
{
    return gated(^IOReturn {
        if (client->fClosed) return kIOReturnSuccess;
        client->fClosed = true;
        if (fClient == client) {
            IOReturn result = releaseClaim();
            client->cleanup();
            fHaveEvent = false;
            fClient = NULL;
            return result;
        }
        return kIOReturnSuccess;
    });
}
IOReturn
PIEBootFramebufferController::powerStatus(void)
{
	pie_rk_power_domain_info_t info = {};
	IOReturn result = piegfxGraphicsState(PIE_RK_PD_VO, &info);
	if (result == kIOReturnNoDevice && !fPowerHeld) {
		return kIOReturnSuccess;
	}
	if (result == kIOReturnSuccess && fPowerHeld && (info.state != PIE_RK_POWER_ON || info.references == 0)) {
		return kIOReturnNotReady;
	}
	return result;
}

IOReturn
PIEBootFramebufferController::refresh(void)
{
	IOReturn result = powerStatus();
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (fClaim != NULL) {
		return kIOReturnSuccess;
	}
	pie_console_copy_geometry_t geometry = {};
	int error = pie_console_binding_get(&geometry);
	if (error != 0) {
		return copyResult(error);
	}
	uint64_t length = 0;
	if (geometry.generation == 0 || geometry.width < 8 || geometry.height < 16 ||
	    !pieboot_geometry(geometry.width, geometry.height, geometry.row_bytes, geometry.depth, &length)) {
		return kIOReturnNotReady;
	}
	fInfo = {kPIEBootFramebufferInterfaceVersion, sizeof(fInfo), geometry.width, geometry.height,
	    geometry.row_bytes, geometry.depth == 32 ? kPIEBootFramebufferPixelFormatXRGB8888 :
	    kPIEBootFramebufferPixelFormatRGB565, kPIEBootFramebufferCopy, 0, geometry.generation};
	return kIOReturnSuccess;
}

IOReturn
PIEBootFramebufferController::graphics(uint64_t generation, bool enabled)
{
	if (generation == 0) {
		return kIOReturnBadArgument;
	}
	IOReturn status = powerStatus();
	if (status != kIOReturnSuccess) {
		releaseClaim();
		return status;
	}
	if (!enabled) {
		IOReturn result = fClaim != NULL ? copyResult(pie_console_copy_set_graphics(fClaim, generation, false)) :
		    generation == fInfo.generation ? kIOReturnSuccess : (IOReturn)kPIEBootFramebufferStale;
		IOReturn released = releaseClaim();
		return result != kIOReturnSuccess ? result : released;
	}
	if (fClaim == NULL) {
		pie_console_copy_geometry_t geometry = {};
		int error = pie_console_copy_claim(generation, &fClaim, &geometry);
		if (error != 0) {
			return copyResult(error);
		}
		uint64_t length = 0;
		if (geometry.generation != generation || geometry.width < 8 || geometry.height < 16 ||
		    !pieboot_geometry(geometry.width, geometry.height, geometry.row_bytes, geometry.depth, &length)) {
			releaseClaim();
			return kIOReturnNotReady;
		}
		fInfo = {kPIEBootFramebufferInterfaceVersion, sizeof(fInfo), geometry.width, geometry.height,
		    geometry.row_bytes, geometry.depth == 32 ? kPIEBootFramebufferPixelFormatXRGB8888 :
		    kPIEBootFramebufferPixelFormatRGB565, kPIEBootFramebufferCopy, 0, geometry.generation};
	}
	IOReturn result = piegfxVOPowerOn(this, &fPowerHeld, true);
	if (result == kIOReturnSuccess) {
		result = copyResult(pie_console_copy_set_graphics(fClaim, generation, true));
	}
	if (result != kIOReturnSuccess) {
		releaseClaim();
		return result;
	}
	fGraphics = true;
	return kIOReturnSuccess;
}

bool
PIEBootFramebufferController::flushEvent(void)
{
	if (fHaveEvent && fClient != NULL && fClient->fQueue != NULL &&
	    fClient->fQueue->enqueue(&fPendingEvent, sizeof(fPendingEvent))) {
		fHaveEvent = false;
	}
	return !fHaveEvent;
}

IOReturn
PIEBootFramebufferController::dispatch(PIEBootFramebufferUserClient *client, uint32_t selector,
    IOExternalMethodArguments *args)
{
	return gated(^IOReturn {
		if (fStopping || client->fClosed || fClient != client) {
			return kIOReturnNotOpen;
		}
		flushEvent();
		if (selector == kPIEBootFramebufferGetInfo || selector == kPIEBootFramebufferRefresh) {
			if (args->scalarInputCount || args->structureOutputSize != sizeof(fInfo) || !args->structureOutput) {
				return kIOReturnBadArgument;
			}
			if (selector == kPIEBootFramebufferRefresh) {
				if (fGraphics) {
					return kIOReturnBusy;
				}
				IOReturn released = releaseClaim();
				if (released != kIOReturnSuccess) {
					return released;
				}
			}
			IOReturn result = refresh();
			if (result == kIOReturnSuccess) {
				memcpy(args->structureOutput, &fInfo, sizeof(fInfo));
			}
			return result;
		}
		if (args->scalarInputCount != 2 || args->scalarInput == NULL || args->structureOutputSize) {
			return kIOReturnBadArgument;
		}
		uint64_t generation = args->scalarInput[0], argument = args->scalarInput[1];
		if (selector == kPIEBootFramebufferSetGraphics) {
			return argument <= 1 ? graphics(generation, argument != 0) : kIOReturnBadArgument;
		}
		if (selector != kPIEBootFramebufferPresent) {
			return kIOReturnUnsupported;
		}
		if (generation != fInfo.generation) {
			return (IOReturn)kPIEBootFramebufferStale;
		}
		if (!fGraphics || fClaim == NULL) {
			return kIOReturnNotOpen;
		}
		if (!argument || argument > UINT32_MAX) {
			return kIOReturnBadArgument;
		}
		if (fHaveEvent || fSequence == UINT64_MAX) {
			return kIOReturnNoSpace;
		}
		IOReturn result = powerStatus();
		if (result == kIOReturnSuccess) {
			IOSurfaceRoot *root = IOSurfaceRoot::get();
			IOSurface *surface = root ? root->copySurfaceForPort(client->fTask, (mach_port_name_t)argument) : NULL;
			if (surface == NULL) {
				return kIOReturnNotFound;
			}
			result = copyResult(pieboot_present_surface(surface, fInfo, cleanSource,
			    [this, generation](const void *source, uint32_t width, uint32_t height, uint32_t pitch, size_t length) {
				    return pie_console_copy_frame(fClaim, generation, source, width, height, pitch, length);
			    }));
			surface->release();
		}
		if (result != kIOReturnSuccess) {
			releaseClaim();
		}
		fPendingEvent = {result == kIOReturnSuccess ? kPIEBootFramebufferCompleted : kPIEBootFramebufferFailed,
		    (uint32_t)result, generation, ++fSequence, mach_absolute_time()};
		fHaveEvent = true;
		flushEvent();
		return result;
	});
}
void PIEBootFramebufferController::stop(IOService *provider)
{
    PIEBootFramebufferUserClient *client = NULL, **saved = &client;
    if (fGateAdded) {
        gated(^IOReturn {
            fStopping = true;
            if (fClient) {
                *saved = fClient;
                (*saved)->retain();
                (*saved)->fClosed = true;
                (*saved)->cleanup();
                fClient = NULL;
            }
            releaseClaim();
            return kIOReturnSuccess;
        });
        if (client) {
            client->terminate();
            client->release();
        }
    }
    IOService::stop(provider);
}
void PIEBootFramebufferController::free(void)
{
    releaseClaim();
    if (fGateAdded) {
        fLoop->removeEventSource(fGate);
        fGateAdded = false;
    }
    OSSafeReleaseNULL(fGate);
    OSSafeReleaseNULL(fLoop);
    IOService::free();
}
bool PIEBootFramebufferUserClient::initWith(PIEBootFramebufferController *controller, task_t task,
    void *security, UInt32 type)
{
    if (!IOUserClient::initWithTask(task, security, type)) return false;
    fController = controller;
    fController->retain();
    fTask = task;
    fQueue = IOSharedDataQueue::withEntries(kPIEGfxQueueEntries, sizeof(PIEBootFramebufferEvent));
    if (fQueue == NULL) return false;
    IOMemoryDescriptor *backing = fQueue->getMemoryDescriptor();
    fQueueMemory = OSTypeAlloc(PIEGfxMemory);
    bool okay = backing != NULL && fQueueMemory != NULL && fQueueMemory->initWith(backing, task, kIOMapDefaultCache);
    OSSafeReleaseNULL(backing);
    return okay;
}
IOReturn PIEBootFramebufferUserClient::clientClose(void)
{
    IOReturn result = fController ? fController->closeClient(this) : kIOReturnSuccess;
    terminate();
    return result;
}
IOReturn PIEBootFramebufferUserClient::clientDied(void) { return clientClose(); }
void PIEBootFramebufferUserClient::free(void)
{
    if (fController && !fClosed) fController->closeClient(this);
    cleanup();
    OSSafeReleaseNULL(fController);
    IOUserClient::free();
}
IOReturn PIEBootFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    IOExternalMethodDispatch *, OSObject *, void *)
{
    if (current_task() != fTask) return kIOReturnNotPermitted;
    if (!args || args->scalarOutputCount || args->structureInputSize || args->structureInputDescriptor ||
        args->structureOutputDescriptor || args->asyncWakePort != MACH_PORT_NULL) return kIOReturnBadArgument;
    return fController->dispatch(this, selector, args);
}

void
PIEBootFramebufferUserClient::cleanup(void)
{
	if (fQueue != NULL) {
		fQueue->setNotificationPort(MACH_PORT_NULL);
	}
	if (fPort != MACH_PORT_NULL) {
		releaseNotificationPort(fPort);
		fPort = MACH_PORT_NULL;
	}
	if (fQueueMemory != NULL) {
		fQueueMemory->revoke();
		IOMemoryMap *mapping;
		while ((mapping = removeMappingForDescriptor(fQueueMemory)) != NULL) {
			mapping->unmap();
			mapping->release();
		}
	}
	OSSafeReleaseNULL(fQueueMemory);
	OSSafeReleaseNULL(fQueue);
}

IOReturn
PIEBootFramebufferUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	if (current_task() != fTask) return kIOReturnNotPermitted;
	if (type != kPIEGfxEventQueue || options == NULL || memory == NULL) return kIOReturnBadArgument;
	*memory = NULL;
	return fController->gated(^IOReturn {
		if (fClosed || fController->fStopping || fController->fClient != this || fQueueMemory == NULL) return kIOReturnNotOpen;
		*options = kIOMapAnywhere;
		fQueueMemory->retain();
		*memory = fQueueMemory;
		return kIOReturnSuccess;
	});
}

IOReturn
PIEBootFramebufferUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t)
{
	if (current_task() != fTask) return kIOReturnNotPermitted;
	if (type != kPIEGfxEventQueue) return kIOReturnBadArgument;
	return fController->gated(^IOReturn {
		if (fClosed || fController->fStopping || fController->fClient != this) return kIOReturnNotOpen;
		mach_port_t old = fPort;
		fPort = port;
		fQueue->setNotificationPort(port);
		if (old != MACH_PORT_NULL) releaseNotificationPort(old);
		fController->flushEvent();
		return kIOReturnSuccess;
	});
}
