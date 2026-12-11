/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef _PIEGFX_V3D_H_
#define _PIEGFX_V3D_H_

#include <stdbool.h>
#include <stdint.h>

enum {
	kPIEGfxFirmwareGetClockState = 0x00030001,
	kPIEGfxFirmwareGetClockRate = 0x00030002,
	kPIEGfxFirmwareGetMaxClockRate = 0x00030004,
	kPIEGfxFirmwareSetClockState = 0x00038001,
	kPIEGfxFirmwareSetClockRate = 0x00038002,
	kPIEGfxFirmwareNotifyDisplayDone = 0x00030066,
};

enum {
	kV3DPMPassword = 0x5a000000U,
	kV3DPMValueMask = 0x00ffffffU,
	kV3DPMGRAFX = 0x10c,
	kV3DPMReset2712 = 0x304,
	kV3DPMPowerUp = 1U << 0,
	kV3DPMFunctional = 1U << 5,
	kV3DPMResetReleased = 1U << 6,
	kV3DASBSlave = 0x08,
	kV3DASBMaster = 0x0c,
	kV3DASBStop = 1U << 0,
	kV3DASBStopped = 1U << 1,
	kV3DSMSREE = 0x000,
	kV3DSMSTEE = 0x400,
	kV3DSMSPowerOff = 1U << 30,
	kV3DSMSPowerOn = 1U << 29,
	kV3DSMSStateMask = 0xf,
	kV3DSMSIdle = 0,
	kV3DSMSReset = 4,
	kV3DSMSOff = 0xd,
	kV3D4GMPStatus = 0x800,
	kV3D4GMPConfig = 0x804,
	kV3D7GMPStatus = 0x600,
	kV3D7GMPConfig = 0x604,
	kV3D7GMPStop = 1U << 1,
	kV3D7GMPPending = (0x7fU << 24) | (0x7fU << 16) | (1U << 5) | (1U << 4) | (1U << 3),
	kV3DGMPReleasePolls = 1000,
	kV3DHubInterruptStatus = 0x50,
	kV3D7HubFaults = (1U << 6) | (1U << 5) | (1U << 4) | (1U << 3),
	kV3DMMUControl = 0x1200,
	kV3DMMUEnabled = 1U << 0,
	kV3DMMUCacheControl = 0x1000,
	kV3DMMUCacheFlushing = 1U << 2,
	kV3DMMUTLBClearing = 1U << 7,
	kV3DMMUTableBytes = 4U << 20,
	kV3DMMUPageTable = 0x1204,
	kV3DMMUViolationID = 0x122c,
	kV3DMMUScratch = 0x1230,
	kV3DMMUViolationAddress = 0x1234,
	kV3DMMUDebug = 0x1238,
	kV3DMMUPAWidthShift = 8,
	kV3DMMUPAWidthMask = 15U << kV3DMMUPAWidthShift,
	kV3DMMUMinPAWidth = 30,
	kV3DMMUMaxPTEWidth = 36,
	kV3DMMUScratchEnabled = 1U << 31,
	kV3DMMUPageMask = 4095,
	kV3DMMUPFNMask = 0xffffff,
};

static inline bool
piegfxV3DDMASegment(uint64_t bus, uint64_t length, uint64_t mask)
{
	return length != 0 && ((bus | length) & kV3DMMUPageMask) == 0 &&
	    bus < (1ULL << kV3DMMUMaxPTEWidth) && length <= (1ULL << kV3DMMUMaxPTEWidth) - bus &&
	    bus <= mask && length - 1 <= mask - bus;
}

static inline uint32_t
piegfxV3DPAWidth(uint32_t debug)
{
	return debug == 0 || debug == UINT32_MAX ? 0 :
	    kV3DMMUMinPAWidth + ((debug & kV3DMMUPAWidthMask) >> kV3DMMUPAWidthShift);
}

static inline uint64_t
piegfxV3DDMAMask(uint32_t bits)
{
	if (bits < kV3DMMUMinPAWidth) {
		bits = kV3DMMUMinPAWidth;
	} else if (bits > kV3DMMUMaxPTEWidth) {
		bits = kV3DMMUMaxPTEWidth;
	}
	return (1ULL << bits) - 1;
}

static inline uint64_t
piegfxV3DReachSpan(uint64_t bus, uint64_t length, uint64_t mask)
{
	if (length == 0 || bus > mask) {
		return 0;
	}
	return length - 1 > mask - bus ? mask - bus + 1 : length;
}

static inline bool
piegfxV3DMMUAddress(uint32_t offset, uint32_t value, uint64_t mask)
{
	if (offset == kV3DMMUPageTable) {
		return value == 0 || ((value & ~(uint32_t)kV3DMMUPFNMask) == 0 &&
		    piegfxV3DDMASegment((uint64_t)value << 12, 4096, mask));
	}
	if (offset == kV3DMMUScratch) {
		return value == 0 || ((value & ~(uint32_t)(kV3DMMUPFNMask | kV3DMMUScratchEnabled)) == 0 &&
		    (value & kV3DMMUPFNMask) != 0 &&
		    piegfxV3DDMASegment((uint64_t)(value & kV3DMMUPFNMask) << 12, 4096, mask));
	}
	return true;
}

static inline bool
piegfxV3D4Isolated(uint32_t reset, uint32_t master, uint32_t slave)
{
	uint32_t stopped = kV3DASBStop | kV3DASBStopped;
	return reset != UINT32_MAX && master != UINT32_MAX && slave != UINT32_MAX &&
	    (reset & kV3DPMResetReleased) == 0 &&
	    (master & stopped) == stopped && (slave & stopped) == stopped;
}

static inline bool
piegfxV3D7Accessible(uint32_t power, uint32_t reset)
{
	uint32_t ready = kV3DPMPowerUp | kV3DPMFunctional;
	return power != UINT32_MAX && reset != UINT32_MAX &&
	    (power & ready) == ready && (reset & kV3DPMResetReleased) != 0;
}

static inline bool
piegfxV3D7AXIIdle(uint32_t config, uint32_t status)
{
	return config != UINT32_MAX && status != UINT32_MAX && (config & kV3D7GMPStop) != 0 &&
	    (status & kV3D7GMPPending) == 0;
}

static inline bool
piegfxV3DSMSAt(uint32_t control, uint32_t state)
{
	return control != UINT32_MAX && (control & kV3DSMSStateMask) == state;
}

static inline bool
piegfxV3DSMSReady(uint32_t tee, uint32_t ree)
{
	return piegfxV3DSMSAt(tee, kV3DSMSIdle) && piegfxV3DSMSAt(ree, kV3DSMSIdle);
}

#endif
