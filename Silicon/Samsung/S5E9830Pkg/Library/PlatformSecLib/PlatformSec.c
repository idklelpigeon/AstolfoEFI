/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/IoLib.h>
#include <Library/PlatformSecLib.h>
#include <Library/MemoryMapHelperLib.h>

#include "PlatformRegisters.h"

VOID
EnableFrameBufferWrites ()
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR DeconRegion;
  EFI_MEMORY_REGION_DESCRIPTOR DmaRegion;
  EFI_MEMORY_REGION_DESCRIPTOR SysMmuRegion;
  EFI_MEMORY_REGION_DESCRIPTOR DisplayRegion;

  Status = LocateMemoryRegionByName ("Decon", &DeconRegion);
  if (EFI_ERROR (Status)) {
    return;
  }

  // Bypass DPU SysMMU-v8 (0x19D00000 & 0x19D10000) so DMA reads physical RAM directly
  Status = LocateMemoryRegionByName ("DPU SysMMU", &SysMmuRegion);
  if (!EFI_ERROR (Status)) {
    MmioAnd32 (SysMmuRegion.Address + SYSMMU_MMU_CTRL, ~0x1U);
    MmioAnd32 (SysMmuRegion.Address + SYSMMU_DPU1_OFFSET + SYSMMU_MMU_CTRL, ~0x1U);
  }

  // Point DPU_DMA Channel 1 (0x19CD1040) to physical Display Reserved buffer (0xF1000000)
  Status = LocateMemoryRegionByName ("DPU DMA1", &DmaRegion);
  if (!EFI_ERROR (Status) && !EFI_ERROR (LocateMemoryRegionByName ("Display Reserved", &DisplayRegion))) {
    MmioWrite32 (DmaRegion.Address + IDMA_BASE_ADDR_Y0, (UINT32)DisplayRegion.Address);
  }

  // Enable continuous HW TE command-mode frame updates (trig_mode = 0)
  MmioWrite32 (DeconRegion.Address + HW_SW_TRIG_CONTROL, 0x11);

  // Latch global shadow registers across DECON and DPU_DMA
  MmioOr32 (DeconRegion.Address + SHADOW_REG_UPDATE_REQ, 0x80000000);
}

VOID
PlatformInitialize ()
{
  EnableFrameBufferWrites ();
}
