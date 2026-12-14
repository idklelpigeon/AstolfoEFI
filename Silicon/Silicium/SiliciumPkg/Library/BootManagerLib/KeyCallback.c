/**
  Copyright (C) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DevicePathLib.h>

#include <Protocol/SimpleTextInEx.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mSimpleInExProtocol    = NULL;
STATIC VOID                              *mVolumeUpNotifyHandle   = NULL;
STATIC VOID                              *mVolumeDownNotifyHandle = NULL;
EFI_STATUS
EFIAPI
KeyNotify (IN EFI_KEY_DATA *KeyData)
{
  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  // Keep Volume Up and Volume Down as separate menu requests.
  if (KeyData->Key.ScanCode == SCAN_UP) {
    mEnterUefiMenu = TRUE;
  } else if (KeyData->Key.ScanCode == SCAN_DOWN) {
    mEnterBootManager = TRUE;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
SetupKeypad (IN EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
  EFI_STATUS  Status;
  EFI_HANDLE  StiHandle;
  EFI_HANDLE *KeypadBuffer;
  UINTN       KeypadCount;

  // Locate Keypad Controller Protocols
  Status = gBS->LocateHandleBuffer (ByProtocol, &gKeypadDeviceProtocolGuid, NULL, &KeypadCount, &KeypadBuffer);
  if (!EFI_ERROR (Status)) {
    // Start all Keypad Controllers
    for (UINTN i = 0; i < KeypadCount; i++) {
      gBS->ConnectController (KeypadBuffer[i], NULL, NULL, TRUE);
    }

    // Free Buffer
    FreePool (KeypadBuffer);
  }

  // Locate STI Protocol Handle
  Status = gBS->LocateDevicePath (&gEfiSimpleTextInputExProtocolGuid, &DevicePath, &StiHandle);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate STI Device Path! Status = %r\n", __FUNCTION__, Status));
    return Status;
  }

  // Get STI Protocol from Handle
  Status = gBS->HandleProtocol (StiHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID *)&mSimpleInExProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get STI Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return Status;
  }

  // Reset STI Device
  Status = mSimpleInExProtocol->Reset (mSimpleInExProtocol, TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Reset STI Device! Status = %r\n", __FUNCTION__, Status));
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
RegisterKeyNotify (
  IN UINT16 ScanCode,
  OUT VOID **NotifyHandle
  )
{
  EFI_STATUS   Status;
  EFI_KEY_DATA KeyData;

  // Match the requested scan code without requiring modifier or toggle state.
  KeyData.KeyState.KeyToggleState = 0;
  KeyData.KeyState.KeyShiftState  = 0;
  KeyData.Key.UnicodeChar         = CHAR_NULL;
  KeyData.Key.ScanCode            = ScanCode;

  Status = mSimpleInExProtocol->RegisterKeyNotify (
                                  mSimpleInExProtocol,
                                  &KeyData,
                                  &KeyNotify,
                                  NotifyHandle
                                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Register Key Notify for scan code 0x%x! Status = %r\n",
      __FUNCTION__, ScanCode, Status));
    return Status;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
RegisterKeyCallback (IN EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
  EFI_STATUS Status;

  // Setup Keypad
  Status = SetupKeypad (DevicePath);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Register Volume Up (short press) Key Notify.
  Status = RegisterKeyNotify (SCAN_UP, &mVolumeUpNotifyHandle);
  if (EFI_ERROR (Status)) {
    UnregisterKeyCallback ();
    return Status;
  }

  // Register Volume Down (short press) Key Notify on the same ConIn handle.
  Status = RegisterKeyNotify (SCAN_DOWN, &mVolumeDownNotifyHandle);
  if (EFI_ERROR (Status)) {
    // Roll back the Volume Up registration if Volume Down cannot be installed.
    UnregisterKeyCallback ();
    return Status;
  }

  return EFI_SUCCESS;
}

VOID
UnregisterKeyCallback ()
{
  EFI_STATUS Status;

  if (mSimpleInExProtocol == NULL) {
    return;
  }

  // Unregister both notifications even if one operation fails.
  if (mVolumeUpNotifyHandle != NULL) {
    Status = mSimpleInExProtocol->UnregisterKeyNotify (mSimpleInExProtocol, mVolumeUpNotifyHandle);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Unregister Volume Up Key Notify! Status = %r\n", __FUNCTION__, Status));
    } else {
      mVolumeUpNotifyHandle = NULL;
    }
  }

  if (mVolumeDownNotifyHandle != NULL) {
    Status = mSimpleInExProtocol->UnregisterKeyNotify (mSimpleInExProtocol, mVolumeDownNotifyHandle);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Unregister Volume Down Key Notify! Status = %r\n", __FUNCTION__, Status));
    } else {
      mVolumeDownNotifyHandle = NULL;
    }
  }
}

