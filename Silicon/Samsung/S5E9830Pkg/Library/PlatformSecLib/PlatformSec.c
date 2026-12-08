/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/CacheMaintenanceLib.h>
#include <Library/PlatformSecLib.h>

VOID
PlatformInitialize ()
{
  // Checkpoint 2: Paint 40-row Green bar below Red bar at physical 0xF102A300
  UINT32 *Fb = (UINT32 *)(UINTN)(0xF1000000 + 0x2A300);
  for (UINTN i = 0; i < (1080 * 40); i++) {
    Fb[i] = 0xFF00FF00;
  }

  WriteBackDataCacheRange ((VOID *)(UINTN)0xF1000000, 0x54600);
}
