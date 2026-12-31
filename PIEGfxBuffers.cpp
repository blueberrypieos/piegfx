/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */


#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMultiMemoryDescriptor.h>
#include <IOSurface/IOSurfaceKernel.h>
#include <IOSurface/IOSurfaceUserClientABI.h>
#include <kern/task.h>
#include <libkern/libkern.h>
#include <mach/vm_param.h>
#include <libkern/c++/OSData.h>
#include <pie/rpi.h>

#include "PIEGfxController.h"
#include "PIEGfxAdreno.h"
#include "PIEGfxHVS.h"
#include "PIEGfxV3D.h"

OSDefineMetaClassAndStructors(PIEGfxBuffer, OSObject);

void
PIEGfxBuffer::free(void)
{
	if (fPrepared) {
		fMemory->complete();
	}
	OSSafeReleaseNULL(fMemory);
	OSSafeReleaseNULL(fDisplay);
	OSSafeReleaseNULL(fPieces);
	OSObject::free();
}

static const uint32_t kMaxMemorySegments = (uint32_t)(kPIEGfxClientMemoryLimit / 4096U);

struct DMARange {
	uint64_t physical;
	uint64_t bus;
	uint64_t length;
};

static DMARange
dmaRange(OSData *data, unsigned index)
{
	DMARange range;
	memcpy(&range, (const uint8_t *)data->getBytesNoCopy() + index * sizeof(range), sizeof(range));
	return range;
}

static IOReturn
dmaRanges(IORegistryEntry *node, OSData **ranges)
{
	OSObject *property = node->getProperty("pieboot,dma-ranges");
	*ranges = OSDynamicCast(OSData, property);
	if (property == NULL) {
		return kIOReturnSuccess;
	}
	if (*ranges == NULL || (*ranges)->getLength() == 0 ||
	    (*ranges)->getLength() % sizeof(DMARange) != 0) {
		return kIOReturnNotPermitted;
	}
	unsigned count = (*ranges)->getLength() / sizeof(DMARange);
	for (unsigned i = 0; i < count; i++) {
		DMARange range = dmaRange(*ranges, i);
		if (range.length == 0 || range.physical > UINT64_MAX - range.length ||
		    range.bus > UINT64_MAX - range.length) {
			return kIOReturnNotPermitted;
		}
	}
	return kIOReturnSuccess;
}

static IOReturn
allocationMask(IORegistryEntry *node, uint64_t busMask, uint64_t *mask)
{
	OSData *ranges;
	IOReturn result = dmaRanges(node, &ranges);
	if (result != kIOReturnSuccess) {
		return result;
	}
	uint64_t reach = 1ULL << 32;
	if (busMask < reach - 1) {
		reach = busMask + 1;
	}
	if (ranges != NULL) {
		reach = 0;
		bool grew;
		do {
			grew = false;
			unsigned count = ranges->getLength() / sizeof(DMARange);
			for (unsigned i = 0; i < count; i++) {
				DMARange range = dmaRange(ranges, i);
				uint64_t usable = piegfxV3DReachSpan(range.bus, range.length, busMask);
				uint64_t end = range.physical + usable;
				if (range.physical <= reach && end > reach) {
					reach = end;
					grew = true;
				}
			}
		} while (grew);
		if (reach > (1ULL << 32)) {
			reach = 1ULL << 32;
		}
	}
	uint64_t aperture = 1;
	while (aperture <= reach / 2) {
		aperture <<= 1;
	}
	if (aperture < kPIEGfxMappingPageSize) {
		return kIOReturnNotPermitted;
	}
	*mask = aperture - 1;
	return kIOReturnSuccess;
}

bool
PIEGfxController::framebufferBus(uint64_t physical, uint64_t length, uint64_t *bus) const
{
	OSData *ranges;
	uint64_t lastBus, firstPhysical, lastPhysical;
	if (fDisplayNode == NULL || length == 0 || physical > UINT64_MAX - length ||
	    dmaRanges(fDisplayNode, &ranges) != kIOReturnSuccess ||
	    !RPiDMAAddress(fDisplayNode, physical, bus) || *bus > UINT64_MAX - length ||
	    !RPiDMAAddress(fDisplayNode, physical + length - 1, &lastBus) ||
	    lastBus != *bus + length - 1 ||
	    !RPiCPUAddress(fDisplayNode, *bus, &firstPhysical) || firstPhysical != physical ||
	    !RPiCPUAddress(fDisplayNode, lastBus, &lastPhysical) || lastPhysical != physical + length - 1) {
		return false;
	}
	if (ranges != NULL) {
		unsigned count = ranges->getLength() / sizeof(DMARange);
		for (unsigned i = 0; i < count; i++) {
			DMARange range = dmaRange(ranges, i);
			uint64_t physicalEnd = range.physical + range.length;
			uint64_t busEnd = range.bus + range.length;
			if ((range.physical > physical && range.physical < physical + length) ||
			    (physicalEnd > physical && physicalEnd < physical + length) ||
			    (range.bus > *bus && range.bus < *bus + length) ||
			    (busEnd > *bus && busEnd < *bus + length)) {
				return false;
			}
		}
	}
	return true;
}

static bool
dmaSpan(IORegistryEntry *node, OSData *ranges, uint64_t physical, uint64_t *length,
    uint64_t *bus)
{
	uint64_t end = physical + *length;
	if (ranges != NULL) {
		unsigned count = ranges->getLength() / sizeof(DMARange);
		for (unsigned i = 0; i < count; i++) {
			DMARange range = dmaRange(ranges, i);
			uint64_t top = range.physical + range.length;
			if (range.physical > physical && range.physical < end) {
				end = range.physical;
			}
			if (top > physical && top < end) {
				end = top;
			}
		}
	}
	uint64_t last;
	*length = end - physical;
	return RPiDMAAddress(node, physical, bus) &&
	    RPiDMAAddress(node, end - 1, &last) &&
	    *bus <= UINT64_MAX - (*length - 1) && last == *bus + *length - 1;
}

static uint64_t
bufferPhysicalMask(uint64_t mask, bool contiguous)
{
	return contiguous ? mask & ~(uint64_t)(kPIEGfxMappingPageSize - 1) : mask;
}

static bool
bufferInPieces(bool contiguous, uint64_t pageSize)
{
	return !contiguous && pageSize < kPIEGfxMappingPageSize;
}

static uint64_t
pieceTime(void)
{
	uint64_t nanoseconds = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);
	return nanoseconds;
}

IOReturn
PIEGfxBuffer::allocatePieces(IOOptionBits options, uint64_t length, uint64_t mask, PIEGfxPieceSize *size)
{
	const uint64_t granule = kPIEGfxMappingPageSize;
	const uint64_t pieceMask = mask & ~(granule - 1);
	if (length == 0 || length % granule != 0 || length > kPIEGfxClientMemoryLimit || pieceMask < granule - 1) {
		return kIOReturnBadArgument;
	}
	const uint32_t capacity = (uint32_t)(length / granule);
	fPieces = OSArray::withCapacity(capacity);
	if (fPieces == NULL) {
		return kIOReturnNoMemory;
	}
	const uint64_t began = size->begin(length, pieceTime());
	uint64_t piece = began, most = began;
	bool refused = false;
	for (uint64_t done = 0; done < length;) {
		while (piece > length - done) {
			piece /= 2;
		}
		IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    options | kIOMemoryPhysicallyContiguous, piece, pieceMask);
		if (buffer == NULL) {
			refused = true;
			if (piece == granule) {
				size->end(began, granule, refused, pieceTime());
				return kIOReturnNoMemory;
			}
			piece /= 2;
			most = piece;
			continue;
		}
		bool kept = fPieces->getCount() < capacity && fPieces->setObject(buffer);
		buffer->release();
		if (!kept) {
			return kIOReturnError;
		}
		IOByteCount run = 0;
		uint64_t physical = buffer->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
		void *bytes = buffer->getBytesNoCopy();
		if (bytes == NULL || ((uintptr_t)bytes & (granule - 1)) != 0 || buffer->getLength() != piece ||
		    physical == 0 || run < piece || (physical & (granule - 1)) != 0 || physical > pieceMask ||
		    piece - 1 > pieceMask - physical) {
			return kIOReturnError;
		}
		bzero(bytes, (size_t)piece);
		done += piece;
	}
	size->end(began, most, refused, pieceTime());
	const uint32_t count = fPieces->getCount();
	IOMemoryDescriptor **descriptors = IONew(IOMemoryDescriptor *, count);
	if (descriptors == NULL) {
		return kIOReturnNoMemory;
	}
	for (uint32_t i = 0; i < count; i++) {
		descriptors[i] = (IOMemoryDescriptor *)fPieces->getObject(i);
	}
	fMemory = IOMultiMemoryDescriptor::withDescriptors(descriptors, count, kIODirectionInOut, false);
	IODelete(descriptors, IOMemoryDescriptor *, count);
	return fMemory != NULL ? kIOReturnSuccess : kIOReturnNoMemory;
}

static IOReturn
walkSegments(IOMemoryDescriptor *memory, uint64_t length, IORegistryEntry *target,
    PIEGfxSegment *segments, uint32_t capacity, uint32_t *count, bool *contiguous)
{
	OSData *ranges;
	IOReturn result = dmaRanges(target, &ranges);
	if (result != kIOReturnSuccess) {
		return result;
	}
	*count = 0;
	*contiguous = true;
	uint64_t previousPhysicalEnd = 0;
	PIEGfxSegment last = {};
	for (IOByteCount offset = 0; offset < length;) {
		IOByteCount run = 0;
		uint64_t physical = memory->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
		run = run < length - offset ? run : length - offset;
		if (physical == 0 || run == 0 || physical > UINT64_MAX - run) {
			return kIOReturnBadArgument;
		}
		if (offset != 0 && physical != previousPhysicalEnd) {
			*contiguous = false;
		}
		previousPhysicalEnd = physical + run;
		for (IOByteCount done = 0; done < run;) {
			uint64_t span = run - done, bus;
			if (!dmaSpan(target, ranges, physical + done, &span, &bus)) {
				return kIOReturnNotPermitted;
			}
			if (*count != 0 && last.busAddress <= UINT64_MAX - last.length &&
			    last.busAddress + last.length == bus) {
				last.length += span;
			} else {
				if (*count == kMaxMemorySegments || (segments != NULL && *count == capacity)) {
					return kIOReturnNoResources;
				}
				last.busAddress = bus;
				last.length = span;
				(*count)++;
			}
			if (segments != NULL) {
				segments[*count - 1] = last;
			}
			done += span;
		}
		offset += run;
	}
	*contiguous = *contiguous && *count == 1;
	return kIOReturnSuccess;
}

static bool
cleanMemory(IOMemoryDescriptor *memory, uint64_t length)
{
	for (IOByteCount offset = 0; offset < length;) {
		IOByteCount run = 0;
		uint64_t physical = memory->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
		run = run < length - offset ? run : length - offset;
		if (physical == 0 || run == 0 || physical > UINT64_MAX - run) {
			return false;
		}
		for (IOByteCount done = 0; done < run;) {
			unsigned chunk = (unsigned)(run - done < (1U << 30) ? run - done : (1U << 30));
			flush_dcache64(physical + done, chunk, TRUE);
			done += chunk;
		}
		offset += run;
	}
	OSMemoryBarrier();
	return true;
}

IOReturn
PIEGfxUserClient::checkMemoryLimit(uint64_t length) const
{
	if (length == 0 || length > kPIEGfxClientMemoryLimit ||
	    fMemoryBytes > fMemoryLimit || length > fMemoryLimit - fMemoryBytes ||
	    fHandles.count >= kPIEGfxMaxMemoryObjects ||
	    fNextMemoryHandle >= UINT32_MAX - kPIEGfxBufferBase) {
		return kIOReturnNoResources;
	}
	return kIOReturnSuccess;
}

static uint64_t
largestMemoryLimit(void)
{
	uint64_t limit = (max_mem / 2) & ~(uint64_t)(kPIEGfxMappingPageSize - 1);
	limit = limit < (1ULL << 32) ? limit : 1ULL << 32;
	return limit > kPIEGfxClientMemoryLimit ? limit : kPIEGfxClientMemoryLimit;
}

IOReturn
PIEGfxUserClient::memoryLimit(IOExternalMethodArguments *args)
{
	const uint64_t limit = args->scalarInput[0], largest = largestMemoryLimit();
	if (limit != 0) {
		if (IOUserClient::clientHasPrivilege(fTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
			return kIOReturnNotPrivileged;
		}
		if (limit > largest || (limit & (kPIEGfxMappingPageSize - 1)) != 0) {
			return kIOReturnBadArgument;
		}
		fMemoryLimit = limit;
	}
	args->scalarOutput[0] = fMemoryLimit;
	args->scalarOutput[1] = largest;
	args->scalarOutput[2] = fMemoryBytes;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::collectSegments(MemoryObject *object, IORegistryEntry *target)
{
	if (object->backing == NULL || object->backing->getLength() < object->info.length) {
		return kIOReturnBadArgument;
	}
	bool contiguous;
	uint32_t count;
	IOReturn result = walkSegments(object->backing, object->info.length, target, NULL, 0,
	    &count, &contiguous);
	if (result != kIOReturnSuccess) {
		return result;
	}
	object->info.segmentCount = count;
	object->segments = IONew(PIEGfxSegment, count);
	if (object->segments == NULL) {
		return kIOReturnNoMemory;
	}
	result = walkSegments(object->backing, object->info.length, target, object->segments,
	    object->info.segmentCount, &count, &contiguous);
	if (result != kIOReturnSuccess || count != object->info.segmentCount) {
		return result != kIOReturnSuccess ? result : kIOReturnBadArgument;
	}
	result = validateV3DMemory(object);
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (contiguous) {
		object->info.flags |= kPIEGfxMemoryContiguous;
		object->info.busAddress = object->segments[0].busAddress;
	}
	result = validateDE33Memory(object);
	return result != kIOReturnSuccess ? result : validateOVLMemory(object);
}

IOReturn
PIEGfxUserClient::validateOVLMemory(const MemoryObject *object) const
{
	if (object->info.target != kPIEGfxTargetOVL) {
		return kIOReturnSuccess;
	}
	if ((object->info.flags & kPIEGfxMemoryContiguous) == 0 || object->info.segmentCount != 1 ||
	    object->segments == NULL || object->segments[0].length < object->info.length ||
	    !pie_ovl_admitted(object->segments[0].busAddress, object->info.length)) {
		if (!fController->fOVLStorageLogged) {
			fController->fOVLStorageLogged = true;
			IOLog("PIEGfx: OVL storage refused segments=%u bus=0x%llx bytes=%llu\n", object->info.segmentCount,
			    (unsigned long long)object->info.busAddress, (unsigned long long)object->info.length);
		}
		return kIOReturnNotPermitted;
	}
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::validateDE33Memory(const MemoryObject *object) const
{
	if (object->info.target != kPIEGfxTargetDE33) {
		return kIOReturnSuccess;
	}
	if ((object->info.flags & kPIEGfxMemoryContiguous) == 0 || object->info.segmentCount != 1 ||
	    object->segments == NULL || object->segments[0].length < object->info.length ||
	    !pie_de33_segment_admitted(object->segments[0].busAddress, object->info.length)) {
		IOLog("PIEGfx: DE33 storage refused segments=%u bus=0x%llx bytes=%llu\n", object->info.segmentCount,
		    (unsigned long long)object->info.busAddress, (unsigned long long)object->info.length);
		return kIOReturnNotPermitted;
	}
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::validateV3DMemory(const MemoryObject *object) const
{
	if (object->info.target != kPIEGfxTargetV3D && object->info.target != kPIEGfxTargetMali &&
	    object->info.target != kPIEGfxTargetAdreno) {
		return kIOReturnSuccess;
	}
	uint64_t mask = object->info.target == kPIEGfxTargetMali ? piegfx_mali_dma_mask(fController->fSoC) :
	    object->info.target == kPIEGfxTargetAdreno ? kAdrenoAddressMask : fController->v3dDMAMask();
	uint64_t covered = 0;
	for (uint32_t i = 0; object->segments != NULL && i < object->info.segmentCount; i++) {
		const PIEGfxSegment &segment = object->segments[i];
		if (!piegfxV3DDMASegment(segment.busAddress, segment.length, mask) ||
		    covered > object->info.length || segment.length > object->info.length - covered) {
			if (object->info.target == kPIEGfxTargetAdreno) {
				if (!fController->fAdrenoSegmentLogged) {
					fController->fAdrenoSegmentLogged = true;
					IOLog("PIEGfx: Adreno DMA rejected segment=%u bus=0x%llx+0x%llx mask=0x%llx\n",
					    i, (unsigned long long)segment.busAddress, (unsigned long long)segment.length,
					    (unsigned long long)mask);
				}
			} else {
				IOLog("PIEGfx: V3D DMA rejected BCM%u segment=%u pa-bits=%u bus=0x%llx+0x%llx mask=0x%llx\n",
				    fController->fSoC, i, fController->fV3DPAWidth, (unsigned long long)segment.busAddress,
				    (unsigned long long)segment.length, (unsigned long long)mask);
			}
			return kIOReturnNotPermitted;
		}
		covered += segment.length;
	}
	if (covered != object->info.length || covered == 0) {
		bool adreno = object->info.target == kPIEGfxTargetAdreno;
		if (!adreno || !fController->fAdrenoCoverageLogged) {
			if (adreno) fController->fAdrenoCoverageLogged = true;
			IOLog("PIEGfx: %.8s DMA coverage rejected bytes=%llu expected=%llu\n", adreno ? "Adreno" : "V3D",
			    (unsigned long long)covered, (unsigned long long)object->info.length);
		}
		return kIOReturnNotPermitted;
	}
	return kIOReturnSuccess;
}

bool
PIEGfxUserClient::indexSurface(MemoryObject *object)
{
	PIEGfxIndex<PIEGfxSurfaceGroup> &surfaces = fController->fSurfaces;
	PIEGfxSurfaceGroup *group = surfaces.find((uintptr_t)object->surface);
	if (group == NULL) {
		group = IONewZero(PIEGfxSurfaceGroup, 1);
		if (group == NULL) {
			return false;
		}
		if (!surfaces.reserve(1)) {
			IODelete(group, PIEGfxSurfaceGroup, 1);
			return false;
		}
		group->surface = object->surface;
		group->index = &surfaces;
		surfaces.insert(group);
	}
	group->references++;
	group->engines |= 1U << object->info.target;
	object->group = group;
	return true;
}

bool
PIEGfxUserClient::indexV3DPages(MemoryObject *object)
{
	uint32_t count = 0;
	for (uint32_t i = 0; i < object->info.segmentCount; i++) {
		const PIEGfxSegment &segment = object->segments[i];
		count += (segment.busAddress + segment.length - 1) / kPIEGfxMappingPageSize -
		    segment.busAddress / kPIEGfxMappingPageSize + 1;
	}
	PIEGfxV3DPage *pages = IONew(PIEGfxV3DPage, count);
	if (pages == NULL) {
		return false;
	}
	if (!fV3DPages.reserve(count)) {
		IODelete(pages, PIEGfxV3DPage, count);
		return false;
	}
	object->pages = pages;
	object->pageCount = count;
	for (uint32_t i = 0; i < object->info.segmentCount; i++) {
		const PIEGfxSegment &segment = object->segments[i];
		uint32_t last = (segment.busAddress + segment.length - 1) / kPIEGfxMappingPageSize;
		for (uint32_t page = segment.busAddress / kPIEGfxMappingPageSize; page <= last; page++) {
			pages->page = page;
			pages->object = object;
			fV3DPages.insert(pages++);
		}
	}
	return true;
}

void
PIEGfxUserClient::removeV3DPages(MemoryObject *object)
{
	if (object->pages != NULL) {
		for (uint32_t i = 0; i < object->pageCount; i++) {
			fV3DPages.remove(&object->pages[i]);
		}
		IODelete(object->pages, PIEGfxV3DPage, object->pageCount);
		object->pages = NULL;
		object->pageCount = 0;
	}
}

IOReturn
PIEGfxUserClient::publishMemory(MemoryObject *object)
{
	if (!fHandles.reserve(1)) {
		return kIOReturnNoMemory;
	}
	if ((object->info.target == kPIEGfxTargetV3D && !indexV3DPages(object)) ||
	    (object->surface != NULL && !indexSurface(object))) {
		removeV3DPages(object);
		fHandles.trim();
		return kIOReturnNoMemory;
	}
	object->info.version = kPIEGfxABIVersion;
	object->info.size = sizeof(object->info);
	object->info.handle = ++fNextMemoryHandle;
	fHandles.insert(object);
	fMemoryBytes += object->info.length;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::allocateBuffer(IOExternalMethodArguments *args)
{
	const PIEGfxAllocateBufferRequest *request = (const PIEGfxAllocateBufferRequest *)args->structureInput;
	MemoryObject *object;
	IOReturn result = createBuffer(request, &object);
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (object->surface) {
        static const uint32_t policies[] = { kPIEGfxCacheWriteCombined, kPIEGfxCacheInhibited,
            kPIEGfxCacheWriteThrough, kPIEGfxCacheCached, kPIEGfxCacheWriteCombined, kPIEGfxCacheCachedInner };
        uint32_t cache = object->surface->getCacheMode();
        if (cache >= sizeof(policies) / sizeof(policies[0])) { destroyMemory(object); return kIOReturnUnsupported; }
        object->info.cachePolicy = policies[cache];
    }
	result = publishMemory(object);
	if (result != kIOReturnSuccess) {
		destroyMemory(object);
		return result;
	}
	memcpy(args->structureOutput, &object->info, sizeof(object->info));
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::createBuffer(const PIEGfxAllocateBufferRequest *request, MemoryObject **output)
{
	*output = NULL;
	if (!piegfx_target_valid(fController->fSoC, request->target) || request->length == 0 ||
	    request->length > kPIEGfxClientMemoryLimit ||
	    piegfx_allocation_cache(request->flags) == 0) {
		return kIOReturnBadArgument;
	}
	IORegistryEntry *target = fController->targetNode(request->target);
	if (target == NULL) {
		return kIOReturnNotFound;
	}
	if (request->target == kPIEGfxTargetDE33 && (!fController->fDE33Ready || (fExtensions & kPIEGfxExtensionDE33) == 0)) {
		return kIOReturnNotPermitted;
	}
	if (request->target == kPIEGfxTargetOVL && (!fController->fOVLReady || (fExtensions & kPIEGfxExtensionOVL) == 0)) {
		return kIOReturnNotPermitted;
	}
	if (request->target == kPIEGfxTargetAdreno && (fExtensions & kPIEGfxExtensionAdreno) == 0) {
		return kIOReturnNotPermitted;
	}
	const uint64_t alignment = kPIEGfxMappingPageSize - 1;
	uint64_t length = (request->length + alignment) & ~alignment;
	IOReturn result = checkMemoryLimit(length);
	if (result != kIOReturnSuccess) {
		return result;
	}
	uint64_t mask;
	uint64_t busMask = request->target == kPIEGfxTargetV3D ? fController->v3dDMAMask() :
	    request->target == kPIEGfxTargetAdreno ? kAdrenoAddressMask :
	    request->target == kPIEGfxTargetDE33 ? PIE_DE33_RAM_END - 1U :
	    request->target == kPIEGfxTargetOVL ? PIE_OVL_RAM_END - 1U : UINT64_MAX;
	result = allocationMask(target, busMask, &mask);
	if (result != kIOReturnSuccess) {
		if (request->target == kPIEGfxTargetV3D) {
			IOLog("PIEGfx: V3D allocation aperture refused BCM%u pa-bits=%u mask=0x%llx result=0x%x\n",
			    fController->fSoC, fController->fV3DPAWidth, (unsigned long long)busMask, result);
		}
		return result;
	}
	MemoryObject *object = IONewZero(MemoryObject, 1);
	if (object == NULL) {
		return kIOReturnNoMemory;
	}
	object->buffer = OSTypeAlloc(PIEGfxBuffer);
	if (object->buffer == NULL || !object->buffer->init()) {
		destroyMemory(object);
		return kIOReturnNoMemory;
	}
	PIEGfxBuffer *storage = object->buffer;
	object->info.length = length;
	object->info.target = request->target;
	bool contiguous = (request->flags & kPIEGfxBufferContiguous) != 0;
	bool writeCombined = (request->flags & kPIEGfxBufferWriteCombined) != 0;
	storage->fCache = writeCombined ? kIOMapWriteCombineCache : kIOMapCopybackCache;
	if (piegfx_display_target(request->target) && writeCombined) {
		IOSurfaceRoot *root = IOSurfaceRoot::get();
		storage->fDisplay = root != NULL ? root->copyDisplayMemory(length, mask) : NULL;
		if (storage->fDisplay != NULL) {
			storage->fCache = kIOMapWriteCombineCache;
			storage->fMemory = storage->fDisplay->getMemoryDescriptor();
			if (storage->fMemory != NULL) {
				storage->fMemory->retain();
			}
		}
	}
	if (storage->fDisplay == NULL) {
		IOOptionBits options = kIODirectionInOut | kIOMemoryMapperNone | kIOMemoryKernelUserShared;
		if (contiguous) {
			options |= kIOMemoryPhysicallyContiguous;
		}
		options |= storage->fCache;
		uint64_t physicalMask = bufferPhysicalMask(mask, contiguous);
		bool pieces = bufferInPieces(contiguous, PAGE_SIZE);
		IOBufferMemoryDescriptor *buffer = NULL;
		if (pieces) {
			result = storage->allocatePieces(options, length, physicalMask,
			    &fController->fPieceSizes[request->target]);
		} else {
			buffer = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, options, length, physicalMask);
			storage->fMemory = buffer;
		}
		if (storage->fMemory == NULL) {
			IOLog("PIEGfx: buffer allocation failed: bytes=%llu target=%u mask=0x%llx physical-mask=0x%llx contiguous=%u pieces=%u pool=%.16s\n",
			    (unsigned long long)length, request->target, (unsigned long long)mask,
			    (unsigned long long)physicalMask, contiguous ? 1U : 0U,
			    storage->fPieces != NULL ? storage->fPieces->getCount() : 0U,
			    piegfx_display_target(request->target) ? "unavailable" : "not-requested");
			destroyMemory(object);
			return kIOReturnNoMemory;
		}
		result = storage->fMemory->prepare();
		if (result != kIOReturnSuccess) {
			destroyMemory(object);
			return result;
		}
		storage->fPrepared = true;
		if (storage->fMemory->getLength() != length || (buffer != NULL && buffer->getBytesNoCopy() == NULL) ||
		    !cleanMemory(storage->fMemory, length)) {
			destroyMemory(object);
			return kIOReturnError;
		}
		if (buffer != NULL) {
			bzero(buffer->getBytesNoCopy(), (size_t)length);
		}
		if (!cleanMemory(storage->fMemory, length)) {
			destroyMemory(object);
			return kIOReturnError;
		}
	}
	object->backing = storage->fMemory;
	if (object->backing != NULL) {
		object->backing->retain();
	}
	if (object->backing == NULL || object->backing->getLength() != length) {
		destroyMemory(object);
		return kIOReturnError;
	}
	result = collectSegments(object, target);
	if (result != kIOReturnSuccess ||
	    (contiguous && (object->info.flags & kPIEGfxMemoryContiguous) == 0)) {
		destroyMemory(object);
		return result != kIOReturnSuccess ? result : kIOReturnNotPermitted;
	}
	object->info.cachePolicy = storage->fCache == kIOMapWriteCombineCache ? kPIEGfxCacheWriteCombined : kPIEGfxCacheCached;
	*output = object;
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::importSurface(IOExternalMethodArguments *args)
{
	const PIEGfxImportSurfaceRequest *request = (const PIEGfxImportSurfaceRequest *)args->structureInput;
	if (!piegfx_target_valid(fController->fSoC, request->target) || request->reserved != 0 ||
	    request->identifier == 0 || request->source > kPIEGfxSurfacePort) {
		return kIOReturnBadArgument;
	}
	IORegistryEntry *target = fController->targetNode(request->target);
	if (target == NULL) {
		return kIOReturnNotFound;
	}
	if (request->target == kPIEGfxTargetDE33 && (!fController->fDE33Ready || (fExtensions & kPIEGfxExtensionDE33) == 0)) {
		return kIOReturnNotPermitted;
	}
	if (request->target == kPIEGfxTargetOVL && (!fController->fOVLReady || (fExtensions & kPIEGfxExtensionOVL) == 0)) {
		return kIOReturnNotPermitted;
	}
	if (request->target == kPIEGfxTargetAdreno && (fExtensions & kPIEGfxExtensionAdreno) == 0) {
		return kIOReturnNotPermitted;
	}
	IOSurfaceRoot *root = IOSurfaceRoot::get();
	if (root == NULL) {
		return kIOReturnNotReady;
	}
	MemoryObject *object = IONewZero(MemoryObject, 1);
	if (object == NULL) {
		return kIOReturnNoMemory;
	}
	object->surface = request->source == kPIEGfxSurfacePort ?
	    root->copySurfaceForPort(fTask, (mach_port_name_t)request->identifier) :
	    root->copySurface(fTask, request->identifier);
	if (object->surface == NULL) {
		destroyMemory(object);
		return kIOReturnNotFound;
	}
	object->info.length = object->surface->getAllocSize();
	object->info.target = request->target;
	IOReturn result = checkMemoryLimit(object->info.length);
	if (result != kIOReturnSuccess) {
		destroyMemory(object);
		return result;
	}
	object->surface->incrementUseCount();
	object->surfaceInUse = true;
	object->backing = object->surface->getMemoryDescriptor();
	if (object->backing != NULL) {
		object->backing->retain();
	}
	result = collectSegments(object, target);
	if (result != kIOReturnSuccess) {
		destroyMemory(object);
		return result;
	}
	if (object->surface) {
        static const uint32_t policies[] = { kPIEGfxCacheWriteCombined, kPIEGfxCacheInhibited,
            kPIEGfxCacheWriteThrough, kPIEGfxCacheCached, kPIEGfxCacheWriteCombined, kPIEGfxCacheCachedInner };
        uint32_t cache = object->surface->getCacheMode();
        if (cache >= sizeof(policies) / sizeof(policies[0])) { destroyMemory(object); return kIOReturnUnsupported; }
        object->info.cachePolicy = policies[cache];
    }
	result = publishMemory(object);
	if (result != kIOReturnSuccess) {
		destroyMemory(object);
		return result;
	}
	memcpy(args->structureOutput, &object->info, sizeof(object->info));
	return kIOReturnSuccess;
}

PIEGfxUserClient::MemoryObject *
PIEGfxUserClient::findMemory(uint32_t handle) const
{
	return fHandles.find(handle);
}

IOReturn
PIEGfxUserClient::getSegments(IOExternalMethodArguments *args)
{
	if (args->structureInputDescriptor != NULL || args->structureOutputDescriptor != NULL ||
	    args->structureInput == NULL || args->structureOutput == NULL ||
	    args->structureInputSize != sizeof(PIEGfxGetSegmentsRequest) ||
	    args->structureOutputSize != sizeof(PIEGfxSegments)) {
		return kIOReturnBadArgument;
	}
	const PIEGfxGetSegmentsRequest *request = (const PIEGfxGetSegmentsRequest *)args->structureInput;
	if (request->count == 0 || request->count > kPIEGfxMaxSegmentsPerCall || request->reserved != 0) {
		return kIOReturnBadArgument;
	}
	MemoryObject *object = findMemory(request->handle);
	if (object == NULL || request->first >= object->info.segmentCount) {
		return kIOReturnBadArgument;
	}
	IOReturn result = validateV3DMemory(object);
	if (result != kIOReturnSuccess) {
		return result;
	}
	PIEGfxSegments *output = (PIEGfxSegments *)args->structureOutput;
	bzero(output, sizeof(*output));
	output->version = kPIEGfxABIVersion;
	output->size = sizeof(*output);
	output->handle = request->handle;
	output->first = request->first;
	output->totalCount = object->info.segmentCount;
	uint32_t remaining = object->info.segmentCount - request->first;
	output->count = request->count < remaining ? request->count : remaining;
	memcpy(output->segments, object->segments + request->first, output->count * sizeof(PIEGfxSegment));
	if (object->info.target == kPIEGfxTargetV3D) {
		output->dmaAddressMask = fController->v3dDMAMask();
		output->physicalAddressBits = fController->fV3DPAWidth;
		output->flags = fController->fV3DPAWidth != 0 ?
		    kPIEGfxDMAReachVerified : kPIEGfxDMAReachConservative;
	} else if (object->info.target == kPIEGfxTargetMali) {
		output->dmaAddressMask = piegfx_mali_dma_mask(fController->fSoC);
		output->flags = kPIEGfxDMAReachConservative;
	} else if (object->info.target == kPIEGfxTargetAdreno) {
		output->dmaAddressMask = kAdrenoAddressMask;
		output->physicalAddressBits = 36;
		output->flags = kPIEGfxDMAReachVerified;
	}
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::releaseMemoryBatch(IOExternalMethodArguments *args)
{
	if (args->structureInputSize != sizeof(PIEGfxReleaseMemoryBatchRequest) ||
	    args->structureOutputSize != sizeof(PIEGfxReleaseMemoryBatchResults) ||
	    args->structureInput == NULL || args->structureOutput == NULL) {
		return kIOReturnBadArgument;
	}
	const PIEGfxReleaseMemoryBatchRequest *request = (const PIEGfxReleaseMemoryBatchRequest *)args->structureInput;
	if (request->reserved != 0) {
		return kIOReturnBadArgument;
	}
	return releaseHandles(request->count, request->handles, NULL,
	    (PIEGfxReleaseMemoryBatchResults *)args->structureOutput);
}

IOReturn
PIEGfxUserClient::releaseMaliMemoryBatch(IOExternalMethodArguments *args)
{
	if (args->structureInputSize != sizeof(PIEGfxReleaseMaliMemoryBatchRequest) ||
	    args->structureOutputSize != sizeof(PIEGfxReleaseMemoryBatchResults) ||
	    args->structureInput == NULL || args->structureOutput == NULL) {
		return kIOReturnBadArgument;
	}
	if ((fExtensions & kPIEGfxExtensionMaliAddressSpaces) == 0 || !fController->maliReleaseSupported()) {
		return kIOReturnUnsupported;
	}
	const PIEGfxReleaseMaliMemoryBatchRequest *request =
	    (const PIEGfxReleaseMaliMemoryBatchRequest *)args->structureInput;
	if (request->version != kPIEGfxABIVersion || request->size != sizeof(*request) || request->reserved != 0) {
		return kIOReturnBadArgument;
	}
	for (uint32_t i = 0; i < kPIEGfxMaxReleaseMemoryBatch; i++) {
		if ((request->addressSpaces[i] & ~(uint32_t)kPIEGfxMaliAddressSpaceMask) != 0 ||
		    (i >= request->count && request->addressSpaces[i] != 0)) {
			return kIOReturnBadArgument;
		}
	}
	return releaseHandles(request->count, request->handles, request->addressSpaces,
	    (PIEGfxReleaseMemoryBatchResults *)args->structureOutput);
}

IOReturn
PIEGfxUserClient::releaseHandles(uint32_t count, const uint32_t *handles, const uint32_t *spaces,
    PIEGfxReleaseMemoryBatchResults *output)
{
	if (count == 0 || count > kPIEGfxMaxReleaseMemoryBatch) {
		return kIOReturnBadArgument;
	}
	MemoryObject *objects[kPIEGfxMaxReleaseMemoryBatch];
	for (uint32_t i = 0; i < count; i++) {
		for (uint32_t j = 0; j < i; j++) {
			if (handles[i] == handles[j]) {
				return kIOReturnBadArgument;
			}
		}
		MemoryObject *object = findMemory(handles[i]);
		if (object == NULL || (object->buffer == NULL) == (object->surface == NULL) ||
		    (spaces != NULL && object->info.target != kPIEGfxTargetMali)) {
			return kIOReturnBadArgument;
		}
		objects[i] = object;
	}
	for (uint32_t i = count; i < kPIEGfxMaxReleaseMemoryBatch; i++) {
		if (handles[i] != 0) {
			return kIOReturnBadArgument;
		}
	}
	bzero(output, sizeof(*output));
	output->version = kPIEGfxABIVersion;
	output->size = sizeof(*output);
	output->count = count;
	PIEGfxScanoutBatch batch = {};
	batch.named = spaces != NULL;
	uint32_t indices[kPIEGfxMaxReleaseMemoryBatch];
	for (uint32_t i = 0; i < output->count; i++) {
		MemoryObject *object = objects[i];
		if (object->console) {
			output->results[i] = kIOReturnNotPermitted;
			continue;
		}
		output->results[i] = kIOReturnBusy;
		indices[batch.count] = i;
		batch.spaces[batch.count] = spaces != NULL ? spaces[i] : 0;
		batch.objects[batch.count++] = object;
	}
	uint64_t safe = fController->retireMemoryBatch(&batch);
	for (uint32_t i = 0; i < batch.count; i++) {
		MemoryObject *object = batch.objects[i];
		if ((safe & (1ULL << i)) == 0) {
			uint8_t cause = batch.causes[i];
			output->causes[indices[i]] = cause;
			if (object->busyCause != cause) {
				object->busyCause = cause;
				IOLog("PIEGfx: ReleaseMemoryBatch Busy handle=%u cause=%.16s\n", object->info.handle,
				    PIEGfxReleaseCauseName(cause));
			}
			continue;
		}
        IOLockLock(fController->fRegisterLock);
        releaseMemory(object);
        IOLockUnlock(fController->fRegisterLock);
        output->results[indices[i]] = kIOReturnSuccess;
	}
	return kIOReturnSuccess;
}

IOReturn
PIEGfxUserClient::freeMemory(uint32_t handle, bool surface, PIEGfxScanoutFailure *failure)
{
	MemoryObject *object = findMemory(handle);
	if (object == NULL || (object->surface != NULL) != surface) {
		return kIOReturnBadArgument;
	}
	if (object->console) {
		return kIOReturnNotPermitted;
	}
    PIEGfxScanoutBatch batch = {};
    batch.objects[0] = object; batch.count = 1;
    if (!(fController->retireMemoryBatch(&batch, failure) & 1U)) {
        if (failure && !failure->reason) failure->reason = "engine-retirement";
        return kIOReturnBusy;
    }
    IOLockLock(fController->fRegisterLock);
    releaseMemory(object);
    IOLockUnlock(fController->fRegisterLock);
    return kIOReturnSuccess;
}

bool
PIEGfxController::v3dAddressOwned(uint64_t bus, uint64_t length) const
{
	if (fGPUClient == NULL || fGPUClient->fClosed || fV3DNode == NULL ||
	    !piegfxV3DDMASegment(bus, length, v3dDMAMask())) {
		return false;
	}
	OSData *ranges;
	if (dmaRanges(fV3DNode, &ranges) != kIOReturnSuccess) {
		return false;
	}
	uint32_t page = bus / kPIEGfxMappingPageSize;
	for (PIEGfxV3DPage *entry = fGPUClient->fV3DPages.find(page); entry != NULL; entry = entry->hashNext) {
		PIEGfxMemoryObject *object = entry->object;
		if (entry->page != page || object->backing == NULL || object->info.length < length) {
			continue;
		}
		uint64_t wanted = bus;
		bool valid = true;
		for (IOByteCount offset = 0; offset < object->info.length && wanted < bus + length;) {
			IOByteCount run = 0;
			uint64_t physical = object->backing->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
			run = run < object->info.length - offset ? run : object->info.length - offset;
			if (physical == 0 || run == 0 || physical > UINT64_MAX - run) {
				break;
			}
			for (IOByteCount done = 0; done < run;) {
				uint64_t span = run - done, address;
				if (!dmaSpan(fV3DNode, ranges, physical + done, &span, &address) ||
				    address > UINT64_MAX - span) {
					valid = false;
					break;
				}
				if (wanted >= address && wanted - address < span) {
					uint64_t bytes = span - (wanted - address);
					wanted += bytes < bus + length - wanted ? bytes : bus + length - wanted;
					if (wanted == bus + length) {
						return true;
					}
				}
				done += span;
			}
			if (!valid) {
				break;
			}
			offset += run;
		}
	}
	return false;
}

bool
PIEGfxController::v3dPageReferences(PIEGfxMemoryObject *object, uint64_t bus,
    PIEGfxScanoutFailure *failure) const
{
	describeMemory(object, failure);
	failure->planeBus = bus;
	failure->planeLength = 4096;
	uint64_t physical = 0, last = 0;
	OSData *ranges;
	if (object->backing == NULL || object->info.length == 0 ||
	    dmaRanges(fV3DNode, &ranges) != kIOReturnSuccess ||
	    !RPiCPUAddress(fV3DNode, bus, &physical) || physical > UINT64_MAX - 4096 ||
	    !RPiCPUAddress(fV3DNode, bus + 4095, &last) || last != physical + 4095) {
		failure->detail = "v3d-page-translation";
		return true;
	}
	failure->planePhysical = physical;
	if (ranges != NULL) {
		unsigned count = ranges->getLength() / sizeof(DMARange);
		for (unsigned i = 0; i < count; i++) {
			DMARange range = dmaRange(ranges, i);
			if ((range.bus > bus && range.bus < bus + 4096) ||
			    (range.bus + range.length > bus && range.bus + range.length < bus + 4096)) {
				failure->detail = "v3d-page-boundary";
				return true;
			}
		}
	}
	for (IOByteCount offset = 0; offset < object->info.length;) {
		IOByteCount run = 0;
		uint64_t base = object->backing->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
		run = run < object->info.length - offset ? run : object->info.length - offset;
		if (base == 0 || run == 0 || base > UINT64_MAX - run) {
			failure->detail = "v3d-backing-range";
			return true;
		}
		if (base < physical + 4096 && physical < base + run) {
			return true;
		}
		offset += run;
	}
	return false;
}

void
PIEGfxUserClient::consolidateDisplayImports(void)
{
	MemoryObject **link = &fClosingMemory;
	while (*link != NULL && ((*link)->engineMask() & kPIEGfxDisplayEngines) != 0) {
		MemoryObject *object = *link;
		PIEGfxSurfaceGroup *group = object->group;
		if (group != NULL && group->references > 1 && object->surfaceInUse && object->backing != NULL &&
		    object->segments != NULL && object->info.segmentCount != 0) {
			MemoryObject *first = group->closing;
			if (first == NULL) {
				group->closing = object;
			} else if (first->backing == object->backing && first->info.target == object->info.target &&
			    first->info.length == object->info.length && first->info.segmentCount == object->info.segmentCount &&
			    memcmp(first->segments, object->segments, sizeof(PIEGfxSegment) * object->info.segmentCount) == 0) {
				*link = object->next;
				releaseMemory(object);
				continue;
			}
		}
		link = &object->next;
	}
	MemoryObject *gpuOnly = *link;
	for (MemoryObject *object = fClosingMemory; object != gpuOnly; object = object->next) {
		if (object->group != NULL) {
			object->group->closing = NULL;
		}
	}
}

void
PIEGfxUserClient::releaseMemory(MemoryObject *object)
{
	unlinkMemory(object);
	revokeMemory(object->memory);
	destroyMemory(object);
}

void
PIEGfxUserClient::unlinkMemory(MemoryObject *object)
{
	fHandles.remove(object);
	removeV3DPages(object);
	if (fClosingMemory == object) {
		fClosingMemory = object->next;
	}
	if (object->info.handle == fConsoleHandle) {
		fConsoleHandle = 0;
	}
	fMemoryBytes -= object->info.length;
}

void
PIEGfxUserClient::destroyMemory(MemoryObject *object)
{
	PIEGfxSurfaceGroup *group = object->group;
	if (group != NULL && --group->references == 0) {
		group->index->remove(group);
		IODelete(group, PIEGfxSurfaceGroup, 1);
	}
	if (object->memory != NULL) {
		object->memory->revoke();
	}
	OSSafeReleaseNULL(object->memory);
	OSSafeReleaseNULL(object->backing);
	if (object->surfaceInUse) {
		object->surface->decrementUseCount();
	}
	OSSafeReleaseNULL(object->surface);
	OSSafeReleaseNULL(object->buffer);
	if (object->segments != NULL) {
		IODelete(object->segments, PIEGfxSegment, object->info.segmentCount);
	}
	IODelete(object, MemoryObject, 1);
}

void
PIEGfxController::describeMemory(PIEGfxMemoryObject *object, PIEGfxScanoutFailure *failure) const
{
	if (failure == NULL || object == NULL) {
		return;
	}
	failure->range = 0;
	failure->objectTarget = object->info.target;
	failure->objectBus = 0;
	failure->objectBusLength = 0;
	failure->objectPhysical = 0;
	failure->objectPhysicalLength = 0;
	if (object->segments != NULL && object->info.segmentCount != 0) {
		failure->objectBus = object->segments[0].busAddress;
		failure->objectBusLength = object->segments[0].length;
	}
	if (object->backing != NULL) {
		IOByteCount run = 0;
		failure->objectPhysical = object->backing->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
		failure->objectPhysicalLength = run < object->info.length ? run : object->info.length;
	}
}

bool
PIEGfxController::memoryOverlaps(PIEGfxMemoryObject *object, uint64_t bus, uint64_t length,
    PIEGfxScanoutFailure *failure) const
{
	describeMemory(object, failure);
	if (failure != NULL) {
		failure->planeBus = bus;
		failure->planeLength = length;
		failure->planePhysical = 0;
	}
	if (length == 0 || bus > UINT64_MAX - length || object->backing == NULL ||
	    object->segments == NULL || fDisplayNode == NULL) {
		if (failure != NULL) {
			failure->reason = "invalid-range";
		}
		return true;
	}
	for (uint32_t i = 0; i < object->info.segmentCount; i++) {
		const PIEGfxSegment &segment = object->segments[i];
		if (piegfxHVSMemoryOverlap(piegfx_display_target(object->info.target),
		    bus, length, segment.busAddress, segment.length)) {
			if (failure != NULL) {
				failure->reason = segment.length == 0 || segment.busAddress > UINT64_MAX - segment.length ?
				    "object-bus-range" : "bus-overlap";
				failure->range = i;
				failure->objectBus = segment.busAddress;
				failure->objectBusLength = segment.length;
			}
			return true;
		}
	}
	OSData *ranges;
	if (dmaRanges(fDisplayNode, &ranges) != kIOReturnSuccess) {
		if (failure != NULL) {
			failure->reason = "dma-ranges";
		}
		return true;
	}
	if (ranges != NULL) {
		unsigned count = ranges->getLength() / sizeof(DMARange);
		for (unsigned i = 0; i < count; i++) {
			DMARange range = dmaRange(ranges, i);
			if ((range.bus > bus && range.bus < bus + length) ||
			    (range.bus + range.length > bus && range.bus + range.length < bus + length)) {
				if (failure != NULL) {
					failure->reason = "bus-aperture-boundary";
					failure->range = i;
				}
				return true;
			}
		}
	}
	uint64_t physical = 0, last = 0;
	bool translated = RPiCPUAddress(fDisplayNode, bus, &physical) &&
	    RPiCPUAddress(fDisplayNode, bus + length - 1, &last) &&
	    physical <= UINT64_MAX - length && last == physical + length - 1;
	if (failure != NULL) {
		failure->planePhysical = physical;
	}
	if (!translated) {
		if (failure != NULL) {
			failure->reason = "bus-translation";
		}
		return true;
	}
	uint32_t range = 0;
	for (IOByteCount offset = 0; offset < object->info.length; range++) {
		IOByteCount run = 0;
		uint64_t base = object->backing->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
		run = run < object->info.length - offset ? run : object->info.length - offset;
		if (base == 0 || piegfxHVSMemoryOverlap(true, physical, length, base, run)) {
			if (failure != NULL) {
				failure->reason = base == 0 || run == 0 || base > UINT64_MAX - run ?
				    "object-physical-range" : "physical-overlap";
				failure->range = range;
				failure->objectPhysical = base;
				failure->objectPhysicalLength = run;
			}
			return true;
		}
		offset += run;
	}
	return false;
}

IOReturn
PIEGfxUserClient::syncBuffer(IOExternalMethodArguments *args)
{
    const PIEGfxSyncBufferRequest *request = (const PIEGfxSyncBufferRequest *)args->structureInput;
    MemoryObject *object = findMemory(request->handle);
    if (!object || !object->backing || !request->length || request->offset > object->info.length ||
        request->length > object->info.length - request->offset ||
        (request->operation != kPIEGfxSyncClean && request->operation != kPIEGfxSyncInvalidate)) return kIOReturnBadArgument;
    if (object->info.cachePolicy != kPIEGfxCacheWriteCombined && object->info.cachePolicy != kPIEGfxCacheInhibited) {
        uint64_t end = request->offset + request->length;
        for (IOByteCount offset = request->offset; offset < end;) {
            IOByteCount run = 0;
            uint64_t physical = object->backing->getPhysicalSegment(offset, &run, kIOMemoryMapperNone);
            run = run < end - offset ? run : end - offset;
            if (!physical || !run || physical > UINT64_MAX - run) return kIOReturnBadArgument;
            while (run) {
                unsigned chunk = (unsigned)(run < (1U << 30) ? run : (1U << 30));
                flush_dcache64(physical, chunk, TRUE);
                physical += chunk; offset += chunk; run -= chunk;
            }
        }
    }
    OSMemoryBarrier();
    return kIOReturnSuccess;
}
