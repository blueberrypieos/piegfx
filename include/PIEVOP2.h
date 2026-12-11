/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_VOP2_H
#define PIE_VOP2_H
#include <stdint.h>
#define PIE_VOP2_CFG_DONE 0x0000U
#define PIE_VOP2_AUTO_GATING 0x0008U
#define PIE_VOP2_OTP 0x0050U
#define PIE_VOP2_STATUS1 0x0064U
#define PIE_VOP2_INTR_EN1 0x00b0U
#define PIE_VOP2_INTR_CLR1 0x00b4U
#define PIE_VOP2_INTR_STATUS1 0x00b8U
#define PIE_VOP2_INTR_RAW1 0x00bcU
#define PIE_VOP2_FS 1U
#define PIE_VOP2_OVL_CTRL 0x0600U
#define PIE_VOP2_LAYER_SEL 0x0604U
#define PIE_VOP2_PORT_SEL 0x0608U
#define PIE_VOP2_MIX0 0x0650U
#define PIE_VOP2_BG1 0x06e4U
#define PIE_VOP2_SMART_DELAY 0x06f8U
#define PIE_VOP2_VP1 0x0d00U
#define PIE_VOP2_ESMART0 0x1800U
#define PIE_VOP2_SMART0 0x1c00U
#define PIE_VOP2_REGION(r) (0x10U + 0x30U * (r))
#define PIE_VOP2_DONE ((1U << 15) | (1U << 12) | (1U << 10) | (1U << 4) | (1U << 1))

#define PIE_VOP2_VP(vp) (0x0c00U + (vp) * 0x100U)
#define PIE_VOP2_INTR_EN(vp) (0x00a0U + (vp) * 0x10U)
#define PIE_VOP2_INTR_CLR(vp) (0x00a4U + (vp) * 0x10U)
#define PIE_VOP2_INTR_STATUS(vp) (0x00a8U + (vp) * 0x10U)
#define PIE_VOP2_INTR_RAW(vp) (0x00acU + (vp) * 0x10U)
#define PIE_VOP2_CLUSTER0 0x1000U
#define PIE_VOP2_CLUSTER1 0x1200U
#define PIE_VOP2_ESMART1 0x1a00U
#define PIE_VOP2_SMART1 0x1e00U
#endif
