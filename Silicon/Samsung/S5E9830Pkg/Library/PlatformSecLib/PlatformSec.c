/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/IoLib.h>
#include <Library/PlatformSecLib.h>
#include <Library/MemoryMapHelperLib.h>

#include "PlatformRegisters.h"

STATIC
VOID
PmsgAppend (
  IN CONST CHAR8 *Str)
{
  volatile UINT32 *Hdr  = (volatile UINT32 *)(UINTN)0x8F020000;
  volatile UINT8  *Data = (volatile UINT8 *)(UINTN)0x8F02000C;

  if (Hdr[0] != 0x43474244) {
    Hdr[0] = 0x43474244;
    Hdr[1] = 0;
    Hdr[2] = 0;
  }

  UINT32 Size = Hdr[2];
  while (*Str != '\0' && Size < 0x1FFF0) {
    Data[Size++] = (UINT8)(*Str++);
  }
  Hdr[2] = Size;
}

VOID
EnableFrameBufferWrites ()
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR DeconRegion;

  PmsgAppend ("SEC_INIT\n");

  // Locate "Decon" Memory Region (0x19F00000 on Exynos 2100)
  Status = LocateMemoryRegionByName ("Decon", &DeconRegion);
  if (EFI_ERROR (Status)) {
    PmsgAppend ("NO_DECON\n");
    return;
  }

  // Trigger continuous MIPI DSI command-mode frame updates
  MmioWrite32 (DeconRegion.Address + HW_SW_TRIG_CONTROL, 0x1281);
  PmsgAppend ("DECON_OK\n");
}

VOID
PlatformInitialize ()
{
  EnableFrameBufferWrites ();
}
