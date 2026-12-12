#include <Uefi.h>

#include <Library/BaseMemoryLib.h>
#include <Library/BitmapLib.h>
#include <Library/KeypadDeviceLib.h>
#include <Library/TimerLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/EFIGpio.h>

#define EXYNOS9840_POWER_DAT 0x15850044ULL

EFI_GPIO_PROTOCOL *mGpioProtocol = NULL;

typedef struct {
  KEY_CONTEXT EfiKeyContext;
  UINT8       BankNumber;
  UINT8       BankId;
  UINT8       Pin;
} KEY_CONTEXT_PRIVATE;

UINTN gBitmapScanCodes[BITMAP_NUM_WORDS(0x18)]    = {0};
UINTN gBitmapUnicodeChars[BITMAP_NUM_WORDS(0x7f)] = {0};

EFI_KEY_DATA gKeyDataEnter = {.Key = {.UnicodeChar = CHAR_CARRIAGE_RETURN,}};

#define MS2NS(ms) (((UINT64)(ms)) * 1000000ULL)

STATIC
inline
VOID
KeySetState (
  UINT16  ScanCode,
  CHAR16  UnicodeChar,
  BOOLEAN Value)
{
  if (ScanCode && ScanCode < 0x18) {
    if (Value) {
      BitmapSet(gBitmapScanCodes, ScanCode);
    } else {
      BitmapClear(gBitmapScanCodes, ScanCode);
    }
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (Value) {
      BitmapSet(gBitmapUnicodeChars, UnicodeChar);
    } else {
      BitmapClear(gBitmapUnicodeChars, UnicodeChar);
    }
  }
}

STATIC
inline
BOOLEAN
KeyGetState (
  UINT16 ScanCode,
  CHAR16 UnicodeChar)
{
  if (ScanCode && ScanCode < 0x18) {
    if (!BitmapTest(gBitmapScanCodes, ScanCode)) {
      return FALSE;
    }
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (!BitmapTest(gBitmapUnicodeChars, UnicodeChar)) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
inline
VOID
LibKeyInitializeKeyContext (KEY_CONTEXT *Context)
{
  SetMem(&Context->KeyData, sizeof(Context->KeyData), 0);

  Context->Time      = 0;
  Context->State     = KEYSTATE_RELEASED;
  Context->Repeat    = FALSE;
  Context->Longpress = FALSE;
}

STATIC
inline
VOID
LibKeyUpdateKeyStatus (
  KEY_CONTEXT       *Context,
  KEYPAD_RETURN_API *KeypadReturnApi,
  BOOLEAN            IsPressed,
  UINT64             Delta)
{
  // Keep Track of the Actual State
  KeySetState (Context->KeyData.Key.ScanCode, Context->KeyData.Key.UnicodeChar, IsPressed);

  // Update Key Time
  Context->Time += Delta;

  switch (Context->State) {
    case KEYSTATE_RELEASED:
      if (IsPressed) {
        // Change to Pressed
        Context->Time  = 0;
        Context->State = KEYSTATE_PRESSED;
      }

      break;

    case KEYSTATE_PRESSED:
      if (IsPressed) {
        // Key Repeat / Longpress
        if (Context->Repeat && Context->Time >= MS2NS(100)) {
          KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
          Context->Time   = 0;
          Context->Repeat = TRUE;
        } else if (!Context->Longpress && Context->Time >= MS2NS(500)) {
          // Long-press Volume Down and Power both emit Enter.
          if ((Context->KeyData.Key.ScanCode == SCAN_DOWN) ||
              (Context->KeyData.Key.UnicodeChar == CHAR_CARRIAGE_RETURN)) {
            KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataEnter);
          } else {
            // Start Keyrepeat for Volume Up unless Power is also pressed.
            if (!KeyGetState (0, CHAR_CARRIAGE_RETURN)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
              Context->Time   = 0;
              Context->Repeat = TRUE;
            }
          }

          Context->Longpress = TRUE;
        }
      } else {
        if (!Context->Longpress) {
          // Short press: emit the configured navigation scan code
          KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
          Context->State = KEYSTATE_LONGPRESS_RELEASE;
        } else if (Context->Time >= MS2NS(10)) {
          // Released after longpress/repeat
          Context->Time      = 0;
          Context->Repeat    = FALSE;
          Context->Longpress = FALSE;
          Context->State     = KEYSTATE_RELEASED;
        }
      }

      break;

    case KEYSTATE_LONGPRESS_RELEASE:
      // Change to Released
      Context->Time      = 0;
      Context->Repeat    = FALSE;
      Context->Longpress = FALSE;
      Context->State     = KEYSTATE_RELEASED;
      break;

    default:
      ASSERT(FALSE);
      break;
  }
}

STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeUp;
STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeDown;
STATIC KEY_CONTEXT_PRIVATE KeyContextPower;

STATIC KEY_CONTEXT_PRIVATE *KeyList[] = {
  &KeyContextVolumeUp,
  &KeyContextVolumeDown
};

STATIC
VOID
KeypadInitializeKeyContextPrivate (KEY_CONTEXT_PRIVATE *Context)
{
  Context->BankNumber = 0;
  Context->BankId     = 0;
  Context->Pin        = 0;
}

STATIC
KEY_CONTEXT_PRIVATE *
KeypadKeyCodeToKeyContext (UINT32 KeyCode)
{
  if (KeyCode == 115) {
    return &KeyContextVolumeUp;
  } else if (KeyCode == 116) {
    return &KeyContextVolumeDown;
  } else if (KeyCode == 117) {
    return &KeyContextPower;
  }

  return NULL;
}

STATIC
BOOLEAN
KeypadEnsureGpio (VOID)
{
  EFI_STATUS           Status;
  KEY_CONTEXT_PRIVATE *StaticContext;

  if (mGpioProtocol != NULL) {
    return TRUE;
  }

  Status = gBS->LocateProtocol (&gEfiGpioProtocolGuid, NULL, (VOID **)&mGpioProtocol);
  if (EFI_ERROR (Status) || (mGpioProtocol == NULL)) {
    mGpioProtocol = NULL;
    return FALSE;
  }

  // Volume Up (gpa0-3): select GPIO input using the proven GPIO protocol path.
  StaticContext             = KeypadKeyCodeToKeyContext (115);
  StaticContext->BankNumber = 0;
  StaticContext->BankId     = BANK_ID_A;
  StaticContext->Pin        = 0x3;
  mGpioProtocol->SetFunction (BANK_ID_A, 0, 0x3, FUNCTION_INPUT);

  // Volume Down (gpa0-4): select GPIO input using the same protocol path.
  StaticContext             = KeypadKeyCodeToKeyContext (116);
  StaticContext->BankNumber = 0;
  StaticContext->BankId     = BANK_ID_A;
  StaticContext->Pin        = 0x4;
  mGpioProtocol->SetFunction (BANK_ID_A, 0, 0x4, FUNCTION_INPUT);

  return TRUE;
}

RETURN_STATUS
EFIAPI
KeypadDeviceConstructor ()
{
  UINTN Index;

  for (Index = 0; Index < (sizeof (KeyList) / sizeof (KeyList[0])); Index++) {
    KeypadInitializeKeyContextPrivate (KeyList[Index]);
  }

  // Retry from KeypadDeviceGetKeys if GpioDxe has not dispatched yet.
  KeypadEnsureGpio ();
  return RETURN_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceReset (KEYPAD_DEVICE_PROTOCOL *This)
{
  UINTN Index;

  for (Index = 0; Index < (sizeof (KeyList) / sizeof (KeyList[0])); Index++) {
    LibKeyInitializeKeyContext (&KeyList[Index]->EfiKeyContext);
    KeypadInitializeKeyContextPrivate (KeyList[Index]);
  }

  LibKeyInitializeKeyContext (&KeyContextPower.EfiKeyContext);
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode = SCAN_UP;
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_DOWN;
  KeyContextPower.EfiKeyContext.KeyData.Key.UnicodeChar = CHAR_CARRIAGE_RETURN;

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceGetKeys (
  KEYPAD_DEVICE_PROTOCOL *This,
  KEYPAD_RETURN_API      *KeypadReturnApi,
  UINT64                  Delta
  )
{
  UINT32 Gpa0Dat;
  UINT32 PowerDat;

  BOOLEAN    GpioState;
  EFI_STATUS Status;

  if (KeypadEnsureGpio ()) {
    for (UINTN Index = 0; Index < (sizeof (KeyList) / sizeof (KeyList[0])); Index++) {
      KEY_CONTEXT_PRIVATE *Context = KeyList[Index];

      GpioState = FALSE;
      Status = mGpioProtocol->GetState (
                               Context->BankId,
                               Context->BankNumber,
                               Context->Pin,
                               &GpioState
                               );
      if (EFI_ERROR (Status)) {
        return Status;
      }

      // The GPIO protocol reports the line level; active-low keys are pressed low.
      LibKeyUpdateKeyStatus (&Context->EfiKeyContext, KeypadReturnApi, !GpioState, Delta);
    }
  }

  // Power remains a separate, read-only MMIO input and is exposed as Enter.
  PowerDat = MmioRead32 (EXYNOS9840_POWER_DAT);
  if ((PowerDat != 0x00000000) && (PowerDat != 0xFFFFFFFF)) {
    LibKeyUpdateKeyStatus (
      &KeyContextPower.EfiKeyContext,
      KeypadReturnApi,
      ((PowerDat & 0x1U) == 0),
      Delta
      );
  }

  return EFI_SUCCESS;
}
