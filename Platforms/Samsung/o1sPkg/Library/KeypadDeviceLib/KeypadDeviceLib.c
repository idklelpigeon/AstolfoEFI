#include <Uefi.h>

#include <Library/BaseMemoryLib.h>
#include <Library/BitmapLib.h>
#include <Library/KeypadDeviceLib.h>
#include <Library/TimerLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>

#define EXYNOS9840_GPA0_DAT 0x15850084ULL

#define ALIVE_DAT_REGISTER_COUNT       9
#define ALIVE_MONITOR_DURATION_NS      300000000000ULL
#define ALIVE_MONITOR_SECOND_DUMP_NS   3000000000ULL

STATIC CONST UINTN mAliveDatRegisters[ALIVE_DAT_REGISTER_COUNT] = {
  0x15850004,
  0x15850024,
  0x15850044,
  0x15850064,
  0x15850084,
  0x158500A4,
  0x158500C4,
  0x158500E4,
  0x15850104
};

STATIC
VOID
KeypadLogAliveDatSnapshot (
  IN CONST CHAR8  *Reason,
  IN CONST UINT32 *Dat
  )
{
  DEBUG ((EFI_D_ERROR,
    "ALIVE DAT %a: [0x15850004]=0x%08x [0x15850024]=0x%08x [0x15850044]=0x%08x [0x15850064]=0x%08x [0x15850084]=0x%08x [0x158500A4]=0x%08x [0x158500C4]=0x%08x [0x158500E4]=0x%08x [0x15850104]=0x%08x\n",
    Reason,
    Dat[0],
    Dat[1],
    Dat[2],
    Dat[3],
    Dat[4],
    Dat[5],
    Dat[6],
    Dat[7],
    Dat[8]
    ));
}

typedef struct {
  KEY_CONTEXT EfiKeyContext;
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
          // Long-press Volume Down emits Enter (CHAR_CARRIAGE_RETURN) to select menu options
          if (Context->KeyData.Key.ScanCode == SCAN_DOWN) {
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
  Context->Pin = 0;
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

  // S-Boot has already configured GPA0[3:4] as pull-up inputs.
  // Keep the hardware configuration untouched; only sample GPA0_DAT.
  KeyContextVolumeUp.Pin   = 3;
  KeyContextVolumeDown.Pin = 4;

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
  STATIC UINT32  PrevDat[ALIVE_DAT_REGISTER_COUNT] = {0};
  STATIC UINT64  ElapsedNs = 0;
  STATIC BOOLEAN DatInitialized = FALSE;
  STATIC BOOLEAN SecondSnapshotPrinted = FALSE;
  UINT32         CurDat[ALIVE_DAT_REGISTER_COUNT];
  UINT32         Dat;
  BOOLEAN        IsPressed;
  BOOLEAN        MonitorActive;
  UINTN          Index;

  // Delta is supplied in nanoseconds by KeypadTimerHandler().
  MonitorActive = (ElapsedNs < ALIVE_MONITOR_DURATION_NS);
  if (MonitorActive) {
    if (Delta >= (ALIVE_MONITOR_DURATION_NS - ElapsedNs)) {
      ElapsedNs = ALIVE_MONITOR_DURATION_NS;
    } else {
      ElapsedNs += Delta;
    }

    for (Index = 0; Index < ALIVE_DAT_REGISTER_COUNT; Index++) {
      CurDat[Index] = MmioRead32 (mAliveDatRegisters[Index]);
    }

    if (!DatInitialized) {
      for (Index = 0; Index < ALIVE_DAT_REGISTER_COUNT; Index++) {
        PrevDat[Index] = CurDat[Index];
      }

      KeypadLogAliveDatSnapshot ("initial", CurDat);
      DatInitialized = TRUE;
    } else {
      for (Index = 0; Index < ALIVE_DAT_REGISTER_COUNT; Index++) {
        if (CurDat[Index] != PrevDat[Index]) {
          DEBUG ((EFI_D_ERROR,
            "ALIVE DAT change: 0x%08x 0x%08x -> 0x%08x xor=0x%08x\n",
            (UINT32)mAliveDatRegisters[Index],
            PrevDat[Index],
            CurDat[Index],
            (PrevDat[Index] ^ CurDat[Index])
            ));

          PrevDat[Index] = CurDat[Index];
        }
      }
    }

    // Repeat the full snapshot after ClearScreen() has had time to run.
    if (!SecondSnapshotPrinted && (ElapsedNs >= ALIVE_MONITOR_SECOND_DUMP_NS)) {
      KeypadLogAliveDatSnapshot ("3-second", CurDat);
      SecondSnapshotPrinted = TRUE;
    }
  }

  Dat = MmioRead32 (EXYNOS9840_GPA0_DAT);
  if ((Dat == 0x00000000) || (Dat == 0xFFFFFFFF)) {
    return EFI_SUCCESS;
  }

  for (UINTN Index = 0; Index < (sizeof(KeyList) / sizeof(KeyList[0])); Index++) {
    KEY_CONTEXT_PRIVATE *Context = KeyList[Index];

    IsPressed = ((Dat & (1U << Context->Pin)) == 0);
    LibKeyUpdateKeyStatus (&Context->EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  return EFI_SUCCESS;
}
