/**
  Copyright (C) DuoWoA authors. All rights reserved.
  Copyright (C) Microsoft Corporation. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Library/AcpiTableUpdateLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/SecureBootHandlerLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/BootGraphicsLib.h>
#include <Library/BootGraphics.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>

#include <Protocol/FirmwareVolume2.h>
#include <Protocol/EFIUsbMsd.h>

#include <Configuration/BootDevices.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC UINTN XPos = 0;
STATIC UINTN YPos = 0;

STATIC EFI_GUID mPlatformBootManagerProtocolGuid = {
  0xaa17add4, 0x756c, 0x460d, { 0x94, 0xb8, 0x43, 0x88, 0xd7, 0xfb, 0x3e, 0x24 }
};

//
// BDS Combo Message
//
STATIC CONST CHAR8 *ComboMessage = "[Volume Up] Boot Manager";

STATIC
BOOLEAN
IsMassStorageBootOption (
  IN CONST EFI_BOOT_MANAGER_LOAD_OPTION *BootOption
  )
{
  return (
    (BootOption != NULL) &&
    (BootOption->Description != NULL) &&
    (StrCmp (BootOption->Description, L"Mass Storage Mode") == 0)
    );
}

STATIC
VOID
StallBeforeMassStorageBootOption (
  VOID
  )
{
  EFI_BOOT_MANAGER_LOAD_OPTION *BootOptions;
  UINTN                        BootOptionCount;
  UINTN                        Index;

  BootOptionCount = 0;
  BootOptions = EfiBootManagerGetLoadOptions (&BootOptionCount, LoadOptionTypeBoot);
  if (BootOptions != NULL) {
    // Match BDS ordering: the first active option in the Boot category is attempted first.
    for (Index = 0; Index < BootOptionCount; Index++) {
      if ((BootOptions[Index].Attributes & LOAD_OPTION_ACTIVE) == 0) {
        continue;
      }

      if ((BootOptions[Index].Attributes & LOAD_OPTION_CATEGORY) != LOAD_OPTION_CATEGORY_BOOT) {
        continue;
      }

      if (IsMassStorageBootOption (&BootOptions[Index])) {
        DEBUG ((EFI_D_ERROR, "[o1s] Mass Storage Mode is next in BootOrder; pausing 5 minutes before launch.\n"));
        gBS->Stall (300000000ULL);
      } else {
        DEBUG ((EFI_D_ERROR, "[o1s] First active BootOrder entry is not Mass Storage Mode; skipping pre-boot delay.\n"));
      }

      break;
    }
  }

  EfiBootManagerFreeLoadOptions (BootOptions, BootOptionCount);
}

STATIC
VOID
RegisterFvShellBootOption (
  VOID
  )
{
  EFI_STATUS                        Status;
  EFI_BOOT_MANAGER_LOAD_OPTION      NewOption;
  EFI_BOOT_MANAGER_LOAD_OPTION      *BootOptions;
  UINTN                             BootOptionCount;
  EFI_HANDLE                        *HandleBuffer;
  UINTN                             HandleCount;
  UINTN                             Index;
  EFI_FIRMWARE_VOLUME2_PROTOCOL     *Fv;
  EFI_FV_FILETYPE                   FileType;
  EFI_FV_FILE_ATTRIBUTES            Attributes;
  UINT32                            AuthenticationStatus;
  UINTN                             FileSize;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH FileNode;
  EFI_DEVICE_PATH_PROTOCOL          *DevicePath;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiFirmwareVolume2ProtocolGuid,
                  NULL,
                  &HandleCount,
                  &HandleBuffer
                  );
  if (EFI_ERROR (Status)) {
    return;
  }

  for (Index = 0; Index < HandleCount; Index++) {
    Status = gBS->HandleProtocol (
                    HandleBuffer[Index],
                    &gEfiFirmwareVolume2ProtocolGuid,
                    (VOID **)&Fv
                    );
    if (EFI_ERROR (Status)) {
      continue;
    }

    FileSize = 0;
    Status = Fv->ReadFile (
                   Fv,
                   &gUefiShellFileGuid,
                   NULL,
                   &FileSize,
                   &FileType,
                   &Attributes,
                   &AuthenticationStatus
                   );
    if (!EFI_ERROR (Status)) {
      EfiInitializeFwVolDevicepathNode (&FileNode, &gUefiShellFileGuid);
      DevicePath = AppendDevicePathNode (
                     DevicePathFromHandle (HandleBuffer[Index]),
                     (EFI_DEVICE_PATH_PROTOCOL *)&FileNode
                     );
      if (DevicePath != NULL) {
        Status = EfiBootManagerInitializeLoadOption (
                   &NewOption,
                   LoadOptionNumberUnassigned,
                   LoadOptionTypeBoot,
                   LOAD_OPTION_ACTIVE,
                   L"UEFI Shell",
                   DevicePath,
                   NULL,
                   0
                   );
        if (!EFI_ERROR (Status)) {
          BootOptions = EfiBootManagerGetLoadOptions (&BootOptionCount, LoadOptionTypeBoot);
          if (EfiBootManagerFindLoadOption (&NewOption, BootOptions, BootOptionCount) == -1) {
            EfiBootManagerAddLoadOptionVariable (&NewOption, (UINTN)-1);
          }
          EfiBootManagerFreeLoadOptions (BootOptions, BootOptionCount);
          EfiBootManagerFreeLoadOption (&NewOption);
        }
        FreePool (DevicePath);
      }
      break;
    }
  }

  FreePool (HandleBuffer);
}

VOID
EFIAPI
PlatformBootManagerBeforeConsole ()
{
  EFI_STATUS  Status;
  VOID        *Interface;

  // Ensure PlatformBootManagerProtocol is published for UEFI applications (e.g. Shell)
  Status = gBS->LocateProtocol (&mPlatformBootManagerProtocolGuid, NULL, &Interface);
  if (EFI_ERROR (Status)) {
    gBS->InstallProtocolInterface (
           &gImageHandle,
           &mPlatformBootManagerProtocolGuid,
           EFI_NATIVE_INTERFACE,
           NULL
           );
  }

  // Signal End Of DXE
  EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);

  // Dispatch Deferred Images
  EfiBootManagerDispatchDeferredImages ();

  // Register Boot Options
  MsBootOptionsLibRegisterDefaultBootOptions ();

  // Register Console Variables
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath,  NULL);
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&UsbKeyboardDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ConOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ErrOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);

  // Execute Secondary Before Console
  DeviceBootManagerBeforeConsole (NULL, NULL);

  // Initialise USB controller
  EfiEventGroupSignal (&gUsbControllerInitGuid);

  // Bind all available controllers (including keypad input) before the boot countdown.
  EfiBootManagerConnectAll ();
}

VOID
PostGopSetup (OUT EFI_GRAPHICS_OUTPUT_PROTOCOL **GopProtocol)
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *LocalGopProtocol;

  // Verify Parameters
  if (GopProtocol == NULL) {
    return;
  }

  // Locate GOP Protocol
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID *)&LocalGopProtocol);
  if (EFI_ERROR (Status) && Status != EFI_UNSUPPORTED) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return;
  }

  // Check Status
  if (Status == EFI_UNSUPPORTED) {
    // Locate GOP Protocol
    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID *)&LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol! Status = %r\n", __FUNCTION__, Status));
      return;
    }

    // Install GOP Protocol
    Status = gBS->InstallProtocolInterface (&gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, EFI_NATIVE_INTERFACE, LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "Failed to Install GOP Protocol onto \"ConsoleOutHandle\"! Status = %r\n", Status));
    }
  }

  // Pass GOP Protocol
  *GopProtocol = LocalGopProtocol;
}

VOID
EFIAPI
PlatformBootManagerAfterConsole ()
{
  EFI_STATUS                    Status          = EFI_SUCCESS;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *GopProtocol     = NULL;
  VOID                         *UsbMsdInterface = NULL;

  // Connect all controllers before probing USB function/MSD drivers or attempting boot options.
  EfiBootManagerConnectAll ();

  Status = gBS->LocateProtocol (&gEfiUsbMsdProtocolGuid, NULL, &UsbMsdInterface);
  DEBUG ((
    EFI_D_ERROR,
    "[o1s] USB MSD protocol: %a (LocateProtocol status: %r)\n",
    EFI_ERROR (Status) ? "NOT FOUND" : "FOUND",
    Status
    ));
  DEBUG ((
    EFI_D_ERROR,
    "[o1s] Live GPA0_DAT MMIO [0x15850004]: 0x%08x\n",
    MmioRead32 (0x15850004)
    ));

  // Keep the USB/GPIO diagnostics visible before the boot countdown and boot-option launch.
  DEBUG ((EFI_D_ERROR, "[o1s] Holding on USB/GPIO diagnostics for 5 minutes.\n"));
  gBS->Stall (300000000ULL);

  // Post Setup GOP
  PostGopSetup (&GopProtocol);

  // Display Boot Logo
  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display Boot Logo! Status = %r\n", __FUNCTION__, Status));
  }

  // Register UEFI Shell Boot Option
  RegisterFvShellBootOption ();

  // Register Key Callback
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
  if (!EFI_ERROR (Status) && GopProtocol != NULL) {
    // Set Screen Resolution
    UINT32 ScreenWidth  = GopProtocol->Mode->Info->HorizontalResolution;
    UINT32 ScreenHeight = GopProtocol->Mode->Info->VerticalResolution;

    // Set Combo Message Position
    XPos = (ScreenWidth - AsciiStrLen (ComboMessage) * EFI_GLYPH_WIDTH) / 2;
    YPos = ScreenHeight * 48 / 50;
  }

  // Execute Secondary After Console
  DeviceBootManagerAfterConsole ();
}

VOID
EFIAPI
PlatformBootManagerOnDemandConInConnect ()
{
  // Execute Secondary On Demand
  DeviceBootManagerOnDemandConInConnect ();
}

VOID
EFIAPI
PlatformBootManagerProcessBootCompletion (OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  if (BootOption == NULL) {
    return;
  }

  if (IsMassStorageBootOption (BootOption)) {
    DEBUG ((EFI_D_ERROR, "[o1s] Mass Storage Mode returned with status: %r\n", BootOption->Status));
  }

  if (EFI_ERROR (BootOption->Status)) {
    DEBUG ((
      EFI_D_ERROR,
      "[o1s] Boot option %s returned error %r; holding this screen for 5 minutes before the next boot option.\n",
      (BootOption->Description != NULL) ? BootOption->Description : L"(unnamed)",
      BootOption->Status
      ));
    gBS->Stall (300000000ULL);
  }
}

VOID
EFIAPI
PlatformBootManagerPriorityBoot (IN OUT UINT16 **BootNext)
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;
  BOOLEAN                      BootManagerFlag;

  // Unregister Key Callback
  UnregisterKeyCallback ();

  // Get Boot Manager Flag
  BootManagerFlag = EnterBootManager ();
  if (BootManagerFlag == FALSE) {
    if ((BootNext == NULL) || (*BootNext == NULL)) {
      StallBeforeMassStorageBootOption ();
    }

    return;
  }

  // Get Boot Manager Load Option
  Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get Boot Manager Load Option! Status = %r", __FUNCTION__, Status));
    return;
  }

  // Execute Boot Manager Load Option
  EfiBootManagerBoot           (&LoadOption);
  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;

  // Verify Combo Message Position
  if (XPos == 0 && YPos == 0) {
    return;
  }

  // Get Timeout Time
  UINT16 Timeout = PcdGet16 (PcdPlatformBootTimeOut);

  // Check Remaining Timeout
  if (TimeoutRemain == Timeout || TimeoutRemain == 0) {
    // Set Draw Color
    UINT8 DrawColor = (TimeoutRemain == Timeout) ? 0xFF : 0x00;

    // Set GOP Draw Color
    Color.Red = Color.Green = Color.Blue = DrawColor;

    // Print Combo Message
    AsciiPrintXY (XPos, YPos, &Color, NULL, ComboMessage);
  }
}

VOID
EFIAPI
PlatformBootManagerUnableToBoot ()
{
  EFI_STATUS Status;

  // Execute Secondary Unable To Boot
  DeviceBootManagerUnableToBoot ();

  // Display No Boot OS Logo
  Status = DisplayBootGraphic (BG_NO_BOOT_OS);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display No Boot OS Logo! Status = %r\n", __FUNCTION__, Status));
    Print (L"No Operating System Found! Please make sure that an OS is Installed.\n");
  }

  // Wait 10s
  gBS->Stall (10000000);

  // Do Cpu Dead Loop
  CpuDeadLoop ();
}

VOID
EFIAPI
PlatformBootManagerBdsEntry ()
{
  EFI_STATUS Status;

  // Setup Secure Boot
  Status = SetupSecureBoot ();
  ASSERT_EFI_ERROR (Status);

  // Update ACPI Tables
  UpdateAcpiTables ();

  // Execute Secondary BDS Entry
  DeviceBootManagerBdsEntry ();
}
