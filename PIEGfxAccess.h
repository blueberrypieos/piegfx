/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_GFX_ACCESS_H
#define PIE_GFX_ACCESS_H
#include <stdint.h>
#include "include/PIEGfx.h"
#define PIEGFX_SKIP(index)
#define PIEGFX_METHODS(X) PIEGFX_METHOD_TABLE(X, PIEGFX_SKIP)
#define PIEGFX_METHOD_TABLE(X, UNUSED) \
    X(GetInfo, kPIEGfxRoleAll, 0, 0, 0, sizeof(PIEGfxInfo)) \
    X(GetRegion, kPIEGfxRoleAll, 1, 0, 0, sizeof(PIEGfxRegion)) \
    X(GetInterrupt, kPIEGfxRoleAll, 1, 0, 0, sizeof(PIEGfxInterrupt)) \
    X(GetBootMode, kPIEGfxRoleMetadata | kPIEGfxRoleDisplay, 0, 0, 0, sizeof(PIEGfxBootMode)) \
    X(ReadRegisters, kPIEGfxRoleHardware, 0, sizeof(PIEGfxReadRegistersRequest), 0, sizeof(PIEGfxRegisterValues)) \
    X(WriteRegisters, kPIEGfxRoleHardware, 0, sizeof(PIEGfxWriteRegistersRequest), 0, 0) \
    X(MaskedWriteRegisters, kPIEGfxRoleHardware, 0, sizeof(PIEGfxMaskedWriteRegistersRequest), 0, 0) \
    X(EnableInterrupt, kPIEGfxRoleHardware, 1, 0, 0, 0) \
    X(DisableInterrupt, kPIEGfxRoleHardware, 1, 0, 0, 0) \
    X(AckInterrupt, kPIEGfxRoleHardware, 1, 0, 0, 0) \
    X(AllocateBuffer, kPIEGfxRoleHardware, 0, sizeof(PIEGfxAllocateBufferRequest), 0, sizeof(PIEGfxMemoryInfo)) \
    X(FreeBuffer, kPIEGfxRoleHardware, 1, 0, 0, 0) \
    X(ImportSurface, kPIEGfxRoleHardware, 0, sizeof(PIEGfxImportSurfaceRequest), 0, sizeof(PIEGfxMemoryInfo)) \
    X(ReleaseSurface, kPIEGfxRoleHardware, 1, 0, 0, 0) \
    X(GetSegments, kPIEGfxRoleHardware, 0, sizeof(PIEGfxGetSegmentsRequest), 0, sizeof(PIEGfxSegments)) \
    X(SyncBuffer, kPIEGfxRoleHardware, 0, sizeof(PIEGfxSyncBufferRequest), 0, 0) \
    X(ReleaseMemoryBatch, kPIEGfxRoleHardware, 0, sizeof(PIEGfxReleaseMemoryBatchRequest), 0, sizeof(PIEGfxReleaseMemoryBatchResults)) \
    X(GPUPower, kPIEGfxRoleGPU, 2, 0, 0, 0) \
    X(GPUPowerState, kPIEGfxRoleMetadata | kPIEGfxRoleGPU, 1, 0, 1, 0) \
    X(ClockGet, kPIEGfxRoleAll, 1, 0, 0, sizeof(PIEGfxClockInfo)) \
    X(ClockSet, kPIEGfxRoleHardware, 2, 0, 0, 0) \
    X(ClockRange, kPIEGfxRoleAll, 1, 0, 0, sizeof(PIEGfxClockInfo)) \
    X(SetConsoleMode, kPIEGfxRoleDisplay, 0, sizeof(PIEGfxConsoleModeRequest), 0, sizeof(PIEGfxConsoleMode)) \
    X(SetGraphics, kPIEGfxRoleDisplay, 1, 0, 0, 0) \
    X(ConsoleShown, kPIEGfxRoleDisplay, 0, 0, 0, sizeof(PIEGfxConsoleSnapshotInfo)) \
    X(ConsoleHidden, kPIEGfxRoleDisplay, 0, 0, 0, 0) \
    X(NotifyDisplayDone, kPIEGfxRoleDisplay, 0, 0, 0, 0) \
    X(ReleaseDisplay, kPIEGfxRoleDisplay, 0, 0, 0, 0) \
    X(ClockSetState, kPIEGfxRoleHardware, 2, 0, 1, 0) \
    X(GetInfoExtended, kPIEGfxRoleAll, 0, 0, 0, sizeof(PIEGfxInfoExtended)) \
    X(NegotiateExtensions, kPIEGfxRoleAll, 1, 0, 1, 0) \
    X(DE33Submit, kPIEGfxRoleDisplay, 0, sizeof(PIEGfxDE33Plan), 0, sizeof(PIEGfxDE33State)) \
    X(DE33GetState, kPIEGfxRoleMetadata | kPIEGfxRoleDisplay, 0, 0, 0, sizeof(PIEGfxDE33State)) \
    X(ReleaseMaliMemoryBatch, kPIEGfxRoleGPU, 0, sizeof(PIEGfxReleaseMaliMemoryBatchRequest), 0, sizeof(PIEGfxReleaseMemoryBatchResults)) \
    X(GPUSuspendAck, kPIEGfxRoleGPU, 2, 0, 0, 0) \
    X(MemoryLimit, kPIEGfxRoleGPU, 1, 0, 3, 0) \
    UNUSED(36) UNUSED(37) UNUSED(38) UNUSED(39) UNUSED(40) \
    X(OVLSubmit, kPIEGfxRoleDisplay, 0, sizeof(PIEGfxOVLPlan), 0, sizeof(PIEGfxOVLState)) \
    X(OVLGetState, kPIEGfxRoleMetadata | kPIEGfxRoleDisplay, 0, 0, 0, sizeof(PIEGfxOVLState)) \
    X(AdrenoZap, kPIEGfxRoleGPU, 2, 0, 0, 0) \
    X(AdrenoTable, kPIEGfxRoleGPU, 2, 0, 0, 0) \
    X(AdrenoFlush, kPIEGfxRoleGPU, 1, 0, 0, 0) \
    X(AdrenoGetState, kPIEGfxRoleGPU, 0, 0, 0, sizeof(PIEGfxAdrenoState))
static inline uint32_t piegfx_selector_roles(uint32_t selector)
{
    switch (selector) {
#define PIEGFX_ROLE_CASE(name, roles, si, in, so, out) case kPIEGfx##name: return roles;
    PIEGFX_METHODS(PIEGFX_ROLE_CASE)
#undef PIEGFX_ROLE_CASE
    default: return 0;
    }
}
static inline const char *piegfx_selector_name(uint32_t selector)
{
    switch (selector) {
#define PIEGFX_NAME_CASE(name, roles, si, in, so, out) case kPIEGfx##name: return #name;
    PIEGFX_METHODS(PIEGFX_NAME_CASE)
#undef PIEGFX_NAME_CASE
    case kPIEGfxMethodCount: return "Mapping";
    case kPIEGfxMethodCount + 1: return "MaliFaultDrain";
    case kPIEGfxMethodCount + 2: return "RetainedRetry";
    case kPIEGfxMethodCount + 3: return "GPUSuspend";
    default: return "Unknown";
    }
}
enum {
    kPIEGfxDisplayEngines = (1U << kPIEGfxTargetHVS) | (1U << kPIEGfxTargetVOP2) |
        (1U << kPIEGfxTargetDE33) | (1U << kPIEGfxTargetOVL)
};
static inline int piegfx_target_valid(uint32_t soc, uint32_t target)
{
    return target < kPIEGfxTargetLimit &&
        (target != kPIEGfxTargetOVL || soc == kPIEGfxSoCMT8189) &&
        (target != kPIEGfxTargetAdreno || soc == kPIEGfxSoCSM8250);
}
static inline int piegfx_display_target(uint32_t target)
{
    return target == kPIEGfxTargetHVS || target == kPIEGfxTargetVOP2 ||
        target == kPIEGfxTargetDE33 || target == kPIEGfxTargetOVL;
}
static inline int piegfx_display_wait(uint32_t selector)
{
    switch (selector) {
    case kPIEGfxConsoleShown:
        return 1;
    default: return 0;
    }
}


static inline uint64_t piegfx_mali_dma_mask(uint32_t soc)
{
    return soc == kPIEGfxSoCMT8189 ? (1ULL << 36) - 1 : UINT32_MAX;
}

static inline uint32_t piegfx_allocation_cache(uint32_t flags)
{
    if (flags & ~(kPIEGfxBufferContiguous | kPIEGfxBufferWriteCombined | kPIEGfxBufferCached)) return 0;
    uint32_t cache = flags & (kPIEGfxBufferWriteCombined | kPIEGfxBufferCached);
    return cache == kPIEGfxBufferWriteCombined ? (uint32_t)kPIEGfxCacheWriteCombined :
        cache == kPIEGfxBufferCached ? (uint32_t)kPIEGfxCacheCached : 0U;
}
#endif
