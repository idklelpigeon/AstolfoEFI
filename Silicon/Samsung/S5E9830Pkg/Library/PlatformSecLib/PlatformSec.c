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

  // Locate "Decon" Memory Region (0x19F00000 on Exynos 2100)
  Status = LocateMemoryRegionByName ("Decon", &DeconRegion);
  if (EFI_ERROR (Status)) {
    return;
  }

  // Enable continuous command-mode frame updates (Exynos 2100 decon_reg_set_trigger)
  MmioWrite32 (DeconRegion.Address + HW_SW_TRIG_CONTROL, 0x102);

  // Latch global shadow registers (Exynos 2100 decon_reg_update_req_global)
  MmioOr32 (DeconRegion.Address + SHADOW_REG_UPDATE_REQ, 0x80000000);
}

VOID
PlatformInitialize ()
{
  EnableFrameBufferWrites ();
}
