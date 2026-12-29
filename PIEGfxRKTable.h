/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
#ifndef PIEGFX_RK_TABLE_H
#define PIEGFX_RK_TABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Page tables of the RK3566's IOMMUs: a directory of 1024 entries, each for a
 * table of 1024 pages of 4 KB. Directory, tables and pages lie below 4 GB.
 *
 * Usage: fill allocate, publish and context, then call Init. allocate returns
 * a zeroed 4 KB page and its bus address, or NULL. publish makes a range of a
 * page visible to the device. Program directoryAddress into MMU_DTE_ADDR.
 * Map refuses a range that has a mapped page. A failure changes no mapping.
 * After Unmap, invalidate the range in the MMU before the memory is released.
 * Tables stay until the owner releases every page in tables and directory.
 * Find returns an address with at least one unmapped page on both sides, or 0.
 * Address 0 to 0x3fff is never mapped. Callers serialize all calls.
 */
#define kPIEGfxRKPageSize       4096U
#define kPIEGfxRKEntries        1024U
#define kPIEGfxRKFirstPage      4U
#define kPIEGfxRKLastPage       0xfffffU
#define kPIEGfxRKPresent        (1U << 0)
#define kPIEGfxRKRead           (1U << 1)
#define kPIEGfxRKWrite          (1U << 2)

typedef struct {
	uint64_t bus, length;
} PIEGfxRKSegment;

typedef struct {
	uint32_t *(*allocate)(void *context, uint32_t *address);
	void (*publish)(void *context, const uint32_t *entries, size_t bytes);
	void *context;
	uint32_t *directory;
	uint32_t directoryAddress;
	uint32_t *tables[kPIEGfxRKEntries];
	uint32_t next;
} PIEGfxRKTable;

static inline bool
PIEGfxRKTableInit(PIEGfxRKTable *t)
{
	t->directory = t->allocate(t->context, &t->directoryAddress);
	t->next = kPIEGfxRKFirstPage;
	if (t->directory == NULL) {
		return false;
	}
	t->publish(t->context, t->directory, kPIEGfxRKPageSize);
	return true;
}

static inline uint32_t
PIEGfxRKTableEntry(const PIEGfxRKTable *t, uint32_t page)
{
	const uint32_t *table = t->tables[page >> 10];
	return table == NULL ? 0 : table[page & (kPIEGfxRKEntries - 1)];
}

static inline bool
PIEGfxRKTableRange(uint32_t address, uint64_t length, uint32_t *page, uint32_t *count)
{
	uint64_t first = address / kPIEGfxRKPageSize, pages = length / kPIEGfxRKPageSize;
	if (address % kPIEGfxRKPageSize != 0 || length % kPIEGfxRKPageSize != 0 || pages == 0 || first < kPIEGfxRKFirstPage ||
	    pages > kPIEGfxRKLastPage || first + pages - 1 > kPIEGfxRKLastPage) {
		return false;
	}
	*page = (uint32_t)first;
	*count = (uint32_t)pages;
	return true;
}

static inline void
PIEGfxRKTableUnmap(PIEGfxRKTable *t, uint32_t address, uint64_t length)
{
	uint32_t page, count;
	if (!PIEGfxRKTableRange(address, length, &page, &count)) {
		return;
	}
	for (uint32_t i = 0; i < count;) {
		uint32_t *table = t->tables[(page + i) >> 10], at = (page + i) & (kPIEGfxRKEntries - 1);
		uint32_t run = kPIEGfxRKEntries - at < count - i ? kPIEGfxRKEntries - at : count - i;
		if (table != NULL) {
			for (uint32_t j = 0; j < run; j++) {
				table[at + j] = 0;
			}
			t->publish(t->context, table + at, run * sizeof(*table));
		}
		i += run;
	}
}

/* Makes the tables for a range that is not mapped. A Map of that range cannot fail afterwards. */
static inline bool
PIEGfxRKTableReserve(PIEGfxRKTable *t, uint32_t address, uint64_t length)
{
	uint32_t page, count;
	if (!PIEGfxRKTableRange(address, length, &page, &count)) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		if (PIEGfxRKTableEntry(t, page + i) != 0) {
			return false;
		}
	}
	for (uint32_t i = page >> 10; i <= (page + count - 1) >> 10; i++) {
		uint32_t bus;
		if (t->tables[i] != NULL) {
			continue;
		}
		t->tables[i] = t->allocate(t->context, &bus);
		if (t->tables[i] == NULL) {
			return false;
		}
		t->publish(t->context, t->tables[i], kPIEGfxRKPageSize);
		t->directory[i] = bus | kPIEGfxRKPresent;
		t->publish(t->context, &t->directory[i], sizeof(t->directory[i]));
	}
	return true;
}

static inline bool
PIEGfxRKTableMap(PIEGfxRKTable *t, uint32_t address, const PIEGfxRKSegment *segments, uint32_t segmentCount, uint32_t access)
{
	uint64_t length = 0;
	uint32_t page, count, done = 0;
	if (access == 0 || (access & ~(kPIEGfxRKRead | kPIEGfxRKWrite)) != 0) {
		return false;
	}
	for (uint32_t i = 0; i < segmentCount; i++) {
		if (segments[i].length == 0 || segments[i].bus % kPIEGfxRKPageSize != 0 || segments[i].length % kPIEGfxRKPageSize != 0 ||
		    segments[i].bus > UINT32_MAX || segments[i].length - 1 > UINT32_MAX - segments[i].bus) {
			return false;
		}
		length += segments[i].length;
	}
	if (!PIEGfxRKTableRange(address, length, &page, &count) || !PIEGfxRKTableReserve(t, address, length)) {
		return false;
	}
	for (uint32_t i = 0; i < segmentCount; i++) {
		for (uint64_t at = 0; at < segments[i].length; at += kPIEGfxRKPageSize, done++) {
			uint32_t *entry = &t->tables[(page + done) >> 10][(page + done) & (kPIEGfxRKEntries - 1)];
			*entry = (uint32_t)(segments[i].bus + at) | access | kPIEGfxRKPresent;
			if (((page + done) & (kPIEGfxRKEntries - 1)) == kPIEGfxRKEntries - 1 || done + 1 == count) {
				uint32_t first = (page + done) & ~(kPIEGfxRKEntries - 1);
				first = first < page ? page : first;
				uint32_t *start = &t->tables[first >> 10][first & (kPIEGfxRKEntries - 1)];
				t->publish(t->context, start, (page + done + 1 - first) * sizeof(*start));
			}
		}
	}
	return true;
}

static inline uint32_t
PIEGfxRKTableFind(PIEGfxRKTable *t, uint64_t length)
{
	uint64_t pages = (length + kPIEGfxRKPageSize - 1) / kPIEGfxRKPageSize;
	if (length == 0 || pages + 2 > kPIEGfxRKLastPage - kPIEGfxRKFirstPage) {
		return 0;
	}
	for (int pass = 0; pass < 2; pass++) {
		uint32_t run = 0, start = pass == 0 ? t->next : kPIEGfxRKFirstPage;
		for (uint32_t page = start; page <= kPIEGfxRKLastPage; page++) {
			if (t->tables[page >> 10] != NULL && PIEGfxRKTableEntry(t, page) != 0) {
				run = 0;
				continue;
			}
			if (++run == pages + 2) {
				uint32_t first = page - (uint32_t)pages;
				t->next = page;
				return first * kPIEGfxRKPageSize;
			}
		}
	}
	return 0;
}
#endif
