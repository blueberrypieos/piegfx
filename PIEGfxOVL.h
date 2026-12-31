/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_GFX_OVL_H
#define PIE_GFX_OVL_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "include/PIEGfx.h"

#define PIE_OVL_BASE 0x14002000ULL
#define PIE_OVL_LENGTH 0x1000ULL
#define PIE_OVL_DVO_BASE 0x14017000ULL
#define PIE_OVL_DVO_LENGTH 0x1000ULL
#define PIE_OVL_RAM_FIRST 0x40000000ULL
#define PIE_OVL_RAM_END 0x100000000ULL
#define PIE_OVL_INT_START (1U << 0)
#define PIE_OVL_CON_XRGB 0x00002000U
#define PIE_OVL_CON_PREMULTIPLIED 0x008031ffU
#define PIE_OVL_DVO_UNDERFLOW (1U << 17)

enum {
	PIE_OVL_INTEN = 0x004,
	PIE_OVL_INTSTA = 0x008,
	PIE_OVL_EN = 0x00c,
	PIE_OVL_ROI_SIZE = 0x020,
	PIE_OVL_SRC_CON = 0x02c,
	PIE_OVL_SCAN = 0x244,
	PIE_OVL_DVO_EN = 0x000,
	PIE_OVL_DVO_INTSTA = 0x00c,
	PIE_OVL_DVO_SIZE = 0x020,
	PIE_OVL_DVO_H0 = 0x050,
	PIE_OVL_DVO_H1 = 0x054,
	PIE_OVL_DVO_V0 = 0x058,
	PIE_OVL_DVO_V1 = 0x05c,

	PIE_OVL_CON = 0,
	PIE_OVL_SIZE = 1,
	PIE_OVL_OFFSET = 2,
	PIE_OVL_PITCH = 3,
	PIE_OVL_CLIP = 4,
	PIE_OVL_CTRL = 5,
	PIE_OVL_GMC = 6,
	PIE_OVL_ADDR = 7,
	PIE_OVL_LAYER_WORDS = 8,
	PIE_OVL_LAYERS = kPIEGfxOVLPlaneCount,
	PIE_OVL_SOURCES = PIE_OVL_LAYERS * PIE_OVL_LAYER_WORDS,
	PIE_OVL_WORDS = PIE_OVL_SOURCES + 1,

	PIE_OVL_WINDOW_FIRST = 2,
	PIE_OVL_WINDOW_GUARD = 16,
	PIE_OVL_RETIRING = 16,
	PIE_OVL_LATE_LOGGED = 8,
};

static inline uint32_t
pie_ovl_register(unsigned word)
{
	static const uint16_t first[PIE_OVL_LAYER_WORDS] = { 0x030, 0x038, 0x03c, 0x044, 0x04c, 0x0c0, 0x0c8, 0xf40 };
	return word == PIE_OVL_SOURCES ? (uint32_t)PIE_OVL_SRC_CON :
	    first[word % PIE_OVL_LAYER_WORDS] + word / PIE_OVL_LAYER_WORDS * 0x20U;
}

static inline uint32_t
pie_ovl_mask(unsigned word)
{
	return word < PIE_OVL_SOURCES && word % PIE_OVL_LAYER_WORDS == PIE_OVL_CTRL ? 1U : UINT32_MAX;
}

static inline unsigned pie_ovl_word(unsigned layer, unsigned word) { return layer * PIE_OVL_LAYER_WORDS + word; }

struct pie_ovl_span {
	uint64_t start, end;
	uint64_t token;
};

struct pie_ovl_layer {
	bool enabled;
	uint32_t format, width, height, x, y, pitch;
	uint64_t bus;
};

static inline bool
pie_ovl_overlap(uint64_t start, uint64_t end, uint64_t otherStart, uint64_t otherEnd)
{
	return start < end && otherStart < otherEnd && start < otherEnd && otherStart < end;
}

static inline bool
pie_ovl_admitted(uint64_t bus, uint64_t length)
{
	return length != 0 && (bus & 3U) == 0 && bus >= PIE_OVL_RAM_FIRST && bus < PIE_OVL_RAM_END &&
	    length <= PIE_OVL_RAM_END - bus;
}

static inline bool
pie_ovl_empty(const PIEGfxOVLPlane *plane)
{
	PIEGfxOVLPlane empty;
	memset(&empty, 0, sizeof(empty));
	return memcmp(plane, &empty, sizeof(empty)) == 0;
}

static inline bool
pie_ovl_plane_check(unsigned index, const PIEGfxOVLPlane *p)
{
	if ((p->flags & kPIEGfxOVLPlaneEnabled) == 0) {
		return pie_ovl_empty(p);
	}
	bool argb = p->format == kPIEGfxOVLFormatARGB8888;
	return p->flags == kPIEGfxOVLPlaneEnabled && p->handle != 0 && (p->offset & 3U) == 0 && (p->pitch & 3U) == 0 &&
	    p->pitch <= kPIEGfxOVLMaxPitch && p->width != 0 && p->height != 0 &&
	    (uint64_t)p->pitch >= (uint64_t)p->width * 4U &&
	    p->width <= kPIEGfxOVLWidth && p->height <= kPIEGfxOVLHeight &&
	    p->x <= kPIEGfxOVLWidth - p->width && p->y <= kPIEGfxOVLHeight - p->height &&
	    (argb || p->format == kPIEGfxOVLFormatXRGB8888) &&
	    (index != kPIEGfxOVLPlanePrimary ||
	    (!argb && p->width == kPIEGfxOVLWidth && p->height == kPIEGfxOVLHeight));
}

static inline bool
pie_ovl_plan_check(const PIEGfxOVLPlan *plan, uint64_t lastToken)
{
	if (plan->version != kPIEGfxOVLVersion || plan->size != sizeof(*plan) || plan->token <= lastToken ||
	    (plan->flags & ~(uint32_t)kPIEGfxOVLPlanHUDOnly) != 0) {
		return false;
	}
	bool hudOnly = (plan->flags & kPIEGfxOVLPlanHUDOnly) != 0;
	for (unsigned i = 0; i < PIE_OVL_LAYERS; i++) {
		if (hudOnly && i != kPIEGfxOVLPlaneHUD ? !pie_ovl_empty(&plan->planes[i]) :
		    !pie_ovl_plane_check(i, &plan->planes[i])) {
			return false;
		}
	}
	return hudOnly || (plan->planes[kPIEGfxOVLPlanePrimary].flags & kPIEGfxOVLPlaneEnabled) != 0;
}

static inline bool
pie_ovl_plane_bus(const PIEGfxOVLPlane *p, uint64_t bus, uint64_t length, uint64_t *start, uint64_t *end)
{
	uint64_t bytes = (uint64_t)p->pitch * (p->height - 1U) + (uint64_t)p->width * 4U;
	if (p->offset > length || bytes > length - p->offset || bus > UINT64_MAX - length) {
		return false;
	}
	*start = bus + p->offset;
	*end = *start + bytes;
	return pie_ovl_admitted(*start, bytes);
}

static inline void
pie_ovl_encode(const uint32_t *image, const uint32_t *shadow, const struct pie_ovl_layer *layers, uint32_t *words)
{
	memcpy(words, shadow, sizeof(uint32_t) * PIE_OVL_WORDS);
	words[PIE_OVL_SOURCES] = image[PIE_OVL_SOURCES] & ~0xfU;
	for (unsigned n = 0; n < PIE_OVL_LAYERS; n++) {
		const struct pie_ovl_layer *l = &layers[n];
		uint32_t *w = &words[pie_ovl_word(n, 0)];
		if (!l->enabled) {
			w[PIE_OVL_CTRL] = w[PIE_OVL_ADDR] = 0;
			continue;
		}
		w[PIE_OVL_CON] = l->format == kPIEGfxOVLFormatXRGB8888 ? PIE_OVL_CON_XRGB : PIE_OVL_CON_PREMULTIPLIED;
		w[PIE_OVL_SIZE] = l->height << 16 | l->width;
		w[PIE_OVL_OFFSET] = l->y << 16 | l->x;
		w[PIE_OVL_PITCH] = l->pitch;
		w[PIE_OVL_CLIP] = 0;
		w[PIE_OVL_CTRL] = 1;
		w[PIE_OVL_GMC] = image[pie_ovl_word(0, PIE_OVL_GMC)];
		w[PIE_OVL_ADDR] = (uint32_t)l->bus;
		words[PIE_OVL_SOURCES] |= 1U << n;
	}
}

static inline bool
pie_ovl_same(const uint32_t *a, const uint32_t *b)
{
	for (unsigned i = 0; i < PIE_OVL_WORDS; i++) {
		if (((a[i] ^ b[i]) & pie_ovl_mask(i)) != 0) {
			return false;
		}
	}
	return true;
}

static inline uint32_t
pie_ovl_reshaped(const uint32_t *before, const uint32_t *after)
{
	uint32_t layers = 0;
	for (unsigned n = 0; n < PIE_OVL_LAYERS; n++) {
		const uint32_t *b = &before[pie_ovl_word(n, 0)], *a = &after[pie_ovl_word(n, 0)];
		if ((b[PIE_OVL_CTRL] & a[PIE_OVL_CTRL] & 1U) != 0 &&
		    (b[PIE_OVL_SIZE] != a[PIE_OVL_SIZE] || b[PIE_OVL_PITCH] != a[PIE_OVL_PITCH])) {
			layers |= 1U << n;
		}
	}
	return layers;
}

static inline unsigned
pie_ovl_pass(unsigned word, uint32_t value)
{
	return word % PIE_OVL_LAYER_WORDS != PIE_OVL_CTRL ? 1U : (value & 1U) != 0 ? 2U : 0U;
}

static inline bool
pie_ovl_layer_span(const uint32_t *words, unsigned layer, uint64_t *start, uint64_t *end)
{
	const uint32_t *w = &words[pie_ovl_word(layer, 0)];
	if (((words[PIE_OVL_SOURCES] >> layer | w[PIE_OVL_CTRL]) & 1U) == 0) {
		return false;
	}
	uint32_t width = w[PIE_OVL_SIZE] & 0x1fffU, height = w[PIE_OVL_SIZE] >> 16 & 0x1fffU;
	*start = w[PIE_OVL_ADDR];
	*end = *start + (uint64_t)(w[PIE_OVL_PITCH] & 0xffffU) * (height != 0 ? height - 1U : 0) + (uint64_t)width * 4U;
	return true;
}

static inline bool
pie_ovl_window(uint32_t line)
{
	return line >= PIE_OVL_WINDOW_FIRST && line < kPIEGfxOVLHeight - PIE_OVL_WINDOW_GUARD;
}

struct pie_ovl_track {
	uint64_t frame;
	uint64_t armed, applied, appliedFrame;
	uint32_t hudArmed, hudApplied;
	uint32_t count;
	bool late;
	struct pie_ovl_span live[PIE_OVL_LAYERS];
	struct pie_ovl_span retiring[PIE_OVL_RETIRING];
};

static inline bool
pie_ovl_track_write(struct pie_ovl_track *t, uint64_t token, uint32_t hud, const struct pie_ovl_span *next, bool late)
{
	uint32_t replaced = 0;
	for (unsigned i = 0; i < PIE_OVL_LAYERS; i++) {
		replaced += t->live[i].start < t->live[i].end &&
		    (t->live[i].start != next[i].start || t->live[i].end != next[i].end);
	}
	if (t->count + replaced > PIE_OVL_RETIRING) {
		return false;
	}
	for (unsigned i = 0; i < PIE_OVL_LAYERS; i++) {
		if (t->live[i].start < t->live[i].end &&
		    (t->live[i].start != next[i].start || t->live[i].end != next[i].end)) {
			t->retiring[t->count] = t->live[i];
			t->retiring[t->count++].token = token;
		}
		t->live[i] = next[i];
	}
	t->armed = token;
	t->hudArmed = hud;
	t->late = late;
	return true;
}

static inline void
pie_ovl_track_frame(struct pie_ovl_track *t)
{
	t->frame++;
	if (t->armed == 0) {
		return;
	}
	if (t->late) {
		t->late = false;
		return;
	}
	t->applied = t->armed;
	t->appliedFrame = t->frame;
	t->hudApplied = t->hudArmed;
	t->armed = 0;
	uint32_t kept = 0;
	for (uint32_t i = 0; i < t->count; i++) {
		if (t->retiring[i].token > t->applied) {
			t->retiring[kept++] = t->retiring[i];
		}
	}
	t->count = kept;
}

static inline bool
pie_ovl_track_busy(const struct pie_ovl_track *t, uint64_t start, uint64_t end)
{
	for (unsigned i = 0; i < PIE_OVL_LAYERS; i++) {
		if (pie_ovl_overlap(start, end, t->live[i].start, t->live[i].end)) {
			return true;
		}
	}
	for (uint32_t i = 0; i < t->count; i++) {
		if (pie_ovl_overlap(start, end, t->retiring[i].start, t->retiring[i].end)) {
			return true;
		}
	}
	return false;
}
#endif
