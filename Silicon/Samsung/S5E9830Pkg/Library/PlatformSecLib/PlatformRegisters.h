/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef _PLATFORM_REGISTERS_H_
#define _PLATFORM_REGISTERS_H_

// Exynos 2100 (S5E9840) DECON0 (0x19F00000) Registers
#define HW_SW_TRIG_CONTROL     0x30
#define SHADOW_REG_UPDATE_REQ  0x50

// Exynos 2100 DPU_DMA Channel 1 (0x19CD1000) Registers
#define IDMA_BASE_ADDR_Y0      0x40
#define IDMA_SHD_BASE_ADDR_Y0  0x440

// Exynos 2100 SysMMU-v8 (0x19D00000 / 0x19D10000) Registers
#define SYSMMU_MMU_CTRL        0x00
#define SYSMMU_DPU1_OFFSET     0x10000

#endif /* _PLATFORM_REGISTERS_H_ */
