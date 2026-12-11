/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_GFX_DE33_H
#define PIE_GFX_DE33_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "include/PIEGfx.h"

#define PIE_DE33_BASE 0x01000000ULL
#define PIE_DE33_SRAM 0x03000004ULL
#define PIE_DE33_CCU 0x03001000ULL
#define PIE_DE33_TOP 0x06510000ULL
#define PIE_DE33_LCD 0x06511000ULL
#define PIE_DE33_BLD 0x01281000ULL
#define PIE_DE33_FMT 0x01285000ULL
#define PIE_DE33_KSC 0x01288000ULL
#define PIE_DE33_RAM_FIRST 0x40000000ULL
#define PIE_DE33_RAM_END 0x80000000ULL
#define PIE_DE33_SRAM_CPU (1U << 24)
#define PIE_DE33_VBLANK_ENABLE (1U << 31)
#define PIE_DE33_VBLANK_PENDING (1U << 15)
#define PIE_DE33_ENABLES 0xffff0000U
#define PIE_DE33_UNDERFLOW (1U << 31)
#define PIE_DE33_SIZE_640 0x01df027fU
#define PIE_DE33_ATTR_XRGB 0xff010403U
#define PIE_DE33_ATTR_PREMULTIPLIED 0xff010001U
#define PIE_DE33_BLEND_OVER 0x03010301U

enum {
	PIE_DE33_LINES = 522,
	PIE_DE33_WINDOW_FIRST = 480,
	PIE_DE33_WINDOW_START_LAST = 515,
	PIE_DE33_WINDOW_END_LAST = 517,
	PIE_DE33_ADDRESS_FIRST = 3,
	PIE_DE33_ADDRESS_START_LAST = 515,
	PIE_DE33_LINE_NANOSECONDS = 32084,
	PIE_DE33_RETIRE_AFTER_APPLY_FRAMES = 0,
	PIE_DE33_RETIRING = 16,
	PIE_DE33_REACH_FRAMES = 2,
	PIE_DE33_SPIN_NANOSECONDS = 500000,
	PIE_DE33_WORD_NANOSECONDS = 1000,
	PIE_DE33_WRITE_NANOSECONDS = 10000,
	PIE_DE33_RESTORE_TRIES = 8,
	PIE_DE33_UI_WORDS = 9,
	PIE_DE33_CCSC_WORDS = 16,
	PIE_DE33_BLD_WORDS = 9,
	PIE_DE33_CCSC_FIRST = 3 * PIE_DE33_UI_WORDS,
	PIE_DE33_BLD_FIRST = PIE_DE33_CCSC_FIRST + 2 * PIE_DE33_CCSC_WORDS,
	PIE_DE33_OWNED_WORDS = PIE_DE33_BLD_FIRST + PIE_DE33_BLD_WORDS,
	PIE_DE33_UI_ATTR = 0,
	PIE_DE33_UI_SIZE = 1,
	PIE_DE33_UI_COORD = 2,
	PIE_DE33_UI_PITCH = 3,
	PIE_DE33_UI_TOP = 4,
	PIE_DE33_UI_BOTTOM = 5,
	PIE_DE33_UI_TOP_HIGH = 6,
	PIE_DE33_UI_BOTTOM_HIGH = 7,
	PIE_DE33_UI_CHANNEL_SIZE = 8,
	PIE_DE33_BLD_ENABLES = 0,
	PIE_DE33_BLD_PIPE1_SIZE = 1,
	PIE_DE33_BLD_PIPE1_COORD = 2,
	PIE_DE33_BLD_PIPE2_SIZE = 3,
	PIE_DE33_BLD_PIPE2_COORD = 4,
	PIE_DE33_BLD_ROUTE = 5,
	PIE_DE33_BLD_PREMULTIPLY = 6,
	PIE_DE33_BLD_PIPE1_BLEND = 7,
	PIE_DE33_BLD_PIPE2_BLEND = 8,
};
static_assert(kPIEGfxDE33Height + kPIEGfxDE33VFrontPorch + kPIEGfxDE33VSync + kPIEGfxDE33VBackPorch == PIE_DE33_LINES,
    "DE33 lines");
static_assert((uint64_t)(kPIEGfxDE33Width + kPIEGfxDE33HFrontPorch + kPIEGfxDE33HSync + kPIEGfxDE33HBackPorch) *
    PIE_DE33_LINES * 1000000000ULL / kPIEGfxDE33PixelClockHz == kPIEGfxDE33FrameNanoseconds, "DE33 frame time");

static inline uint64_t pie_de33_channel(unsigned physical) { return PIE_DE33_BASE + 0x100000ULL + physical * 0x20000ULL; }
static inline uint64_t pie_de33_overlay(unsigned physical) { return pie_de33_channel(physical) + 0x1000ULL; }
static inline uint64_t pie_de33_ccsc(unsigned physical) { return pie_de33_channel(physical) + 0x800ULL; }
static inline uint32_t pie_de33_size(uint32_t width, uint32_t height) { return ((height - 1U) << 16) | (width - 1U); }
static inline uint32_t pie_de33_position(uint32_t x, uint32_t y) { return (y << 16) | x; }
static inline unsigned pie_de33_plane_channel(unsigned plane) { return 6U + plane; }

static inline unsigned pie_de33_ui_index(unsigned plane, unsigned word) { return plane * PIE_DE33_UI_WORDS + word; }
static inline unsigned pie_de33_ccsc_index(unsigned plane, unsigned word)
{
	return PIE_DE33_CCSC_FIRST + (plane - 1U) * PIE_DE33_CCSC_WORDS + word;
}
static inline unsigned pie_de33_bld_index(unsigned word) { return PIE_DE33_BLD_FIRST + word; }

static inline uint64_t
pie_de33_owned_address(unsigned index)
{
	static const uint32_t ui[PIE_DE33_UI_WORDS] = { 0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x80, 0x84, 0x88 };
	static const uint32_t bld[PIE_DE33_BLD_WORDS] = { 0x00, 0x18, 0x1c, 0x28, 0x2c, 0x80, 0x84, 0x94, 0x98 };
	if (index < PIE_DE33_CCSC_FIRST) {
		return pie_de33_overlay(pie_de33_plane_channel(index / PIE_DE33_UI_WORDS)) + ui[index % PIE_DE33_UI_WORDS];
	}
	if (index < PIE_DE33_BLD_FIRST) {
		unsigned plane = 1U + (index - PIE_DE33_CCSC_FIRST) / PIE_DE33_CCSC_WORDS;
		return pie_de33_ccsc(pie_de33_plane_channel(plane)) + 4U * ((index - PIE_DE33_CCSC_FIRST) % PIE_DE33_CCSC_WORDS);
	}
	if (index < PIE_DE33_OWNED_WORDS) {
		return PIE_DE33_BLD + bld[index - PIE_DE33_BLD_FIRST];
	}
	return 0;
}

static inline bool
pie_de33_add(uint64_t a, uint64_t b, uint64_t *sum)
{
	if (a > UINT64_MAX - b) {
		return false;
	}
	*sum = a + b;
	return true;
}

enum {
	PIE_DE33_PLAN_OK = 0,
	PIE_DE33_PLAN_INVALID = 1,
	PIE_DE33_PLAN_RANGE = 2,
};

static inline int
pie_de33_plane_check(unsigned index, const PIEGfxDE33Plane *plane)
{
	if (index >= kPIEGfxDE33PlaneCount || (plane->flags & ~(uint32_t)kPIEGfxDE33PlaneEnabled) != 0) {
		return PIE_DE33_PLAN_INVALID;
	}
	if ((plane->flags & kPIEGfxDE33PlaneEnabled) == 0) {
		return plane->handle == 0 && plane->offset == 0 && plane->pitch == 0 && plane->format == 0 &&
		    plane->width == 0 && plane->height == 0 && plane->x == 0 && plane->y == 0 ?
		    PIE_DE33_PLAN_OK : PIE_DE33_PLAN_INVALID;
	}
	if (plane->handle == 0 || (plane->offset & 3U) != 0 || (plane->pitch & 3U) != 0 ||
	    plane->pitch > kPIEGfxDE33MaxPitch || plane->width == 0 || plane->height == 0 ||
	    (uint64_t)plane->pitch < (uint64_t)plane->width * 4U) {
		return PIE_DE33_PLAN_INVALID;
	}
	if (plane->width > kPIEGfxDE33Width || plane->height > kPIEGfxDE33Height ||
	    plane->x > kPIEGfxDE33Width - plane->width || plane->y > kPIEGfxDE33Height - plane->height) {
		return PIE_DE33_PLAN_INVALID;
	}
	switch (index) {
	case kPIEGfxDE33PlanePrimary:
		return plane->format == kPIEGfxDE33FormatXRGB8888 && plane->width == kPIEGfxDE33Width &&
		    plane->height == kPIEGfxDE33Height && plane->x == 0 && plane->y == 0 ?
		    PIE_DE33_PLAN_OK : PIE_DE33_PLAN_INVALID;
	case kPIEGfxDE33PlaneOverlay:
		return plane->format == kPIEGfxDE33FormatXRGB8888 || plane->format == kPIEGfxDE33FormatARGB8888 ?
		    PIE_DE33_PLAN_OK : PIE_DE33_PLAN_INVALID;
	default:
		return plane->format == kPIEGfxDE33FormatARGB8888 && plane->width == kPIEGfxDE33HUDWidth &&
		    plane->height == kPIEGfxDE33HUDHeight ? PIE_DE33_PLAN_OK : PIE_DE33_PLAN_INVALID;
	}
}

static inline int
pie_de33_plan_check(const PIEGfxDE33Plan *plan, uint64_t lastToken)
{
	if (plan->version != kPIEGfxDE33Version || plan->size != sizeof(*plan) ||
	    (plan->flags & ~(uint32_t)kPIEGfxDE33PlanHUDOnly) != 0 || plan->token <= lastToken) {
		return PIE_DE33_PLAN_INVALID;
	}
	bool hudOnly = (plan->flags & kPIEGfxDE33PlanHUDOnly) != 0;
	for (unsigned i = 0; i < kPIEGfxDE33PlaneCount; i++) {
		if (hudOnly && i != kPIEGfxDE33PlaneHUD) {
			const PIEGfxDE33Plane *p = &plan->planes[i];
			if (p->flags != 0 || p->handle != 0 || p->offset != 0 || p->pitch != 0 || p->format != 0 ||
			    p->width != 0 || p->height != 0 || p->x != 0 || p->y != 0) {
				return PIE_DE33_PLAN_INVALID;
			}
			continue;
		}
		if (pie_de33_plane_check(i, &plan->planes[i]) != PIE_DE33_PLAN_OK) {
			return PIE_DE33_PLAN_INVALID;
		}
	}
	if (!hudOnly && (plan->planes[kPIEGfxDE33PlanePrimary].flags & kPIEGfxDE33PlaneEnabled) == 0) {
		return PIE_DE33_PLAN_INVALID;
	}
	return PIE_DE33_PLAN_OK;
}

static inline bool
pie_de33_plane_bytes(const PIEGfxDE33Plane *plane, uint64_t *bytes)
{
	return pie_de33_add((uint64_t)plane->pitch * (plane->height - 1U), (uint64_t)plane->width * 4U, bytes);
}

static inline int
pie_de33_plane_bus(const PIEGfxDE33Plane *plane, uint64_t segmentBus, uint64_t segmentLength, uint64_t *bus,
    uint64_t *end)
{
	uint64_t bytes, last, first;
	if (!pie_de33_plane_bytes(plane, &bytes) || !pie_de33_add(plane->offset, bytes, &last) ||
	    last > segmentLength || !pie_de33_add(segmentBus, plane->offset, &first) ||
	    !pie_de33_add(first, bytes, end)) {
		return PIE_DE33_PLAN_RANGE;
	}
	if (first < PIE_DE33_RAM_FIRST || *end > PIE_DE33_RAM_END || (first & 3U) != 0) {
		return PIE_DE33_PLAN_RANGE;
	}
	*bus = first;
	return PIE_DE33_PLAN_OK;
}

static inline bool
pie_de33_segment_admitted(uint64_t bus, uint64_t length)
{
	uint64_t end;
	return length != 0 && pie_de33_add(bus, length, &end) && bus >= PIE_DE33_RAM_FIRST &&
	    end <= PIE_DE33_RAM_END && (bus & 3U) == 0;
}

struct pie_de33_layer {
	bool enabled;
	uint32_t format, width, height, x, y, pitch;
	uint64_t bus;
};

static inline void
pie_de33_encode(const uint32_t *image, const struct pie_de33_layer *layers, uint32_t *words)
{
	for (unsigned i = 0; i < PIE_DE33_OWNED_WORDS; i++) {
		words[i] = image[i];
	}
	for (unsigned plane = 0; plane < kPIEGfxDE33PlaneCount; plane++) {
		const struct pie_de33_layer *layer = &layers[plane];
		if (!layer->enabled) {
			words[pie_de33_ui_index(plane, PIE_DE33_UI_ATTR)] &= ~1U;
			continue;
		}
		uint32_t size = pie_de33_size(layer->width, layer->height);
		words[pie_de33_ui_index(plane, PIE_DE33_UI_ATTR)] = layer->format == kPIEGfxDE33FormatXRGB8888 ?
		    PIE_DE33_ATTR_XRGB : PIE_DE33_ATTR_PREMULTIPLIED;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_SIZE)] = size;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_COORD)] = 0;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_PITCH)] = layer->pitch;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_TOP)] = (uint32_t)layer->bus;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_BOTTOM)] = 0;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_TOP_HIGH)] = 0;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_BOTTOM_HIGH)] = 0;
		words[pie_de33_ui_index(plane, PIE_DE33_UI_CHANNEL_SIZE)] = size;
		if (plane != kPIEGfxDE33PlanePrimary) {
			for (unsigned i = 0; i < PIE_DE33_CCSC_WORDS; i++) {
				words[pie_de33_ccsc_index(plane, i)] = i == 0 ? 1U : (i == 4 || i == 9 || i == 14) ? 0x20000U : 0;
			}
		}
	}
	bool overlay = layers[kPIEGfxDE33PlaneOverlay].enabled, hud = layers[kPIEGfxDE33PlaneHUD].enabled;
	uint32_t enables = image[pie_de33_bld_index(PIE_DE33_BLD_ENABLES)];
	words[pie_de33_bld_index(PIE_DE33_BLD_ENABLES)] = (enables & ~0x707U) | 0x101U |
	    (overlay ? 0x200U : 0) | (hud ? 0x400U : 0);
	if (overlay) {
		const struct pie_de33_layer *layer = &layers[kPIEGfxDE33PlaneOverlay];
		words[pie_de33_bld_index(PIE_DE33_BLD_PIPE1_SIZE)] = pie_de33_size(layer->width, layer->height);
		words[pie_de33_bld_index(PIE_DE33_BLD_PIPE1_COORD)] = pie_de33_position(layer->x, layer->y);
		words[pie_de33_bld_index(PIE_DE33_BLD_PIPE1_BLEND)] = PIE_DE33_BLEND_OVER;
	}
	if (hud) {
		const struct pie_de33_layer *layer = &layers[kPIEGfxDE33PlaneHUD];
		words[pie_de33_bld_index(PIE_DE33_BLD_PIPE2_SIZE)] = pie_de33_size(layer->width, layer->height);
		words[pie_de33_bld_index(PIE_DE33_BLD_PIPE2_COORD)] = pie_de33_position(layer->x, layer->y);
		words[pie_de33_bld_index(PIE_DE33_BLD_PIPE2_BLEND)] = PIE_DE33_BLEND_OVER;
	}
	if (overlay || hud) {
		uint32_t route = image[pie_de33_bld_index(PIE_DE33_BLD_ROUTE)];
		words[pie_de33_bld_index(PIE_DE33_BLD_ROUTE)] = (route & ~0xff0U) | 0x320U;
	}
	words[pie_de33_bld_index(PIE_DE33_BLD_PREMULTIPLY)] = image[pie_de33_bld_index(PIE_DE33_BLD_PREMULTIPLY)] |
	    (overlay ? 2U : 0) | (hud ? 4U : 0);
}

static inline void
pie_de33_encode_console(const uint32_t *image, uint32_t *words)
{
	struct pie_de33_layer off[kPIEGfxDE33PlaneCount] = {};
	pie_de33_encode(image, off, words);
	for (unsigned i = 0; i < PIE_DE33_UI_WORDS; i++) {
		words[pie_de33_ui_index(kPIEGfxDE33PlanePrimary, i)] =
		    image[pie_de33_ui_index(kPIEGfxDE33PlanePrimary, i)];
	}
}

static inline bool
pie_de33_address_only(const uint32_t *current, const uint32_t *next)
{
	bool changed = false;
	for (unsigned i = 0; i < PIE_DE33_OWNED_WORDS; i++) {
		if (current[i] == next[i]) {
			continue;
		}
		if (i != pie_de33_ui_index(kPIEGfxDE33PlanePrimary, PIE_DE33_UI_TOP) ||
		    (next[pie_de33_ui_index(kPIEGfxDE33PlanePrimary, PIE_DE33_UI_ATTR)] & 1U) == 0) {
			return false;
		}
		changed = true;
	}
	return changed;
}

static inline bool
pie_de33_window_open(uint32_t line)
{
	return line >= PIE_DE33_WINDOW_FIRST && line <= PIE_DE33_WINDOW_START_LAST;
}

static inline bool
pie_de33_window_held(uint32_t before, uint32_t after)
{
	return pie_de33_window_open(before) && after >= before && after <= PIE_DE33_WINDOW_END_LAST;
}

static inline bool
pie_de33_address_open(uint32_t line)
{
	return line >= PIE_DE33_ADDRESS_FIRST && line <= PIE_DE33_ADDRESS_START_LAST;
}

static inline bool
pie_de33_address_held(uint32_t before, uint32_t after)
{
	return pie_de33_address_open(before) && after >= before && after <= PIE_DE33_WINDOW_END_LAST;
}

struct pie_de33_window {
	uint32_t first, last;
};

static inline struct pie_de33_window
pie_de33_write_window(bool windowed, unsigned words)
{
	uint64_t span = PIE_DE33_WRITE_NANOSECONDS + (uint64_t)words * PIE_DE33_WORD_NANOSECONDS;
	uint64_t lines = (span + PIE_DE33_LINE_NANOSECONDS - 1U) / PIE_DE33_LINE_NANOSECONDS;
	struct pie_de33_window window;
	window.first = windowed ? PIE_DE33_WINDOW_FIRST : PIE_DE33_ADDRESS_FIRST;
	window.last = lines < PIE_DE33_WINDOW_END_LAST ? PIE_DE33_WINDOW_END_LAST - (uint32_t)lines : 0;
	if (window.last > PIE_DE33_WINDOW_START_LAST) {
		window.last = PIE_DE33_WINDOW_START_LAST;
	}
	return window;
}

static inline bool
pie_de33_window_admits(const struct pie_de33_window *window, uint32_t line)
{
	return line >= window->first && line <= window->last;
}

struct pie_de33_put {
	unsigned index;
	uint32_t value;
};

enum { PIE_DE33_PUTS = PIE_DE33_OWNED_WORDS + kPIEGfxDE33PlaneCount + 1 };

static inline uint64_t
pie_de33_read_span(const uint32_t *words, unsigned plane)
{
	uint32_t size = words[pie_de33_ui_index(plane, PIE_DE33_UI_SIZE)];
	uint64_t rows = ((size >> 16) & 0x1fffU) + 1U, columns = (size & 0x1fffU) + 1U;
	return (uint64_t)words[pie_de33_ui_index(plane, PIE_DE33_UI_PITCH)] * (rows - 1U) + columns * 4U;
}

static inline void
pie_de33_put_word(const uint32_t *words, bool full, uint32_t *current, bool *done, unsigned index,
    struct pie_de33_put *puts, unsigned *count)
{
	if ((full && !done[index]) || words[index] != current[index]) {
		puts[*count].index = index;
		puts[*count].value = words[index];
		(*count)++;
		current[index] = words[index];
		done[index] = true;
	}
}

static inline unsigned
pie_de33_commit_order(const uint32_t *shadow, const uint32_t *words, bool full, struct pie_de33_put *puts)
{
	uint32_t current[PIE_DE33_OWNED_WORDS];
	bool done[PIE_DE33_OWNED_WORDS];
	unsigned count = 0;
	unsigned enables = pie_de33_bld_index(PIE_DE33_BLD_ENABLES);
	memcpy(current, shadow, sizeof(current));
	memset(done, 0, sizeof(done));
	uint32_t resized = 0;
	for (unsigned plane = 0; plane < kPIEGfxDE33PlaneCount; plane++) {
		unsigned attr = pie_de33_ui_index(plane, PIE_DE33_UI_ATTR);
		unsigned size = pie_de33_ui_index(plane, PIE_DE33_UI_SIZE);
		unsigned channel = pie_de33_ui_index(plane, PIE_DE33_UI_CHANNEL_SIZE);
		if ((current[attr] & 1U) != 0 && (words[attr] & 1U) != 0 &&
		    (current[size] != words[size] || current[channel] != words[channel])) {
			resized |= 0x100U << plane;
		}
	}
	for (unsigned plane = 0; plane < kPIEGfxDE33PlaneCount; plane++) {
		unsigned attr = pie_de33_ui_index(plane, PIE_DE33_UI_ATTR);
		if ((current[attr] & 1U) != 0 && (words[attr] & 1U) == 0) {
			pie_de33_put_word(words, full, current, done, attr, puts, &count);
		}
	}
	if ((current[enables] & ~(words[enables] & ~resized)) != 0) {
		current[enables] &= words[enables] & ~resized;
		puts[count].index = enables;
		puts[count].value = current[enables];
		count++;
	}
	for (unsigned plane = 0; plane < kPIEGfxDE33PlaneCount; plane++) {
		unsigned attr = pie_de33_ui_index(plane, PIE_DE33_UI_ATTR);
		if ((resized & (0x100U << plane)) != 0) {
			current[attr] &= ~1U;
			puts[count].index = attr;
			puts[count].value = current[attr];
			count++;
		}
	}
	for (unsigned plane = 0; plane < kPIEGfxDE33PlaneCount; plane++) {
		unsigned attr = pie_de33_ui_index(plane, PIE_DE33_UI_ATTR);
		unsigned top = pie_de33_ui_index(plane, PIE_DE33_UI_TOP), high = pie_de33_ui_index(plane, PIE_DE33_UI_TOP_HIGH);
		bool moved = (current[attr] & 1U) != 0 && (words[attr] & 1U) != 0 &&
		    (current[top] != words[top] || current[high] != words[high]);
		if (moved && pie_de33_read_span(words, plane) >= pie_de33_read_span(current, plane)) {
			pie_de33_put_word(words, full, current, done, top, puts, &count);
			pie_de33_put_word(words, full, current, done, high, puts, &count);
		}
		for (unsigned word = 0; word < PIE_DE33_UI_WORDS; word++) {
			if (word != PIE_DE33_UI_ATTR && word != PIE_DE33_UI_TOP && word != PIE_DE33_UI_TOP_HIGH) {
				pie_de33_put_word(words, full, current, done, pie_de33_ui_index(plane, word), puts, &count);
			}
		}
		pie_de33_put_word(words, full, current, done, top, puts, &count);
		pie_de33_put_word(words, full, current, done, high, puts, &count);
	}
	for (unsigned index = PIE_DE33_CCSC_FIRST; index < PIE_DE33_OWNED_WORDS; index++) {
		if (index != enables && index != pie_de33_bld_index(PIE_DE33_BLD_ROUTE) &&
		    index != pie_de33_bld_index(PIE_DE33_BLD_PREMULTIPLY)) {
			pie_de33_put_word(words, full, current, done, index, puts, &count);
		}
	}
	for (unsigned plane = 0; plane < kPIEGfxDE33PlaneCount; plane++) {
		pie_de33_put_word(words, full, current, done, pie_de33_ui_index(plane, PIE_DE33_UI_ATTR), puts, &count);
	}
	pie_de33_put_word(words, full, current, done, pie_de33_bld_index(PIE_DE33_BLD_ROUTE), puts, &count);
	pie_de33_put_word(words, full, current, done, pie_de33_bld_index(PIE_DE33_BLD_PREMULTIPLY), puts, &count);
	pie_de33_put_word(words, full, current, done, enables, puts, &count);
	return count;
}

static inline uint32_t
pie_de33_lines_until(uint32_t line, uint32_t target)
{
	if (line >= PIE_DE33_LINES) {
		return 0;
	}
	return line <= target ? target - line : PIE_DE33_LINES - line + target;
}

enum {
	PIE_DE33_SLOT_OFF = 0,
	PIE_DE33_SLOT_SPAN = 1,
	PIE_DE33_SLOT_UNKNOWN = 2,
};

static inline int
pie_de33_slot_span(uint32_t attr, uint32_t size, uint32_t pitch, uint32_t top, uint32_t bottom,
    uint32_t topHigh, uint32_t bottomHigh, uint64_t *start, uint64_t *end)
{
	if ((attr & 1U) == 0) {
		return PIE_DE33_SLOT_OFF;
	}
	uint32_t format = (attr >> 8) & 31U;
	uint64_t width = (size & 0x1fffU) + 1U, height = ((size >> 16) & 0x1fffU) + 1U;
	if ((format != 0 && format != 4) || bottom != 0 || bottomHigh != 0 || pitch < width * 4U) {
		return PIE_DE33_SLOT_UNKNOWN;
	}
	uint64_t first = ((uint64_t)(topHigh & 0xffU) << 32) | top;
	uint64_t bytes = (uint64_t)pitch * (height - 1U) + width * 4U;
	if (!pie_de33_add(first, bytes, end)) {
		return PIE_DE33_SLOT_UNKNOWN;
	}
	*start = first;
	return PIE_DE33_SLOT_SPAN;
}

struct pie_de33_span {
	uint64_t start, end;
	uint64_t token, until;
};

struct pie_de33_track {
	uint64_t frame;
	uint64_t armed, armedAfter;
	uint64_t applied, appliedFrame;
	uint64_t retired;
	uint32_t hudArmed, hudApplied, hudRetired;
	uint32_t count;
	struct pie_de33_span live[kPIEGfxDE33PlaneCount];
	struct pie_de33_span retiring[PIE_DE33_RETIRING];
};

static inline bool
pie_de33_overlap(uint64_t start, uint64_t end, uint64_t otherStart, uint64_t otherEnd)
{
	return start < end && otherStart < otherEnd && start < otherEnd && otherStart < end;
}

static inline unsigned
pie_de33_track_replaced(const struct pie_de33_track *track, const struct pie_de33_span *next)
{
	unsigned replaced = 0;
	for (unsigned i = 0; i < kPIEGfxDE33PlaneCount; i++) {
		const struct pie_de33_span *live = &track->live[i];
		if (live->start < live->end && (live->start != next[i].start || live->end != next[i].end)) {
			replaced++;
		}
	}
	return replaced;
}

static inline bool
pie_de33_track_write(struct pie_de33_track *track, uint64_t token, uint32_t hud,
    const struct pie_de33_span *next, bool straddled)
{
	if (track->count + pie_de33_track_replaced(track, next) > PIE_DE33_RETIRING || token == 0) {
		return false;
	}
	for (unsigned i = 0; i < kPIEGfxDE33PlaneCount; i++) {
		struct pie_de33_span *live = &track->live[i];
		if (live->start < live->end && (live->start != next[i].start || live->end != next[i].end)) {
			struct pie_de33_span *old = &track->retiring[track->count++];
			old->start = live->start;
			old->end = live->end;
			old->token = token;
			old->until = 0;
		}
		live->start = next[i].start;
		live->end = next[i].end;
		live->token = token;
		live->until = 0;
	}
	track->armed = token;
	track->armedAfter = track->frame + (straddled ? 1U : 0U);
	track->hudArmed = hud;
	return true;
}

static inline void
pie_de33_track_rearm(struct pie_de33_track *track, bool straddled)
{
	if (track->armed != 0) {
		track->armedAfter = track->frame + (straddled ? 1U : 0U);
	}
}

static inline void
pie_de33_track_retire(struct pie_de33_track *track)
{
	if (track->retired < track->applied &&
	    track->frame >= track->appliedFrame + PIE_DE33_RETIRE_AFTER_APPLY_FRAMES) {
		track->retired = track->applied;
		track->hudRetired = track->hudApplied;
	}
}

static inline void
pie_de33_track_vblank(struct pie_de33_track *track)
{
	track->frame++;
	pie_de33_track_retire(track);
	if (track->armed != 0 && track->frame > track->armedAfter) {
		track->applied = track->armed;
		track->appliedFrame = track->frame;
		track->hudApplied = track->hudArmed;
		track->armed = 0;
		for (unsigned i = 0; i < track->count; i++) {
			if (track->retiring[i].until == 0 && track->retiring[i].token <= track->applied) {
				track->retiring[i].until = track->frame + PIE_DE33_RETIRE_AFTER_APPLY_FRAMES;
			}
		}
		pie_de33_track_retire(track);
	}
	unsigned kept = 0;
	for (unsigned i = 0; i < track->count; i++) {
		if (track->retiring[i].until != 0 && track->frame >= track->retiring[i].until) {
			continue;
		}
		track->retiring[kept++] = track->retiring[i];
	}
	track->count = kept;
}

static inline bool
pie_de33_track_busy(const struct pie_de33_track *track, uint64_t start, uint64_t end)
{
	for (unsigned i = 0; i < kPIEGfxDE33PlaneCount; i++) {
		if (pie_de33_overlap(start, end, track->live[i].start, track->live[i].end)) {
			return true;
		}
	}
	for (unsigned i = 0; i < track->count; i++) {
		if (pie_de33_overlap(start, end, track->retiring[i].start, track->retiring[i].end)) {
			return true;
		}
	}
	return false;
}

static inline bool
pie_de33_track_settled(const struct pie_de33_track *track)
{
	return track->armed == 0 && track->count == 0 && track->retired == track->applied;
}
#endif
