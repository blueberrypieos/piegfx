/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef _PIEGFX_MEMORY_INDEX_H_
#define _PIEGFX_MEMORY_INDEX_H_

template <class Entry>
struct PIEGfxIndex {
	Entry **buckets;
	uint32_t capacity;
	uint32_t count;

	uint32_t bucket(uintptr_t key) const
	{
		uint64_t hash = key * 0x9e3779b97f4a7c15ULL;
		return (uint32_t)(hash ^ (hash >> 32)) & (capacity - 1);
	}

	Entry *find(uintptr_t key) const
	{
		if (capacity == 0) {
			return NULL;
		}
		for (Entry *item = buckets[bucket(key)]; item != NULL; item = item->hashNext) {
			if (item->key() == key) {
				return item;
			}
		}
		return NULL;
	}

	void insert(Entry *item)
	{
		Entry **link = &buckets[bucket(item->key())];
		item->hashNext = *link;
		item->hashLink = link;
		if (*link != NULL) {
			(*link)->hashLink = &item->hashNext;
		}
		*link = item;
		count++;
	}

	bool reserve(uint32_t extra)
	{
		if (extra <= capacity - count) {
			return true;
		}
		uint32_t size = capacity ? capacity : 16;
		while (extra > size - count) {
			if (size > UINT32_MAX / 2) {
				return false;
			}
			size *= 2;
		}
		Entry **table = IONewZero(Entry *, size);
		if (table == NULL) {
			return false;
		}
		Entry **old = buckets;
		uint32_t previous = capacity;
		buckets = table;
		capacity = size;
		count = 0;
		for (uint32_t i = 0; i < previous; i++) {
			for (Entry *item = old[i]; item != NULL;) {
				Entry *next = item->hashNext;
				insert(item);
				item = next;
			}
		}
		if (old != NULL) {
			IODelete(old, Entry *, previous);
		}
		return true;
	}

	void trim()
	{
		if (count == 0 && buckets != NULL) {
			IODelete(buckets, Entry *, capacity);
			buckets = NULL;
			capacity = 0;
		}
	}

	void remove(Entry *item)
	{
		*item->hashLink = item->hashNext;
		if (item->hashNext != NULL) {
			item->hashNext->hashLink = item->hashLink;
		}
		item->hashLink = NULL;
		item->hashNext = NULL;
		count--;
		trim();
	}
};

struct PIEGfxMemoryObject;

struct PIEGfxSurfaceGroup {
	PIEGfxSurfaceGroup *hashNext;
	PIEGfxSurfaceGroup **hashLink;
	PIEGfxIndex<PIEGfxSurfaceGroup> *index;
	IOSurface *surface;
	PIEGfxMemoryObject *closing;
	uint32_t references;
	uint32_t engines;

	uintptr_t key() const { return (uintptr_t)surface; }
};

struct PIEGfxV3DPage {
	PIEGfxV3DPage *hashNext;
	PIEGfxV3DPage **hashLink;
	PIEGfxMemoryObject *object;
	uint32_t page;

	uintptr_t key() const { return page; }
};

struct PIEGfxMemoryObject {
	PIEGfxMemoryObject *hashNext;
	PIEGfxMemoryObject **hashLink;
	PIEGfxMemoryObject *next;
	PIEGfxMemoryInfo info;
	PIEGfxSegment *segments;
	IOMemoryDescriptor *backing;
	IOSurface *surface;
	PIEGfxBuffer *buffer;
	PIEGfxMemory *memory;
	PIEGfxSurfaceGroup *group;
	PIEGfxV3DPage *pages;
	uint32_t pageCount;
	bool surfaceInUse;
	bool console;
	bool quarantined;
	uint8_t busyCause;

	uintptr_t key() const { return info.handle; }
	uint32_t engineMask() const { return group ? group->engines : 1U << info.target; }
};

#endif
