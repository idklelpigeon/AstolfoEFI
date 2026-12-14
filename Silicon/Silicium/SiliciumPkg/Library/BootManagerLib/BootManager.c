/**
  Copyright (C) DuoWoA authors. All rights reserved.
  Copyright (C) Microsoft Corporation. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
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
#include <Library/UefiLib.h>

#include <Protocol/FirmwareVolume2.h>
#include <Protocol/EFIUsbMsd.h>

#include <Configuration/BootDevices.h>

#include "BootManager.h"

//
// Global Variables
//
BOOLEAN       mEnterUefiMenu          = FALSE;
BOOLEAN       mEnterBootManager       = FALSE;
STATIC BOOLEAN mPowerKeyTriggered     = FALSE;
STATIC BOOLEAN mTriggerMessagePrinted = FALSE;
STATIC BOOLEAN mGpa0RegistersLogged   = FALSE;

STATIC EFI_GUID mPlatformBootManagerProtocolGuid = {
  0xaa17add4, 0x756c, 0x460d, { 0x94, 0xb8, 0x43, 0x88, 0xd7, 0xfb, 0x3e, 0x24 }
};

//
// BDS Combo Message
//

STATIC
VOID
PrintCenteredConsoleMessage (
  IN CONST CHAR16 *Message
  )
{
  EFI_STATUS Status;
  UINTN      Columns;
  UINTN      Rows;
  UINTN      Length;
  UINTN      Column;
  UINTN      Row;
  UINTN      Index;

  if ((gST->ConOut == NULL) || (Message == NULL)) {
    return;
  }

  Columns = 0;
  Rows    = 0;
  Status  = gST->ConOut->QueryMode (
                           gST->ConOut,
                           gST->ConOut->Mode->Mode,
                           &Columns,
                           &Rows
                           );
  if (EFI_ERROR (Status) || (Columns == 0) || (Rows == 0)) {
    return;
  }

  Length = StrLen (Message);
  Column = (Length < Columns) ? ((Columns - Length) / 2) : 0;
  Row    = (Rows > 1) ? (Rows - 2) : 0;

  gST->ConOut->SetAttribute (gST->ConOut, EFI_WHITE | EFI_BACKGROUND_BLACK);
  gST->ConOut->SetCursorPosition (gST->ConOut, 0, Row);

  // Clear the previous prompt/status text on this row.
  for (Index = 0; Index < Columns; Index++) {
    gST->ConOut->OutputString (gST->ConOut, L" ");
  }

  gST->ConOut->SetCursorPosition (gST->ConOut, Column, Row);
  gST->ConOut->OutputString (gST->ConOut, (CHAR16 *)Message);
}

STATIC
BOOLEAN
PollBootManagerTriggerKeys (
  VOID
  )
{
  EFI_INPUT_KEY Key;
  UINT32        Gpa0Dat;
  UINT32        PowerDat;

  // Drain queued console input, mapping each scan code independently.
  if (gST->ConIn != NULL) {
    while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if (Key.ScanCode == SCAN_UP) {
        mEnterUefiMenu = TRUE;
      } else if (Key.ScanCode == SCAN_DOWN) {
        mEnterBootManager = TRUE;
      } else if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
        // Preserve the existing Power/Enter shortcut as a Boot Manager request.
        mEnterBootManager   = TRUE;
        mPowerKeyTriggered = TRUE;
      }
    }
  }

  // Poll active-low GPA0 inputs separately: bit 3 is Volume Up, bit 4 is Volume Down.
  Gpa0Dat = MmioRead32 (0x14EC0004ULL);
  if ((Gpa0Dat != 0x00000000) && (Gpa0Dat != 0xFFFFFFFF)) {
    if ((Gpa0Dat & (1U << 3)) == 0) {
      mEnterUefiMenu = TRUE;
    }

    if ((Gpa0Dat & (1U << 4)) == 0) {
      mEnterBootManager = TRUE;
    }
  }

  // Keep the active-low Power key mapped to the Boot Manager list.
  PowerDat = MmioRead32 (0x15850044ULL);
  if ((PowerDat != 0x00000000) && (PowerDat != 0xFFFFFFFF) &&
      ((PowerDat & 0x1U) == 0))
  {
    mEnterBootManager   = TRUE;
    mPowerKeyTriggered = TRUE;
  }

  return (BOOLEAN)(mEnterUefiMenu || mEnterBootManager);
}

STATIC CONST EFI_GUID mUiAppFileGuid = {
  0x462CAA21,
  0x7614,
  0x4503,
  { 0x83, 0x6E, 0x8A, 0xB6, 0xF4, 0x66, 0x23, 0x31 }
};

// BootManagerMenuApp's FILE_GUID from Mu_Basecore/MdeModulePkg/Application/BootManagerMenuApp.inf.
STATIC CONST EFI_GUID mAstolfoBootMgrFileGuid = {
  0x9D2F4C10,
  0x8A3B,
  0x4E71,
  { 0xB5, 0x12, 0x6C, 0x9E, 0x1A, 0x4D, 0x8F, 0x21 }
};

STATIC CONST EFI_GUID mBootManagerMenuAppFileGuid = {
  0xEEC25BDC,
  0x67F2,
  0x4D95,
  { 0xB1, 0xD5, 0xF8, 0x1B, 0x20, 0x39, 0xD1, 0x1D }
};

STATIC
EFI_STATUS
BuildFvLoadOptionFromGuid (
  IN  CONST EFI_GUID *FileGuid,
  IN  CONST CHAR16   *Description,
  OUT EFI_BOOT_MANAGER_LOAD_OPTION *LoadOption
  )
{
  EFI_STATUS                        Status;
  EFI_HANDLE                        *FvHandleBuffer;
  UINTN                             FvHandleCount;
  UINTN                             Index;
  EFI_FIRMWARE_VOLUME2_PROTOCOL     *Fv;
  VOID                              *ImageBuffer;
  UINTN                             ImageSize;
  UINT32                            AuthenticationStatus;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH FileNode;
  EFI_DEVICE_PATH_PROTOCOL          *DevicePath;

  if ((FileGuid == NULL) || (Description == NULL) || (LoadOption == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  SetMem (LoadOption, sizeof (*LoadOption), 0);
  FvHandleBuffer = NULL;
  FvHandleCount  = 0;
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiFirmwareVolume2ProtocolGuid,
                  NULL,
                  &FvHandleCount,
                  &FvHandleBuffer
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EFI_NOT_FOUND;
  for (Index = 0; Index < FvHandleCount; Index++) {
    Fv = NULL;
    Status = gBS->HandleProtocol (
                    FvHandleBuffer[Index],
                    &gEfiFirmwareVolume2ProtocolGuid,
                    (VOID **)&Fv
                    );
    if (EFI_ERROR (Status)) {
      continue;
    }

    // Verify this volume contains the requested application before building its path.
    ImageBuffer          = NULL;
    ImageSize            = 0;
    AuthenticationStatus = 0;
    Status = Fv->ReadSection (
                   Fv,
                   (EFI_GUID *)FileGuid,
                   EFI_SECTION_PE32,
                   0,
                   &ImageBuffer,
                   &ImageSize,
                   &AuthenticationStatus
                   );
    if (EFI_ERROR (Status)) {
      if (ImageBuffer != NULL) {
        FreePool (ImageBuffer);
      }

      continue;
    }

    if (ImageBuffer != NULL) {
      FreePool (ImageBuffer);
    }

    EfiInitializeFwVolDevicepathNode (&FileNode, (EFI_GUID *)FileGuid);
    DevicePath = AppendDevicePathNode (
                   DevicePathFromHandle (FvHandleBuffer[Index]),
                   (EFI_DEVICE_PATH_PROTOCOL *)&FileNode
                   );
    if (DevicePath == NULL) {
      Status = EFI_OUT_OF_RESOURCES;
      continue;
    }

    Status = EfiBootManagerInitializeLoadOption (
               LoadOption,
               LoadOptionNumberUnassigned,
               LoadOptionTypeBoot,
               LOAD_OPTION_CATEGORY_APP | LOAD_OPTION_ACTIVE | LOAD_OPTION_HIDDEN,
               (CHAR16 *)Description,
               DevicePath,
               NULL,
               0
               );
    FreePool (DevicePath);
    if (!EFI_ERROR (Status)) {
      break;
    }
  }

  FreePool (FvHandleBuffer);
  return Status;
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
  UINT32                            AuthenticationStatus;
  VOID                              *ImageBuffer;
  UINTN                             ImageSize;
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

    // Verify Shell.efi exists in this volume before constructing its path.
    ImageBuffer          = NULL;
    ImageSize            = 0;
    AuthenticationStatus = 0;
    Status = Fv->ReadSection (
                   Fv,
                   &gUefiShellFileGuid,
                   EFI_SECTION_PE32,
                   0,
                   &ImageBuffer,
                   &ImageSize,
                   &AuthenticationStatus
                   );
    if (EFI_ERROR (Status)) {
      if (ImageBuffer != NULL) {
        FreePool (ImageBuffer);
      }

      continue;
    }

    if (ImageBuffer != NULL) {
      FreePool (ImageBuffer);
    }

    EfiInitializeFwVolDevicepathNode (&FileNode, &gUefiShellFileGuid);
    DevicePath = AppendDevicePathNode (
                   DevicePathFromHandle (HandleBuffer[Index]),
                   (EFI_DEVICE_PATH_PROTOCOL *)&FileNode
                   );
    if (DevicePath == NULL) {
      continue;
    }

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
    FreePool (DevicePath);
    if (EFI_ERROR (Status)) {
      continue;
    }

    BootOptions = EfiBootManagerGetLoadOptions (&BootOptionCount, LoadOptionTypeBoot);
    for (UINTN OptionIndex = 0; OptionIndex < BootOptionCount; OptionIndex++) {
      if ((BootOptions[OptionIndex].Description != NULL) &&
          (StrCmp (BootOptions[OptionIndex].Description, L"UEFI Shell") == 0)) {
        Status = EfiBootManagerDeleteLoadOptionVariable (
                   BootOptions[OptionIndex].OptionNumber,
                   LoadOptionTypeBoot
                   );
        if (EFI_ERROR (Status)) {
          DEBUG ((EFI_D_ERROR, "[o1s] Failed to move existing UEFI Shell entry: %r\n", Status));
        }
      }
    }
    EfiBootManagerFreeLoadOptions (BootOptions, BootOptionCount);

    Status = EfiBootManagerAddLoadOptionVariable (&NewOption, 0);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "[o1s] Failed to register UEFI Shell at BootOrder[0]: %r\n", Status));
    }

    EfiBootManagerFreeLoadOption (&NewOption);
    break;
  }

  FreePool (HandleBuffer);
}

STATIC
VOID
RegisterFvUiAppBootOption (
  VOID
  )
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION NewOption;
  EFI_BOOT_MANAGER_LOAD_OPTION *BootOptions;
  UINTN                        BootOptionCount;
  UINTN                        Index;

  // Locate UiApp in a firmware volume and build its FV-backed load option.
  Status = BuildFvLoadOptionFromGuid (&mUiAppFileGuid, L"Boot Manager", &NewOption);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[o1s] Failed to create UiApp boot option: %r\n", Status));
    return;
  }

  // Remove any older UiApp entry so only one secondary UiApp option remains.
  BootOptions     = NULL;
  BootOptionCount = 0;
  BootOptions = EfiBootManagerGetLoadOptions (&BootOptionCount, LoadOptionTypeBoot);
  for (Index = 0; Index < BootOptionCount; Index++) {
    if ((BootOptions[Index].Description != NULL) &&
        (StrCmp (BootOptions[Index].Description, L"Boot Manager") == 0)) {
      Status = EfiBootManagerDeleteLoadOptionVariable (
                 BootOptions[Index].OptionNumber,
                 LoadOptionTypeBoot
                 );
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR, "[o1s] Failed to remove old Boot Manager entry: %r\n", Status));
      }
    }
  }

  EfiBootManagerFreeLoadOptions (BootOptions, BootOptionCount);

  // Shell is registered at BootOrder[0]; keep UiApp immediately after it.
  Status = EfiBootManagerAddLoadOptionVariable (&NewOption, 1);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[o1s] Failed to register secondary UiApp boot option: %r\n", Status));
  }

  EfiBootManagerFreeLoadOption (&NewOption);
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
  UINT32                        Gpa0Con;
  UINT32                        Gpa0Dat;
  UINT32                        Gpa0Pud;

  // Connect all controllers before probing USB function/MSD drivers or attempting boot options.
  EfiBootManagerConnectAll ();

  // Capture the GPA0 pin configuration once to diagnose inactive Volume Up input.
  if (!mGpa0RegistersLogged) {
    Gpa0Con = MmioRead32 (0x14EC0000ULL);
    Gpa0Dat = MmioRead32 (0x14EC0004ULL);
    Gpa0Pud = MmioRead32 (0x14EC0008ULL);
    DEBUG ((EFI_D_INFO, "GPA0 CON=0x%08x DAT=0x%08x PUD=0x%08x\n", Gpa0Con, Gpa0Dat, Gpa0Pud));
    mGpa0RegistersLogged = TRUE;
  }

  Status = gBS->LocateProtocol (&gEfiUsbMsdProtocolGuid, NULL, &UsbMsdInterface);
  DEBUG ((
    EFI_D_ERROR,
    "[o1s] USB MSD protocol: %a (LocateProtocol status: %r)\n",
    EFI_ERROR (Status) ? "NOT FOUND" : "FOUND",
    Status
    ));

  // Post Setup GOP
  PostGopSetup (&GopProtocol);

  // Display Boot Logo
  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display Boot Logo! Status = %r\n", __FUNCTION__, Status));
  }

  mEnterUefiMenu          = FALSE;
  mEnterBootManager       = FALSE;
  mPowerKeyTriggered     = FALSE;
  mTriggerMessagePrinted = FALSE;

  PrintCenteredConsoleMessage (L"Volume Up: UEFI Menu   |   Volume Down: Boot Manager");

  // Register independent Volume Up and Volume Down key notifications.
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[o1s] Failed to register volume-key callbacks: %r\n", Status));
  }

  // Execute Secondary After Console
  DeviceBootManagerAfterConsole ();

  // Register Shell first, then put UiApp ahead of it as the default target.
  RegisterFvShellBootOption ();
  RegisterFvUiAppBootOption ();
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

  if (EFI_ERROR (BootOption->Status)) {
    DEBUG ((
      EFI_D_ERROR,
      "[o1s] Boot option %s returned error %r; holding this screen for 2 seconds before the next boot option.\n",
      (BootOption->Description != NULL) ? BootOption->Description : L"(unnamed)",
      BootOption->Status
      ));
    gBS->Stall (2000000ULL);
  }
}

VOID
EFIAPI
PlatformBootManagerPriorityBoot (IN OUT UINT16 **BootNext)
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;
  CONST EFI_GUID              *TargetFileGuid;
  CONST CHAR16                *TargetDescription;

  // Catch queued input and direct GPIO presses before unregistering notifications.
  PollBootManagerTriggerKeys ();
  UnregisterKeyCallback ();

  // Volume Up has priority if both keys are observed in the same polling window.
  if (mEnterUefiMenu) {
    TargetFileGuid    = &mUiAppFileGuid;
    TargetDescription = L"UEFI Menu";
    if (!mTriggerMessagePrinted) {
      PrintCenteredConsoleMessage (L">> Volume Up pressed: UEFI Menu selected");
      mTriggerMessagePrinted = TRUE;
    }
  } else if (mEnterBootManager) {
    TargetFileGuid    = &mBootManagerMenuAppFileGuid;
    TargetDescription = L"Boot Manager";
    if (!mTriggerMessagePrinted) {
      if (mPowerKeyTriggered) {
        PrintCenteredConsoleMessage (L">> Power pressed: Boot Manager selected");
      } else {
        PrintCenteredConsoleMessage (L">> Volume Down pressed: Boot Manager selected");
      }

      mTriggerMessagePrinted = TRUE;
    }
  } else {
    TargetFileGuid    = &mAstolfoBootMgrFileGuid;
    TargetDescription = L"Astolfo Boot Manager (auto)";
    if (!mTriggerMessagePrinted) {
      PrintCenteredConsoleMessage (L"No volume-key override: auto-booting Linux");
      mTriggerMessagePrinted = TRUE;
    }
  }

  Status = BuildFvLoadOptionFromGuid (TargetFileGuid, TargetDescription, &LoadOption);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[o1s] Failed to locate %s application in the firmware volume: %r\n", TargetDescription, Status));
    return;
  }

  // EfiBootManagerInitializeLoadOption was given NULL/0 LoadOptions: UiApp starts at FrontPage.
  LoadOption.Status = EFI_SUCCESS;
  EfiBootManagerBoot (&LoadOption);
  if (EFI_ERROR (LoadOption.Status)) {
    DEBUG ((EFI_D_ERROR, "[o1s] %s launch failed: %r\n", TargetDescription, LoadOption.Status));
  }

  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  (VOID)TimeoutRemain;

  PollBootManagerTriggerKeys ();

  if (mEnterUefiMenu && !mTriggerMessagePrinted) {
    PrintCenteredConsoleMessage (L">> Volume Up pressed: UEFI Menu selected");
    mTriggerMessagePrinted = TRUE;
  } else if (mEnterBootManager && !mTriggerMessagePrinted) {
    if (mPowerKeyTriggered) {
      PrintCenteredConsoleMessage (L">> Power pressed: Boot Manager selected");
    } else {
      PrintCenteredConsoleMessage (L">> Volume Down pressed: Boot Manager selected");
    }

    mTriggerMessagePrinted = TRUE;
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

  // Briefly show the failure screen.
  gBS->Stall (2000000ULL);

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
