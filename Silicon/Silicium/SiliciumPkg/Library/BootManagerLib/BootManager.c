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
#include <Library/UefiLib.h>

#include <Protocol/FirmwareVolume2.h>
#include <Protocol/EFIUsbMsd.h>

#include <Configuration/BootDevices.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC UINTN XPos = 0;
STATIC UINTN YPos = 0;

STATIC BOOLEAN mForceBootManager = FALSE;
STATIC BOOLEAN mGpa0RegistersLogged = FALSE;
STATIC BOOLEAN mForceBootManagerStatusPrinted = FALSE;

STATIC EFI_GUID mPlatformBootManagerProtocolGuid = {
  0xaa17add4, 0x756c, 0x460d, { 0x94, 0xb8, 0x43, 0x88, 0xd7, 0xfb, 0x3e, 0x24 }
};

//
// BDS Combo Message
//
STATIC CONST CHAR8 *ComboMessage = "[Volume Up] Boot Manager";

STATIC
BOOLEAN
PollBootManagerTriggerKeys (
  VOID
  )
{
  EFI_INPUT_KEY  Key;
  UINT32         Gpa0Dat;
  UINT32         PowerDat;
  BOOLEAN        Triggered;

  Triggered = FALSE;

  // Drain queued console keystrokes while remembering any Boot Manager trigger.
  if (gST->ConIn != NULL) {
    while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if ((Key.ScanCode == SCAN_UP) ||
          (Key.ScanCode == SCAN_DOWN) ||
          (Key.UnicodeChar == CHAR_CARRIAGE_RETURN)) {
        Triggered = TRUE;
      }
    }
  }

  // Poll active-low Volume Up and Volume Down inputs on GPA0.
  Gpa0Dat = MmioRead32 (0x14EC0004ULL);
  if ((Gpa0Dat != 0x00000000) && (Gpa0Dat != 0xFFFFFFFF)) {
    if (((Gpa0Dat & (1U << 3)) == 0) || ((Gpa0Dat & (1U << 4)) == 0)) {
      Triggered = TRUE;
    }
  }

  // Poll the active-low Power key input.
  PowerDat = MmioRead32 (0x15850044ULL);
  if ((PowerDat != 0x00000000) && (PowerDat != 0xFFFFFFFF)) {
    if ((PowerDat & 0x1U) == 0) {
      Triggered = TRUE;
    }
  }

  return Triggered;
}


STATIC CONST EFI_GUID mUiAppFileGuid = {
  0x462CAA21,
  0x7614,
  0x4503,
  { 0x83, 0x6E, 0x8A, 0xB6, 0xF4, 0x66, 0x23, 0x31 }
};

STATIC
EFI_STATUS
BuildBootManagerLoadOptionFromFv (
  IN OUT EFI_BOOT_MANAGER_LOAD_OPTION *LoadOption
  )
{
  EFI_STATUS                        Status;
  EFI_HANDLE                        *FvHandleBuffer;
  UINTN                             FvHandleCount;
  UINTN                             Index;
  EFI_FIRMWARE_VOLUME2_PROTOCOL     *Fv;
  EFI_GUID                          *UiAppFileGuid;
  VOID                              *ImageBuffer;
  UINTN                             ImageSize;
  UINT32                            AuthenticationStatus;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH FileNode;
  EFI_DEVICE_PATH_PROTOCOL          *DevicePath;

  if (LoadOption == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Prefer the platform PCD, retaining the upstream UiApp FILE_GUID as a
  // fallback in case the PCD is not available in this build.
  //
  UiAppFileGuid = (EFI_GUID *)&mUiAppFileGuid;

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

    //
    // Verify this volume contains the UiApp executable before constructing
    // a device path rooted at this exact firmware-volume handle.
    //
    ImageBuffer          = NULL;
    ImageSize            = 0;
    AuthenticationStatus = 0;
    Status = Fv->ReadSection (
                   Fv,
                   UiAppFileGuid,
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

    EfiInitializeFwVolDevicepathNode (&FileNode, UiAppFileGuid);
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
               L"Boot Manager",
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
  Status = BuildBootManagerLoadOptionFromFv (&NewOption);
  if (EFI_ERROR (Status)) {
    Print (L"BootManager (UiApp) failed: %r\n", Status);
    gBS->Stall (5000000);
    return;
  }

  // Remove any older UiApp entry so this one is always first in BootOrder.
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

  // Insert UiApp at BootOrder[0]. Shell is registered immediately before
  // this call, so it remains at BootOrder[1] as the fallback.
  Status = EfiBootManagerAddLoadOptionVariable (&NewOption, 0);
  if (EFI_ERROR (Status)) {
    Print (L"BootManager (UiApp) failed: %r\n", Status);
    gBS->Stall (5000000);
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

  // Register the Volume-Up Boot Manager callback.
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
    if ((BootOption->Description != NULL) &&
        (StrCmp (BootOption->Description, L"Boot Manager") == 0)) {
      Print (L"BootManager (UiApp) failed: %r\n", BootOption->Status);
      gBS->Stall (5000000);
      return;
    }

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
  BOOLEAN                      BootManagerFlag;

  // Poll queued console input and physical keys before unregistering the callback.
  if (PollBootManagerTriggerKeys ()) {
    mForceBootManager = TRUE;
  }

  // Unregister Key Callback
  UnregisterKeyCallback ();

  // Get Boot Manager Flag (Volume Up, Volume Down, or Power)
  BootManagerFlag = (EnterBootManager () || mForceBootManager);
  if (BootManagerFlag == FALSE) {
    return;
  }

  // Locate UiApp directly in the FV so the device path uses the volume that
  // actually contains the application, rather than the currently loaded image.
  Status = BuildBootManagerLoadOptionFromFv (&LoadOption);
  if (EFI_ERROR (Status)) {
    Print (L"BootManager (UiApp) failed: %r\n", Status);
    gBS->Stall (5000000);
    return;
  }

  // EfiBootManagerBoot is VOID; it records the application result in LoadOption.Status.
  EfiBootManagerBoot (&LoadOption);
  Status = LoadOption.Status;
  if (EFI_ERROR (Status)) {
    Print (L"BootManager (UiApp) failed: %r\n", Status);
    gBS->Stall (5000000);
  }

  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;

  if (PollBootManagerTriggerKeys ()) {
    mForceBootManager = TRUE;
  }

  // Keep the selection visible as soon as a key latches Boot Manager.
  if (mForceBootManager) {
    Color.Red = Color.Green = Color.Blue = 0xFF;
    if ((XPos != 0) || (YPos != 0)) {
      AsciiPrintXY (XPos, YPos, &Color, NULL, "[Boot Manager Selected]");
      mForceBootManagerStatusPrinted = TRUE;
    } else if (!mForceBootManagerStatusPrinted) {
      Print (L"[Boot Manager Selected]\n");
      mForceBootManagerStatusPrinted = TRUE;
    }

    return;
  }

  // Verify Combo Message Position only after polling input.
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
