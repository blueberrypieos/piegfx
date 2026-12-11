/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_BOOT_FRAMEBUFFER_H
#define PIE_BOOT_FRAMEBUFFER_H
#include <stdint.h>
#include "PIEGfx.h"

#define kPIEBootFramebufferClass "PIEBootFramebufferController"
#define kPIEBootFramebufferInterfaceVersion 1U
#define kPIEBootFramebufferCopy 1U
#define kPIEBootFramebufferPixelFormatXRGB8888 0x58523234U
#define kPIEBootFramebufferPixelFormatRGB565 0x52473136U
#define kPIEBootFramebufferMaxDimension 4096U
#define kPIEBootFramebufferMaxBytes (64ULL * 1024 * 1024)

enum {
    kPIEBootFramebufferGetInfo = 0,
    kPIEBootFramebufferSetGraphics = 1,
    kPIEBootFramebufferPresent = 2,
    kPIEBootFramebufferRefresh = 3,
    kPIEBootFramebufferCompleted = 1,
    kPIEBootFramebufferFailed = 2,
};

#define kPIEBootFramebufferStale 0xe3ff8001U

/* Usage: open kPIEGfxCopyClient as an administrator. The connection can stay
 * open across native display ownership. GetInfo queries the current binding.
 * Refresh drops an idle claim and queries the binding again. Both return Info.
 * SetGraphics takes generation and 0 or 1. Enabling claims that generation.
 * Disabling drains copying and releases the claim, allowing native ownership.
 * Present takes generation and the caller's IOSurface Mach send right.
 * Supply a linear, nonplanar XRGB8888 surface with the claimed dimensions.
 * Finish IOSurfaceUnlock before submitting. Present cleans and invalidates a
 * cached source before reading it. Write-combined and uncached sources need no
 * maintenance. Success finishes CPU writes and permits source reuse. It does
 * not establish hardware vblank.
 * ESTALE returns kPIEBootFramebufferStale. Refresh and explicitly enable the
 * new generation before retrying. A failed copy never silently changes it.
 * Map kPIEGfxEventQueue and register its notification port for completion
 * events. Each admitted Present reports its result, generation and sequence.
 * Drain the queue after notifications. One undelivered event is retained;
 * further Present calls return NoSpace until it can be queued. GetInfo retries
 * that delivery. Malformed, stale and unclaimed requests have no event.
 * No source is retained after Present returns, including errors. Close and
 * death drain synchronous work, revoke the queue and release only this claim.
 * Native restoration publishes a new binding only after kernel verification.
 * RK domain faults return NotReady. An admitted Present reports failure
 * without looking up or copying its source.
 * Held power references stay retained. Recovery requires system recovery.
 */
typedef struct {
    uint32_t version, size, width, height;
    uint32_t bytesPerRow, pixelFormat, capabilities, reserved;
    uint64_t generation;
} PIEBootFramebufferInfo;

typedef struct {
    uint32_t type, result;
    uint64_t generation, sequence, timestamp;
} PIEBootFramebufferEvent;

#ifdef __cplusplus
static_assert(sizeof(PIEBootFramebufferEvent) == 32, "copy event ABI");
static_assert(sizeof(PIEBootFramebufferInfo) == 40, "boot framebuffer ABI");
#else
_Static_assert(sizeof(PIEBootFramebufferEvent) == 32, "copy event ABI");
_Static_assert(sizeof(PIEBootFramebufferInfo) == 40, "boot framebuffer ABI");
#endif
#endif
