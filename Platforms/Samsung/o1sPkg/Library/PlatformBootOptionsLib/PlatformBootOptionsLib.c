#include <Uefi.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PlatformBootOptionsLib.h>

STATIC EFI_GUID mAstolfoBootMgrFileGuid = {
  0x9D2F4C10, 0x8A3B, 0x4E71, { 0xB5, 0x12, 0x6C, 0x9E, 0x1A, 0x4D, 0x8F, 0x21 }
};

STATIC EFI_GUID mLinuxLoaderFileGuid = {
  0x8B4E9A12, 0x3C7D, 0x4F61, { 0x9E, 0x20, 0x5A, 0x1D, 0x8C, 0x4B, 0x7E, 0x90 }
};

VOID
GetPlatformBootOptions (
  OUT EFI_PLATFORM_BOOT_OPTION  **BootOption,
  OUT UINT8                     *BootOptionCount
  )
{
  EFI_PLATFORM_BOOT_OPTION *Options = AllocateZeroPool (sizeof (EFI_PLATFORM_BOOT_OPTION) * 2);
  if (Options == NULL) {
    *BootOption      = NULL;
    *BootOptionCount = 0;
    return;
  }

  Options[0].AppName       = L"Astolfo Boot Manager";
  Options[0].AppGuid       = &mAstolfoBootMgrFileGuid;
  Options[0].LoadAttribute = LOAD_OPTION_ACTIVE;

  Options[1].AppName       = L"Boot Linux / Android";
  Options[1].AppGuid       = &mLinuxLoaderFileGuid;
  Options[1].LoadAttribute = LOAD_OPTION_ACTIVE;

  *BootOption      = Options;
  *BootOptionCount = 2;
}
