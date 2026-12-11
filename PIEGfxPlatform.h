/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_GFX_PLATFORM_H
#define PIE_GFX_PLATFORM_H
#include <pie/rockchip.h>

static inline IOReturn
piegfxGraphicsState(unsigned domain, pie_rk_power_domain_info_t *output, bool *faulted = nullptr)
{
	*output = {};
	if (faulted != nullptr) {
		*faulted = false;
	}
	pie_rk_graphics_suspend_info_t suspend = {};
	suspend.version = PIE_RK_GRAPHICS_VERSION;
	suspend.size = sizeof(suspend);
	IOReturn result = pie_rk_graphics_suspend_query(&suspend);
	if (result != kIOReturnSuccess) {
		return result;
	}
	uint32_t fault = domain == PIE_RK_PD_GPU ? PIE_RK_SUSPEND_GPU_FAULTED : PIE_RK_SUSPEND_VO_FAULTED;
	if (suspend.version != PIE_RK_GRAPHICS_VERSION || suspend.size != sizeof(suspend) || suspend.reserved != 0) {
		return kIOReturnNotReady;
	}
	if ((suspend.flags & fault) != 0) {
		if (faulted != nullptr) {
			*faulted = true;
		}
		return kIOReturnNotReady;
	}
	pie_rk_power_domain_info_t info = {};
	info.version = PIE_RK_GRAPHICS_VERSION;
	info.size = sizeof(info);
	result = pie_rk_power_domain_state(domain, &info);
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (info.version != PIE_RK_GRAPHICS_VERSION || info.size != sizeof(info) || info.domain != domain ||
	    info.state > PIE_RK_POWER_UNKNOWN || info.reserved != 0) {
		return kIOReturnNotReady;
	}
	if ((info.flags & PIE_RK_POWER_FAULTED) != 0) {
		if (faulted != nullptr) {
			*faulted = true;
		}
		return kIOReturnNotReady;
	}
	*output = info;
	return kIOReturnSuccess;
}

static inline bool
piegfxVOPowerReady(void)
{
	pie_rk_power_domain_info_t info = {};
	return piegfxGraphicsState(PIE_RK_PD_VO, &info) == kIOReturnSuccess &&
	    info.state == PIE_RK_POWER_ON && info.references != 0;
}

static inline IOReturn
piegfxVOPowerOn(IOService *client, bool *held, bool optional)
{
	pie_rk_power_domain_info_t info = {};
	IOReturn result = piegfxGraphicsState(PIE_RK_PD_VO, &info);
	if (optional && !*held && result == kIOReturnNoDevice) {
		return kIOReturnSuccess;
	}
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (info.state >= PIE_RK_POWER_UNKNOWN) {
		return kIOReturnNotReady;
	}
	if (*held) {
		return info.state == PIE_RK_POWER_ON && info.references != 0 ? kIOReturnSuccess : kIOReturnNotReady;
	}
	result = pie_rk_power_domain_on(PIE_RK_PD_VO, client);
	if (result == kIOReturnSuccess) {
		*held = true;
	}
	return result;
}

static inline IOReturn
piegfxVOPowerOff(IOService *client, bool *held)
{
	if (!*held) {
		return kIOReturnSuccess;
	}
	pie_rk_power_domain_info_t info = {};
	IOReturn result = piegfxGraphicsState(PIE_RK_PD_VO, &info);
	if (result != kIOReturnSuccess) {
		return result;
	}
	if (info.state != PIE_RK_POWER_ON || info.references == 0) {
		return kIOReturnNotReady;
	}
	result = pie_rk_power_domain_off(PIE_RK_PD_VO, client, PIE_RK_POWER_QUIESCED);
	if (result == kIOReturnSuccess) {
		*held = false;
	}
	return result;
}
#endif
