#include <PiPei.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>

EFI_STATUS
EFIAPI
PlatformPeim (
  VOID
  )
{
  // S-Boot already initialized clocks, DRAM, and DECON splash framebuffer
  return EFI_SUCCESS;
}
