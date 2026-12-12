#include <Uefi.h>

#include <Library/BaseMemoryLib.h>
#include <Library/BitmapLib.h>
#include <Library/KeypadDeviceLib.h>
#include <Library/TimerLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>

#define EXYNOS9840_GPA0_CON  0x14EC0000ULL
#define EXYNOS9840_GPA0_DAT  0x14EC0004ULL
#define EXYNOS9840_POWER_DAT 0x15850044ULL

typedef struct {
  KEY_CONTEXT EfiKeyContext;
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
          // Long-press Volume Down or Power emits Enter.
          if ((Context->KeyData.Key.ScanCode == SCAN_DOWN) ||
              (Context->KeyData.Key.UnicodeChar == CHAR_CARRIAGE_RETURN)) {
            KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataEnter);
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
  &KeyContextVolumeDown,
  &KeyContextPower
};

STATIC BOOLEAN mGpa0Initialized = FALSE;

RETURN_STATUS
EFIAPI
KeypadDeviceConstructor ()
{
  if (!mGpa0Initialized) {
    // Switch GPA0[3:4] from EINT (0xF) to input (0x0), preserving other pins.
    MmioAnd32 (EXYNOS9840_GPA0_CON, ~((0xFU << 12) | (0xFU << 16)));
    mGpa0Initialized = TRUE;
  }

  return RETURN_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceReset (KEYPAD_DEVICE_PROTOCOL *This)
{
  UINTN Index;

  for (Index = 0; Index < (sizeof (KeyList) / sizeof (KeyList[0])); Index++) {
    LibKeyInitializeKeyContext (&KeyList[Index]->EfiKeyContext);
  }

  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode = SCAN_UP;
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.UnicodeChar = 0;
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_DOWN;
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.UnicodeChar = 0;
  KeyContextPower.EfiKeyContext.KeyData.Key.ScanCode = 0;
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
  UINT32  Gpa0Dat;
  UINT32  PowerDat;
  BOOLEAN IsPressed;

  Gpa0Dat = MmioRead32 (EXYNOS9840_GPA0_DAT);
  if ((Gpa0Dat != 0x00000000) && (Gpa0Dat != 0xFFFFFFFF)) {
    IsPressed = ((Gpa0Dat & (1U << 3)) == 0);
    LibKeyUpdateKeyStatus (&KeyContextVolumeUp.EfiKeyContext, KeypadReturnApi, IsPressed, Delta);

    IsPressed = ((Gpa0Dat & (1U << 4)) == 0);
    LibKeyUpdateKeyStatus (&KeyContextVolumeDown.EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  PowerDat = MmioRead32 (EXYNOS9840_POWER_DAT);
  if ((PowerDat != 0x00000000) && (PowerDat != 0xFFFFFFFF)) {
    IsPressed = ((PowerDat & 0x1U) == 0);
    LibKeyUpdateKeyStatus (&KeyContextPower.EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  return EFI_SUCCESS;
}
