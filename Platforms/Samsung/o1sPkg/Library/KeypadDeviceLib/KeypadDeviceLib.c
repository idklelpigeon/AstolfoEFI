#include <Uefi.h>

#include <Library/BaseMemoryLib.h>
#include <Library/BitmapLib.h>
#include <Library/KeypadDeviceLib.h>
#include <Library/TimerLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#define EXYNOS9840_ALIVE_BASE 0x15850000ULL
#define EXYNOS9840_GPA0_CON   (EXYNOS9840_ALIVE_BASE + 0x80ULL)
#define EXYNOS9840_GPA0_DAT   (EXYNOS9840_ALIVE_BASE + 0x84ULL)
#define GPA0_KEY_PIN_MASK     ((0xFU << 12) | (0xFU << 16))

STATIC BOOLEAN mGpa0Configured = FALSE;

typedef struct {
  KEY_CONTEXT EfiKeyContext;
  UINT8       BankNumber;
  UINT8       BankId;
  UINT8       Pin;
} KEY_CONTEXT_PRIVATE;

UINTN gBitmapScanCodes[BITMAP_NUM_WORDS(0x18)]    = {0};
UINTN gBitmapUnicodeChars[BITMAP_NUM_WORDS(0x7f)] = {0};

EFI_KEY_DATA gKeyDataPowerDown      = {.Key = {.ScanCode = SCAN_RIGHT,}};
EFI_KEY_DATA gKeyDataPowerUp        = {.Key = {.ScanCode = SCAN_LEFT,}};
EFI_KEY_DATA gKeyDataPowerLongpress = {.Key = {.ScanCode = SCAN_ESC,}};
EFI_KEY_DATA gKeyDataEnter          = {.Key = {.UnicodeChar = CHAR_CARRIAGE_RETURN,}};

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
          // Long-press Volume Up emits Enter (CHAR_CARRIAGE_RETURN) to select menu options
          if (Context->KeyData.Key.ScanCode == SCAN_UP) {
            KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataEnter);
          } else if (Context->KeyData.Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
            if (KeyGetState (SCAN_DOWN, 0)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerDown);
            } else if (KeyGetState (SCAN_UP, 0)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerUp);
            } else {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerLongpress);
            }
          } else {
            // Start Keyrepeat for Volume Up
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
          // Short press: emit SCAN_UP or SCAN_DOWN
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

STATIC KEY_CONTEXT_PRIVATE *KeyList[] = { &KeyContextVolumeUp, &KeyContextVolumeDown };

STATIC
VOID
KeypadInitializeKeyContextPrivate (KEY_CONTEXT_PRIVATE *Context)
{
  Context->BankNumber = 0;
  Context->BankId     = 0;
  Context->Pin        = 0;
}

STATIC
VOID
KeypadDumpAliveRegisters (VOID)
{
  UINT32 Value;

  // Dump the complete pinctrl_alive window used by the S5E9840 GPIO banks.
  // Keep only non-zero words so the boot log is compact and useful.
  for (UINTN Offset = 0; Offset <= 0x100; Offset += sizeof (UINT32)) {
    Value = MmioRead32 ((UINTN)(EXYNOS9840_ALIVE_BASE + Offset));
    if (Value != 0) {
      DEBUG ((EFI_D_ERROR, "pinctrl_alive[0x%03x] @ 0x%08x = 0x%08x\n",
        (UINT32)Offset, (UINT32)(EXYNOS9840_ALIVE_BASE + Offset), Value));
    }
  }
}

STATIC
VOID
KeypadEnsureGpa0 (VOID)
{
  UINT32 Con;
  UINT32 Dat;

  if (mGpa0Configured) {
    return;
  }

  // GPA0[3] = Volume Up, GPA0[4] = Volume Down. Select GPIO input
  // by clearing only the two 4-bit function fields; retain pull settings.
  Con = MmioRead32 (EXYNOS9840_GPA0_CON);
  Con &= ~GPA0_KEY_PIN_MASK;
  MmioWrite32 (EXYNOS9840_GPA0_CON, Con);
  mGpa0Configured = TRUE;

  Dat = MmioRead32 (EXYNOS9840_GPA0_DAT);
  DEBUG ((EFI_D_ERROR, "Keypad GPA0_DAT @ 0x%08x = 0x%08x (VolUp=%d VolDn=%d)\n",
    (UINT32)EXYNOS9840_GPA0_DAT, Dat,
    (Dat & (1U << 3)) ? 1 : 0, (Dat & (1U << 4)) ? 1 : 0));

}

RETURN_STATUS
EFIAPI
KeypadDeviceConstructor ()
{
  UINTN Index;

  // Reset all keys
  for (Index = 0; Index < (sizeof(KeyList) / sizeof(KeyList[0])); Index++) {
    KeypadInitializeKeyContextPrivate(KeyList[Index]);
  }

  // Capture the untouched ALIVE pinctrl state before changing GPA0 and
  // before UfsDxe is dispatched. KeypadDeviceDxe is in the DXE APRIORI list.
  DEBUG ((EFI_D_ERROR, "Keypad: early pinctrl_alive register dump (0x15850000-0x15850100)\n"));
  KeypadDumpAliveRegisters ();

  // Configure the Exynos GPA0 volume-key pins directly.
  KeypadEnsureGpa0 ();

  return RETURN_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceReset (KEYPAD_DEVICE_PROTOCOL *This)
{
  LibKeyInitializeKeyContext(&KeyContextVolumeUp.EfiKeyContext);
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode   = SCAN_UP;

  LibKeyInitializeKeyContext(&KeyContextVolumeDown.EfiKeyContext);
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_DOWN;

  LibKeyInitializeKeyContext(&KeyContextPower.EfiKeyContext);
  KeyContextPower.EfiKeyContext.KeyData.Key.UnicodeChar   = CHAR_CARRIAGE_RETURN;

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceGetKeys (
  KEYPAD_DEVICE_PROTOCOL *This,
  KEYPAD_RETURN_API      *KeypadReturnApi,
  UINT64                  Delta)
{
  UINT32  Dat;
  BOOLEAN DatValid;

  KeypadEnsureGpa0 ();
  Dat      = MmioRead32 (EXYNOS9840_GPA0_DAT);
  DatValid = (Dat != 0x00000000) && (Dat != 0xFFFFFFFF);

  for (UINTN Index = 0; Index < (sizeof(KeyList) / sizeof(KeyList[0])); Index++) {
    KEY_CONTEXT_PRIVATE *Context = KeyList[Index];
    UINTN Pin = (Index == 0) ? 3 : 4;
    BOOLEAN IsPressed = FALSE;

    // Invalid/unmapped reads must never appear as active-low key presses.
    if (DatValid) {
      IsPressed = ((Dat & (1U << Pin)) == 0);
    }

    LibKeyUpdateKeyStatus (&Context->EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  return EFI_SUCCESS;
}
