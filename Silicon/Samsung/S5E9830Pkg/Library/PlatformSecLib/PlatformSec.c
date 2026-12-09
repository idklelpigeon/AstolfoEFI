#include <Library/IoLib.h>
#include <Library/PlatformSecLib.h>
#include <Library/MemoryMapHelperLib.h>

#include "PlatformRegisters.h"

VOID
EnableFrameBufferWrites ()
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR DeconRegion;

  Status = LocateMemoryRegionByName ("Decon", &DeconRegion);
  if (EFI_ERROR (Status)) {
    return;
  }

  // Unmask DECON0 HW TE trigger (clear bit 4 of TRIG_CON: 0x3071 -> 0x3061)
  MmioAnd32 (DeconRegion.Address + TRIG_CON, ~HW_TRIG_MASK_DECON);
}

VOID
PlatformInitialize ()
{
  EnableFrameBufferWrites ();
}
