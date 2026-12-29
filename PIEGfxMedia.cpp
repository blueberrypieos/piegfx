/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOSurface/IOSurfaceKernel.h>
#include <IOSurface/IOSurfaceUserClientABI.h>
#include <kern/task.h>
#include <libkern/OSByteOrder.h>
#include <libkern/c++/OSBoolean.h>
#include <pie/rockchip.h>

#include "PIEGfxController.h"
#include "PIEGfxMedia.h"

OSDefineMetaClassAndStructors(PIEGfxMedia, OSObject);
OSDefineMetaClassAndStructors(PIEGfxMediaUserClient, IOUserClient);

static const unsigned kVideoDomain = PIE_RK_PD_VPU;
static const uint64_t kBlockBase = 0xfdea0000ULL;
static const uint64_t kMappingLength = 0x1000;
static const uint64_t kClockDivider = 4;
/* Surfaces start below this page, so they end below shared memory. */
static const uint32_t kSurfaceEndPage = 0xc0000;
static const uint32_t kSharedBase = 0xf0000000U;

static bool
nodeCompatible(IORegistryEntry *node, const char *compatible)
{
	OSData *data = OSDynamicCast(OSData, node->getProperty("compatible"));
	if (data == NULL) {
		return false;
	}
	const char *bytes = (const char *)data->getBytesNoCopy();
	for (size_t offset = 0, length = data->getLength(); offset < length;) {
		size_t count = strnlen(bytes + offset, length - offset);
		if (count == length - offset) {
			return false;
		}
		if (strcmp(bytes + offset, compatible) == 0) {
			return true;
		}
		offset += count + 1;
	}
	return false;
}

static bool
nodeEnabled(IORegistryEntry *node)
{
	OSData *data = OSDynamicCast(OSData, node->getProperty("status"));
	if (data == NULL) {
		return node->getProperty("status") == NULL;
	}
	return (data->getLength() == 5 && memcmp(data->getBytesNoCopy(), "okay", 5) == 0) ||
	    (data->getLength() == 3 && memcmp(data->getBytesNoCopy(), "ok", 3) == 0);
}

/* The enabled node with this compatible string and register base, retained. */
static IOService *
findNode(const char *compatible, uint64_t base)
{
	IORegistryIterator *iterator = IORegistryIterator::iterateOver(gIODTPlane, kIORegistryIterateRecursively);
	IOService *found = NULL;
	if (iterator == NULL) {
		return NULL;
	}
	for (IORegistryEntry *entry; found == NULL && (entry = iterator->getNextObject()) != NULL;) {
		IOService *service = OSDynamicCast(IOService, entry);
		if (service == NULL || !nodeCompatible(entry, compatible) || !nodeEnabled(entry)) {
			continue;
		}
		service->getResources();
		IODeviceMemory *memory = service->getDeviceMemoryWithIndex(0);
		OSArray *lines = OSDynamicCast(OSArray, service->getProperty(gIOInterruptSpecifiersKey));
		if (memory != NULL && memory->getPhysicalAddress() == base && lines != NULL && lines->getCount() != 0) {
			found = service;
			found->retain();
		}
	}
	iterator->release();
	return found;
}

static void
barrier(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

uint32_t
PIEGfxMedia::coreRead(void *context, uint32_t offset)
{
	PIEGfxMedia *self = (PIEGfxMedia *)context;
	barrier();
	uint32_t value = *(volatile uint32_t *)(self->fWindow->getVirtualAddress() + offset);
	barrier();
	return value;
}

void
PIEGfxMedia::coreWrite(void *context, uint32_t offset, uint32_t value)
{
	PIEGfxMedia *self = (PIEGfxMedia *)context;
	barrier();
	*(volatile uint32_t *)(self->fWindow->getVirtualAddress() + offset) = value;
	barrier();
}

void
PIEGfxMedia::coreDelay(void *, uint32_t microseconds)
{
	IODelay(microseconds);
}

piemedia::Answer
PIEGfxMedia::coreDomain(void *context, piemedia::Domain action)
{
	PIEGfxMedia *self = (PIEGfxMedia *)context;
	IOReturn result = action == piemedia::On ? pie_rk_power_domain_on(kVideoDomain, self->fOwner) :
	    pie_rk_power_domain_off(kVideoDomain, self->fOwner, action == piemedia::Cut ? PIE_RK_POWER_CUT : PIE_RK_POWER_QUIESCED);
	if (result != kIOReturnSuccess) {
		IOLog("PIEGfx: media power %u failed: 0x%x\n", action, result);
	}
	return result == kIOReturnSuccess ? piemedia::Done : result == kIOReturnBusy ? piemedia::InUse : piemedia::Failed;
}

int
PIEGfxMedia::coreClock(void *, uint32_t offset, uint32_t mask, uint32_t value)
{
	return pie_rk_update(PIE_RK_CRU, offset, mask, value) == kIOReturnSuccess ? 0 : 1;
}

uint32_t *
PIEGfxMedia::takeTable(uint32_t *address)
{
	if (fTableFree == NULL) {
		if (fTableChunkCount == kPIEGfxMediaTableChunks) {
			return NULL;
		}
		IOBufferMemoryDescriptor *chunk = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMapWriteCombineCache, kPIEGfxMediaTableBytes,
		    0xffffffffULL & ~(uint64_t)(kPIEGfxMappingPageSize - 1));
		IOByteCount run = 0;
		uint64_t physical = chunk != NULL ? chunk->getPhysicalSegment(0, &run, kIOMemoryMapperNone) : 0;
		if (physical == 0 || run < kPIEGfxMediaTableBytes || physical % kPIEGfxRKPageSize != 0 ||
		    physical > UINT32_MAX - kPIEGfxMediaTableBytes) {
			OSSafeReleaseNULL(chunk);
			return NULL;
		}
		uint8_t *bytes = (uint8_t *)chunk->getBytesNoCopy();
		bzero(bytes, kPIEGfxMediaTableBytes);
		fTableChunks[fTableChunkCount++] = chunk;
		for (uint32_t at = 0; at < kPIEGfxMediaTableBytes; at += kPIEGfxRKPageSize) {
			uint32_t *page = (uint32_t *)(void *)(bytes + at);
			*(uint32_t **)(void *)page = fTableFree;
			page[2] = (uint32_t)physical + at;
			fTableFree = page;
		}
	}
	uint32_t *page = fTableFree;
	fTableFree = *(uint32_t **)(void *)page;
	*address = page[2];
	bzero(page, kPIEGfxRKPageSize);
	return page;
}

uint32_t *
PIEGfxMedia::tableAllocate(void *context, uint32_t *address)
{
	return ((PIEGfxMedia *)context)->takeTable(address);
}

void
PIEGfxMedia::tablePublish(void *, const uint32_t *, size_t)
{
	barrier();
}

/* The directory holds the bus address of each table. */
void
PIEGfxMedia::dropTable(PIEGfxRKTable *table)
{
	for (uint32_t i = 0; table->directory != NULL && i < kPIEGfxRKEntries; i++) {
		uint32_t *page = table->tables[i];
		if (page != NULL) {
			uint32_t address = table->directory[i] & ~(kPIEGfxRKPageSize - 1);
			*(uint32_t **)(void *)page = fTableFree;
			page[2] = address;
			fTableFree = page;
		}
	}
	if (table->directory != NULL) {
		*(uint32_t **)(void *)table->directory = fTableFree;
		table->directory[2] = table->directoryAddress;
		fTableFree = table->directory;
	}
	bzero(table, sizeof(*table));
}

PIEGfxMedia *
PIEGfxMedia::create(IOService *owner)
{
	PIEGfxMedia *media = OSTypeAlloc(PIEGfxMedia);
	if (media != NULL && !media->initWith(owner)) {
		OSSafeReleaseNULL(media);
	}
	return media;
}

bool
PIEGfxMedia::initWith(IOService *owner)
{
	if (!OSObject::init()) {
		return false;
	}
	fOwner = owner;
	fLock = IOLockAlloc();
	piemedia::IO io = { this, coreRead, coreWrite, coreDelay, coreDomain, coreClock };
	fCore = new piemedia::Core(io);
	if (fLock == NULL || fCore == NULL) {
		return false;
	}
	fNode = findNode("rockchip,rk3568-vpu", kBlockBase);
	fMMUNode = findNode("rockchip,rk3568-iommu", kBlockBase + piemedia::MMUOffset);
	if (fNode == NULL || fMMUNode == NULL) {
		IOLog("PIEGfx: no video decoder in the device tree\n");
		return false;
	}
	int length = sizeof(fPath);
	if (!fNode->getPath(fPath, &length, gIODTPlane)) {
		return false;
	}
	pie_rk_power_domain_info_t info = {};
	info.version = PIE_RK_GRAPHICS_VERSION;
	info.size = sizeof(info);
	IOReturn result = pie_rk_power_domain_state(kVideoDomain, &info);
	if (result != kIOReturnSuccess) {
		IOLog("PIEGfx: the kernel does not manage the video decoder's power: 0x%x\n", result);
		return false;
	}
	IODeviceMemory *memory = IODeviceMemory::withRange(kBlockBase, kMappingLength);
	fWindow = memory != NULL ? memory->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(memory);
	return fWindow != NULL && fWindow->getLength() >= piemedia::BlockBytes && startInterrupts();
}

bool
PIEGfxMedia::startInterrupts(void)
{
	fWorkLoop = IOWorkLoop::workLoop();
	fDecoderLine = IOFilterInterruptEventSource::filterInterruptEventSource(this, lineAction, lineFilter, fNode, 0);
	fMMULine = IOFilterInterruptEventSource::filterInterruptEventSource(this, lineAction, lineFilter, fMMUNode, 0);
	fRetry = IOTimerEventSource::timerEventSource(this, retryAction);
	return fWorkLoop != NULL && fDecoderLine != NULL && fMMULine != NULL && fRetry != NULL &&
	    fWorkLoop->addEventSource(fDecoderLine) == kIOReturnSuccess &&
	    fWorkLoop->addEventSource(fMMULine) == kIOReturnSuccess &&
	    fWorkLoop->addEventSource(fRetry) == kIOReturnSuccess;
}

void
PIEGfxMedia::free(void)
{
	stop();
	if (fWorkLoop != NULL) {
		if (fDecoderLine != NULL) {
			fWorkLoop->removeEventSource(fDecoderLine);
		}
		if (fMMULine != NULL) {
			fWorkLoop->removeEventSource(fMMULine);
		}
		if (fRetry != NULL) {
			fRetry->cancelTimeout();
			fWorkLoop->removeEventSource(fRetry);
		}
	}
	OSSafeReleaseNULL(fRetry);
	OSSafeReleaseNULL(fDecoderLine);
	OSSafeReleaseNULL(fMMULine);
	OSSafeReleaseNULL(fWorkLoop);
	OSSafeReleaseNULL(fWindow);
	OSSafeReleaseNULL(fNode);
	OSSafeReleaseNULL(fMMUNode);
	if (fCore == NULL || !fCore->isDead()) {
		for (uint32_t i = 0; i < fTableChunkCount; i++) {
			OSSafeReleaseNULL(fTableChunks[i]);
		}
	}
	delete fCore;
	if (fLock != NULL) {
		IOLockFree(fLock);
	}
	OSObject::free();
}

void
PIEGfxMedia::stop(void)
{
	if (fLock == NULL) {
		return;
	}
	IOLockLock(fLock);
	fStopping = true;
	PIEGfxMediaUserClient *client = fClient;
	if (client != NULL) {
		client->retain();
	}
	IOLockUnlock(fLock);
	if (client != NULL) {
		close(client);
		client->release();
	}
}

bool
PIEGfxMedia::lineFilter(OSObject *, IOFilterInterruptEventSource *source)
{
	source->disable();
	return true;
}

/* Lets a line through only while a picture runs and no event waits. */
void
PIEGfxMedia::updateLines(void)
{
	bool live = fCore->running() && !fCore->isDead() && fClient != NULL && fSpurious < kPIEGfxMediaMaxSpurious;
	if (live && !fPending) {
		fDecoderLine->enable();
	} else {
		fDecoderLine->disable();
	}
	if (live && !fMMUPending) {
		fMMULine->enable();
	} else {
		fMMULine->disable();
	}
}

void
PIEGfxMedia::lineAction(OSObject *owner, IOInterruptEventSource *source, int)
{
	PIEGfxMedia *self = (PIEGfxMedia *)owner;
	IOLockLock(self->fLock);
	piemedia::Fault fault = {};
	if (source == self->fDecoderLine) {
		if (!self->fPending) {
			self->fPending = self->fCore->takeInterrupt();
			self->fSpurious += !self->fPending;
			if (self->fPending) {
				self->post(kPIEGfxMediaEventDecoder, 0, self->fActiveSpace, 0);
			}
		}
	} else if (!self->fMMUPending) {
		self->fMMUPending = self->fCore->takeFault(&fault);
		self->fSpurious += !self->fMMUPending;
		if (self->fMMUPending) {
			IOLog("PIEGfx: media page fault at %#x space %u %.8s\n", fault.address, self->fActiveSpace,
			    fault.write ? "write" : "read");
			self->post(kPIEGfxMediaEventFault, fault.write ? kPIEGfxMediaFaultWrite : 0, self->fActiveSpace, fault.address);
		}
	}
	if (self->fSpurious >= kPIEGfxMediaMaxSpurious) {
		if (!self->fStorm) {
			IOLog("PIEGfx: media interrupts without a cause; looking every %u ms\n", kPIEGfxMediaRetryMS);
		}
		self->fStorm = true;
		self->fRetry->setTimeoutMS(kPIEGfxMediaRetryMS);
	}
	self->updateLines();
	IOLockUnlock(self->fLock);
}

void
PIEGfxMedia::post(uint32_t kind, uint32_t flags, uint32_t space, uint32_t address)
{
	if (fClient == NULL || fClient->fQueue == NULL) {
		return;
	}
	PIEGfxMediaEvent event = { kind, flags, space, address, fCore->pictures(), ++fEvents, mach_absolute_time() };
	if (kind == kPIEGfxMediaEventSuspend || kind == kPIEGfxMediaEventResume) {
		/* Of the waiting power events only the last suspend and what follows it count. */
		for (uint32_t i = fWaitingCount; kind == kPIEGfxMediaEventSuspend && i-- > 0;) {
			if (fWaiting[i].kind == kPIEGfxMediaEventSuspend) {
				event.flags |= fWaiting[i].flags;
			}
			if (fWaiting[i].kind == kPIEGfxMediaEventSuspend || fWaiting[i].kind == kPIEGfxMediaEventResume) {
				forget(i);
			}
		}
	}
	if (fWaitingCount == kPIEGfxMediaWaitingEvents) {
		forget(0);
	}
	fWaiting[fWaitingCount++] = event;
	deliver();
}

void
PIEGfxMedia::forget(uint32_t index)
{
	fWaitingCount--;
	for (uint32_t i = index; i < fWaitingCount; i++) {
		fWaiting[i] = fWaiting[i + 1];
	}
}

/* Events wait here while the client's queue is full. */
void
PIEGfxMedia::deliver(void)
{
	while (fWaitingCount != 0 && fClient != NULL && fClient->fQueue != NULL &&
	    fClient->fQueue->enqueue(&fWaiting[0], sizeof(fWaiting[0]))) {
		forget(0);
	}
	if (fWaitingCount != 0) {
		fRetry->setTimeoutMS(kPIEGfxMediaRetryMS);
	}
}

void
PIEGfxMedia::retryAction(OSObject *owner, IOTimerEventSource *)
{
	PIEGfxMedia *self = (PIEGfxMedia *)owner;
	IOLockLock(self->fLock);
	self->fSpurious = 0;
	self->updateLines();
	self->deliver();
	IOLockUnlock(self->fLock);
}

/* After a stop: no picture is left for these. */
void
PIEGfxMedia::stopped(void)
{
	fPending = fMMUPending = false;
	fActiveSpace = 0;
	for (uint32_t i = fWaitingCount; i-- > 0;) {
		if (fWaiting[i].kind == kPIEGfxMediaEventDecoder || fWaiting[i].kind == kPIEGfxMediaEventFault) {
			forget(i);
		}
	}
}

static uint32_t
tableAccess(const PIEGfxMediaObject *object)
{
	return kPIEGfxRKRead | (object->access == kPIEGfxMediaReadWrite ? kPIEGfxRKWrite : 0);
}

uint32_t
PIEGfxMedia::directory(uint32_t space) const
{
	return space == 0 ? 0 : fSpaces[space - 1].table.directoryAddress;
}

PIEGfxMediaObject *
PIEGfxMedia::find(uint32_t handle) const
{
	PIEGfxMediaObject *object = fObjects;
	while (object != NULL && object->handle != handle) {
		object = object->next;
	}
	return object;
}

IOReturn
PIEGfxMedia::describe(PIEGfxMediaObject *object)
{
	if (object->backing == NULL || object->length == 0 || object->length % kPIEGfxRKPageSize != 0 ||
	    object->backing->getLength() < object->length || object->length > kPIEGfxMediaMaxBytes) {
		return kIOReturnBadArgument;
	}
	for (int pass = 0; pass < 2; pass++) {
		uint32_t count = 0;
		for (uint64_t offset = 0; offset < object->length;) {
			IOByteCount run = 0;
			uint64_t physical = object->backing->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
			run = run < object->length - offset ? run : object->length - offset;
			if (physical == 0 || run == 0 || physical % kPIEGfxRKPageSize != 0 || run % kPIEGfxRKPageSize != 0 ||
			    physical > UINT32_MAX || run - 1 > UINT32_MAX - physical) {
				return kIOReturnNotPermitted;
			}
			if (pass == 1) {
				object->segments[count] = (PIEGfxRKSegment){ physical, run };
			}
			count++;
			offset += run;
		}
		if (pass == 0) {
			object->segments = IONew(PIEGfxRKSegment, count);
			object->segmentCount = count;
			if (object->segments == NULL) {
				return kIOReturnNoMemory;
			}
		}
	}
	return kIOReturnSuccess;
}

/* Maps the object and puts it on the list. Shared memory takes an address that is
 * free in every space. */
IOReturn
PIEGfxMedia::publish(PIEGfxMediaObject *object)
{
	if (fObjectCount >= kPIEGfxMediaMaxObjects || object->length > kPIEGfxMediaMaxBytes - fBytes ||
	    fNextHandle >= UINT32_MAX - kPIEGfxMediaBufferBase) {
		return kIOReturnNoResources;
	}
	uint32_t access = tableAccess(object);
	if (object->space != 0) {
		PIEGfxRKTable *table = &fSpaces[object->space - 1].table;
		if (table->next >= kSurfaceEndPage) {
			table->next = kPIEGfxRKFirstPage;
		}
		object->address = PIEGfxRKTableFind(table, object->length);
		if (object->address == 0) {
			return kIOReturnNoSpace;
		}
		if (!PIEGfxRKTableMap(table, object->address, object->segments, object->segmentCount, access)) {
			return kIOReturnNoMemory;
		}
	} else {
		uint32_t top = 0xfffff000U;
		for (PIEGfxMediaObject *other = fObjects; other != NULL; other = other->next) {
			if (other->space == 0 && other->address - kPIEGfxRKPageSize < top) {
				top = other->address - kPIEGfxRKPageSize;
			}
		}
		if (object->length >= 0x10000000U || top < kSharedBase + object->length) {
			return kIOReturnNoSpace;
		}
		object->address = top - (uint32_t)object->length;
		/* Every space gets its tables first, so no translation is ever taken back while a picture runs. */
		for (uint32_t i = 0; i < kPIEGfxMediaMaxSpaces; i++) {
			if (fSpaces[i].used && !PIEGfxRKTableReserve(&fSpaces[i].table, object->address, object->length)) {
				return kIOReturnNoMemory;
			}
		}
		for (uint32_t i = 0; i < kPIEGfxMediaMaxSpaces; i++) {
			if (fSpaces[i].used && !PIEGfxRKTableMap(&fSpaces[i].table, object->address, object->segments,
			    object->segmentCount, access)) {
				return kIOReturnNoMemory;
			}
		}
	}
	object->handle = ++fNextHandle;
	object->next = fObjects;
	fObjects = object;
	fObjectCount++;
	fBytes += object->length;
	return kIOReturnSuccess;
}

void
PIEGfxMedia::unmap(PIEGfxMediaObject *object)
{
	for (uint32_t i = 0; i < kPIEGfxMediaMaxSpaces; i++) {
		if (fSpaces[i].used && (object->space == 0 || object->space == i + 1)) {
			PIEGfxRKTableUnmap(&fSpaces[i].table, object->address, object->length);
		}
	}
	fCore->zap(directory(object->space));
	PIEGfxMediaObject **link = &fObjects;
	while (*link != object) {
		link = &(*link)->next;
	}
	*link = object->next;
	fObjectCount--;
	fBytes -= object->length;
}

void
PIEGfxMedia::destroy(PIEGfxMediaObject *object)
{
	OSSafeReleaseNULL(object->memory);
	OSSafeReleaseNULL(object->backing);
	if (object->surface != NULL) {
		object->surface->decrementUseCount();
		object->surface->release();
	}
	if (object->segments != NULL) {
		IODelete(object->segments, PIEGfxRKSegment, object->segmentCount);
	}
	IODelete(object, PIEGfxMediaObject, 1);
}

IOReturn
PIEGfxMedia::createSpace(uint32_t *number)
{
	uint32_t index = 0;
	while (index < kPIEGfxMediaMaxSpaces && fSpaces[index].used) {
		index++;
	}
	if (index == kPIEGfxMediaMaxSpaces) {
		return kIOReturnNoResources;
	}
	PIEGfxRKTable *table = &fSpaces[index].table;
	bzero(table, sizeof(*table));
	table->allocate = tableAllocate;
	table->publish = tablePublish;
	table->context = this;
	bool okay = PIEGfxRKTableInit(table);
	for (PIEGfxMediaObject *object = fObjects; okay && object != NULL; object = object->next) {
		okay = object->space != 0 || PIEGfxRKTableMap(table, object->address, object->segments, object->segmentCount,
		    tableAccess(object));
	}
	if (!okay) {
		dropTable(table);
		return kIOReturnNoMemory;
	}
	fSpaces[index].used = true;
	*number = index + 1;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxMedia::destroySpace(uint32_t number)
{
	if (number == 0 || number > kPIEGfxMediaMaxSpaces || !fSpaces[number - 1].used) {
		return kIOReturnBadArgument;
	}
	for (PIEGfxMediaObject *object = fObjects; object != NULL; object = object->next) {
		if (object->space == number) {
			return kIOReturnStillOpen;
		}
	}
	if (fCore->isDead()) {
		return kIOReturnNotResponding;
	}
	if (fCore->powered() && fCore->activeDirectory() == directory(number)) {
		piemedia::Error error = fCore->powerOff();
		updateLines();
		if (error != piemedia::Success) {
			return error == piemedia::Busy ? kIOReturnBusy : kIOReturnNotResponding;
		}
		fActiveSpace = 0;
	}
	dropTable(&fSpaces[number - 1].table);
	fSpaces[number - 1].used = false;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxMedia::import(PIEGfxMediaUserClient *client, PIEGfxMediaMemory *memory)
{
	if (memory->space == 0 || memory->space > kPIEGfxMediaMaxSpaces || !fSpaces[memory->space - 1].used ||
	    memory->port == 0 || memory->access > kPIEGfxMediaReadWrite || memory->handle != 0 || memory->address != 0 ||
	    memory->length != 0 || memory->reserved != 0) {
		return kIOReturnBadArgument;
	}
	IOSurfaceRoot *root = IOSurfaceRoot::get();
	PIEGfxMediaObject *object = root != NULL ? IONewZero(PIEGfxMediaObject, 1) : NULL;
	if (object == NULL) {
		return root != NULL ? kIOReturnNoMemory : kIOReturnNotReady;
	}
	IOSurface *surface = root->copySurfaceForPort(client->fTask, (mach_port_name_t)memory->port);
	if (surface == NULL) {
		destroy(object);
		return kIOReturnNotFound;
	}
	surface->incrementUseCount();
	object->surface = surface;
	object->space = memory->space;
	object->access = memory->access;
	object->length = surface->getAllocSize();
	object->backing = surface->getMemoryDescriptor();
	if (object->backing != NULL) {
		object->backing->retain();
		uint64_t pages = (object->length + kPIEGfxRKPageSize - 1) & ~(uint64_t)(kPIEGfxRKPageSize - 1);
		if (pages <= object->backing->getLength()) {
			object->length = pages;
		}
	}
	IOReturn result = describe(object);
	if (result == kIOReturnSuccess) {
		result = publish(object);
	}
	if (result != kIOReturnSuccess) {
		destroy(object);
		return result;
	}
	memory->handle = object->handle;
	memory->address = object->address;
	memory->length = object->length;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxMedia::allocate(PIEGfxMediaUserClient *client, PIEGfxMediaMemory *memory)
{
	if (memory->space != 0 || memory->port != 0 || memory->access > kPIEGfxMediaReadWrite || memory->handle != 0 || memory->address != 0 ||
	    memory->reserved != 0 || memory->length == 0 || memory->length > (16U << 20)) {
		return kIOReturnBadArgument;
	}
	const uint64_t mask = kPIEGfxMappingPageSize - 1;
	PIEGfxMediaObject *object = IONewZero(PIEGfxMediaObject, 1);
	if (object == NULL) {
		return kIOReturnNoMemory;
	}
	object->length = (memory->length + mask) & ~mask;
	object->access = memory->access;
	IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryKernelUserShared | kIOMapWriteCombineCache, object->length, 0xffffffffULL & ~mask);
	object->backing = buffer;
	object->memory = OSTypeAlloc(PIEGfxMemory);
	IOReturn result = kIOReturnNoMemory;
	if (buffer != NULL) {
		bzero(buffer->getBytesNoCopy(), object->length);
		barrier();
		if (object->memory != NULL && object->memory->initWith(buffer, client->fTask, kIOMapWriteCombineCache)) {
			result = describe(object);
		}
	}
	if (result == kIOReturnSuccess) {
		result = publish(object);
	}
	if (result != kIOReturnSuccess) {
		destroy(object);
		return result;
	}
	memory->handle = object->handle;
	memory->address = object->address;
	memory->length = object->length;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxMedia::releaseObject(PIEGfxMediaUserClient *client, uint32_t handle)
{
	PIEGfxMediaObject *object = find(handle);
	if (object == NULL) {
		return kIOReturnBadArgument;
	}
	if (!fCore->released(directory(object->space))) {
		return fCore->isDead() ? kIOReturnNotResponding : kIOReturnBusy;
	}
	unmap(object);
	client->revoke(object->memory);
	destroy(object);
	return kIOReturnSuccess;
}

IOReturn
PIEGfxMedia::sync(const PIEGfxMediaSyncRange *range)
{
	PIEGfxMediaObject *object = find(range->handle);
	if (object == NULL || range->reserved != 0 || range->length == 0 || range->offset > object->length ||
	    range->length > object->length - range->offset) {
		return kIOReturnBadArgument;
	}
	uint32_t mode = object->surface != NULL ? object->surface->getCacheMode() : kIOSurfaceABICacheWriteCombine;
	if (mode != kIOSurfaceABICacheWriteThru && mode != kIOSurfaceABICacheCopyback && mode != kIOSurfaceABICacheCopybackInner) {
		barrier();
		return kIOReturnSuccess;
	}
	uint64_t at = 0, end = range->offset + range->length;
	for (uint32_t i = 0; i < object->segmentCount && at < end; i++) {
		const PIEGfxRKSegment *segment = &object->segments[i];
		uint64_t first = at > range->offset ? at : range->offset;
		uint64_t last = at + segment->length < end ? at + segment->length : end;
		if (first < last) {
			flush_dcache64(segment->bus + (first - at), (unsigned)(last - first), TRUE);
		}
		at += segment->length;
	}
	barrier();
	return kIOReturnSuccess;
}

void
PIEGfxMedia::getInfo(PIEGfxMediaInfo *info) const
{
	bzero(info, sizeof(*info));
	info->version = kPIEGfxMediaVersion;
	info->size = sizeof(*info);
	info->decoder = kPIEGfxMediaVDPU121;
	info->flags = (fCore->powered() ? kPIEGfxMediaPowered : 0) | (fCore->running() ? kPIEGfxMediaRunning : 0) |
	    (fCore->isDead() ? kPIEGfxMediaDead : 0) | (fCore->suspended() ? kPIEGfxMediaSuspended : 0);
	info->windowBase = kBlockBase + piemedia::WindowOffset;
	info->windowLength = piemedia::DecoderBytes + piemedia::MMUBytes;
	info->startOffset = piemedia::StartOffset;
	IODeviceMemory *memory = fNode->getDeviceMemoryWithIndex(0);
	info->nodeBase = memory->getPhysicalAddress();
	info->nodeLength = memory->getLength();
	info->activeSpace = fActiveSpace;
	for (uint32_t i = 0; i < kPIEGfxMediaMaxSpaces; i++) {
		info->spaces += fSpaces[i].used;
	}
	info->objects = fObjectCount;
	info->stops = fCore->stops;
	info->pictures = fCore->pictures();
	info->bytes = fBytes;
	uint32_t feedback = 0;
	if (pie_rk_read(PIE_RK_CRU, 0x40, &feedback) == kIOReturnSuccess) {
		info->clockHz = feedback == 0x2064 ? 1200000000ULL / kClockDivider :
		    feedback == 0x2063 ? 1188000000ULL / kClockDivider : 0;
	}
	strlcpy(info->nodePath, fPath, sizeof(info->nodePath));
}

IOReturn
PIEGfxMedia::readRegisters(PIEGfxMediaRead *request)
{
	if (request->count > kPIEGfxMediaMaxRegisters || !fCore->readAllowed(request->offset, request->count)) {
		return kIOReturnBadArgument;
	}
	if (!fCore->powered() || fCore->isDead()) {
		return kIOReturnNotReady;
	}
	for (uint32_t i = 0; i < request->count; i++) {
		request->values[i] = fCore->readRegister(request->offset + i * 4);
	}
	return kIOReturnSuccess;
}

static IOReturn
answer(piemedia::Error error)
{
	static const IOReturn results[] = { kIOReturnSuccess, kIOReturnBusy, kIOReturnNotReady, kIOReturnNotResponding };
	return results[error];
}

IOReturn
PIEGfxMedia::writeRegisters(const PIEGfxMediaWrite *request)
{
	if (request->count == 0 || request->count > kPIEGfxMediaMaxRegisters || request->reserved != 0) {
		return kIOReturnBadArgument;
	}
	for (uint32_t i = 0; i < request->count; i++) {
		if (!piemedia::Core::writeAllowed(request->registers[i].offset)) {
			return kIOReturnNotPermitted;
		}
	}
	if (!fCore->powered() || fCore->isDead() || fActiveSpace == 0) {
		return kIOReturnNotReady;
	}
	for (uint32_t i = 0; i < request->count; i++) {
		if (request->registers[i].offset == piemedia::StartOffset && (request->registers[i].value & piemedia::StartBit)) {
			fSpurious = 0;
			fStorm = false;
		}
		piemedia::Error error = fCore->writeRegister(request->registers[i].offset, request->registers[i].value);
		if (error != piemedia::Success) {
			return answer(error);
		}
	}
	return kIOReturnSuccess;
}

template <class Structure>
static bool
versioned(const Structure *structure)
{
	return structure->version == kPIEGfxMediaVersion && structure->size == sizeof(*structure);
}

IOReturn
PIEGfxMedia::method(PIEGfxMediaUserClient *client, uint32_t selector, IOExternalMethodArguments *args)
{
	const void *input = args->structureInput;
	uint64_t scalar = args->scalarInputCount != 0 ? args->scalarInput[0] : 0;
	IOReturn result = kIOReturnUnsupported;
	if (scalar > UINT32_MAX) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fLock);
	if (fStopping || fClient != client || client->fClosed) {
		IOLockUnlock(fLock);
		return kIOReturnNotOpen;
	}
	if (fCore->isDead() && (selector == kPIEGfxMediaCreateSpace || selector == kPIEGfxMediaImportSurface ||
	    selector == kPIEGfxMediaAllocateBuffer)) {
		IOLockUnlock(fLock);
		return kIOReturnNotResponding;
	}
	switch (selector) {
	case kPIEGfxMediaGetInfo:
		getInfo((PIEGfxMediaInfo *)args->structureOutput);
		result = kIOReturnSuccess;
		break;
	case kPIEGfxMediaReadRegisters: {
		PIEGfxMediaRead *request = (PIEGfxMediaRead *)args->structureOutput;
		memcpy(request, input, sizeof(*request));
		result = versioned(request) ? readRegisters(request) : kIOReturnBadArgument;
		break;
	}
	case kPIEGfxMediaWriteRegisters: {
		const PIEGfxMediaWrite *request = (const PIEGfxMediaWrite *)input;
		result = versioned(request) ? writeRegisters(request) : kIOReturnBadArgument;
		break;
	}
	case kPIEGfxMediaCreateSpace: {
		uint32_t number = 0;
		result = createSpace(&number);
		args->scalarOutput[0] = number;
		break;
	}
	case kPIEGfxMediaDestroySpace:
		result = destroySpace((uint32_t)scalar);
		break;
	case kPIEGfxMediaImportSurface:
	case kPIEGfxMediaAllocateBuffer: {
		PIEGfxMediaMemory *memory = (PIEGfxMediaMemory *)args->structureOutput;
		memcpy(memory, input, sizeof(*memory));
		result = !versioned(memory) ? kIOReturnBadArgument :
		    selector == kPIEGfxMediaImportSurface ? import(client, memory) : allocate(client, memory);
		break;
	}
	case kPIEGfxMediaRelease:
		result = releaseObject(client, (uint32_t)scalar);
		break;
	case kPIEGfxMediaSync: {
		const PIEGfxMediaSyncRange *range = (const PIEGfxMediaSyncRange *)input;
		result = versioned(range) ? sync(range) : kIOReturnBadArgument;
		break;
	}
	case kPIEGfxMediaActivate:
		if (scalar == 0 || scalar > kPIEGfxMediaMaxSpaces || !fSpaces[scalar - 1].used) {
			result = kIOReturnBadArgument;
			break;
		}
		result = answer(fCore->activate(directory((uint32_t)scalar)));
		if (result == kIOReturnSuccess) {
			fActiveSpace = (uint32_t)scalar;
		} else if (!fCore->powered()) {
			fActiveSpace = 0;
		}
		break;
	case kPIEGfxMediaAckInterrupt:
		if (!fPending) {
			result = fCore->isDead() ? kIOReturnNotResponding : kIOReturnNotReady;
			break;
		}
		result = answer(fCore->settle());
		if (result == kIOReturnSuccess) {
			fPending = false;
		}
		break;
	case kPIEGfxMediaPowerOn:
		result = answer(fCore->powerOn());
		break;
	case kPIEGfxMediaStop:
	case kPIEGfxMediaPowerOff:
		result = answer(selector == kPIEGfxMediaStop ? fCore->stop() : fCore->powerOff());
		if (result == kIOReturnSuccess) {
			stopped();
		}
		break;
	default:
		break;
	}
	updateLines();
	IOLockUnlock(fLock);
	return result;
}

/* The IOSleep calls let the running picture end. */
void
PIEGfxMedia::suspend(void)
{
	IOLockLock(fLock);
	fCore->suspend();
	fLost = false;
	for (uint32_t waited = 0; fCore->running() && waited < kPIEGfxMediaSuspendMS; waited += 5) {
		IOLockUnlock(fLock);
		IOSleep(5);
		IOLockLock(fLock);
	}
	fLost = fCore->running();
	piemedia::Error error = fCore->stop();
	if (error == piemedia::Success) {
		stopped();
	}
	updateLines();
	post(kPIEGfxMediaEventSuspend, fLost ? kPIEGfxMediaSuspendLost : 0, 0, 0);
	IOLockUnlock(fLock);
	if (fLost) {
		IOLog("PIEGfx: media suspend cut a picture\n");
	}
	if (error != piemedia::Success) {
		IOLog("PIEGfx: video decoder not proved idle before sleep; it is off limits\n");
	}
}

void
PIEGfxMedia::resume(void)
{
	IOLockLock(fLock);
	fCore->resume();
	post(kPIEGfxMediaEventResume, 0, 0, 0);
	IOLockUnlock(fLock);
}

IOReturn
PIEGfxMedia::open(task_t task, void *securityID, UInt32 type, IOUserClient **handler)
{
	PIEGfxMediaUserClient *client = OSTypeAlloc(PIEGfxMediaUserClient);
	if (client == NULL) {
		return kIOReturnNoMemory;
	}
	if (!client->initWith(this, task, securityID, type)) {
		client->fClosed = true;
		client->release();
		return kIOReturnNoMemory;
	}
	IOLockLock(fLock);
	IOReturn result = fStopping ? kIOReturnNotReady : fClient != NULL ? kIOReturnExclusiveAccess :
	    fCore->isDead() ? kIOReturnNotResponding : kIOReturnSuccess;
	if (result == kIOReturnSuccess) {
		fClient = client;
		fPending = fMMUPending = false;
		fWaitingCount = 0;
	}
	IOLockUnlock(fLock);
	if (result == kIOReturnSuccess && !client->attach(fOwner)) {
		result = kIOReturnError;
	} else if (result == kIOReturnSuccess && !client->start(fOwner)) {
		client->detach(fOwner);
		result = kIOReturnError;
	}
	if (result != kIOReturnSuccess) {
		close(client);
		client->release();
		return result;
	}
	*handler = client;
	return kIOReturnSuccess;
}

/* After a failed proof the client's memory, its surfaces and the page tables stay
 * allocated for good. */
void
PIEGfxMedia::close(PIEGfxMediaUserClient *client)
{
	PIEGfxMemory *queueMemory = NULL;
	IOSharedDataQueue *queue = NULL;
	mach_port_t port = MACH_PORT_NULL;
	IOLockLock(fLock);
	if (client->fClosed) {
		IOLockUnlock(fLock);
		return;
	}
	client->fClosed = true;
	queue = client->fQueue;
	queueMemory = client->fQueueMemory;
	port = client->fPort;
	if (queue != NULL) {
		queue->setNotificationPort(MACH_PORT_NULL);
	}
	client->fQueue = NULL;
	client->fQueueMemory = NULL;
	client->fPort = MACH_PORT_NULL;
	if (fClient == client) {
		bool proved = fCore->stop() == piemedia::Success;
		uint32_t kept = 0;
		stopped();
		fWaitingCount = 0;
		for (PIEGfxMediaObject *object = fObjects, *next; object != NULL; object = next) {
			next = object->next;
			client->revoke(object->memory);
			if (proved) {
				unmap(object);
				destroy(object);
			} else {
				kept++;
			}
		}
		for (uint32_t i = 0; proved && i < kPIEGfxMediaMaxSpaces; i++) {
			if (fSpaces[i].used) {
				dropTable(&fSpaces[i].table);
				fSpaces[i].used = false;
			}
		}
		fClient = NULL;
		updateLines();
		if (!proved) {
			IOLog("PIEGfx: media decoder not proved idle; %u objects and %llu bytes stay pinned\n", kept,
			    (unsigned long long)fBytes);
		}
	}
	IOLockUnlock(fLock);
	if (port != MACH_PORT_NULL) {
		client->releaseNotificationPort(port);
	}
	client->revoke(queueMemory);
	OSSafeReleaseNULL(queueMemory);
	OSSafeReleaseNULL(queue);
}

bool
PIEGfxMediaUserClient::initWith(PIEGfxMedia *media, task_t task, void *securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(task, securityID, type)) {
		return false;
	}
	fMedia = media;
	fMedia->retain();
	fTask = task;
	if (!setProperty(kIOUserClientDefaultLockingKey, kOSBooleanFalse) ||
	    !setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse)) {
		return false;
	}
	fQueue = IOSharedDataQueue::withEntries(kPIEGfxMediaQueueEntries, sizeof(PIEGfxMediaEvent));
	IOMemoryDescriptor *backing = fQueue != NULL ? fQueue->getMemoryDescriptor() : NULL;
	fQueueMemory = OSTypeAlloc(PIEGfxMemory);
	bool okay = backing != NULL && fQueueMemory != NULL && fQueueMemory->initWith(backing, task, kIOMapDefaultCache);
	OSSafeReleaseNULL(backing);
	return okay;
}

void
PIEGfxMediaUserClient::revoke(PIEGfxMemory *memory)
{
	if (memory == NULL) {
		return;
	}
	memory->revoke();
	IOMemoryMap *mapping;
	while ((mapping = removeMappingForDescriptor(memory->mappedDescriptor())) != NULL) {
		mapping->unmap();
		mapping->release();
	}
}

IOReturn
PIEGfxMediaUserClient::close(void)
{
	fMedia->close(this);
	terminate();
	return kIOReturnSuccess;
}

IOReturn PIEGfxMediaUserClient::clientClose(void) { return close(); }
IOReturn PIEGfxMediaUserClient::clientDied(void) { return close(); }

void
PIEGfxMediaUserClient::free(void)
{
	if (fMedia != NULL) {
		fMedia->close(this);
	}
	OSSafeReleaseNULL(fQueueMemory);
	OSSafeReleaseNULL(fQueue);
	OSSafeReleaseNULL(fMedia);
	IOUserClient::free();
}

static const struct { uint32_t scalarIn, structureIn, scalarOut, structureOut; } sShapes[kPIEGfxMediaMethodCount] = {
	{ 0, 0, 0, sizeof(PIEGfxMediaInfo) },
	{ 0, sizeof(PIEGfxMediaRead), 0, sizeof(PIEGfxMediaRead) },
	{ 0, sizeof(PIEGfxMediaWrite), 0, 0 },
	{ 0, 0, 1, 0 },
	{ 1, 0, 0, 0 },
	{ 0, sizeof(PIEGfxMediaMemory), 0, sizeof(PIEGfxMediaMemory) },
	{ 0, sizeof(PIEGfxMediaMemory), 0, sizeof(PIEGfxMediaMemory) },
	{ 1, 0, 0, 0 },
	{ 0, sizeof(PIEGfxMediaSyncRange), 0, 0 },
	{ 1, 0, 0, 0 },
	{ 0, 0, 0, 0 },
	{ 0, 0, 0, 0 },
	{ 0, 0, 0, 0 },
	{ 0, 0, 0, 0 },
};

IOReturn
PIEGfxMediaUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
    OSObject *, void *)
{
	if (current_task() != fTask) {
		return kIOReturnNotPermitted;
	}
	if (selector >= kPIEGfxMediaMethodCount) {
		return kIOReturnUnsupported;
	}
	if (args == NULL || args->structureInputDescriptor != NULL || args->structureOutputDescriptor != NULL ||
	    args->asyncWakePort != MACH_PORT_NULL || args->scalarInputCount != sShapes[selector].scalarIn ||
	    args->structureInputSize != sShapes[selector].structureIn ||
	    args->scalarOutputCount != sShapes[selector].scalarOut ||
	    args->structureOutputSize != sShapes[selector].structureOut ||
	    (args->structureInputSize != 0 && args->structureInput == NULL) ||
	    (args->structureOutputSize != 0 && args->structureOutput == NULL)) {
		return kIOReturnBadArgument;
	}
	return fMedia->method(this, selector, args);
}

IOReturn
PIEGfxMediaUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	if (options == NULL || memory == NULL) {
		return kIOReturnBadArgument;
	}
	*memory = NULL;
	*options = 0;
	if (current_task() != fTask) {
		return kIOReturnNotPermitted;
	}
	IOReturn result = kIOReturnBadArgument;
	IOLockLock(fMedia->fLock);
	if (fClosed) {
		result = kIOReturnNotOpen;
	} else if (type == kPIEGfxMediaEventQueue) {
		*memory = fQueueMemory;
	} else if (type > kPIEGfxMediaBufferBase) {
		PIEGfxMediaObject *object = fMedia->find(type - kPIEGfxMediaBufferBase);
		if (object != NULL && object->memory != NULL) {
			*memory = object->memory;
			*options = kIOMapWriteCombineCache;
		}
	}
	if (*memory != NULL) {
		(*memory)->retain();
		result = kIOReturnSuccess;
	}
	IOLockUnlock(fMedia->fLock);
	return result;
}

IOReturn
PIEGfxMediaUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t)
{
	if (current_task() != fTask) {
		return kIOReturnNotPermitted;
	}
	if (type != kPIEGfxMediaEventQueue) {
		return kIOReturnBadArgument;
	}
	mach_port_t old = MACH_PORT_NULL;
	IOReturn result = kIOReturnNotOpen;
	IOLockLock(fMedia->fLock);
	if (!fClosed && fQueue != NULL) {
		old = fPort;
		fPort = port;
		fQueue->setNotificationPort(port);
		result = kIOReturnSuccess;
	}
	IOLockUnlock(fMedia->fLock);
	if (old != MACH_PORT_NULL) {
		releaseNotificationPort(old);
	}
	return result;
}
