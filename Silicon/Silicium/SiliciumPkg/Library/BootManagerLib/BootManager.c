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
#include <Protocol/SimpleTextOut.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/BlockIo.h>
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

STATIC EFI_GUID mMassStorageFileGuid = {
  0xFB14ECD8, 0x9432, 0x48B8, { 0xA6, 0x92, 0xAE, 0x4B, 0xC1, 0x9D, 0x56, 0x8B }
};


STATIC
VOID
BootManagerErrorScreenAndHalt (
  IN CONST CHAR16 *ErrorCode,
  IN EFI_STATUS    Status
  )
{
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
  UINTN                            Mode;
  UINTN                            BestMode;
  UINTN                            BestCells;

  if (gST == NULL || gST->ConOut == NULL || gST->ConOut->Mode == NULL) {
    return;
  }

  ConOut = gST->ConOut;
  BestMode = ConOut->Mode->Mode;
  BestCells = 0;

  if (ConOut->QueryMode != NULL && ConOut->SetMode != NULL) {
    for (Mode = 0; Mode < ConOut->Mode->MaxMode; Mode++) {
      UINTN Columns;
      UINTN Rows;

      Columns = 0;
      Rows = 0;
      if (!EFI_ERROR (ConOut->QueryMode (ConOut, Mode, &Columns, &Rows)) &&
          (Columns != 0) && (Rows != 0) && (Columns * Rows > BestCells)) {
        BestCells = Columns * Rows;
        BestMode = Mode;
      }
    }

    if ((BestCells != 0) && (BestMode != ConOut->Mode->Mode)) {
      ConOut->SetMode (ConOut, BestMode);
    }
  }

  ConOut->ClearScreen (ConOut);
  Print (L"ERR: %s %016lx\r\n", ErrorCode, (UINT64)Status);

  while (TRUE) {
    gBS->Stall (1000000);
  }
}

//
// BDS Combo Message
//
STATIC CONST CHAR8 *ComboMessage = "[Power / Vol+] Boot Manager";

STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mPowerKeyInputExProtocol = NULL;
STATIC VOID                              *mPowerKeyNotifyHandle      = NULL;
STATIC BOOLEAN                            mPowerKeyBootManagerFlag   = FALSE;

STATIC
EFI_STATUS
EFIAPI
PowerKeyNotify (
  IN EFI_KEY_DATA *KeyData
  )
{
  mPowerKeyBootManagerFlag = TRUE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
RegisterPowerKeyNotify (
  IN EFI_DEVICE_PATH_PROTOCOL *DevicePath
  )
{
  EFI_STATUS                 Status;
  EFI_HANDLE                 InputHandle;
  EFI_DEVICE_PATH_PROTOCOL  *RemainingDevicePath;
  EFI_KEY_DATA               KeyData;

  RemainingDevicePath = DevicePath;
  Status = gBS->LocateDevicePath (
                  &gEfiSimpleTextInputExProtocolGuid,
                  &RemainingDevicePath,
                  &InputHandle
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to locate Power-key input path: %r\\n", __FUNCTION__, Status));
    return Status;
  }

  Status = gBS->HandleProtocol (
                  InputHandle,
                  &gEfiSimpleTextInputExProtocolGuid,
                  (VOID **)&mPowerKeyInputExProtocol
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get Power-key input protocol: %r\\n", __FUNCTION__, Status));
    mPowerKeyInputExProtocol = NULL;
    return Status;
  }

  KeyData.KeyState.KeyToggleState = 0;
  KeyData.KeyState.KeyShiftState  = 0;
  KeyData.Key.UnicodeChar         = CHAR_NULL;
  KeyData.Key.ScanCode            = SCAN_DOWN;

  Status = mPowerKeyInputExProtocol->RegisterKeyNotify (
                                       mPowerKeyInputExProtocol,
                                       &KeyData,
                                       &PowerKeyNotify,
                                       &mPowerKeyNotifyHandle
                                       );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to register Power-key Boot Manager notify: %r\\n", __FUNCTION__, Status));
    mPowerKeyNotifyHandle = NULL;
  }

  return Status;
}

STATIC
VOID
UnregisterPowerKeyNotify (
  VOID
  )
{
  EFI_STATUS Status;

  if ((mPowerKeyInputExProtocol == NULL) || (mPowerKeyNotifyHandle == NULL)) {
    return;
  }

  Status = mPowerKeyInputExProtocol->UnregisterKeyNotify (
                                      mPowerKeyInputExProtocol,
                                      mPowerKeyNotifyHandle
                                      );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to unregister Power-key Boot Manager notify: %r\\n", __FUNCTION__, Status));
  }

  mPowerKeyNotifyHandle = NULL;
  mPowerKeyInputExProtocol = NULL;
}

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
RegisterFvMassStorageBootOption (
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
  UINTN                             ExistingOptionNumber;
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
    DEBUG ((EFI_D_ERROR, "[o1s] Failed to locate firmware volumes for Mass Storage Mode: %r\n", Status));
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
                   &mMassStorageFileGuid,
                   NULL,
                   &FileSize,
                   &FileType,
                   &Attributes,
                   &AuthenticationStatus
                   );
    if (EFI_ERROR (Status)) {
      continue;
    }

    EfiInitializeFwVolDevicepathNode (&FileNode, &mMassStorageFileGuid);
    DevicePath = AppendDevicePathNode (
                   DevicePathFromHandle (HandleBuffer[Index]),
                   (EFI_DEVICE_PATH_PROTOCOL *)&FileNode
                   );
    if (DevicePath == NULL) {
      break;
    }

    Status = EfiBootManagerInitializeLoadOption (
               &NewOption,
               LoadOptionNumberUnassigned,
               LoadOptionTypeBoot,
               LOAD_OPTION_ACTIVE,
               L"Mass Storage Mode",
               DevicePath,
               NULL,
               0
               );
    FreePool (DevicePath);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "[o1s] Failed to initialize Mass Storage boot option: %r\n", Status));
      break;
    }

    // Remove any existing Mass Storage entries so this copy becomes BootOrder[0].
    BootOptions = EfiBootManagerGetLoadOptions (&BootOptionCount, LoadOptionTypeBoot);
    for (UINTN OptionIndex = 0; OptionIndex < BootOptionCount; OptionIndex++) {
      if ((BootOptions[OptionIndex].Description != NULL) &&
          (StrCmp (BootOptions[OptionIndex].Description, L"Mass Storage Mode") == 0)) {
        ExistingOptionNumber = BootOptions[OptionIndex].OptionNumber;
        Status = EfiBootManagerDeleteLoadOptionVariable (ExistingOptionNumber, LoadOptionTypeBoot);
        if (EFI_ERROR (Status)) {
          DEBUG ((EFI_D_ERROR, "[o1s] Failed to remove existing Mass Storage boot option: %r\n", Status));
        }
      }
    }
    EfiBootManagerFreeLoadOptions (BootOptions, BootOptionCount);

    Status = EfiBootManagerAddLoadOptionVariable (&NewOption, 0);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "[o1s] Failed to put Mass Storage Mode first in BootOrder: %r\n", Status));
    } else {
      DEBUG ((EFI_D_INFO, "[o1s] Mass Storage Mode registered at BootOrder index 0 (ahead of UEFI Shell).\n"));
    }

    EfiBootManagerFreeLoadOption (&NewOption);
    break;
  }

  FreePool (HandleBuffer);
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
  EFI_HANDLE                   *BlockIoHandles  = NULL;
  UINTN                         BlockIoCount    = 0;

  // Connect all controllers before probing USB function/MSD drivers or attempting boot options.
  EfiBootManagerConnectAll ();

  // Do not let UEFI Shell hide a failed storage bring-up behind an empty map.
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &BlockIoCount,
                  &BlockIoHandles
                  );
  if (EFI_ERROR (Status) || (BlockIoCount == 0)) {
    if (BlockIoHandles != NULL) {
      FreePool (BlockIoHandles);
    }
    if (!EFI_ERROR (Status)) {
      Status = EFI_NOT_FOUND;
    }
    BootManagerErrorScreenAndHalt (L"M0", Status);
    return;
  }

  FreePool (BlockIoHandles);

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

  // Register Mass Storage first, then register UEFI Shell behind it.
  RegisterFvMassStorageBootOption ();
  RegisterFvShellBootOption ();

  // Register Key Callback
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
  if (!EFI_ERROR (Status)) {
    EFI_STATUS PowerKeyStatus;

    PowerKeyStatus = RegisterPowerKeyNotify ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
    if (EFI_ERROR (PowerKeyStatus)) {
      DEBUG ((EFI_D_ERROR, "%a: Power-key Boot Manager notify unavailable: %r\\n", __FUNCTION__, PowerKeyStatus));
    }
  }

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

  if (IsMassStorageBootOption (BootOption) && EFI_ERROR (BootOption->Status)) {
    DEBUG ((EFI_D_ERROR, "[o1s] Mass Storage Mode returned with status: %r\n", BootOption->Status));
    BootManagerErrorScreenAndHalt (L"M1", BootOption->Status);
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
  BOOLEAN                      BootManagerFlag;

  // Unregister Key Callbacks
  UnregisterKeyCallback ();
  UnregisterPowerKeyNotify ();

  // Get Boot Manager Flag (Volume Up or short-press Power)
  BootManagerFlag = (EnterBootManager () || mPowerKeyBootManagerFlag);
  if (BootManagerFlag == FALSE) {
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
