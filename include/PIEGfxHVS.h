/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef _PIEGFX_HVS_H_
#define _PIEGFX_HVS_H_

#include <stdbool.h>
#include <stdint.h>

/* Usage: compare bus ranges only within one DMA address space; compare translated physical ranges for every target. */
static inline bool
piegfxHVSMemoryOverlap(bool sameAddressSpace, uint64_t plane, uint64_t length,
    uint64_t object, uint64_t objectLength)
{
	if (length == 0 || plane > UINT64_MAX - length ||
	    objectLength == 0 || object > UINT64_MAX - objectLength) {
		return true;
	}
	return sameAddressSpace && plane < object + objectLength && object < plane + length;
}

/* Usage: reserve generation zero for permanent boot storage; advance the console generation before releasing replaced storage. */
static inline bool
piegfxHVSStorageCurrent(bool boot, uint64_t saved, uint64_t current)
{
	return boot ? saved == 0 : saved != 0 && saved == current;
}

enum {
	kHVSListOffset = 0x4000,
	kHVS5ListWords = 4096,
	kHVS5HeadBase = 0x20,
	kHVS5HeadStride = 0x04,
	kHVS5ControlBase = 0x40,
	kHVS5ControlStride = 0x10,
	kHVS5BackgroundBase = 0x44,
	kHVS5BackgroundFill = 1U << 24,
	kHVS5BackgroundColorMask = 0x00ffffff,
	kHVS5ActiveBase = 0x30,
	kHVS5StatusBase = 0x48,
	kHVS5StatusModeShift = 30,
	kHVS5StatusEmpty = 1U << 28,
	kHVS5StatusFull = 1U << 29,
	kHVS5Frame01 = 0x58,
	kHVS5Frame2 = 0x68,
	kHVS6Version = 0x00,
	kHVS6VersionMask = 0xff,
	kHVS6VersionC0 = 0x53,
	kHVS6VersionD0 = 0x54,
	kHVS6ListSize = 0x04,
	kHVS6CControlBase = 0x30,
	kHVS6CHeadBase = 0x3c,
	kHVS6CStatusBase = 0x44,
	kHVS6CActiveBase = 0x48,
	kHVS6CChannelStride = 0x20,
	kHVS6DControlBase = 0x100,
	kHVS6DHeadBase = 0x110,
	kHVS6DStatusBase = 0x118,
	kHVS6DActiveBase = 0x11c,
	kHVS6DChannelStride = 0x40,
	kHVS6HeadMask = 0xfff,
	kHVS6StatusModeShift = 13,
	kHVS6StatusEmpty = 1U << 22,
	kHVSStatusModeMask = 3,
	kHVSFrameMask = 0x3f,
	kHVSChannelEnabled = 1U << 31,
	kHVSChannelReset = 1U << 30,
	kHVSListEnd = 1U << 31,
	kHVSListStepShift = 24,
	kHVSListStepMask = 0x3f,
	kHVSPlaneValid = 1U << 30,
	kHVSPlaneUnity = 1U << 15,
	kHVSPlaneFormatMask = 0x1f,
	kHVSPlaneRGB565 = 4,
	kHVSPlaneRGB8888 = 7,
	kHVSPlaneYUV420Planar = 8,
	kHVSPlaneYUV420 = 9,
	kHVSPlaneYUV422 = 11,
	kHVSPlaneRGB2101010 = 16,
	kHVSPlaneYUV420Deep = 24,
	kHVSPlaneOrderShift = 13,
	kHVSPlaneOrderMask = 3,
	kHVSPlaneConsoleOrder = 2,
	kHVSPlaneSwappedOrder = 3,
	kHVSMaxSpans = 3,
	kHVS5ConversionWords = 3,
	kHVS5RGBExpand = 1U << 11,
	kHVS5AlphaExpand = 1U << 12,
	kHVS5FixedAlpha = 1U << 30,
	kHVS5OpaqueAlpha = 0xfffU << 4,
	kHVS5RecoveryWords = 9,
	kHVS5TilingMask = 3U << 20,
	kHVS6TilingMask = 7U << 20,
	kHVSPlaneSizeMask = 0x1fff,
	kHVSPlaneHeightShift = 16,
	kHVS5PitchMask = 0xffff,
	kHVS6PitchMask = 0x1ffff,
	kHVSPlaneHFlip = 1U << 15,
	kHVSPlaneVFlip = 1U << 31,
	kHVS6AddressHighMask = 0xff,
	kHVS6RGBTransform = 1U << 23,
	kHVS6AlphaMask = 3U << 18,
	kHVS6AlphaFixed = 3U << 18,
	kHVS6LineSkipMask = 7U << 24,
	kHVSScaleModeMask = 7,
	kHVSScale0Shift = 5,
	kHVSScale1Shift = 8,
	kHVS5ColorKeyMask = 3U << 17,
};

typedef struct PIEGfxHVSLayout {
	uint32_t controlBase;
	uint32_t controlStride;
	uint32_t headBase;
	uint32_t headStride;
	uint32_t headMask;
	uint32_t activeBase;
	uint32_t activeStride;
	uint32_t statusBase;
	uint32_t statusStride;
	uint32_t modeShift;
	uint32_t emptyMask;
	uint32_t fullMask;
	uint32_t frameOffset[3];
	uint32_t frameShift[3];
} PIEGfxHVSLayout;

typedef struct PIEGfxHVSFormat {
	uint8_t code;
	uint8_t planes;
	uint8_t horizontalShift;
	uint8_t verticalShift;
	uint8_t bytes[2];
	bool gen6;
} PIEGfxHVSFormat;

/* One pointer of a plane, with the lines that the display reads there. */
typedef struct PIEGfxHVSSpan {
	uint64_t address;
	uint32_t stride;
	uint32_t rows;
	uint32_t pitchIndex;
} PIEGfxHVSSpan;

/*
 * address, stride and format describe the first span; format is its bits per pixel.
 * console says that the console could draw into this layout.
 */
typedef struct PIEGfxHVSPlane {
	uint64_t address;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint32_t pointerIndex;
	uint32_t pointerWords;
	uint32_t parameterIndex;
	uint32_t spanCount;
	bool console;
	PIEGfxHVSSpan spans[kHVSMaxSpans];
} PIEGfxHVSPlane;

typedef struct PIEGfxHVSFrameTiming {
	uint64_t edgeAt;
	uint64_t baselineAt;
	uint64_t period;
	uint32_t frame;
	bool haveEdge;
} PIEGfxHVSFrameTiming;

typedef struct PIEGfxHVSFrameWait {
	uint64_t started;
	uint64_t minimum;
	uint64_t maximum;
	PIEGfxHVSFrameTiming channels[3];
} PIEGfxHVSFrameWait;

typedef enum PIEGfxHVSListStatus {
	kHVSListCaptured,
	kHVSListInvalidControl,
	kHVSListInvalidStep,
	kHVSListLimit,
	kHVSListChanged,
} PIEGfxHVSListStatus;

typedef struct PIEGfxHVSListCapture {
	PIEGfxHVSListStatus status;
	PIEGfxHVSListStatus initialStatus;
	uint32_t count;
	uint32_t word;
	uint32_t control;
	uint32_t value;
	uint32_t reread;
	uint32_t firstControl;
} PIEGfxHVSListCapture;

typedef uint32_t (*PIEGfxHVSReadWord)(void *context, uint32_t word);

static inline PIEGfxHVSListStatus
piegfxHVSRecordStep(uint32_t control, bool gen6, uint32_t available, uint32_t *step)
{
	*step = 1;
	if (available == 0) {
		return kHVSListLimit;
	}
	if ((control & kHVSListEnd) != 0) {
		return kHVSListCaptured;
	}
	if (!gen6 && (control & kHVSPlaneValid) == 0) {
		return kHVSListInvalidControl;
	}
	*step = (control >> kHVSListStepShift) & kHVSListStepMask;
	return *step == 0 || *step > available ? kHVSListInvalidStep : kHVSListCaptured;
}

/* Usage: use one monotonic time unit for all frame-wait timestamps and intervals. */
static inline void
piegfxHVSStartFrameWait(PIEGfxHVSFrameWait *wait, const uint32_t frames[3],
    uint64_t now, uint64_t minimum, uint64_t maximum)
{
	wait->started = now;
	wait->minimum = minimum < maximum ? minimum : maximum;
	wait->maximum = maximum;
	for (uint32_t channel = 0; channel < 3; channel++) {
		PIEGfxHVSFrameTiming *timing = &wait->channels[channel];
		timing->edgeAt = 0;
		timing->baselineAt = now;
		timing->period = 0;
		timing->frame = frames[channel];
		timing->haveEdge = false;
	}
}

static inline void
piegfxHVSObserveFrame(PIEGfxHVSFrameTiming *timing, uint32_t frame, uint64_t now)
{
	uint32_t delta = (frame - timing->frame) & kHVSFrameMask;
	if (delta == 0) {
		return;
	}
	if (delta >= 32 || (timing->haveEdge && now <= timing->edgeAt)) {
		timing->period = 0;
		timing->haveEdge = false;
	}
	if (timing->haveEdge) {
		uint64_t elapsed = now - timing->edgeAt;
		uint64_t period = elapsed / delta + (elapsed % delta != 0);
		if (period > timing->period) {
			timing->period = period;
		}
	}
	timing->edgeAt = now;
	timing->frame = frame;
	timing->haveEdge = true;
}

static inline uint64_t
piegfxHVSFrameBudget(const PIEGfxHVSFrameWait *wait, uint32_t channel)
{
	uint64_t period = wait->channels[channel].period;
	uint64_t budget = period == 0 || period >= wait->maximum / 3 ? wait->maximum : 3 * period;
	return budget > wait->minimum ? budget : wait->minimum;
}

static inline bool
piegfxHVSFrameExpired(const PIEGfxHVSFrameWait *wait, uint32_t channel, uint64_t now)
{
	return now < wait->started || now - wait->started >= wait->maximum ||
	    (now >= wait->channels[channel].baselineAt &&
	    now - wait->channels[channel].baselineAt >= piegfxHVSFrameBudget(wait, channel));
}

static inline bool
piegfxHVSSnapshotRetryExpired(PIEGfxHVSFrameWait *wait, uint32_t unstable,
    const uint32_t frames[3], uint64_t now)
{
	bool expired = false;
	for (uint32_t channel = 0; channel < 3; channel++) {
		piegfxHVSObserveFrame(&wait->channels[channel], frames[channel], now);
		if ((unstable & (1U << channel)) != 0 && piegfxHVSFrameExpired(wait, channel, now)) {
			expired = true;
		}
	}
	return expired;
}

static inline bool
piegfxHVSSnapshotChannelMatches(uint32_t control, uint32_t active, uint32_t pending,
    uint32_t expectedControl, uint32_t expectedHead)
{
	bool running = (expectedControl & kHVSChannelEnabled) != 0;
	return ((control & kHVSChannelEnabled) != 0) == running &&
	    (!running || (control == expectedControl && (control & kHVSChannelReset) == 0 &&
	    active == expectedHead && pending == expectedHead));
}

static inline bool
piegfxHVSGetLayout(bool gen6, uint32_t version, PIEGfxHVSLayout *layout)
{
	if (!gen6) {
		layout->controlBase = kHVS5ControlBase;
		layout->controlStride = kHVS5ControlStride;
		layout->headBase = kHVS5HeadBase;
		layout->headStride = kHVS5HeadStride;
		layout->headMask = UINT32_MAX;
		layout->activeBase = kHVS5ActiveBase;
		layout->activeStride = kHVS5HeadStride;
		layout->statusBase = kHVS5StatusBase;
		layout->statusStride = kHVS5ControlStride;
		layout->modeShift = kHVS5StatusModeShift;
		layout->emptyMask = kHVS5StatusEmpty;
		layout->fullMask = kHVS5StatusFull;
		layout->frameOffset[0] = layout->frameOffset[1] = kHVS5Frame01;
		layout->frameOffset[2] = kHVS5Frame2;
		layout->frameShift[0] = 20;
		layout->frameShift[1] = layout->frameShift[2] = 14;
		return true;
	}
	layout->headMask = kHVS6HeadMask;
	if ((version & kHVS6VersionMask) == kHVS6VersionC0) {
		layout->controlBase = kHVS6CControlBase;
		layout->headBase = kHVS6CHeadBase;
		layout->controlStride = layout->headStride = kHVS6CChannelStride;
		layout->statusBase = kHVS6CStatusBase;
		layout->activeBase = kHVS6CActiveBase;
	} else if ((version & kHVS6VersionMask) == kHVS6VersionD0) {
		layout->controlBase = kHVS6DControlBase;
		layout->headBase = kHVS6DHeadBase;
		layout->controlStride = layout->headStride = kHVS6DChannelStride;
		layout->statusBase = kHVS6DStatusBase;
		layout->activeBase = kHVS6DActiveBase;
	} else {
		return false;
	}
	layout->statusStride = layout->activeStride = layout->controlStride;
	layout->modeShift = kHVS6StatusModeShift;
	layout->emptyMask = kHVS6StatusEmpty;
	layout->fullMask = 0;
	for (uint32_t channel = 0; channel < 3; channel++) {
		layout->frameOffset[channel] = layout->statusBase + channel * layout->statusStride;
		layout->frameShift[channel] = 16;
	}
	return true;
}

static inline bool
piegfxHVSIdleStatus(const PIEGfxHVSLayout *layout, uint32_t control, uint32_t status)
{
	return (control & (kHVSChannelEnabled | kHVSChannelReset)) == 0 &&
	    ((status >> layout->modeShift) & kHVSStatusModeMask) == 0 &&
	    (status & (layout->emptyMask | layout->fullMask)) == layout->emptyMask;
}

/* Usage: restart uncertain channels and keep proven two-frame windows current while others wait. */
static inline uint32_t
piegfxHVSRetirementProgress(uint32_t baselines[3], const uint32_t current[3],
    uint32_t references, uint32_t unstable, uint32_t stopped, uint32_t idle)
{
	uint32_t safe = idle;
	for (uint32_t channel = 0; channel < 3; channel++) {
		uint32_t bit = 1U << channel;
		if (((references | unstable) & bit) != 0) {
			baselines[channel] = current[channel];
		}
		uint32_t delta = (current[channel] - baselines[channel]) & kHVSFrameMask;
		if (((references | unstable | stopped) & bit) == 0 && delta >= 2 && delta < 32) {
			safe |= bit;
			baselines[channel] = (current[channel] - 2U) & kHVSFrameMask;
		}
	}
	return safe;
}

/* Usage: pass a record's control word; false for a format or component order without a known layout. */
static inline bool
piegfxHVSGetFormat(uint32_t control, bool gen6, PIEGfxHVSFormat *format)
{
	static const PIEGfxHVSFormat formats[] = {
		{ kHVSPlaneRGB565, 1, 0, 0, { 2, 0 }, false },
		{ kHVSPlaneRGB8888, 1, 0, 0, { 4, 0 }, false },
		{ kHVSPlaneRGB2101010, 1, 0, 0, { 4, 0 }, false },
		{ kHVSPlaneYUV420Planar, 3, 1, 1, { 1, 1 }, false },
		{ kHVSPlaneYUV420, 2, 1, 1, { 1, 2 }, false },
		{ kHVSPlaneYUV422, 2, 1, 0, { 1, 2 }, false },
		{ kHVSPlaneYUV420Deep, 2, 1, 1, { 2, 4 }, true },
	};
	uint32_t order = (control >> kHVSPlaneOrderShift) & kHVSPlaneOrderMask;
	for (uint32_t i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
		if (formats[i].code != (control & kHVSPlaneFormatMask)) {
			continue;
		}
		*format = formats[i];
		if (format->gen6 && !gen6) {
			return false;
		}
		if (format->planes > 1) {
			return order == 0;
		}
		return order == kHVSPlaneConsoleOrder ||
		    (order == kHVSPlaneSwappedOrder && format->code != kHVSPlaneRGB565);
	}
	return false;
}

static inline bool
piegfxHVSDecodePlane(const uint32_t *words, uint32_t count, bool gen6, PIEGfxHVSPlane *plane)
{
	if (count == 0 || (words[0] & (kHVSListEnd | kHVSPlaneValid)) != kHVSPlaneValid) {
		return false;
	}
	uint32_t control = words[0];
	uint32_t step = (control >> kHVSListStepShift) & kHVSListStepMask;
	uint32_t pointer = (control & kHVSPlaneUnity) != 0 ? 5U : 6U;
	PIEGfxHVSFormat format;
	if (!piegfxHVSGetFormat(control, gen6, &format)) {
		return false;
	}
	uint32_t parameters = pointer + 3U * format.planes +
	    (!gen6 && format.planes > 1 ? kHVS5ConversionWords : 0U);
	if (step > count || step < parameters ||
	    (control & (gen6 ? kHVS6TilingMask : kHVS5TilingMask)) != 0 ||
	    (words[1] & kHVSPlaneHFlip) != 0 || (!gen6 && (words[1] & kHVSPlaneVFlip) != 0)) {
		return false;
	}
	uint32_t dimensions = words[pointer - 2];
	plane->width = (dimensions & kHVSPlaneSizeMask) + (gen6 ? 1U : 0U);
	plane->height = ((dimensions >> kHVSPlaneHeightShift) & kHVSPlaneSizeMask) + (gen6 ? 1U : 0U);
	plane->format = format.bytes[0] * 8U;
	plane->pointerIndex = pointer;
	plane->pointerWords = gen6 ? 2U : 1U;
	plane->parameterIndex = parameters;
	plane->spanCount = format.planes;
	plane->console = format.planes == 1 && format.code != kHVSPlaneRGB2101010 &&
	    ((control >> kHVSPlaneOrderShift) & kHVSPlaneOrderMask) == kHVSPlaneConsoleOrder;
	if (plane->width == 0 || plane->height == 0) {
		return false;
	}
	for (uint32_t i = 0; i < format.planes; i++) {
		PIEGfxHVSSpan *span = &plane->spans[i];
		uint32_t index = gen6 ? pointer + 3U * i : pointer + i;
		uint32_t horizontal = i == 0 ? 0U : format.horizontalShift;
		uint32_t vertical = i == 0 ? 0U : format.verticalShift;
		uint32_t columns = (plane->width + (1U << horizontal) - 1U) >> horizontal;
		if (gen6 && (words[index] & kHVSPlaneVFlip) != 0) {
			return false;
		}
		span->address = gen6 ? ((uint64_t)(words[index] & kHVS6AddressHighMask) << 32) |
		    words[index + 1] : words[index];
		span->pitchIndex = gen6 ? index + 2U : pointer + 2U * format.planes + i;
		span->stride = words[span->pitchIndex] & (gen6 ? kHVS6PitchMask : kHVS5PitchMask);
		span->rows = (plane->height + (1U << vertical) - 1U) >> vertical;
		if (span->stride < columns * format.bytes[i == 0 ? 0 : 1]) {
			return false;
		}
	}
	plane->address = plane->spans[0].address;
	plane->stride = plane->spans[0].stride;
	return true;
}

static inline bool
piegfxHVSDecodeReference(const uint32_t *words, uint32_t count, bool gen6,
    uint32_t version, PIEGfxHVSPlane *plane)
{
	if (!piegfxHVSDecodePlane(words, count, gen6, plane) ||
	    (!gen6 && (words[0] & kHVS5ColorKeyMask) != 0)) {
		return false;
	}
	if (gen6) {
		uint32_t alpha = words[0] & kHVS6AlphaMask;
		if ((words[0] & kHVS6RGBTransform) != 0 ||
		    (alpha != 0 && (alpha != kHVS6AlphaFixed ||
		    (version & kHVS6VersionMask) != kHVS6VersionD0))) {
			return false;
		}
		for (uint32_t i = 0; i < plane->spanCount; i++) {
			if ((words[plane->spans[i].pitchIndex] & kHVS6LineSkipMask) != 0) {
				return false;
			}
		}
	}
	return true;
}

/*
 * Usage: advance over one group of scaling words and mark the word that the hardware changes.
 * The filter words come first, then the averaging words, each with the horizontal ones in front.
 * Each vertical part ends with a context word.
 */
static inline uint32_t
piegfxHVSScaleGroup(uint32_t mode, uint32_t index, uint64_t *mask)
{
	bool filterHorizontal = mode == 0 || mode == 2 || mode == 4;
	bool filterVertical = mode == 0 || mode == 1 || mode == 5;
	bool averageHorizontal = mode == 1 || mode == 3 || mode == 7;
	bool averageVertical = mode == 2 || mode == 3 || mode == 6;
	index += filterHorizontal ? 1U : 0U;
	if (filterVertical) {
		index += 2;
		*mask |= 1ULL << (index - 1);
	}
	index += averageHorizontal ? 2U : 0U;
	if (averageVertical) {
		index += 3;
		*mask |= 1ULL << (index - 1);
	}
	return index;
}

static inline bool
piegfxHVSContextMask(const uint32_t *words, uint32_t count, bool gen6,
    uint32_t version, uint64_t *mask)
{
	PIEGfxHVSPlane plane;
	if (!piegfxHVSDecodeReference(words, count, gen6, version, &plane)) {
		return false;
	}
	uint64_t contexts = 1ULL << (plane.pointerIndex - 1);
	for (uint32_t i = 0; !gen6 && i < plane.spanCount; i++) {
		contexts |= 1ULL << (plane.pointerIndex + plane.spanCount + i);
	}
	bool unity = (words[0] & kHVSPlaneUnity) != 0;
	uint32_t modes[2] = {
		(words[0] >> kHVSScale0Shift) & kHVSScaleModeMask,
		(words[0] >> kHVSScale1Shift) & kHVSScaleModeMask,
	};
	uint32_t groups;
	if (plane.spanCount == 1) {
		groups = unity ? 0U : 1U;
		if (!unity && modes[0] != modes[1]) {
			return false;
		}
	} else {
		groups = unity ? 1U : 2U;
		if (unity && modes[1] != 0) {
			return false;
		}
	}
	bool vertical = false;
	for (uint32_t i = 0; i < groups; i++) {
		vertical = vertical || (modes[i] != 4 && modes[i] != 7);
	}
	uint32_t index = plane.parameterIndex + (vertical ? 1U : 0U);
	for (uint32_t i = 0; i < groups; i++) {
		index = piegfxHVSScaleGroup(modes[i], index, &contexts);
	}
	if (index > ((words[0] >> kHVSListStepShift) & kHVSListStepMask)) {
		return false;
	}
	*mask = contexts;
	return true;
}

static inline bool
piegfxHVSCheckListWord(PIEGfxHVSReadWord readWord, void *context, const uint32_t *words,
    uint32_t index, uint32_t control, PIEGfxHVSListCapture *capture)
{
	uint32_t reread = readWord(context, index);
	if (reread == words[index]) {
		return true;
	}
	capture->initialStatus = capture->status;
	capture->status = kHVSListChanged;
	capture->word = index;
	capture->control = control;
	capture->value = words[index];
	capture->reread = reread;
	return false;
}

/* Usage: bound every read by capacity and verify partial failures as well as complete lists. */
static inline PIEGfxHVSListStatus
piegfxHVSCaptureList(PIEGfxHVSReadWord readWord, void *context, bool gen6,
    uint32_t version, uint32_t capacity, uint32_t *words, PIEGfxHVSListCapture *capture)
{
	capture->status = kHVSListLimit;
	capture->initialStatus = kHVSListLimit;
	capture->count = 0;
	capture->word = 0;
	capture->control = 0;
	capture->value = 0;
	capture->reread = 0;
	capture->firstControl = 0;
	while (capture->count < capacity) {
		uint32_t index = capture->count;
		uint32_t control = readWord(context, index);
		words[index] = control;
		capture->count++;
		if (index == 0) {
			capture->firstControl = control;
		}
		capture->word = index;
		capture->control = control;
		capture->value = control;
		capture->reread = control;
		capture->status = kHVSListCaptured;
		if (!piegfxHVSCheckListWord(readWord, context, words, index, control, capture)) {
			return capture->status;
		}
		if ((control & kHVSListEnd) != 0) {
			capture->status = kHVSListCaptured;
			break;
		}
		uint32_t step;
		capture->status = piegfxHVSRecordStep(control, gen6, capacity - index, &step);
		if (capture->status != kHVSListCaptured) {
			break;
		}
		for (uint32_t word = 1; word < step; word++) {
			words[index + word] = readWord(context, index + word);
		}
		capture->count += step - 1;
		capture->status = kHVSListLimit;
	}
	capture->initialStatus = capture->status;
	for (uint32_t index = 0; index < capture->count;) {
		uint32_t control = words[index];
		if (!piegfxHVSCheckListWord(readWord, context, words, index, control, capture)) {
			return capture->status;
		}
		uint32_t step;
		if ((control & kHVSListEnd) != 0 ||
		    piegfxHVSRecordStep(control, gen6, capture->count - index, &step) != kHVSListCaptured) {
			break;
		}
		if (gen6 && (control & kHVSPlaneValid) == 0) {
			index += step;
			continue;
		}
		uint64_t contexts = 0;
		if (!piegfxHVSContextMask(words + index, step, gen6, version, &contexts)) {
			contexts = 0;
		}
		for (uint32_t word = 1; word < step; word++) {
			if ((contexts & (1ULL << word)) == 0 &&
			    !piegfxHVSCheckListWord(readWord, context, words, index + word, control, capture)) {
				return capture->status;
			}
		}
		index += step;
	}
	return capture->status;
}

/* Usage: bound the reader and compare every record control, including inactive GEN6 records. */
static inline bool
piegfxHVSListMatches(PIEGfxHVSReadWord readWord, void *context, bool gen6, uint32_t version,
    const uint32_t *words, uint32_t count, bool ignoreAddresses, PIEGfxHVSListCapture *difference)
{
	PIEGfxHVSListCapture empty = { kHVSListCaptured, kHVSListCaptured, 0, 0, 0, 0, 0, 0 };
	*difference = empty;
	difference->count = count;
	if (count == 0 || (ignoreAddresses && gen6)) {
		return false;
	}
	difference->firstControl = words[0];
	for (uint32_t index = 0; index < count;) {
		uint32_t control = words[index];
		if (!piegfxHVSCheckListWord(readWord, context, words, index, control, difference)) {
			return false;
		}
		if ((control & kHVSListEnd) != 0) {
			return index + 1 == count;
		}
		uint32_t step;
		if (piegfxHVSRecordStep(control, gen6, count - index, &step) != kHVSListCaptured) {
			return false;
		}
		if (gen6 && (control & kHVSPlaneValid) == 0) {
			index += step;
			continue;
		}
		uint64_t contexts = 0;
		if (!piegfxHVSContextMask(words + index, step, gen6, version, &contexts)) {
			if (ignoreAddresses) {
				return false;
			}
			contexts = 0;
		}
		uint32_t pointer = UINT32_MAX, pointers = 0;
		if (ignoreAddresses) {
			PIEGfxHVSPlane plane;
			if (!piegfxHVSDecodeReference(words + index, step, gen6, version, &plane)) {
				return false;
			}
			pointer = plane.pointerIndex;
			pointers = plane.spanCount;
		}
		for (uint32_t word = 1; word < step; word++) {
			if (ignoreAddresses && word >= pointer && word - pointer < pointers) {
				continue;
			}
			if ((contexts & (1ULL << word)) == 0 &&
			    !piegfxHVSCheckListWord(readWord, context, words, index + word, control, difference)) {
				return false;
			}
		}
		index += step;
	}
	return false;
}

/* Usage: supply the common viewport bounded by every running output and the target buffer. */
static inline bool
piegfxHVSRecoveryPlane(uint32_t width, uint32_t height, uint32_t depth,
    uint64_t pitch, uint64_t length, uint64_t bus, uint32_t words[kHVS5RecoveryWords])
{
	if (width == 0 || width > kHVSPlaneSizeMask || height == 0 || height > kHVSPlaneSizeMask ||
	    (depth != 16 && depth != 32) || pitch == 0 || pitch > kHVS5PitchMask ||
	    pitch < (uint64_t)width * (depth / 8U) || length == 0 ||
	    height > length / pitch || bus > UINT32_MAX || length - 1 > UINT32_MAX - bus) {
		return false;
	}
	words[0] = kHVSPlaneValid | (8U << kHVSListStepShift) | kHVSPlaneUnity |
	    (kHVSPlaneConsoleOrder << kHVSPlaneOrderShift) | kHVS5RGBExpand | kHVS5AlphaExpand |
	    (depth == 16 ? kHVSPlaneRGB565 : kHVSPlaneRGB8888);
	words[1] = 0;
	words[2] = kHVS5FixedAlpha | kHVS5OpaqueAlpha;
	words[3] = width | (height << kHVSPlaneHeightShift);
	words[4] = 0;
	words[5] = (uint32_t)bus;
	words[6] = 0;
	words[7] = (uint32_t)pitch;
	words[8] = kHVSListEnd;
	return true;
}

/* Usage: preserve the live GEN6 plane's fetch storage while bounding its replacement. */
static inline bool
piegfxHVS6RecoveryPlane(const uint32_t *source, uint32_t count, uint32_t version,
    uint32_t width, uint32_t height, uint32_t depth, uint64_t pitch,
    uint64_t length, uint64_t bus, uint32_t words[kHVS5RecoveryWords])
{
    PIEGfxHVSPlane plane;
    uint64_t contexts;
    uint32_t revision = version & kHVS6VersionMask;
    if ((revision != kHVS6VersionC0 && revision != kHVS6VersionD0) ||
        !piegfxHVSDecodeReference(source, count, true, version, &plane) ||
        !piegfxHVSContextMask(source, count, true, version, &contexts) ||
        !width || !height || width > plane.width || height > plane.height ||
        (depth != 16 && depth != 32) ||
        (uint64_t)width * (depth / 8U) > (uint64_t)plane.width * (plane.format / 8U) ||
        !pitch || pitch > kHVS6PitchMask || pitch < (uint64_t)width * (depth / 8U) ||
        !length || height > length / pitch || bus >= (1ULL << 40) || length > (1ULL << 40) - bus) return false;
    words[0] = kHVSPlaneValid | (8U << kHVSListStepShift) | kHVSPlaneUnity |
        (kHVSPlaneConsoleOrder << kHVSPlaneOrderShift) |
        (revision == kHVS6VersionD0 ? kHVS6AlphaFixed : 0U) |
        (depth == 16 ? kHVSPlaneRGB565 : kHVSPlaneRGB8888);
    words[1] = 0;
    words[2] = (revision == kHVS6VersionC0 ? kHVS5FixedAlpha : 0U) | kHVS5OpaqueAlpha;
    words[3] = (width - 1U) | ((height - 1U) << kHVSPlaneHeightShift);
    words[4] = 0;
    words[5] = (source[plane.pointerIndex] & ~(uint32_t)(kHVSPlaneVFlip | kHVS6AddressHighMask)) | (uint32_t)(bus >> 32);
    words[6] = (uint32_t)bus;
    words[7] = (uint32_t)pitch;
    words[8] = kHVSListEnd;
    return true;
}

/* Usage: use disjoint channel slots with room for each complete replacement. */
static inline bool
piegfxHVSRecoverySlots(uint32_t first, uint32_t firstCount, uint32_t second,
    uint32_t secondCount, uint32_t capacity)
{
	if (firstCount < kHVS5RecoveryWords || secondCount < kHVS5RecoveryWords ||
	    first >= capacity || firstCount > capacity - first ||
	    second >= capacity || secondCount > capacity - second) {
		return false;
	}
	return first + firstCount <= second || second + secondCount <= first;
}

#endif
