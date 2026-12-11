/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_BOOT_FRAMEBUFFER_HELPERS_H
#define PIE_BOOT_FRAMEBUFFER_HELPERS_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/errno.h>
#include "include/PIEBootFramebuffer.h"

static inline int pieboot_geometry(uint64_t width, uint64_t height, uint64_t pitch,
    uint64_t depth, uint64_t *length)
{
    if (!length || !width || width > kPIEBootFramebufferMaxDimension || !height ||
        height > kPIEBootFramebufferMaxDimension || (depth != 16 && depth != 32) ||
        pitch < width * (depth / 8) || pitch > kPIEBootFramebufferMaxBytes / height) return 0;
    *length = pitch * height;
    return 1;
}

enum {
    kPIEBootSourceWriteThrough = 2,
    kPIEBootSourceCopyback = 3,
    kPIEBootSourceCopybackInner = 5,
    kPIEBootSourceModeCount = 6,
};

static inline int pieboot_source_cached(uint32_t mode)
{
    return mode == kPIEBootSourceWriteThrough || mode == kPIEBootSourceCopyback ||
        mode == kPIEBootSourceCopybackInner;
}

#ifdef __cplusplus
template <class Surface, class Clean, class Copy>
static inline int pieboot_present_surface(Surface *surface, const PIEBootFramebufferInfo& info, Clean clean, Copy copy)
{
    if (!surface) return EINVAL;
    uint64_t length = 0;
    uint32_t pitch = surface->getPlaneBytesPerRow(0);
    bool valid = surface->getWidth() == info.width && surface->getHeight() == info.height &&
        surface->getPixelFormat() == kPIEBootFramebufferPixelFormatXRGB8888 && !surface->getPlaneCount() &&
        !surface->getModifier() && !surface->getPlaneOffset(0) && surface->getPlaneBytesPerElement(0) == 4 &&
        surface->getCacheMode() < kPIEBootSourceModeCount &&
        surface->getAllocSize() <= kPIEBootFramebufferMaxBytes &&
        pieboot_geometry(surface->getWidth(), surface->getHeight(), pitch, 32, &length) &&
        length <= surface->getAllocSize();
    if (!valid) return EINVAL;
    surface->incrementUseCount();
    const void *source = surface->getKernelAddress();
    int result = source ? 0 : ENOMEM;
    if (!result && pieboot_source_cached(surface->getCacheMode())) result = clean(surface, length);
    if (!result) result = copy(source, info.width, info.height, pitch, (size_t)length);
    surface->decrementUseCount();
    return result;
}
#endif
#endif
