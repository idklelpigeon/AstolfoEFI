#include <Uefi.h>
#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/BmpSupportLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/FileHandleLib.h>

#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/AbsolutePointer.h>

#define SCREEN_W          1080
#define SCREEN_H          2400
#define AUTOBOOT_DELAY_MS 3000U
#define LOOP_INTERVAL_MS  20U

typedef enum {
  ITEM_WINDOWS = 0,
  ITEM_ANDROID,
  ITEM_LINUX,
  ITEM_SHUTDOWN,
  ITEM_REBOOT,
  ITEM_SETTINGS,
  ITEM_COUNT
} MENU_ITEM_ID;

typedef struct {
  MENU_ITEM_ID  Id;
  CONST CHAR16  *Label;
  CONST CHAR16  *BmpPath;
  EFI_GUID      BmpGuid;
  INTN          CenterX;
  INTN          CenterY;
  INTN          HitHalfW;
  INTN          HitHalfH;
} MENU_ITEM;

STATIC EFI_GUID mLinuxLoaderGuid = {
  0x8B4E9A12, 0x3C7D, 0x4F61, { 0x9E, 0x20, 0x5A, 0x1D, 0x8C, 0x4B, 0x7E, 0x90 }
};

STATIC EFI_GUID mUiAppGuid = {
  0x462CAA21, 0x7614, 0x4503, { 0x83, 0x6E, 0x8A, 0xB6, 0xF4, 0x66, 0x23, 0x31 }
};

STATIC EFI_GUID mBgBmpGuid = {
  0xA1010001, 0x1111, 0x2222, { 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01 }
};

STATIC MENU_ITEM mItems[ITEM_COUNT] = {
  {
    ITEM_WINDOWS, L"Windows", L"\\EFI\\BootMgr\\win.bmp",
    { 0xA1010002, 0x1111, 0x2222, { 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02 } },
    240, 1140, 110, 110
  },
  {
    ITEM_ANDROID, L"Android", L"\\EFI\\BootMgr\\android.bmp",
    { 0xA1010003, 0x1111, 0x2222, { 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03 } },
    540, 1140, 115, 110
  },
  {
    ITEM_LINUX, L"Linux", L"\\EFI\\BootMgr\\linux.bmp",
    { 0xA1010004, 0x1111, 0x2222, { 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04 } },
    840, 1140, 110, 110
  },
  {
    ITEM_SHUTDOWN, L"Power Off", L"\\EFI\\BootMgr\\power.bmp",
    { 0xA1010005, 0x1111, 0x2222, { 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05 } },
    425, 1375, 42, 42
  },
  {
    ITEM_REBOOT, L"Reboot", L"\\EFI\\BootMgr\\reboot.bmp",
    { 0xA1010006, 0x1111, 0x2222, { 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06 } },
    540, 1375, 42, 42
  },
  {
    ITEM_SETTINGS, L"UEFI Setup", L"\\EFI\\BootMgr\\settings.bmp",
    { 0xA1010007, 0x1111, 0x2222, { 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07 } },
    655, 1375, 42, 42
  }
};

STATIC
EFI_GRAPHICS_OUTPUT_BLT_PIXEL
MakePixel (
  IN UINT8  R,
  IN UINT8  G,
  IN UINT8  B
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Px;
  Px.Red      = R;
  Px.Green    = G;
  Px.Blue     = B;
  Px.Reserved = 0xFF;
  return Px;
}

STATIC
VOID
SetPixelSafe (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN INTN                           X,
  IN INTN                           Y,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  if (X >= 0 && X < Width && Y >= 0 && Y < Height) {
    Canvas[Y * Width + X] = Color;
  }
}

STATIC
VOID
FillRect (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN INTN                           X0,
  IN INTN                           Y0,
  IN INTN                           W,
  IN INTN                           H,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  for (INTN y = Y0; y < Y0 + H; y++) {
    for (INTN x = X0; x < X0 + W; x++) {
      SetPixelSafe (Canvas, Width, Height, x, y, Color);
    }
  }
}

STATIC
VOID
FillCircle (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN INTN                           Cx,
  IN INTN                           Cy,
  IN INTN                           Radius,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INTN R2 = Radius * Radius;
  for (INTN dy = -Radius; dy <= Radius; dy++) {
    for (INTN dx = -Radius; dx <= Radius; dx++) {
      if ((dx * dx + dy * dy) <= R2) {
        SetPixelSafe (Canvas, Width, Height, Cx + dx, Cy + dy, Color);
      }
    }
  }
}

STATIC
VOID
DrawRing (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN INTN                           Cx,
  IN INTN                           Cy,
  IN INTN                           OuterR,
  IN INTN                           InnerR,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INTN Out2 = OuterR * OuterR;
  INTN In2  = InnerR * InnerR;
  for (INTN dy = -OuterR; dy <= OuterR; dy++) {
    for (INTN dx = -OuterR; dx <= OuterR; dx++) {
      INTN d2 = dx * dx + dy * dy;
      if (d2 <= Out2 && d2 >= In2) {
        SetPixelSafe (Canvas, Width, Height, Cx + dx, Cy + dy, Color);
      }
    }
  }
}

STATIC
VOID
DrawThickLine (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN INTN                           X0,
  IN INTN                           Y0,
  IN INTN                           X1,
  IN INTN                           Y1,
  IN INTN                           Radius,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INTN Dx    = (X1 > X0) ? (X1 - X0) : (X0 - X1);
  INTN Dy    = (Y1 > Y0) ? (Y1 - Y0) : (Y0 - Y1);
  INTN Steps = (Dx > Dy) ? Dx : Dy;
  if (Steps == 0) {
    FillCircle (Canvas, Width, Height, X0, Y0, Radius, Color);
    return;
  }

  for (INTN i = 0; i <= Steps; i++) {
    INTN X = X0 + ((X1 - X0) * i) / Steps;
    INTN Y = Y0 + ((Y1 - Y0) * i) / Steps;
    FillCircle (Canvas, Width, Height, X, Y, Radius, Color);
  }
}

STATIC
BOOLEAN
PointInTriangle (
  IN INTN  Px,
  IN INTN  Py,
  IN INTN  Ax,
  IN INTN  Ay,
  IN INTN  Bx,
  IN INTN  By,
  IN INTN  Cx,
  IN INTN  Cy
  )
{
  INT64 D1 = (INT64)(Px - Bx) * (Ay - By) - (INT64)(Ax - Bx) * (Py - By);
  INT64 D2 = (INT64)(Px - Cx) * (By - Cy) - (INT64)(Bx - Cx) * (Py - Cy);
  INT64 D3 = (INT64)(Px - Ax) * (Cy - Ay) - (INT64)(Cx - Ax) * (Py - Ay);
  BOOLEAN HasNeg = (D1 < 0) || (D2 < 0) || (D3 < 0);
  BOOLEAN HasPos = (D1 > 0) || (D2 > 0) || (D3 > 0);
  return !(HasNeg && HasPos);
}

STATIC
VOID
FillTriangle (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN INTN                           Ax,
  IN INTN                           Ay,
  IN INTN                           Bx,
  IN INTN                           By,
  IN INTN                           Cx,
  IN INTN                           Cy,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INTN MinX = MIN (Ax, MIN (Bx, Cx));
  INTN MaxX = MAX (Ax, MAX (Bx, Cx));
  INTN MinY = MIN (Ay, MIN (By, Cy));
  INTN MaxY = MAX (Ay, MAX (By, Cy));

  for (INTN y = MinY; y <= MaxY; y++) {
    for (INTN x = MinX; x <= MaxX; x++) {
      if (PointInTriangle (x, y, Ax, Ay, Bx, By, Cx, Cy)) {
        SetPixelSafe (Canvas, Width, Height, x, y, Color);
      }
    }
  }
}

STATIC
VOID
RenderProceduralBackground (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL C0 = MakePixel (9, 11, 14);
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL C1 = MakePixel (28, 33, 40);
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL C2 = MakePixel (42, 49, 58);

  for (INTN y = 0; y < Height; y++) {
    for (INTN x = 0; x < Width; x++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL Px = C0;
      // Upper diagonal dark slate band matching mockup
      if ((x + y) > 760 && (x + y) < 2450) {
        Px = C1;
      }
      // Curved lower-right wave accent
      INT64 Dx = (INT64)x - 980;
      INT64 Dy = (INT64)y - 1680;
      if ((Dx * Dx + Dy * Dy) < (780LL * 780LL)) {
        Px = C2;
      }
      Canvas[y * Width + x] = Px;
    }
  }
}

STATIC
VOID
DrawProceduralIcon (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN MENU_ITEM_ID                   Id,
  IN INTN                           Cx,
  IN INTN                           Cy
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL White = MakePixel (245, 247, 250);
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Dark  = MakePixel (28, 33, 40);

  switch (Id) {
    case ITEM_WINDOWS:
      // 4-pane grid
      FillRect (Canvas, Width, Height, Cx - 76, Cy - 76, 70, 70, White);
      FillRect (Canvas, Width, Height, Cx + 6,  Cy - 76, 70, 70, White);
      FillRect (Canvas, Width, Height, Cx - 76, Cy + 6,  70, 70, White);
      FillRect (Canvas, Width, Height, Cx + 6,  Cy + 6,  70, 70, White);
      break;

    case ITEM_ANDROID:
      // Android head dome + antennae + eyes
      for (INTN dy = -78; dy <= 52; dy++) {
        for (INTN dx = -88; dx <= 88; dx++) {
          if (dy <= 0) {
            if ((dx * dx + dy * dy) <= (88 * 88)) {
              SetPixelSafe (Canvas, Width, Height, Cx + dx, Cy + 18 + dy, White);
            }
          } else if (dy <= 34) {
            SetPixelSafe (Canvas, Width, Height, Cx + dx, Cy + 18 + dy, White);
          }
        }
      }
      DrawThickLine (Canvas, Width, Height, Cx - 42, Cy - 48, Cx - 66, Cy - 86, 5, White);
      DrawThickLine (Canvas, Width, Height, Cx + 42, Cy - 48, Cx + 66, Cy - 86, 5, White);
      FillCircle (Canvas, Width, Height, Cx - 38, Cy - 14, 9, Dark);
      FillCircle (Canvas, Width, Height, Cx + 38, Cy - 14, 9, Dark);
      break;

    case ITEM_LINUX:
      // postmarketOS geometric triangle
      FillTriangle (Canvas, Width, Height, Cx, Cy - 78, Cx - 82, Cy + 64, Cx + 82, Cy + 64, White);
      FillTriangle (Canvas, Width, Height, Cx, Cy - 26, Cx - 38, Cy + 40, Cx + 38, Cy + 40, Dark);
      DrawThickLine (Canvas, Width, Height, Cx - 10, Cy - 36, Cx + 24, Cy - 10, 4, Dark);
      DrawThickLine (Canvas, Width, Height, Cx - 46, Cy + 24, Cx - 14, Cy + 42, 4, Dark);
      DrawThickLine (Canvas, Width, Height, Cx + 18, Cy + 40, Cx + 52, Cy + 18, 4, Dark);
      break;

    case ITEM_SHUTDOWN:
      DrawRing (Canvas, Width, Height, Cx, Cy, 19, 15, White);
      FillRect (Canvas, Width, Height, Cx - 6, Cy - 21, 12, 16, Dark);
      FillRect (Canvas, Width, Height, Cx - 2, Cy - 22, 4, 18, White);
      break;

    case ITEM_REBOOT:
      DrawRing (Canvas, Width, Height, Cx, Cy, 19, 15, White);
      FillRect (Canvas, Width, Height, Cx - 20, Cy - 20, 18, 16, Dark);
      FillTriangle (Canvas, Width, Height, Cx - 2, Cy - 23, Cx - 2, Cy - 11, Cx - 11, Cy - 17, White);
      break;

    case ITEM_SETTINGS:
      DrawRing (Canvas, Width, Height, Cx, Cy, 16, 7, White);
      for (INTN i = 0; i < 8; i++) {
        INTN Ox = (i == 0 || i == 4) ? 0 : ((i < 4) ? 17 : -17);
        INTN Oy = (i == 2 || i == 6) ? 0 : ((i > 2 && i < 6) ? 17 : -17);
        if ((i % 2) == 1) {
          Ox = (Ox * 7) / 10;
          Oy = (Oy * 7) / 10;
        }
        FillCircle (Canvas, Width, Height, Cx + Ox, Cy + Oy, 4, White);
      }
      break;

    default:
      break;
  }
}

STATIC
VOID
DrawSelectionHighlight (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN CONST MENU_ITEM                *Item
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Accent = MakePixel (130, 185, 255);
  INTN X0 = Item->CenterX - Item->HitHalfW;
  INTN Y0 = Item->CenterY - Item->HitHalfH;
  INTN X1 = Item->CenterX + Item->HitHalfW;
  INTN Y1 = Item->CenterY + Item->HitHalfH;

  for (INTN t = 0; t < 4; t++) {
    for (INTN x = X0 + 14; x <= X1 - 14; x++) {
      SetPixelSafe (Canvas, Width, Height, x, Y0 + t, Accent);
      SetPixelSafe (Canvas, Width, Height, x, Y1 - t, Accent);
    }
    for (INTN y = Y0 + 14; y <= Y1 - 14; y++) {
      SetPixelSafe (Canvas, Width, Height, X0 + t, y, Accent);
      SetPixelSafe (Canvas, Width, Height, X1 - t, y, Accent);
    }
  }
}

STATIC
EFI_STATUS
LoadBmpFromFat32 (
  IN  CONST CHAR16  *Path,
  OUT VOID          **Data,
  OUT UINTN         *Size
  )
{
  EFI_STATUS                       Status;
  UINTN                            Count   = 0;
  EFI_HANDLE                       *Handles = NULL;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs      = NULL;
  EFI_FILE_PROTOCOL                *Root    = NULL;
  EFI_FILE_PROTOCOL                *File    = NULL;
  EFI_FILE_INFO                    *Info    = NULL;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    return EFI_NOT_FOUND;
  }

  for (UINTN i = 0; i < Count; i++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) {
      continue;
    }
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      continue;
    }
    if (EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0))) {
      Root->Close (Root);
      continue;
    }
    Info = FileHandleGetInfo (File);
    if (Info != NULL && Info->FileSize > 0) {
      UINTN BufSz = (UINTN)Info->FileSize;
      VOID  *Buf  = AllocatePool (BufSz);
      FreePool (Info);
      if (Buf != NULL) {
        Status = File->Read (File, &BufSz, Buf);
        File->Close (File);
        Root->Close (Root);
        FreePool (Handles);
        if (!EFI_ERROR (Status)) {
          *Data = Buf;
          *Size = BufSz;
          return EFI_SUCCESS;
        }
        FreePool (Buf);
      }
    } else if (Info != NULL) {
      FreePool (Info);
    }
    File->Close (File);
    Root->Close (Root);
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
BOOLEAN
BlitCustomBmpCentered (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           CanvasW,
  IN INTN                           CanvasH,
  IN CONST CHAR16                   *FatPath,
  IN EFI_GUID                       *FvGuid,
  IN INTN                           CenterX,
  IN INTN                           CenterY,
  IN BOOLEAN                        SkipDarkBg
  )
{
  VOID                           *RawBmp   = NULL;
  UINTN                          RawSize   = 0;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BltBuf   = NULL;
  UINTN                          BltSize   = 0;
  UINTN                          ImgW      = 0;
  UINTN                          ImgH      = 0;

  if (EFI_ERROR (LoadBmpFromFat32 (FatPath, &RawBmp, &RawSize))) {
    if (EFI_ERROR (GetSectionFromAnyFv (FvGuid, EFI_SECTION_RAW, 0, &RawBmp, &RawSize))) {
      return FALSE;
    }
  }

  if (EFI_ERROR (TranslateBmpToGopBlt (RawBmp, RawSize, &BltBuf, &BltSize, &ImgH, &ImgW))) {
    FreePool (RawBmp);
    return FALSE;
  }

  INTN StartX = CenterX - ((INTN)ImgW / 2);
  INTN StartY = CenterY - ((INTN)ImgH / 2);

  for (UINTN y = 0; y < ImgH; y++) {
    for (UINTN x = 0; x < ImgW; x++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL Px = BltBuf[y * ImgW + x];
      if (SkipDarkBg && Px.Red < 18 && Px.Green < 18 && Px.Blue < 18) {
        continue;
      }
      SetPixelSafe (Canvas, CanvasW, CanvasH, StartX + (INTN)x, StartY + (INTN)y, Px);
    }
  }

  FreePool (BltBuf);
  FreePool (RawBmp);
  return TRUE;
}

STATIC
VOID
RenderScreen (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL   *Gop,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas,
  IN INTN                           Width,
  IN INTN                           Height,
  IN UINTN                          SelectedIdx
  )
{
  if (!BlitCustomBmpCentered (Canvas, Width, Height, L"\\EFI\\BootMgr\\bg.bmp", &mBgBmpGuid, Width / 2, Height / 2, FALSE)) {
    RenderProceduralBackground (Canvas, Width, Height);
  }

  for (UINTN i = 0; i < ITEM_COUNT; i++) {
    if (!BlitCustomBmpCentered (Canvas, Width, Height, mItems[i].BmpPath, &mItems[i].BmpGuid, mItems[i].CenterX, mItems[i].CenterY, TRUE)) {
      DrawProceduralIcon (Canvas, Width, Height, mItems[i].Id, mItems[i].CenterX, mItems[i].CenterY);
    }
  }

  DrawSelectionHighlight (Canvas, Width, Height, &mItems[SelectedIdx]);

  Gop->Blt (
         Gop,
         Canvas,
         EfiBltBufferToVideo,
         0,
         0,
         0,
         0,
         (UINTN)Width,
         (UINTN)Height,
         0
         );
}

STATIC
EFI_STATUS
LaunchFvApplication (
  IN CONST EFI_GUID  *AppGuid,
  IN CHAR16          *Description
  )
{
  EFI_STATUS                         Status;
  EFI_LOADED_IMAGE_PROTOCOL          *LoadedImage = NULL;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FileNode;
  EFI_DEVICE_PATH_PROTOCOL           *DevicePath  = NULL;
  EFI_BOOT_MANAGER_LOAD_OPTION       Option;

  Status = gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EfiInitializeFwVolDevicepathNode (&FileNode, AppGuid);
  DevicePath = DevicePathFromHandle (LoadedImage->DeviceHandle);
  if (DevicePath == NULL) {
    return EFI_NOT_FOUND;
  }

  DevicePath = AppendDevicePathNode (DevicePath, (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
  if (DevicePath == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = EfiBootManagerInitializeLoadOption (
             &Option,
             LoadOptionNumberUnassigned,
             LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE,
             Description,
             DevicePath,
             NULL,
             0
             );
  FreePool (DevicePath);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EfiBootManagerBoot (&Option);
  Status = Option.Status;
  EfiBootManagerFreeLoadOption (&Option);
  return Status;
}

STATIC
VOID
ExecuteMenuAction (
  IN MENU_ITEM_ID  Id
  )
{
  switch (Id) {
    case ITEM_WINDOWS:
    case ITEM_ANDROID:
    case ITEM_LINUX:
      LaunchFvApplication (&mLinuxLoaderGuid, L"Boot Linux / Android");
      break;

    case ITEM_SHUTDOWN:
      gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
      break;

    case ITEM_REBOOT:
      gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
      break;

    case ITEM_SETTINGS:
      LaunchFvApplication (&mUiAppGuid, L"Boot Manager");
      break;

    default:
      break;
  }
}

EFI_STATUS
EFIAPI
AstolfoBootMgrMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                     Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL   *Gop         = NULL;
  EFI_ABSOLUTE_POINTER_PROTOCOL  *Touch       = NULL;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Canvas      = NULL;
  UINTN                          SelectedIdx  = ITEM_ANDROID;
  UINTN                          AutoBootElapsedMs = 0;
  BOOLEAN                        AutoBootEnabled = TRUE;

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (EFI_ERROR (Status) || Gop == NULL) {
    Print (L"[AstolfoBootMgr] GOP not found: %r\n", Status);
    return Status;
  }

  // Optional touch protocol (will become active once touch DXE driver is added)
  gBS->LocateProtocol (&gEfiAbsolutePointerProtocolGuid, NULL, (VOID **)&Touch);

  INTN Width  = (INTN)Gop->Mode->Info->HorizontalResolution;
  INTN Height = (INTN)Gop->Mode->Info->VerticalResolution;
  if (Width == 0 || Height == 0) {
    Width  = SCREEN_W;
    Height = SCREEN_H;
  }

  Canvas = AllocatePages (EFI_SIZE_TO_PAGES ((UINTN)Width * (UINTN)Height * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL)));
  if (Canvas == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  RenderScreen (Gop, Canvas, Width, Height, SelectedIdx);
  Print (L"[AstolfoBootMgr] Auto-booting Android/Linux in %u seconds; input opens the menu.\n",
         AUTOBOOT_DELAY_MS / 1000U);

  while (TRUE) {
    EFI_INPUT_KEY Key;
    if (gST->ConIn != NULL && !EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      AutoBootEnabled = FALSE;
      if (Key.ScanCode == SCAN_UP || Key.ScanCode == SCAN_LEFT) {
        SelectedIdx = (SelectedIdx == 0) ? (ITEM_COUNT - 1) : (SelectedIdx - 1);
        RenderScreen (Gop, Canvas, Width, Height, SelectedIdx);
      } else if (Key.ScanCode == SCAN_DOWN || Key.ScanCode == SCAN_RIGHT) {
        SelectedIdx = (SelectedIdx + 1) % ITEM_COUNT;
        RenderScreen (Gop, Canvas, Width, Height, SelectedIdx);
      } else if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
        ExecuteMenuAction (mItems[SelectedIdx].Id);
        RenderScreen (Gop, Canvas, Width, Height, SelectedIdx);
      }
    }

    if (Touch != NULL) {
      EFI_ABSOLUTE_POINTER_STATE TouchState;
      if (!EFI_ERROR (Touch->GetState (Touch, &TouchState)) &&
          (TouchState.ActiveButtons & EFI_ABSP_TouchActive) != 0)
      {
        AutoBootEnabled = FALSE;
        INTN Tx = (INTN)((TouchState.CurrentX * (UINT64)Width) / Touch->Mode->AbsoluteMaxX);
        INTN Ty = (INTN)((TouchState.CurrentY * (UINT64)Height) / Touch->Mode->AbsoluteMaxY);
        for (UINTN i = 0; i < ITEM_COUNT; i++) {
          if (Tx >= (mItems[i].CenterX - mItems[i].HitHalfW) &&
              Tx <= (mItems[i].CenterX + mItems[i].HitHalfW) &&
              Ty >= (mItems[i].CenterY - mItems[i].HitHalfH) &&
              Ty <= (mItems[i].CenterY + mItems[i].HitHalfH))
          {
            SelectedIdx = i;
            RenderScreen (Gop, Canvas, Width, Height, SelectedIdx);
            gBS->Stall (150000);
            ExecuteMenuAction (mItems[SelectedIdx].Id);
            RenderScreen (Gop, Canvas, Width, Height, SelectedIdx);
            break;
          }
        }
      }
    }

    if (AutoBootEnabled) {
      if (AutoBootElapsedMs >= AUTOBOOT_DELAY_MS) {
        AutoBootEnabled = FALSE;
        Print (L"[AstolfoBootMgr] No input received; launching the default Android/Linux entry.\n");
        ExecuteMenuAction (ITEM_ANDROID);
        RenderScreen (Gop, Canvas, Width, Height, SelectedIdx);
      } else {
        AutoBootElapsedMs += LOOP_INTERVAL_MS;
      }
    }

    gBS->Stall (LOOP_INTERVAL_MS * 1000U);
  }
}
