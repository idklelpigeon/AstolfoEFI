#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiLib.h>
#include <Library/PrintLib.h>
#include <Library/FdtLib.h>
#include <Library/FileHandleLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/MemoryMapLib.h>
#include <Protocol/SimpleTextIn.h>

#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Guid/Fdt.h>

STATIC
CONST CHAR8 *
GetFdtRejectionReason (
  IN VOID   *Blob,
  IN UINTN  BlobSize
  );

#define ANDROID_BOOT_MAGIC       "ANDROID!"
#define ANDROID_BOOT_MAGIC_SIZE  8
#define VENDOR_BOOT_MAGIC        "VNDRBOOT"
#define VENDOR_BOOT_MAGIC_SIZE   8
#define ARM64_IMAGE_MAGIC        0x644d5241U
#define SAMSUNG_DT_HEADER_SIZE   64
#define FDT_EXTRA_SPACE                 0x3000U
#define FDT_OVERLAY_EXTRA_SPACE          0x20000U
#define SKIP_DTBO_APPLY                 1
#define USE_SBOOT_LIVE_DTB_DIRECTLY     1
#define SBOOT_LIVE_DTB_ADDR             0x9DE40000ULL
#define SBOOT_LIVE_DTB_MAX              0x00100000U
#define ARM64_IMAGE_HEADER_SIZE         64U
#define ARM64_IMAGE_TEXT_OFFSET_OFFSET  0x08U
#define ARM64_KERNEL_ALIGNMENT         0x00200000ULL
#define ARM64_INITRD_WINDOW_ALIGNMENT  0x40000000ULL
#define ARM64_INITRD_WINDOW_MAX_SIZE   0x800000000ULL
#define BOOTCONFIG_MAGIC               "#BOOTCONFIG\n"
#define BOOTCONFIG_MAGIC_SIZE          12U
#define BOOTCONFIG_TRAILER_SIZE        20U
#define ARM64_PHYSICAL_ADDRESS_LIMIT   0x0001000000000000ULL
//
// o1s low-DRAM Linux payload slots. KernelBase is a load-address anchor;
// the first 0x80000 bytes [0x80000000, 0x80080000) are never allocated,
// written, zeroed, or cache-maintained. The 0x90000000-0x9fffffff
// bootloader/UEFI window remains excluded.
//
#define O1S_LINUX_SAFE_DRAM_BASE         0x80080000ULL
#define O1S_LINUX_SAFE_DRAM_LIMIT        0x90000000ULL
#define O1S_LINUX_KERNEL_BASE            0x80000000ULL
#define O1S_LINUX_INITRD_BASE             0x84000000ULL
#define O1S_LINUX_DTB_BASE                0x86000000ULL
#define FDT_HEADER_SIZE                 40U
#define DT_TABLE_MAGIC_BYTES            { 0xD7, 0xB7, 0xAB, 0x1E }
#define DT_TABLE_HEADER_MIN_SIZE        32U
#define DT_TABLE_ENTRY_MIN_SIZE         32U

#pragma pack(1)
typedef struct {
  UINT32  Magic;
  UINT32  TotalSize;
  UINT32  HeaderSize;
  UINT32  DtEntrySize;
  UINT32  DtEntryCount;
  UINT32  DtEntriesOffset;
  UINT32  PageSize;
  UINT32  Version;
} ANDROID_DT_TABLE_HEADER;

typedef struct {
  UINT32  DtSize;
  UINT32  DtOffset;
  UINT32  Id;
  UINT32  Rev;
  UINT32  Custom[4];
} ANDROID_DT_TABLE_ENTRY;
#pragma pack()

#pragma pack(1)
typedef struct {
  UINT8   Magic[ANDROID_BOOT_MAGIC_SIZE];
  UINT32  KernelSize;
  UINT32  RamdiskSize;
  UINT32  OsVersion;
  UINT32  HeaderSize;
  UINT32  Reserved[4];
  UINT32  HeaderVersion;
  CHAR8   Cmdline[1536];
} BOOT_IMG_HDR_V3;

typedef struct {
  UINT8   Magic[VENDOR_BOOT_MAGIC_SIZE];
  UINT32  HeaderVersion;
  UINT32  PageSize;
  UINT32  KernelAddr;
  UINT32  RamdiskAddr;
  UINT32  VendorRamdiskSize;
  CHAR8   Cmdline[2048];
  UINT32  TagsAddr;
  CHAR8   Name[16];
  UINT32  HeaderSize;
  UINT32  DtbSize;
  UINT64  DtbAddr;
} VENDOR_BOOT_HDR_V3;

typedef struct {
  VENDOR_BOOT_HDR_V3  V3;
  UINT32              VendorRamdiskTableSize;
  UINT32              VendorRamdiskTableEntryNum;
  UINT32              VendorRamdiskTableEntrySize;
  UINT32              BootconfigSize;
} VENDOR_BOOT_HDR_V4;

#pragma pack()

typedef struct {
  UINT32  Code0;
  UINT32  Code1;
  UINT64  TextOffset;
  UINT64  ImageSize;
  UINT64  Flags;
  UINT64  Reserved2;
  UINT64  Reserved3;
  UINT64  Reserved4;
  UINT32  Magic;
  UINT32  Reserved5;
} ARM64_IMAGE_HEADER;

STATIC CONST CHAR8 *mSbootLiveDtbSource = "not resolved";
STATIC UINTN        mSbootLiveDtbCapacity = 0;

VOID EFIAPI Arm64MaskInterrupts (VOID);
VOID EFIAPI Arm64LinuxBoot (
  IN VOID                 *KernelEntry,
  IN VOID                 *DeviceTree,
  IN EFI_PHYSICAL_ADDRESS FrameBufferBase,
  IN UINT32               FrameBufferWidth,
  IN UINT32               FrameBufferHeight,
  IN UINT32               FrameBufferBpp
  );

STATIC
VOID
ConnectAllStorageControllers (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       HandleCount = 0;
  EFI_HANDLE  *Handles    = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] No BlockIo handles found: %r\n", Status);
    return;
  }

  Print (L"[LinuxLoader] Connecting %u BlockIo handles...\n", (UINT32)HandleCount);
  for (UINTN i = 0; i < HandleCount; i++) {
    gBS->ConnectController (Handles[i], NULL, NULL, TRUE);
  }

  FreePool (Handles);
}

STATIC
EFI_STATUS
ReadGptPartition (
  IN  CONST CHAR16  *PartName,
  IN  UINTN         MaxBytes,
  OUT VOID          **OutBuffer,
  OUT UINTN         *OutSize
  )
{
  EFI_STATUS                   Status;
  UINTN                        HandleCount = 0;
  EFI_HANDLE                   *Handles    = NULL;
  EFI_PARTITION_INFO_PROTOCOL  *PartInfo   = NULL;
  EFI_BLOCK_IO_PROTOCOL        *BlockIo    = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiPartitionInfoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (UINTN i = 0; i < HandleCount; i++) {
    Status = gBS->HandleProtocol (Handles[i], &gEfiPartitionInfoProtocolGuid, (VOID **)&PartInfo);
    if (EFI_ERROR (Status) || (PartInfo->Type != PARTITION_TYPE_GPT)) {
      continue;
    }

    if (StrCmp (PartInfo->Info.Gpt.PartitionName, PartName) != 0) {
      continue;
    }

    Status = gBS->HandleProtocol (Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
    if (EFI_ERROR (Status) || (BlockIo->Media == NULL) || !BlockIo->Media->MediaPresent) {
      continue;
    }

    UINTN BlockSize  = BlockIo->Media->BlockSize;
    UINTN TotalBytes = (UINTN)(BlockIo->Media->LastBlock + 1) * BlockSize;
    UINTN ReadBytes  = (MaxBytes > 0 && MaxBytes < TotalBytes) ? ALIGN_VALUE (MaxBytes, BlockSize) : TotalBytes;

    VOID *Buffer = AllocatePages (EFI_SIZE_TO_PAGES (ReadBytes));
    if (Buffer == NULL) {
      FreePool (Handles);
      return EFI_OUT_OF_RESOURCES;
    }

    Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 0, ReadBytes, Buffer);
    FreePool (Handles);
    if (EFI_ERROR (Status)) {
      FreePages (Buffer, EFI_SIZE_TO_PAGES (ReadBytes));
      return Status;
    }

    *OutBuffer = Buffer;
    *OutSize   = ReadBytes;
    return EFI_SUCCESS;
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
VOID
DumpAvailableGptPartitions (
  VOID
  )
{
  EFI_STATUS                   Status;
  UINTN                        HandleCount = 0;
  EFI_HANDLE                   *Handles    = NULL;
  EFI_PARTITION_INFO_PROTOCOL  *PartInfo   = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiPartitionInfoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] GPT PartitionInfo handles: 0 (%r)\n", Status);
    return;
  }

  Print (L"[LinuxLoader] Found %u GPT partitions:\n ", (UINT32)HandleCount);
  for (UINTN i = 0; i < HandleCount; i++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiPartitionInfoProtocolGuid, (VOID **)&PartInfo)) &&
        PartInfo->Type == PARTITION_TYPE_GPT)
    {
      Print (L" %s", PartInfo->Info.Gpt.PartitionName);
    }
  }
  Print (L"\n");
  FreePool (Handles);
}

STATIC
EFI_STATUS
ReadFileFromAnyFs (
  IN  CONST CHAR16  *FilePath,
  OUT VOID          **OutBuffer,
  OUT UINTN         *OutSize
  )
{
  EFI_STATUS                       Status;
  UINTN                            HandleCount = 0;
  EFI_HANDLE                       *Handles    = NULL;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs         = NULL;
  EFI_FILE_PROTOCOL                *Root       = NULL;
  EFI_FILE_PROTOCOL                *File       = NULL;
  EFI_FILE_INFO                    *FileInfo   = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (UINTN i = 0; i < HandleCount; i++) {
    Status = gBS->HandleProtocol (Handles[i], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = Root->Open (Root, &File, (CHAR16 *)FilePath, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      Root->Close (Root);
      continue;
    }

    FileInfo = FileHandleGetInfo (File);
    if (FileInfo == NULL || FileInfo->FileSize == 0) {
      if (FileInfo != NULL) {
        FreePool (FileInfo);
      }
      File->Close (File);
      Root->Close (Root);
      continue;
    }

    UINTN Size = (UINTN)FileInfo->FileSize;
    VOID  *Buf = AllocatePages (EFI_SIZE_TO_PAGES (Size));
    FreePool (FileInfo);
    if (Buf == NULL) {
      File->Close (File);
      Root->Close (Root);
      FreePool (Handles);
      return EFI_OUT_OF_RESOURCES;
    }

    Status = File->Read (File, &Size, Buf);
    File->Close (File);
    Root->Close (Root);
    if (!EFI_ERROR (Status)) {
      FreePool (Handles);
      *OutBuffer = Buf;
      *OutSize   = Size;
      return EFI_SUCCESS;
    }

    FreePages (Buf, EFI_SIZE_TO_PAGES (Size));
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
VOID *
ValidateFdtAtAddress (
  IN VOID   *Blob,
  IN UINTN  BlobSize
  )
{
  STATIC CONST UINT8 FdtMagic[4] = { 0xD0, 0x0D, 0xFE, 0xED };
  UINTN TotalSize;

  if ((Blob == NULL) || (BlobSize < FDT_HEADER_SIZE) ||
      (CompareMem (Blob, FdtMagic, sizeof (FdtMagic)) != 0) ||
      (FdtCheckHeader (Blob) != 0))
  {
    return NULL;
  }

  TotalSize = FdtTotalSize (Blob);
  if ((TotalSize < FDT_HEADER_SIZE) || (TotalSize > BlobSize)) {
    return NULL;
  }

  return Blob;
}

STATIC
VOID *
FindValidFdt (
  IN  VOID   *Blob,
  IN  UINTN  BlobSize
  )
{
  VOID *OffsetBlob;

  if (ValidateFdtAtAddress (Blob, BlobSize) != NULL) {
    return Blob;
  }

  // Samsung DTB images can have a 64-byte wrapper before the FDT.
  if ((Blob != NULL) && (BlobSize > SAMSUNG_DT_HEADER_SIZE)) {
    OffsetBlob = (UINT8 *)Blob + SAMSUNG_DT_HEADER_SIZE;
    return ValidateFdtAtAddress (OffsetBlob, BlobSize - SAMSUNG_DT_HEADER_SIZE);
  }

  return NULL;
}


STATIC
VOID *
LocateSbootLiveFdt (
  VOID
  )
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR Region;
  VOID                         *Candidate;
  UINTN                        Index;
  CHAR8                        LiveDtbRegionName[] = "Live DTB";

  // Resolve the DTB reservation from the platform memory map that also
  // prevents UEFI allocations from overwriting S-Boot's original live tree.
  ZeroMem (&Region, sizeof (Region));
  Status = LocateMemoryRegionByName (LiveDtbRegionName, &Region);
  if (!EFI_ERROR (Status) &&
      (Region.Address != 0) &&
      (Region.Address <= MAX_UINTN) &&
      (Region.Length >= FDT_HEADER_SIZE) &&
      (Region.Length <= MAX_UINTN) &&
      (Region.MemoryType == EfiReservedMemoryType))
  {
    Candidate = FindValidFdt (
                  (VOID *)(UINTN)Region.Address,
                  (UINTN)Region.Length
                  );
    if (Candidate != NULL) {
      mSbootLiveDtbSource = "MemoryMapLib: Live DTB reserved region";
      mSbootLiveDtbCapacity = (UINTN)(Region.Length -
                                     ((UINT64)(UINTN)Candidate - Region.Address));
      Print (L"[LinuxLoader] S-Boot live DTB resolved from platform memory map: base=0x%lx size=0x%lx totalsize=0x%x.\n",
             Region.Address, Region.Length, (UINT32)FdtTotalSize (Candidate));
      return Candidate;
    }
  }

  // Retain the known Exynos reservation as a fallback if platform lookup
  // metadata is unavailable during early boot.
  Candidate = FindValidFdt (
                (VOID *)(UINTN)SBOOT_LIVE_DTB_ADDR,
                SBOOT_LIVE_DTB_MAX
                );
  if (Candidate != NULL) {
    mSbootLiveDtbSource = "fixed Exynos S-Boot address";
    mSbootLiveDtbCapacity = (UINTN)(SBOOT_LIVE_DTB_MAX -
                                   ((UINT64)(UINTN)Candidate - SBOOT_LIVE_DTB_ADDR));
    Print (L"[LinuxLoader] S-Boot live DTB found at reserved address 0x%lx (totalsize=0x%x).\n",
           (UINT64)(UINTN)Candidate, (UINT32)FdtTotalSize (Candidate));
    return Candidate;
  }

  // Some firmware revisions also publish the live DTB in the EFI system
  // configuration table. Accept it only after validating the FDT header.
  if ((gST != NULL) && (gST->ConfigurationTable != NULL)) {
    for (Index = 0; Index < gST->NumberOfTableEntries; Index++) {
      if (CompareMem (
            &gST->ConfigurationTable[Index].VendorGuid,
            &gFdtTableGuid,
            sizeof (EFI_GUID)
            ) != 0)
      {
        continue;
      }

      Candidate = FindValidFdt (
                    gST->ConfigurationTable[Index].VendorTable,
                    SBOOT_LIVE_DTB_MAX
                    );
      if (Candidate != NULL) {
        mSbootLiveDtbSource = "EFI configuration table: FDT GUID";
        mSbootLiveDtbCapacity = FdtTotalSize (Candidate);
        Print (L"[LinuxLoader] S-Boot live DTB found in EFI configuration table at 0x%lx (totalsize=0x%x).\n",
               (UINT64)(UINTN)Candidate, (UINT32)FdtTotalSize (Candidate));
        return Candidate;
      }
    }
  }

  Print (L"[LinuxLoader] S-Boot live DTB was not found at 0x%lx or in EFI configuration tables.\n",
         SBOOT_LIVE_DTB_ADDR);
  return NULL;
}

STATIC
BOOLEAN
IsAndroidDtTable (
  IN CONST VOID  *Blob,
  IN UINTN       BlobSize
  )
{
  STATIC CONST UINT8 DtTableMagic[4] = DT_TABLE_MAGIC_BYTES;

  return (Blob != NULL) && (BlobSize >= sizeof (DtTableMagic)) &&
         (CompareMem (Blob, DtTableMagic, sizeof (DtTableMagic)) == 0);
}


STATIC
UINT32
ReadBigEndian32 (
  IN CONST VOID  *Buffer
  )
{
  CONST UINT8 *Bytes = (CONST UINT8 *)Buffer;

  return ((UINT32)Bytes[0] << 24) |
         ((UINT32)Bytes[1] << 16) |
         ((UINT32)Bytes[2] << 8)  |
         (UINT32)Bytes[3];
}

STATIC
BOOLEAN
FdtStringListsHaveCommonItem (
  IN VOID  *FirstFdt,
  IN VOID  *SecondFdt,
  IN CONST CHAR8 *PropertyName
  )
{
  INT32 FirstSize;
  INT32 SecondSize;
  CONST UINT8 *First;
  CONST UINT8 *Second;
  UINTN FirstOffset;
  UINTN SecondOffset;
  UINTN FirstLength;
  UINTN SecondLength;
  UINTN Scan;

  First = FdtGetProp (FirstFdt, 0, PropertyName, &FirstSize);
  Second = FdtGetProp (SecondFdt, 0, PropertyName, &SecondSize);
  if ((First == NULL) || (Second == NULL) || (FirstSize <= 0) || (SecondSize <= 0)) {
    return FALSE;
  }

  for (FirstOffset = 0; FirstOffset < (UINTN)FirstSize; FirstOffset += FirstLength + 1) {
    FirstLength = 0;
    for (Scan = FirstOffset; Scan < (UINTN)FirstSize && First[Scan] != '\0'; Scan++) {
      FirstLength++;
    }
    if ((Scan >= (UINTN)FirstSize) || (FirstLength == 0)) {
      return FALSE;
    }

    for (SecondOffset = 0; SecondOffset < (UINTN)SecondSize; SecondOffset += SecondLength + 1) {
      SecondLength = 0;
      for (Scan = SecondOffset; Scan < (UINTN)SecondSize && Second[Scan] != '\0'; Scan++) {
        SecondLength++;
      }
      if ((Scan >= (UINTN)SecondSize) || (SecondLength == 0)) {
        return FALSE;
      }

      if ((FirstLength == SecondLength) &&
          (CompareMem (First + FirstOffset, Second + SecondOffset, FirstLength) == 0))
      {
        return TRUE;
      }
    }
  }

  return FALSE;
}

STATIC
CONST CHAR8 *
GetFdtFirstRootString (
  IN VOID        *Fdt,
  IN CONST CHAR8 *PropertyName
  )
{
  INT32        PropertySize;
  CONST CHAR8  *Property;
  UINTN        Index;

  if (Fdt == NULL) {
    return NULL;
  }

  Property = FdtGetProp (Fdt, 0, PropertyName, &PropertySize);
  if ((Property == NULL) || (PropertySize <= 1)) {
    return NULL;
  }

  for (Index = 0; Index < (UINTN)PropertySize; Index++) {
    if (Property[Index] == '\0') {
      return (Index > 0) ? Property : NULL;
    }
  }

  return NULL;
}

STATIC
BOOLEAN
GetFdtRootU32Variants (
  IN  VOID        *Fdt,
  IN  CONST CHAR8 *PropertyName,
  OUT UINT32      *RawValue,
  OUT UINT32      *SwappedValue
  )
{
  INT32       PropertySize;
  CONST VOID  *Property;

  if ((Fdt == NULL) || (RawValue == NULL) || (SwappedValue == NULL)) {
    return FALSE;
  }

  Property = FdtGetProp (Fdt, 0, PropertyName, &PropertySize);
  if ((Property == NULL) || (PropertySize != sizeof (UINT32))) {
    return FALSE;
  }

  CopyMem (RawValue, Property, sizeof (*RawValue));
  *SwappedValue = SwapBytes32 (*RawValue);
  return TRUE;
}

STATIC
INT32
ScoreMatchingRootU32Property (
  IN VOID        *CandidateFdt,
  IN VOID        *LiveFdt,
  IN CONST CHAR8 *CandidateProperty,
  IN CONST CHAR8 *LiveProperty,
  IN INT32       MatchScore,
  IN INT32       MismatchPenalty
  )
{
  UINT32 CandidateRaw;
  UINT32 CandidateSwapped;
  UINT32 LiveRaw;
  UINT32 LiveSwapped;

  if (!GetFdtRootU32Variants (CandidateFdt, CandidateProperty,
                              &CandidateRaw, &CandidateSwapped) ||
      !GetFdtRootU32Variants (LiveFdt, LiveProperty, &LiveRaw, &LiveSwapped))
  {
    return 0;
  }

  // Zero-valued board IDs/revisions are placeholders, not a mismatch signal.
  if ((CandidateRaw == 0) || (LiveRaw == 0)) {
    return 0;
  }

  if ((CandidateRaw == LiveRaw) || (CandidateRaw == LiveSwapped) ||
      (CandidateSwapped == LiveRaw) || (CandidateSwapped == LiveSwapped))
  {
    return MatchScore;
  }

  return -MismatchPenalty;
}

STATIC
INT32
ScoreTableIdentityAgainstLiveFdt (
  IN VOID        *LiveFdt,
  IN UINT32      EntryValueRaw,
  IN UINT32      EntryValueSwapped,
  IN CONST CHAR8 *FirstProperty,
  IN CONST CHAR8 *SecondProperty,
  IN CONST CHAR8 *ThirdProperty,
  IN INT32       MatchScore,
  IN INT32       MismatchPenalty
  )
{
  CONST CHAR8 *PropertyNames[3];
  UINT32      PropertyRaw;
  UINT32      PropertySwapped;
  BOOLEAN     FoundProperty;
  UINTN       Index;

  if ((EntryValueRaw == 0) && (EntryValueSwapped == 0)) {
    return 0;
  }

  PropertyNames[0] = FirstProperty;
  PropertyNames[1] = SecondProperty;
  PropertyNames[2] = ThirdProperty;
  FoundProperty = FALSE;

  for (Index = 0; Index < ARRAY_SIZE (PropertyNames); Index++) {
    if ((PropertyNames[Index] == NULL) ||
        !GetFdtRootU32Variants (LiveFdt, PropertyNames[Index],
                                &PropertyRaw, &PropertySwapped))
    {
      continue;
    }

    if ((PropertyRaw == 0) || (PropertySwapped == 0)) {
      continue;
    }

    FoundProperty = TRUE;
    if ((EntryValueRaw == PropertyRaw) ||
        (EntryValueRaw == PropertySwapped) ||
        (EntryValueSwapped == PropertyRaw) ||
        (EntryValueSwapped == PropertySwapped))
    {
      return MatchScore;
    }
  }

  return FoundProperty ? -MismatchPenalty : 0;
}

STATIC
INT32
ScoreFdtAgainstLiveSbootFdt (
  IN VOID    *CandidateFdt,
  IN VOID    *LiveFdt,
  IN UINT32  EntryIdRaw,
  IN UINT32  EntryIdSwapped,
  IN UINT32  EntryRevRaw,
  IN UINT32  EntryRevSwapped
  )
{
  INT32 Score;

  Score = 0;

  // DTBO overlays may identify the board with root model/compatible strings
  // rather than Android DT_TABLE id/rev fields.
  if (FdtStringListsHaveCommonItem (CandidateFdt, LiveFdt, "compatible")) {
    Score += 4000;
  }
  if (FdtStringListsHaveCommonItem (CandidateFdt, LiveFdt, "model")) {
    Score += 2500;
  }

  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "samsung,board_id", "samsung,board_id", 2400, 4800);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "samsung,board_id", "id", 1800, 3600);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "id", "samsung,board_id", 1800, 3600);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "id", "id", 1600, 3200);

  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "samsung,board_rev", "samsung,board_rev", 3200, 6400);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "samsung,board_rev", "samsung,rev", 2800, 5600);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "samsung,board_rev", "rev", 2400, 4800);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "samsung,rev", "samsung,board_rev", 2800, 5600);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "samsung,rev", "samsung,rev", 2800, 5600);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "rev", "samsung,board_rev", 2400, 4800);
  Score += ScoreMatchingRootU32Property (
             CandidateFdt, LiveFdt, "rev", "rev", 2000, 4000);

  Score += ScoreTableIdentityAgainstLiveFdt (
             LiveFdt, EntryIdRaw, EntryIdSwapped,
             "id", "samsung,board_id", NULL, 1800, 3600);
  Score += ScoreTableIdentityAgainstLiveFdt (
             LiveFdt, EntryRevRaw, EntryRevSwapped,
             "rev", "samsung,rev", "samsung,board_rev", 3000, 6000);

  return Score;
}

STATIC
EFI_STATUS
SelectFdtFromAndroidDtTable (
  IN  CONST CHAR8 *TableName,
  IN  VOID    *DtTableBlob,
  IN  UINTN   DtTableBlobSize,
  IN  VOID    *LiveFdt,
  OUT VOID    **SelectedFdt,
  OUT UINTN   *SelectedFdtSize,
  OUT UINT32  *SelectedIndex,
  OUT CHAR8   *Diagnostic,
  IN  UINTN   DiagnosticSize
  )
{
  ANDROID_DT_TABLE_HEADER *Header;
  ANDROID_DT_TABLE_ENTRY  *Entry;
  UINT8                   *EntryBytes;
  UINT32                  TotalSize;
  UINT32                  HeaderSize;
  UINT32                  EntrySize;
  UINT32                  EntryCount;
  UINT32                  EntriesOffset;
  UINT32                  TableVersion;
  UINTN                   EntriesEnd;
  UINT32                  Index;
  UINT32                  DtSize;
  UINT32                  DtOffset;
  UINT32                  EntryIdRaw;
  UINT32                  EntryRevRaw;
  UINT32                  EntryIdSwapped;
  UINT32                  EntryRevSwapped;
  VOID                    *CandidateBlob;
  VOID                    *CandidateFdt;
  INT32                   FdtHeaderStatus;
  UINTN                   CandidateTotalSize;
  CONST CHAR8             *ModelString;
  CONST CHAR8             *CompatibleString;
  CONST CHAR8             *RejectionReason;
  VOID                    *BestFdt;
  UINTN                   BestFdtSize;
  UINT32                  BestIndex;
  INT32                   Score;
  INT32                   BestScore;
  BOOLEAN                 BestTied;

  if ((TableName == NULL) || (DtTableBlob == NULL) || (SelectedFdt == NULL) ||
      (SelectedFdtSize == NULL) || (SelectedIndex == NULL) ||
      (Diagnostic == NULL) || (DiagnosticSize == 0))
  {
    return EFI_INVALID_PARAMETER;
  }

  *SelectedFdt = NULL;
  *SelectedFdtSize = 0;
  *SelectedIndex = MAX_UINT32;
  Diagnostic[0] = '\0';

  if (!IsAndroidDtTable (DtTableBlob, DtTableBlobSize) ||
      (DtTableBlobSize < DT_TABLE_HEADER_MIN_SIZE))
  {
    AsciiSPrint (Diagnostic, DiagnosticSize, "not an Android DT_TABLE header");
    return EFI_UNSUPPORTED;
  }

  Header = (ANDROID_DT_TABLE_HEADER *)DtTableBlob;
  TotalSize = ReadBigEndian32 (&Header->TotalSize);
  HeaderSize = ReadBigEndian32 (&Header->HeaderSize);
  EntrySize = ReadBigEndian32 (&Header->DtEntrySize);
  EntryCount = ReadBigEndian32 (&Header->DtEntryCount);
  EntriesOffset = ReadBigEndian32 (&Header->DtEntriesOffset);
  TableVersion = ReadBigEndian32 (&Header->Version);

  if ((TotalSize < DT_TABLE_HEADER_MIN_SIZE) ||
      (TotalSize > DtTableBlobSize) ||
      (HeaderSize < DT_TABLE_HEADER_MIN_SIZE) ||
      (HeaderSize > TotalSize) ||
      (EntrySize < DT_TABLE_ENTRY_MIN_SIZE) ||
      (EntryCount == 0) ||
      (EntriesOffset < HeaderSize) ||
      (EntriesOffset > TotalSize) ||
      ((UINTN)EntryCount > ((UINTN)TotalSize - (UINTN)EntriesOffset) / (UINTN)EntrySize))
  {
    AsciiSPrint (
      Diagnostic,
      DiagnosticSize,
      "%a DT_TABLE header bounds invalid: total=0x%x header=0x%x entry_size=0x%x count=%u entries=0x%x blob=0x%lx",
      TableName, TotalSize, HeaderSize, EntrySize, EntryCount, EntriesOffset, (UINT64)DtTableBlobSize
      );
    Print (L"[LinuxLoader] %a\n", Diagnostic);
    return EFI_COMPROMISED_DATA;
  }

  EntriesEnd = (UINTN)EntriesOffset + ((UINTN)EntryCount * (UINTN)EntrySize);
  Print (L"[LinuxLoader] %a DT_TABLE: total=0x%x header=0x%x entry_size=0x%x count=%u entries_offset=0x%x entries_end=0x%lx page_size=0x%x version=%u\n",
         TableName,
         TotalSize, HeaderSize, EntrySize, EntryCount, EntriesOffset,
         (UINT64)EntriesEnd, ReadBigEndian32 (&Header->PageSize), TableVersion);
  Print (L"[LinuxLoader] %a DT_TABLE entry scan (candidate offsets are relative to DT_TABLE start):\n",
         TableName);

  BestFdt = NULL;
  BestFdtSize = 0;
  BestIndex = MAX_UINT32;
  BestScore = -MAX_INT32;
  BestTied = FALSE;

  for (Index = 0; Index < EntryCount; Index++) {
    EntryBytes = (UINT8 *)DtTableBlob + EntriesOffset + ((UINTN)Index * (UINTN)EntrySize);
    Entry = (ANDROID_DT_TABLE_ENTRY *)EntryBytes;
    DtSize = ReadBigEndian32 (&Entry->DtSize);
    DtOffset = ReadBigEndian32 (&Entry->DtOffset);
    CopyMem (&EntryIdRaw, &Entry->Id, sizeof (EntryIdRaw));
    CopyMem (&EntryRevRaw, &Entry->Rev, sizeof (EntryRevRaw));
    EntryIdSwapped = SwapBytes32 (EntryIdRaw);
    EntryRevSwapped = SwapBytes32 (EntryRevRaw);

    CandidateBlob = NULL;
    CandidateFdt = NULL;
    FdtHeaderStatus = -9999; // Bounds prevented a safe FdtCheckHeader call.
    CandidateTotalSize = 0;
    ModelString = NULL;
    CompatibleString = NULL;

    if ((DtOffset >= EntriesEnd) &&
        ((UINTN)DtOffset <= (UINTN)TotalSize) &&
        ((UINTN)DtSize <= ((UINTN)TotalSize - (UINTN)DtOffset)) &&
        (DtSize >= FDT_HEADER_SIZE))
    {
      CandidateBlob = (UINT8 *)DtTableBlob + DtOffset;
      FdtHeaderStatus = FdtCheckHeader (CandidateBlob);
      if (FdtHeaderStatus == 0) {
        CandidateTotalSize = FdtTotalSize (CandidateBlob);
        if ((CandidateTotalSize >= FDT_HEADER_SIZE) &&
            (CandidateTotalSize <= DtSize))
        {
          CandidateFdt = CandidateBlob;
          ModelString = GetFdtFirstRootString (CandidateFdt, "model");
          CompatibleString = GetFdtFirstRootString (CandidateFdt, "compatible");
        }
      }
    }

    Print (L"[LinuxLoader] %a[%u] hdr=%d dt_size=0x%x dt_offset=0x%x id_raw=%08x id_swap=%08x rev_raw=%08x rev_swap=%08x model=%a compatible=%a ",
           TableName, Index, FdtHeaderStatus, DtSize, DtOffset,
           EntryIdRaw, EntryIdSwapped, EntryRevRaw, EntryRevSwapped,
           (ModelString != NULL) ? ModelString : "-",
           (CompatibleString != NULL) ? CompatibleString : "-");

    if (CandidateFdt == NULL) {
      RejectionReason = (CandidateBlob != NULL) ?
                        GetFdtRejectionReason (CandidateBlob, DtSize) :
                        "entry bounds or dt_size prevented safe FDT validation";
      Print (L"candidate=REJECTED reason=%a totalsize=0x%lx\n",
             RejectionReason, (UINT64)CandidateTotalSize);
      continue;
    }

    if ((EntryCount == 1) || (LiveFdt == NULL)) {
      Score = 0;
    } else {
      Score = ScoreFdtAgainstLiveSbootFdt (
                CandidateFdt, LiveFdt,
                EntryIdRaw, EntryIdSwapped, EntryRevRaw, EntryRevSwapped
                );
    }

    Print (L"candidate=VALID totalsize=0x%x match_score=%d%s\n",
           (UINT32)FdtTotalSize (CandidateFdt),
           Score,
           (EntryCount == 1) ? L" (single-entry table)" :
           ((LiveFdt == NULL) ? L" (no valid live S-Boot FDT)" : L""));

    // Keep the first structurally valid entry when the table has no usable
    // board metadata. Positive model/compatible/id/revision matches replace
    // it; explicit non-zero identity conflicts remain rejectable.
    if (BestFdt == NULL) {
      BestFdt = CandidateFdt;
      BestFdtSize = DtSize;
      BestIndex = Index;
      BestScore = Score;
      BestTied = FALSE;
      continue;
    }

    if (Score > BestScore) {
      BestFdt = CandidateFdt;
      BestFdtSize = DtSize;
      BestIndex = Index;
      BestScore = Score;
      BestTied = FALSE;
    } else if ((Score > 0) && (Score == BestScore)) {
      BestTied = TRUE;
    }
  }

  if ((BestFdt == NULL) || (BestScore < 0)) {
    AsciiSPrint (Diagnostic, DiagnosticSize,
                 "%a DT_TABLE v%u: no structurally valid non-conflicting FDT entry (count=%u; live S-Boot FDT %a)",
                 TableName, TableVersion, EntryCount, (LiveFdt != NULL) ? "available" : "unavailable");
    Print (L"[LinuxLoader] %a\n", Diagnostic);
    return EFI_NOT_FOUND;
  }

  if ((EntryCount > 1) && (BestScore > 0) && BestTied) {
    AsciiSPrint (Diagnostic, DiagnosticSize,
                 "%a DT_TABLE v%u: ambiguous board match across %u entries (best_score=%d tied=%u); refusing conflicting revisions",
                 TableName, TableVersion, EntryCount, BestScore, BestTied ? 1U : 0U);
    Print (L"[LinuxLoader] %a\n", Diagnostic);
    return EFI_NOT_FOUND;
  }

  if ((EntryCount > 1) && (BestScore == 0)) {
    Print (L"[LinuxLoader] %a DT_TABLE: no non-zero board identity matched; retaining first structurally valid entry %u rather than rejecting zero id/rev metadata.\n",
           TableName, BestIndex);
  }

  *SelectedFdt = BestFdt;
  *SelectedFdtSize = BestFdtSize;
  *SelectedIndex = BestIndex;
  EntryBytes = (UINT8 *)DtTableBlob + EntriesOffset + ((UINTN)BestIndex * (UINTN)EntrySize);
  Entry = (ANDROID_DT_TABLE_ENTRY *)EntryBytes;
  CopyMem (&EntryIdRaw, &Entry->Id, sizeof (EntryIdRaw));
  CopyMem (&EntryRevRaw, &Entry->Rev, sizeof (EntryRevRaw));
  AsciiSPrint (
    Diagnostic,
    DiagnosticSize,
    "%a DT_TABLE v%u selected entry %u/%u id=0x%08x(raw=0x%08x swap=0x%08x) rev=0x%08x(raw=0x%08x swap=0x%08x) dt_size=0x%x score=%d%a",
    TableName, TableVersion, BestIndex, EntryCount,
    ReadBigEndian32 (&Entry->Id), EntryIdRaw, SwapBytes32 (EntryIdRaw),
    ReadBigEndian32 (&Entry->Rev), EntryRevRaw, SwapBytes32 (EntryRevRaw),
    (UINT32)BestFdtSize, BestScore,
    (BestScore == 0) ? " (first valid: no identity metadata)" : ""
    );
  Print (L"[LinuxLoader] %a DT_TABLE SELECTED: index=%u/%u score=%d slice_size=0x%lx FDT totalsize=0x%x\n",
         TableName, BestIndex, EntryCount, BestScore, (UINT64)BestFdtSize, (UINT32)FdtTotalSize (BestFdt));
  Print (L"[LinuxLoader] %a\n", Diagnostic);
  return EFI_SUCCESS;
}

STATIC
CONST CHAR8 *
GetFdtRejectionReason (
  IN VOID   *Blob,
  IN UINTN  BlobSize
  )
{
  STATIC CONST UINT8 FdtMagic[4] = { 0xD0, 0x0D, 0xFE, 0xED };
  UINTN CandidateOffset;
  UINTN CandidateSize;
  VOID  *Candidate;
  UINTN TotalSize;
  INT32 HeaderStatus;

  if (Blob == NULL) {
    return "DTB buffer is NULL";
  }
  if (IsAndroidDtTable (Blob, BlobSize)) {
    return "payload starts with Android DT_TABLE magic 0xd7b7ab1e, not a raw FDT";
  }
  if (BlobSize < FDT_HEADER_SIZE) {
    return "payload is shorter than the 40-byte FDT header";
  }

  for (UINTN Attempt = 0; Attempt < 2; Attempt++) {
    CandidateOffset = (Attempt == 0) ? 0 : SAMSUNG_DT_HEADER_SIZE;
    if (CandidateOffset > BlobSize) {
      continue;
    }

    CandidateSize = BlobSize - CandidateOffset;
    if (CandidateSize < FDT_HEADER_SIZE) {
      continue;
    }

    Candidate = (UINT8 *)Blob + CandidateOffset;
    if (CompareMem (Candidate, FdtMagic, sizeof (FdtMagic)) != 0) {
      continue;
    }

    HeaderStatus = FdtCheckHeader (Candidate);
    if (HeaderStatus != 0) {
      return (Attempt == 0) ?
             "FDT magic found at +0x0 but FdtCheckHeader rejected it" :
             "FDT magic found at +0x40 but FdtCheckHeader rejected it";
    }

    TotalSize = FdtTotalSize (Candidate);
    if ((TotalSize < FDT_HEADER_SIZE) || (TotalSize > CandidateSize)) {
      return (Attempt == 0) ?
             "FDT at +0x0 has an invalid totalsize for dtb_size" :
             "FDT at +0x40 has an invalid totalsize for the remaining dtb_size";
    }

    return "FDT validation succeeded";
  }

  return "FDT magic 0xd00dfeed not found at payload offsets +0x0 or +0x40";
}

STATIC
BOOLEAN
CmdlineContainsToken (
  IN CONST CHAR8  *Cmdline,
  IN CONST CHAR8  *Token
  )
{
  UINTN CmdlineLength;
  UINTN TokenLength;

  if ((Cmdline == NULL) || (Token == NULL) || (Token[0] == '\0')) {
    return FALSE;
  }

  CmdlineLength = AsciiStrLen (Cmdline);
  TokenLength   = AsciiStrLen (Token);
  if (TokenLength > CmdlineLength) {
    return FALSE;
  }

  for (UINTN Index = 0; Index <= CmdlineLength - TokenLength; Index++) {
    if (CompareMem (Cmdline + Index, Token, TokenLength) != 0) {
      continue;
    }

    if ((Index > 0) && (Cmdline[Index - 1] != ' ') && (Cmdline[Index - 1] != '\t')) {
      continue;
    }

    if ((Cmdline[Index + TokenLength] == '\0') ||
        (Cmdline[Index + TokenLength] == ' ') ||
        (Cmdline[Index + TokenLength] == '\t'))
    {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
EFI_STATUS
AppendCmdlineToken (
  IN OUT CHAR8       *Cmdline,
  IN     UINTN       CmdlineCapacity,
  IN     CONST CHAR8 *Token
  )
{
  UINTN CmdlineLength;
  UINTN TokenLength;
  UINTN RequiredLength;
  BOOLEAN AddSpace;

  if ((Cmdline == NULL) || (Token == NULL) || (CmdlineCapacity < 2)) {
    return EFI_INVALID_PARAMETER;
  }

  CmdlineLength = AsciiStrLen (Cmdline);
  TokenLength   = AsciiStrLen (Token);
  AddSpace      = (CmdlineLength > 0) &&
                  (Cmdline[CmdlineLength - 1] != ' ') &&
                  (Cmdline[CmdlineLength - 1] != '\t');
  RequiredLength = TokenLength + (AddSpace ? 1U : 0U) + 1U;

  if ((CmdlineLength >= CmdlineCapacity) ||
      (RequiredLength > CmdlineCapacity - CmdlineLength))
  {
    return EFI_BUFFER_TOO_SMALL;
  }

  if (AddSpace) {
    Cmdline[CmdlineLength++] = ' ';
  }

  CopyMem (Cmdline + CmdlineLength, Token, TokenLength);
  Cmdline[CmdlineLength + TokenLength] = '\0';
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NormalizeNormalBootArgs (
  IN OUT CHAR8  *Cmdline,
  IN     UINTN  CmdlineCapacity
  )
{
  CHAR8       *Normalized;
  UINTN       ReadOffset;
  UINTN       WriteOffset;
  UINTN       CmdlineLength;
  UINTN       TokenStart;
  UINTN       TokenLength;
  UINTN       RemovedRecoveryTokens;
  UINTN       ForceNormalPrefixLength;
  BOOLEAN     KeepToken;
  EFI_STATUS  Status;

  if ((Cmdline == NULL) || (CmdlineCapacity < 2)) {
    return EFI_INVALID_PARAMETER;
  }

  Normalized = AllocateZeroPool (CmdlineCapacity);
  if (Normalized == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  ForceNormalPrefixLength = AsciiStrLen ("androidboot.force_normal_boot=");
  CmdlineLength = AsciiStrLen (Cmdline);
  ReadOffset = 0;
  WriteOffset = 0;
  RemovedRecoveryTokens = 0;

  while (ReadOffset < CmdlineLength) {
    while ((ReadOffset < CmdlineLength) &&
           ((Cmdline[ReadOffset] == ' ') || (Cmdline[ReadOffset] == '\t')))
    {
      ReadOffset++;
    }
    if (ReadOffset >= CmdlineLength) {
      break;
    }

    TokenStart = ReadOffset;
    while ((ReadOffset < CmdlineLength) &&
           (Cmdline[ReadOffset] != ' ') && (Cmdline[ReadOffset] != '\t'))
    {
      ReadOffset++;
    }
    TokenLength = ReadOffset - TokenStart;

    KeepToken = TRUE;
    if (((TokenLength == AsciiStrLen ("bootmode=2")) &&
         (CompareMem (Cmdline + TokenStart, "bootmode=2", TokenLength) == 0)) ||
        ((TokenLength == AsciiStrLen ("androidboot.bootmode=recovery")) &&
         (CompareMem (Cmdline + TokenStart, "androidboot.bootmode=recovery", TokenLength) == 0)) ||
        ((TokenLength >= ForceNormalPrefixLength) &&
         (CompareMem (Cmdline + TokenStart, "androidboot.force_normal_boot=",
                      ForceNormalPrefixLength) == 0)))
    {
      KeepToken = FALSE;
      RemovedRecoveryTokens++;
    }

    if (KeepToken) {
      if (WriteOffset > 0) {
        if (WriteOffset >= CmdlineCapacity - 1) {
          FreePool (Normalized);
          return EFI_BUFFER_TOO_SMALL;
        }
        Normalized[WriteOffset++] = ' ';
      }

      if ((WriteOffset >= CmdlineCapacity) ||
          (TokenLength >= CmdlineCapacity - WriteOffset))
      {
        FreePool (Normalized);
        return EFI_BUFFER_TOO_SMALL;
      }

      CopyMem (Normalized + WriteOffset, Cmdline + TokenStart, TokenLength);
      WriteOffset += TokenLength;
    }
  }

  Status = AppendCmdlineToken (
             Normalized,
             CmdlineCapacity,
             "androidboot.force_normal_boot=1"
             );
  if (EFI_ERROR (Status)) {
    FreePool (Normalized);
    return Status;
  }

  ZeroMem (Cmdline, CmdlineCapacity);
  CopyMem (Cmdline, Normalized, AsciiStrSize (Normalized));
  FreePool (Normalized);

  Print (L"[LinuxLoader] Normal boot arguments enforced: removed %u recovery/override token(s); androidboot.force_normal_boot=1.\n",
         (UINT32)RemovedRecoveryTokens);
  return EFI_SUCCESS;
}

STATIC
UINT32
CalculateBootconfigChecksum (
  IN CONST UINT8  *Buffer,
  IN UINTN        Size
  )
{
  UINT32 Sum = 0;

  for (UINTN Index = 0; Index < Size; Index++) {
    Sum += Buffer[Index];
  }

  return Sum;
}

STATIC
VOID
WriteLittleEndian32 (
  OUT VOID   *Buffer,
  IN  UINT32 Value
  )
{
  UINT8 *Bytes = (UINT8 *)Buffer;

  Bytes[0] = (UINT8)(Value & 0xFF);
  Bytes[1] = (UINT8)((Value >> 8) & 0xFF);
  Bytes[2] = (UINT8)((Value >> 16) & 0xFF);
  Bytes[3] = (UINT8)((Value >> 24) & 0xFF);
}

STATIC
EFI_STATUS
PatchMemoryNodeFromUefiMap (
  IN VOID  *Fdt
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize     = 0;
  EFI_MEMORY_DESCRIPTOR  *MemMap     = NULL;
  UINTN                  MapKey      = 0;
  UINTN                  DescSize    = 0;
  UINT32                 DescVersion = 0;

  Status = gBS->GetMemoryMap (&MapSize, MemMap, &MapKey, &DescSize, &DescVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return Status;
  }

  MapSize += 2 * DescSize;
  MemMap   = AllocatePool (MapSize);
  if (MemMap == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->GetMemoryMap (&MapSize, MemMap, &MapKey, &DescSize, &DescVersion);
  if (EFI_ERROR (Status)) {
    FreePool (MemMap);
    return Status;
  }

  INTN OldMem = FdtSubnodeOffset (Fdt, 0, "memory");
  if (OldMem >= 0) {
    FdtDelNode (Fdt, OldMem);
  }

  INTN MemNode = FdtAddSubnode (Fdt, 0, "memory");
  if (MemNode < 0) {
    FreePool (MemMap);
    return EFI_DEVICE_ERROR;
  }

  FdtSetPropString (Fdt, MemNode, "device_type", "memory");

  UINTN EntryCount = MapSize / DescSize;
  for (UINTN i = 0; i < EntryCount; i++) {
    EFI_MEMORY_DESCRIPTOR *Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)MemMap + (i * DescSize));
    if (Desc->Type == EfiConventionalMemory ||
        Desc->Type == EfiBootServicesCode ||
        Desc->Type == EfiBootServicesData ||
        Desc->Type == EfiLoaderCode ||
        Desc->Type == EfiLoaderData)
    {
      UINT64 Reg[2];
      Reg[0] = CpuToFdt64 (Desc->PhysicalStart);
      Reg[1] = CpuToFdt64 (Desc->NumberOfPages * EFI_PAGE_SIZE);
      FdtAppendProp (Fdt, MemNode, "reg", Reg, sizeof (Reg));
    }
  }

  FreePool (MemMap);
  return EFI_SUCCESS;
}


STATIC
EFI_STATUS
AllocateFixedConventionalPages (
  IN  UINT64  Base,
  IN  UINTN   BufferSize,
  OUT VOID    **Buffer,
  OUT UINTN   *AllocatedSize
  )
{
  EFI_STATUS             Status;
  EFI_PHYSICAL_ADDRESS   AllocationBase;
  EFI_MEMORY_DESCRIPTOR  *MemoryMap;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  DescriptorSize;
  UINTN                  EntryCount;
  UINTN                  Pages;
  UINTN                  Index;
  UINT64                 AllocationBytes;
  UINT64                 RangeEnd;
  UINT64                 DescriptorEnd;
  UINT32                 DescriptorVersion;
  BOOLEAN                IsConventional;

  if ((Buffer == NULL) || (AllocatedSize == NULL) || (BufferSize == 0) ||
      (Base < O1S_LINUX_SAFE_DRAM_BASE) ||
      ((Base & (EFI_PAGE_SIZE - 1)) != 0) ||
      (Base > MAX_UINTN) ||
      (BufferSize > MAX_UINTN - (EFI_PAGE_SIZE - 1)))
  {
    return EFI_INVALID_PARAMETER;
  }

  Pages = EFI_SIZE_TO_PAGES (BufferSize);
  if ((Pages == 0) || ((UINT64)Pages > (MAX_UINT64 / EFI_PAGE_SIZE))) {
    return EFI_BAD_BUFFER_SIZE;
  }

  AllocationBytes = (UINT64)Pages * EFI_PAGE_SIZE;
  if ((Base > MAX_UINT64 - AllocationBytes) ||
      (Base + AllocationBytes > O1S_LINUX_SAFE_DRAM_LIMIT))
  {
    Print (L"[LinuxLoader] Fixed payload [0x%lx,+0x%lx) leaves safe low DRAM [0x%lx,0x%lx).\n",
           Base, AllocationBytes, O1S_LINUX_SAFE_DRAM_BASE, O1S_LINUX_SAFE_DRAM_LIMIT);
    return EFI_ACCESS_DENIED;
  }
  RangeEnd = Base + AllocationBytes;

  // Refuse fixed placement unless the complete page-rounded range is still
  // conventional DRAM in the live UEFI map. HypLoaderDxe's EfiReservedMemory
  // allocation and any PEI/firmware carveout therefore cannot be overwritten.
  MapSize = 0;
  Status = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (DescriptorSize < sizeof (EFI_MEMORY_DESCRIPTOR)) ||
      (DescriptorSize > MAX_UINTN / 2))
  {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  if (MapSize > MAX_UINTN - (2 * DescriptorSize)) {
    return EFI_OUT_OF_RESOURCES;
  }
  MapSize += 2 * DescriptorSize;
  MemoryMap = AllocatePool (MapSize);
  if (MemoryMap == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->GetMemoryMap (&MapSize, MemoryMap, &MapKey, &DescriptorSize, &DescriptorVersion);
  if (EFI_ERROR (Status) || (DescriptorSize < sizeof (EFI_MEMORY_DESCRIPTOR))) {
    FreePool (MemoryMap);
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  IsConventional = FALSE;
  EntryCount = MapSize / DescriptorSize;
  for (Index = 0; Index < EntryCount; Index++) {
    EFI_MEMORY_DESCRIPTOR *Descriptor;

    Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)MemoryMap + Index * DescriptorSize);
    if ((Descriptor->Type != EfiConventionalMemory) || (Descriptor->NumberOfPages == 0) ||
        (Descriptor->NumberOfPages > (MAX_UINT64 / EFI_PAGE_SIZE)))
    {
      continue;
    }

    if (Descriptor->PhysicalStart > MAX_UINT64 - Descriptor->NumberOfPages * EFI_PAGE_SIZE) {
      continue;
    }
    DescriptorEnd = Descriptor->PhysicalStart + Descriptor->NumberOfPages * EFI_PAGE_SIZE;
    if ((Base >= Descriptor->PhysicalStart) && (RangeEnd <= DescriptorEnd)) {
      IsConventional = TRUE;
      break;
    }
  }

  FreePool (MemoryMap);
  if (!IsConventional) {
    Print (L"[LinuxLoader] Refusing fixed range [0x%lx,0x%lx): not wholly EfiConventionalMemory; every page of the S-Boot load slot must be free in the live UEFI map.\n",
           Base, RangeEnd);
    return EFI_ACCESS_DENIED;
  }

  AllocationBase = Base;
  Status = gBS->AllocatePages (AllocateAddress, EfiLoaderData, Pages, &AllocationBase);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] AllocateAddress(0x%lx, %u pages) failed: %r\n",
           Base, (UINT32)Pages, Status);
    return Status;
  }

  if (AllocationBase != Base) {
    gBS->FreePages (AllocationBase, Pages);
    return EFI_DEVICE_ERROR;
  }

  *Buffer = (VOID *)(UINTN)Base;
  *AllocatedSize = (UINTN)AllocationBytes;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
AllocateLinuxKernelImage (
  IN CONST VOID *SourceImage,
  IN UINTN SourceSize,
  OUT VOID **KernelImage,
  OUT UINTN *KernelMemorySize,
  OUT UINT64 *TextOffset,
  OUT UINT64 *ImageSize,
  OUT UINT64 *KernelBase
  )
{
  EFI_STATUS Status;
  ARM64_IMAGE_HEADER *Header;
  UINT64 RequiredImageSize;
  UINT64 AllocationSize;
  UINT64 KernelEntry;
  UINT64 AlignedImageBase;
  UINTN AllocatedBytes;
  VOID *AllocationBuffer;
  UINT64 ImageCopySize;

  if ((SourceImage == NULL) || (KernelImage == NULL) ||
      (KernelMemorySize == NULL) || (TextOffset == NULL) ||
      (ImageSize == NULL) || (KernelBase == NULL) ||
      (SourceSize < ARM64_IMAGE_HEADER_SIZE))
  {
    return EFI_INVALID_PARAMETER;
  }

  Header = (ARM64_IMAGE_HEADER *)(UINTN)SourceImage;
  if (Header->Magic != ARM64_IMAGE_MAGIC) {
    Print (L"[LinuxLoader] Invalid ARM64 Image magic: 0x%08x\n", Header->Magic);
    return EFI_UNSUPPORTED;
  }

  // ARM64 Image.text_offset is the little-endian u64 at header offset 0x08.
  CopyMem (
    TextOffset,
    (CONST UINT8 *)SourceImage + ARM64_IMAGE_TEXT_OFFSET_OFFSET,
    sizeof (*TextOffset)
    );
  *ImageSize = Header->ImageSize;
  Print (L"[LinuxLoader] ARM64 Image header: text_offset@0x08=0x%lx image_size=0x%lx.\n",
         *TextOffset, *ImageSize);
  if (*ImageSize == 0) {
    Print (L"[LinuxLoader] image_size=0 legacy Image cannot be safely sized for BSS.\n");
    return EFI_UNSUPPORTED;
  }
  if (*ImageSize < ARM64_IMAGE_HEADER_SIZE) {
    Print (L"[LinuxLoader] image_size is smaller than the ARM64 Image header: 0x%lx\n", *ImageSize);
    return EFI_UNSUPPORTED;
  }
  if ((*ImageSize > MAX_UINTN) || (*TextOffset > MAX_UINTN)) {
    Print (L"[LinuxLoader] ARM64 Image exceeds the addressable size_t range.\n");
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Header->Flags & BIT0) != 0) {
    Print (L"[LinuxLoader] Big-endian ARM64 kernel is unsupported.\n");
    return EFI_UNSUPPORTED;
  }
  if ((*TextOffset & (EFI_PAGE_SIZE - 1)) != 0) {
    Print (L"[LinuxLoader] Invalid text_offset alignment: 0x%lx\n", *TextOffset);
    return EFI_UNSUPPORTED;
  }
  if (*TextOffset > MAX_UINT64 - *ImageSize) {
    return EFI_BAD_BUFFER_SIZE;
  }

  RequiredImageSize = (*ImageSize > (UINT64)SourceSize) ?
                      *ImageSize : (UINT64)SourceSize;
  Print (L"[LinuxLoader] Kernel allocation size: max(file=0x%lx, header_image_size=0x%lx) = 0x%lx.\n",
         (UINT64)SourceSize, *ImageSize, RequiredImageSize);
  AlignedImageBase = O1S_LINUX_KERNEL_BASE;
  if ((AlignedImageBase & (ARM64_KERNEL_ALIGNMENT - 1)) != 0) {
    Print (L"[LinuxLoader] Configured ARM64 Image base 0x%lx is not 2MiB-aligned.\n",
           AlignedImageBase);
    return EFI_UNSUPPORTED;
  }

  if (AlignedImageBase > MAX_UINT64 - *TextOffset) {
    return EFI_BAD_BUFFER_SIZE;
  }
  KernelEntry = AlignedImageBase + *TextOffset;
  if ((KernelEntry < AlignedImageBase) ||
      (KernelEntry > MAX_UINT64 - RequiredImageSize) ||
      (RequiredImageSize > MAX_UINT64 - (EFI_PAGE_SIZE - 1)))
  {
    return EFI_BAD_BUFFER_SIZE;
  }

  // Allocate only the actual Image range at KernelEntry. KernelBase remains
  // the 2MiB-aligned ARM64 Image base used to derive KernelEntry; the
  // text_offset prefix is deliberately left unallocated and untouched.
  AllocationSize = (RequiredImageSize + EFI_PAGE_SIZE - 1) &
                   ~((UINT64)EFI_PAGE_SIZE - 1);

  if ((KernelEntry < O1S_LINUX_SAFE_DRAM_BASE) ||
      (KernelEntry > MAX_UINT64 - AllocationSize) ||
      (KernelEntry + AllocationSize > O1S_LINUX_INITRD_BASE))
  {
    Print (L"[LinuxLoader] Kernel Image does not fit before the fixed initrd slot.\n");
    return EFI_OUT_OF_RESOURCES;
  }

  if ((Header->Flags & BIT3) != 0 &&
      ((KernelEntry >= ARM64_PHYSICAL_ADDRESS_LIMIT) ||
       (RequiredImageSize > ARM64_PHYSICAL_ADDRESS_LIMIT - KernelEntry)))
  {
    Print (L"[LinuxLoader] Kernel Image exceeds the ARM64 physical address limit.\n");
    return EFI_UNSUPPORTED;
  }

  Status = AllocateFixedConventionalPages (
             KernelEntry,
             (UINTN)AllocationSize,
             &AllocationBuffer,
             &AllocatedBytes
             );
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] Could not reserve fixed KernelBase 0x%lx: %r\n",
           O1S_LINUX_KERNEL_BASE, Status);
    return Status;
  }

  *KernelImage = AllocationBuffer;
  ImageCopySize = (SourceSize < RequiredImageSize) ? SourceSize : RequiredImageSize;

  // Deliberately do not copy, zero, or cache-maintain [KernelBase, KernelEntry).
  // Only the actual ARM64 Image range is written and cleaned.
  CopyMem (*KernelImage, SourceImage, (UINTN)ImageCopySize);
  if (RequiredImageSize > ImageCopySize) {
    ZeroMem ((UINT8 *)*KernelImage + (UINTN)ImageCopySize,
             (UINTN)(RequiredImageSize - ImageCopySize));
  }
  if ((UINT64)SourceSize > RequiredImageSize) {
    Print (L"[LinuxLoader] Ignoring %lu trailing kernel bytes beyond image_size.\n",
           (UINT64)SourceSize - RequiredImageSize);
  }

  *KernelMemorySize = (UINTN)RequiredImageSize;
  *KernelBase = AlignedImageBase;

  Print (L"[LinuxLoader] Fixed kernel placement: KernelBase=0x%lx KernelEntry=0x%lx image_size=0x%lx allocation=0x%lx\n",
         *KernelBase, KernelEntry, *ImageSize, (UINT64)AllocatedBytes);
  Print (L"[LinuxLoader] text_offset prefix [0x%lx,0x%lx) was not allocated or touched by LinuxLoader.\n",
         *KernelBase, KernelEntry);
  Print (L"[LinuxLoader] Kernel write/cache range: [0x%lx,0x%lx) file_size=0x%lx memory_size=0x%lx.\n",
         KernelEntry, KernelEntry + RequiredImageSize,
         (UINT64)SourceSize, RequiredImageSize);
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
RangesOverlap (
  IN UINT64 FirstStart,
  IN UINT64 FirstSize,
  IN UINT64 SecondStart,
  IN UINT64 SecondSize
  )
{
  UINT64 FirstEnd;
  UINT64 SecondEnd;

  if ((FirstSize == 0) || (SecondSize == 0)) {
    return FALSE;
  }
  if ((FirstStart > MAX_UINT64 - FirstSize) ||
      (SecondStart > MAX_UINT64 - SecondSize))
  {
    return TRUE;
  }

  FirstEnd  = FirstStart + FirstSize;
  SecondEnd = SecondStart + SecondSize;
  return (FirstStart < SecondEnd) && (SecondStart < FirstEnd);
}

STATIC
BOOLEAN
IsWithinSafeLowDram (
  IN UINT64 Start,
  IN UINT64 Size
  )
{
  if ((Size == 0) || (Start > MAX_UINT64 - Size)) {
    return FALSE;
  }

  return (Start >= O1S_LINUX_SAFE_DRAM_BASE) &&
         ((Start + Size) <= O1S_LINUX_SAFE_DRAM_LIMIT);
}

STATIC
UINT64
DecodeFdtU64 (
  IN CONST UINT8 *Bytes
  )
{
  return ((UINT64)Bytes[0] << 56) |
         ((UINT64)Bytes[1] << 48) |
         ((UINT64)Bytes[2] << 40) |
         ((UINT64)Bytes[3] << 32) |
         ((UINT64)Bytes[4] << 24) |
         ((UINT64)Bytes[5] << 16) |
         ((UINT64)Bytes[6] << 8)  |
         (UINT64)Bytes[7];
}

STATIC
VOID
LogChosenU64Property (
  IN VOID        *Fdt,
  IN INTN        Chosen,
  IN CONST CHAR8 *PropertyName
  )
{
  INT32       PropertySize;
  CONST UINT8 *Property;

  Property = FdtGetProp (Fdt, Chosen, PropertyName, &PropertySize);
  if (Property == NULL) {
    Print (L"[LinuxLoader] /chosen/%a: absent\n", PropertyName);
  } else if (PropertySize == sizeof (UINT64)) {
    Print (L"[LinuxLoader] /chosen/%a: existing=0x%lx (will be replaced)\n",
           PropertyName, DecodeFdtU64 (Property));
  } else {
    Print (L"[LinuxLoader] /chosen/%a: existing property has %d bytes (will be replaced)\n",
           PropertyName, PropertySize);
  }
}

STATIC
EFI_STATUS
ValidatePayloadPlacement (
  IN UINT64 KernelBase,
  IN UINT64 TextOffset,
  IN VOID   *KernelImage,
  IN UINTN  KernelSize,
  IN VOID   *InitrdBuffer,
  IN UINTN  InitrdSize,
  IN VOID   *DeviceTree,
  IN UINTN  DeviceTreeSize
  )
{
  UINT64 KernelLoadAddress;
  UINT64 KernelEnd;
  UINT64 KernelAllocationSize;
  UINT64 KernelAlignedRangeSize;
  UINT64 InitrdStart = 0;
  UINT64 InitrdEnd   = 0;
  UINT64 FdtStart;
  UINT64 FdtEnd;
  UINT64 WindowBase;
  UINT64 RangeEnd;
  UINT64 InitrdWindowBase;
  BOOLEAN DirectLiveDtb;

  if ((KernelImage == NULL) || (KernelSize == 0) ||
      (DeviceTree == NULL) || (DeviceTreeSize == 0) ||
      (TextOffset > MAX_UINT64 - KernelSize))
  {
    return EFI_INVALID_PARAMETER;
  }

  KernelLoadAddress = KernelBase + TextOffset;
  if ((KernelBase != O1S_LINUX_KERNEL_BASE) ||
      (KernelLoadAddress < O1S_LINUX_SAFE_DRAM_BASE) ||
      (KernelLoadAddress > MAX_UINT64 - KernelSize) ||
      (KernelSize > MAX_UINT64 - (EFI_PAGE_SIZE - 1)))
  {
    Print (L"[LinuxLoader] Kernel Image range violates the S-Boot low-memory layout.\n");
    return EFI_ACCESS_DENIED;
  }

  KernelAllocationSize = (KernelSize + EFI_PAGE_SIZE - 1) &
                         ~((UINT64)EFI_PAGE_SIZE - 1);
  if (TextOffset > MAX_UINT64 - KernelAllocationSize) {
    return EFI_INVALID_PARAMETER;
  }
  KernelAlignedRangeSize = TextOffset + KernelAllocationSize;
  if (!IsWithinSafeLowDram (KernelLoadAddress, KernelAllocationSize) ||
      (KernelBase < O1S_LINUX_KERNEL_BASE) ||
      (KernelBase > MAX_UINT64 - KernelAlignedRangeSize) ||
      (KernelBase + KernelAlignedRangeSize > O1S_LINUX_SAFE_DRAM_LIMIT))
  {
    Print (L"[LinuxLoader] Kernel Image pages are not inside safe low DRAM.\n");
    return EFI_ACCESS_DENIED;
  }

  if (KernelLoadAddress != (UINT64)(UINTN)KernelImage) {
    Print (L"[LinuxLoader] Kernel entry does not equal base + text_offset.\n");
    return EFI_INVALID_PARAMETER;
  }
  if (KernelLoadAddress > MAX_UINT64 - KernelSize) {
    return EFI_INVALID_PARAMETER;
  }
  KernelEnd = KernelLoadAddress + KernelSize;

  FdtStart = (UINT64)(UINTN)DeviceTree;
  if (FdtStart > MAX_UINT64 - DeviceTreeSize) {
    return EFI_INVALID_PARAMETER;
  }
  FdtEnd = FdtStart + DeviceTreeSize;
  DirectLiveDtb =
    (USE_SBOOT_LIVE_DTB_DIRECTLY != 0) &&
    (FdtStart >= SBOOT_LIVE_DTB_ADDR) &&
    (FdtStart < (SBOOT_LIVE_DTB_ADDR + SBOOT_LIVE_DTB_MAX)) &&
    (DeviceTreeSize <= (SBOOT_LIVE_DTB_ADDR + SBOOT_LIVE_DTB_MAX - FdtStart));

  if ((InitrdBuffer == NULL) != (InitrdSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  if (InitrdBuffer != NULL) {
    InitrdStart = (UINT64)(UINTN)InitrdBuffer;
    if (InitrdStart > MAX_UINT64 - InitrdSize) {
      return EFI_INVALID_PARAMETER;
    }
    InitrdEnd = InitrdStart + InitrdSize;
  }

  // The actual Linux Image begins at KernelEntry (KernelBase + text_offset).
  // [0x80000000, KernelEntry) is deliberately never allocated or touched.
  // Normal mode uses the low-DRAM DTB slot; direct A/B mode can use the
  // original S-Boot FDT in its explicitly reserved high-DRAM region.
  if (DirectLiveDtb) {
    Print (L"[LinuxLoader] Direct S-Boot DTB range accepted: [0x%lx,0x%lx).\n",
           FdtStart, FdtEnd);
  } else if ((FdtStart != O1S_LINUX_DTB_BASE) ||
             ((FdtStart & (ARM64_KERNEL_ALIGNMENT - 1)) != 0) ||
             !IsWithinSafeLowDram (FdtStart, DeviceTreeSize))
  {
    Print (L"[LinuxLoader] Kernel/DTB placement violates the o1s safe low-DRAM layout.\n");
    return EFI_ACCESS_DENIED;
  }

  if (InitrdBuffer != NULL &&
      ((InitrdStart != O1S_LINUX_INITRD_BASE) ||
       !IsWithinSafeLowDram (InitrdStart, InitrdSize)))
  {
    Print (L"[LinuxLoader] Initrd placement violates the o1s safe low-DRAM layout.\n");
    return EFI_ACCESS_DENIED;
  }

  // The kernel allocation starts at KernelEntry; the text_offset prefix
  // is not part of the kernel's writable range.
  if (RangesOverlap (KernelBase, KernelAlignedRangeSize, FdtStart, DeviceTreeSize) ||
      RangesOverlap (KernelLoadAddress, KernelAllocationSize, FdtStart, DeviceTreeSize))
  {
    Print (L"[LinuxLoader] DTB overlaps the aligned kernel/Image allocation span.\n");
    return EFI_ACCESS_DENIED;
  }

  if (InitrdBuffer != NULL) {
    if (RangesOverlap (KernelBase, KernelAlignedRangeSize, InitrdStart, InitrdSize) ||
        RangesOverlap (KernelLoadAddress, KernelAllocationSize, InitrdStart, InitrdSize))
    {
      Print (L"[LinuxLoader] Ramdisk overlaps the aligned kernel/Image allocation span.\n");
      return EFI_ACCESS_DENIED;
    }
    if (RangesOverlap (InitrdStart, InitrdSize, FdtStart, DeviceTreeSize)) {
      Print (L"[LinuxLoader] Ramdisk overlaps the DTB allocation.\n");
      return EFI_ACCESS_DENIED;
    }

    WindowBase = KernelLoadAddress & ~(ARM64_INITRD_WINDOW_ALIGNMENT - 1);
    InitrdWindowBase = InitrdStart & ~(ARM64_INITRD_WINDOW_ALIGNMENT - 1);
    if (InitrdWindowBase < WindowBase) {
      WindowBase = InitrdWindowBase;
    }

    RangeEnd = (KernelEnd > InitrdEnd) ? KernelEnd : InitrdEnd;
    if ((RangeEnd < WindowBase) ||
        ((RangeEnd - WindowBase) > ARM64_INITRD_WINDOW_MAX_SIZE))
    {
      Print (L"[LinuxLoader] Kernel/initrd exceed the ARM64 1GiB-aligned, <=32GiB window.\n");
      return EFI_UNSUPPORTED;
    }
  }

  Print (L"[LinuxLoader] Payloads: kernel=[0x%lx,0x%lx) initrd=[0x%lx,0x%lx) dtb=[0x%lx,0x%lx)\n",
         KernelLoadAddress, KernelEnd, InitrdStart, InitrdEnd, FdtStart, FdtEnd);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ExitBootServicesWithRetry (
  IN EFI_HANDLE ImageHandle
  )
{
  EFI_STATUS Status;
  EFI_MEMORY_DESCRIPTOR *MemoryMap;
  UINTN MapSize, MapKey, DescriptorSize, Attempt, CurrentMapSize;
  UINT32 DescriptorVersion;

  MapSize = 0;
  Status = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (DescriptorSize == 0)) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }
  if (MapSize > MAX_UINTN - 0x2000) {
    return EFI_OUT_OF_RESOURCES;
  }

  MapSize += 0x2000;
  MemoryMap = AllocatePool (MapSize);
  if (MemoryMap == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Attempt = 0; Attempt < 2; Attempt++) {
    CurrentMapSize = MapSize;
    Status = gBS->GetMemoryMap (&CurrentMapSize, MemoryMap, &MapKey, &DescriptorSize, &DescriptorVersion);
    if (EFI_ERROR (Status)) {
      FreePool (MemoryMap);
      return Status;
    }

    Status = gBS->ExitBootServices (ImageHandle, MapKey);
    if (!EFI_ERROR (Status)) {
      // Retain the map buffer; Boot Services are no longer available to free it.
      // Do not issue console output after this point; CoreExitBootServices
      // uninstalls the console output protocol.
      return EFI_SUCCESS;
    }

    // ExitBootServices failed, so Boot Services and console output remain active.
    Print (L"[linuxloader] ExitBootServices attempt %u/2 failed: %r\n",
           (UINT32)(Attempt + 1), Status);
    if ((Status != EFI_INVALID_PARAMETER) || (Attempt != 0)) {
      FreePool (MemoryMap);
      return Status;
    }

    // Retry once with an updated key from the next GetMemoryMap call.
  }

  FreePool (MemoryMap);
  return Status;
}

STATIC
EFI_STATUS
GetDebugFramebuffer (
  OUT EFI_PHYSICAL_ADDRESS  *BaseAddress,
  OUT UINT32                *Width,
  OUT UINT32                *Height,
  OUT UINT32                *BitsPerPixel,
  OUT UINTN                 *BufferSize
  )
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR Region;
  CHAR8                        DisplayRegionName[] = "Display Reserved";
  CHAR8                        AlternateRegionName[] = "Display_Reserved";
  UINT64                       RequiredBytes;

  if ((BaseAddress == NULL) || (Width == NULL) || (Height == NULL) ||
      (BitsPerPixel == NULL) || (BufferSize == NULL))
  {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&Region, sizeof (Region));
  Status = LocateMemoryRegionByName (DisplayRegionName, &Region);
  if (EFI_ERROR (Status)) {
    Status = LocateMemoryRegionByName (AlternateRegionName, &Region);
  }
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Width        = FixedPcdGet32 (PcdFrameBufferWidth);
  *Height       = FixedPcdGet32 (PcdFrameBufferHeight);
  *BitsPerPixel = FixedPcdGet8 (PcdFrameBufferColorDepth);

  if ((*Width == 0) || (*Height == 0) || (*BitsPerPixel != 32) ||
      (Region.Address == 0) || (Region.Length == 0) ||
      (Region.MemoryType != EfiReservedMemoryType) ||
      (Region.ArmAttributes != WRITE_THROUGH))
  {
    return EFI_UNSUPPORTED;
  }

  RequiredBytes = (UINT64)*Width * (UINT64)*Height * (*BitsPerPixel / 8U);
  if ((RequiredBytes > MAX_UINTN) || (RequiredBytes > Region.Length)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  *BaseAddress = Region.Address;
  *BufferSize  = (UINTN)RequiredBytes;
  return EFI_SUCCESS;
}

STATIC
VOID
LogAutomaticHandoff (
  VOID
  )
{
  Print (L"[LinuxLoader] Automatic handoff enabled; no keyboard input or handoff wait is required.\n");
}

STATIC
EFI_STATUS
MergeMissingFdtNodeContent (
  IN OUT VOID  *DestinationFdt,
  IN INT32    DestinationNode,
  IN VOID     *SourceFdt,
  IN INT32    SourceNode,
  IN BOOLEAN  ReplaceExistingProperties
  )
{
  INT32 PropertyOffset;
  INT32 PropertySize;
  INT32 SourceChild;
  INT32 DestinationChild;
  CONST CHAR8       *PropertyName;
  CONST CHAR8       *ChildName;
  CONST VOID        *PropertyValue;
  CONST FDT_PROPERTY *Property;
  EFI_STATUS        Status;

  for (PropertyOffset = FdtFirstPropertyOffset (SourceFdt, SourceNode);
       PropertyOffset >= 0;
       PropertyOffset = FdtNextPropertyOffset (SourceFdt, PropertyOffset))
  {
    PropertySize = 0;
    Property = FdtGetPropertyByOffset (
                 SourceFdt,
                 PropertyOffset,
                 &PropertySize
                 );
    if ((Property == NULL) || (PropertySize < 0)) {
      return EFI_COMPROMISED_DATA;
    }

    PropertyName = FdtGetString (
                     SourceFdt,
                     SwapBytes32 (Property->NameOffset),
                     NULL
                     );
    PropertyValue = Property->Data;
    if ((PropertyName == NULL) ||
        ((PropertySize > 0) && (PropertyValue == NULL)))
    {
      return EFI_COMPROMISED_DATA;
    }

    if (ReplaceExistingProperties ||
        (FdtGetProp (DestinationFdt, DestinationNode, PropertyName, NULL) == NULL))
    {
      if (FdtSetProp (DestinationFdt, DestinationNode, PropertyName,
                      PropertyValue, (UINT32)PropertySize) != 0)
      {
        Print (L"[LinuxLoader] Failed to copy live FDT property %a (size=%d).\n",
               PropertyName, PropertySize);
        return EFI_DEVICE_ERROR;
      }
    }
  }

  for (SourceChild = FdtFirstSubnode (SourceFdt, SourceNode);
       SourceChild >= 0;
       SourceChild = FdtNextSubnode (SourceFdt, SourceChild))
  {
    ChildName = FdtGetName (SourceFdt, SourceChild, NULL);
    if (ChildName == NULL) {
      return EFI_COMPROMISED_DATA;
    }

    DestinationChild = FdtSubnodeOffset (DestinationFdt, DestinationNode, ChildName);
    if (DestinationChild < 0) {
      DestinationChild = FdtAddSubnode (DestinationFdt, DestinationNode, ChildName);
      if (DestinationChild < 0) {
        Print (L"[LinuxLoader] Failed to add live FDT node %a (%d).\n",
               ChildName, DestinationChild);
        return EFI_DEVICE_ERROR;
      }
    }

    Status = MergeMissingFdtNodeContent (
               DestinationFdt, DestinationChild, SourceFdt, SourceChild,
               ReplaceExistingProperties);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}


STATIC
INT32
FindFdtMemoryNode (
  IN VOID  *Fdt
  )
{
  INT32        Node;
  INT32        NameLength;
  INT32        DeviceTypeSize;
  CONST CHAR8  *NodeName;
  CONST CHAR8  *DeviceType;

  if (Fdt == NULL) {
    return -1;
  }

  for (Node = FdtFirstSubnode (Fdt, 0);
       Node >= 0;
       Node = FdtNextSubnode (Fdt, Node))
  {
    NameLength = 0;
    NodeName = FdtGetName (Fdt, Node, &NameLength);
    if ((NodeName != NULL) &&
        ((AsciiStrCmp (NodeName, "memory") == 0) ||
         ((NameLength >= 7) && (CompareMem (NodeName, "memory@", 7) == 0))))
    {
      return Node;
    }

    DeviceType = FdtGetProp (Fdt, Node, "device_type", &DeviceTypeSize);
    if ((DeviceType != NULL) && (DeviceTypeSize == 7) &&
        (CompareMem (DeviceType, "memory", 7) == 0))
    {
      return Node;
    }
  }

  return -1;
}

STATIC
EFI_STATUS
MergeLiveFdtRootCellProperties (
  IN OUT VOID  *DestinationFdt,
  IN     VOID  *LiveFdt
  )
{
  STATIC CONST CHAR8 *RootPropertyNames[] = {
    "#address-cells",
    "#size-cells"
  };
  UINTN       Index;
  INT32       PropertySize;
  CONST VOID  *Property;

  for (Index = 0; Index < ARRAY_SIZE (RootPropertyNames); Index++) {
    Property = FdtGetProp (LiveFdt, 0, RootPropertyNames[Index], &PropertySize);
    if (Property == NULL) {
      continue;
    }

    if ((PropertySize != sizeof (UINT32)) ||
        (FdtSetProp (DestinationFdt, 0, RootPropertyNames[Index],
                     Property, (UINT32)PropertySize) != 0))
    {
      Print (L"[LinuxLoader] Failed to copy S-Boot root cell property %a.\n",
             RootPropertyNames[Index]);
      return EFI_DEVICE_ERROR;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MergeLiveFdtMemoryNode (
  IN OUT VOID  *DestinationFdt,
  IN     VOID  *LiveFdt
  )
{
  INT32        LiveNode;
  INT32        DestinationNode;
  CONST CHAR8  *NodeName;
  EFI_STATUS   Status;

  LiveNode = FindFdtMemoryNode (LiveFdt);
  if (LiveNode < 0) {
    Print (L"[LinuxLoader] S-Boot live FDT has no memory or memory@... node.\n");
    return EFI_NOT_FOUND;
  }

  NodeName = FdtGetName (LiveFdt, LiveNode, NULL);
  if (NodeName == NULL) {
    return EFI_COMPROMISED_DATA;
  }

  DestinationNode = FdtSubnodeOffset (DestinationFdt, 0, NodeName);
  if (DestinationNode < 0) {
    // vendor_boot can use a different unit-address suffix. Reuse its existing
    // device_type="memory" node instead of creating a duplicate memory map.
    DestinationNode = FindFdtMemoryNode (DestinationFdt);
  }

  if (DestinationNode < 0) {
    DestinationNode = FdtAddSubnode (DestinationFdt, 0, NodeName);
    if (DestinationNode < 0) {
      Print (L"[LinuxLoader] Could not create S-Boot memory node %a (%d).\n",
             NodeName, DestinationNode);
      return EFI_DEVICE_ERROR;
    }
  }

  Print (L"[LinuxLoader] Synchronizing S-Boot memory node /%a and its properties.\n",
         NodeName);
  Status = MergeMissingFdtNodeContent (
             DestinationFdt, DestinationNode, LiveFdt, LiveNode, TRUE
             );
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] Failed to synchronize S-Boot memory node: %r\n", Status);
  }

  return Status;
}

STATIC
EFI_STATUS
MergeLiveFdtChosenBootargs (
  IN OUT VOID  *DestinationFdt,
  IN     VOID  *LiveFdt
  )
{
  INT32       LiveChosen;
  INT32       DestinationChosen;
  INT32       BootargsSize;
  CONST CHAR8  *LiveBootargs;

  LiveChosen = FdtSubnodeOffset (LiveFdt, 0, "chosen");
  if (LiveChosen < 0) {
    Print (L"[LinuxLoader] S-Boot live FDT has no /chosen node.\n");
    return EFI_NOT_FOUND;
  }

  LiveBootargs = FdtGetProp (LiveFdt, LiveChosen, "bootargs", &BootargsSize);
  if ((LiveBootargs == NULL) || (BootargsSize <= 0) ||
      (LiveBootargs[BootargsSize - 1] != '\0'))
  {
    Print (L"[LinuxLoader] S-Boot live FDT /chosen/bootargs is missing or not NUL-terminated.\n");
    return EFI_COMPROMISED_DATA;
  }

  DestinationChosen = FdtSubnodeOffset (DestinationFdt, 0, "chosen");
  if (DestinationChosen < 0) {
    DestinationChosen = FdtAddSubnode (DestinationFdt, 0, "chosen");
    if (DestinationChosen < 0) {
      return EFI_DEVICE_ERROR;
    }
  }

  if (FdtSetProp (
        DestinationFdt,
        DestinationChosen,
        "bootargs",
        LiveBootargs,
        (UINT32)BootargsSize
        ) != 0)
  {
    Print (L"[LinuxLoader] Failed to copy S-Boot /chosen/bootargs (%d bytes).\n",
           BootargsSize);
    return EFI_DEVICE_ERROR;
  }

  Print (L"[LinuxLoader] Copied S-Boot /chosen/bootargs (%d bytes) into the Linux handoff DTB.\n",
         BootargsSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MergeLiveFdtRootNode (
  IN OUT VOID        *DestinationFdt,
  IN     VOID        *LiveFdt,
  IN     CONST CHAR8 *NodeName,
  IN     BOOLEAN     ReplaceExistingProperties
  )
{
  INT32       LiveNode;
  INT32       DestinationNode;
  EFI_STATUS  Status;

  if ((DestinationFdt == NULL) || (LiveFdt == NULL) || (NodeName == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  LiveNode = FdtSubnodeOffset (LiveFdt, 0, NodeName);
  if (LiveNode < 0) {
    Print (L"[LinuxLoader] S-Boot live FDT has no /%a node to merge.\n", NodeName);
    return EFI_SUCCESS;
  }

  DestinationNode = FdtSubnodeOffset (DestinationFdt, 0, NodeName);
  if (ReplaceExistingProperties) {
    // Replace the entire subtree so stale vendor_boot carveouts cannot remain
    // beside S-Boot's runtime TrustZone and uh reservations.
    if ((DestinationNode >= 0) &&
        (FdtDelNode (DestinationFdt, DestinationNode) != 0))
    {
      Print (L"[LinuxLoader] Failed to remove stale /%a subtree before live merge.\n",
             NodeName);
      return EFI_DEVICE_ERROR;
    }

    DestinationNode = FdtAddSubnode (DestinationFdt, 0, NodeName);
    if (DestinationNode < 0) {
      Print (L"[LinuxLoader] Failed to create live /%a subtree (%d).\n",
             NodeName, DestinationNode);
      return EFI_DEVICE_ERROR;
    }
    Print (L"[LinuxLoader] Replacing the complete /%a subtree from S-Boot live FDT.\n",
           NodeName);
  } else if (DestinationNode < 0) {
    DestinationNode = FdtAddSubnode (DestinationFdt, 0, NodeName);
    if (DestinationNode < 0) {
      Print (L"[LinuxLoader] Failed to create /%a from S-Boot FDT (%d).\n",
             NodeName, DestinationNode);
      return EFI_DEVICE_ERROR;
    }
    Print (L"[LinuxLoader] Restoring missing /%a node from S-Boot live FDT.\n", NodeName);
  } else {
    Print (L"[LinuxLoader] Preserving existing /%a values and merging missing live properties/children.\n", NodeName);
  }

  Status = MergeMissingFdtNodeContent (
             DestinationFdt, DestinationNode, LiveFdt, LiveNode,
             ReplaceExistingProperties);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] Failed to preserve S-Boot /%a subtree: %r\n", NodeName, Status);
  }
  return Status;
}


STATIC
EFI_STATUS
UpdateLiveDtbInitrdBoundsDirect (
  IN  VOID   *LiveFdt,
  IN  UINTN  LiveFdtCapacity,
  IN  VOID   *InitrdBuffer,
  IN  UINTN  InitrdSize,
  OUT UINTN  *FinalFdtSize
  )
{
  EFI_STATUS  Status;
  VOID        *WorkingFdt;
  UINTN       WorkingAllocationSize;
  INTN        Chosen;
  UINT64      InitrdStart;
  UINT64      InitrdEnd;
  UINTN       PackedSize;
  INT32       FdtStatus;
  INT32       BootargsSize;
  CONST CHAR8 *ExistingBootargs;
  CHAR8       *NormalizedBootargs;

  if ((LiveFdt == NULL) || (FinalFdtSize == NULL) ||
      (LiveFdtCapacity < FDT_HEADER_SIZE) ||
      (LiveFdtCapacity > MAX_INT32) ||
      ((InitrdBuffer == NULL) != (InitrdSize == 0)))
  {
    return EFI_INVALID_PARAMETER;
  }

  if (LiveFdtCapacity > MAX_UINTN - (EFI_PAGE_SIZE - 1)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  WorkingAllocationSize = EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (LiveFdtCapacity));
  WorkingFdt = AllocatePages (EFI_SIZE_TO_PAGES (LiveFdtCapacity));
  if (WorkingFdt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  ZeroMem (WorkingFdt, WorkingAllocationSize);

  FdtStatus = FdtOpenInto (LiveFdt, WorkingFdt, (INT32)LiveFdtCapacity);
  if (FdtStatus != 0) {
    Print (L"[LinuxLoader] Could not stage S-Boot live DTB for direct initrd-property update: %d (%a).\\n",
           FdtStatus, FdtStrerror (FdtStatus));
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_COMPROMISED_DATA;
  }

  Chosen = FdtSubnodeOffset (WorkingFdt, 0, "chosen");
  if (Chosen < 0) {
    Print (L"[LinuxLoader] Direct S-Boot DTB has no /chosen node; refusing to change the live tree.\\n");
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_NOT_FOUND;
  }

  ExistingBootargs = FdtGetProp (WorkingFdt, Chosen, "bootargs", &BootargsSize);
  if ((ExistingBootargs != NULL) &&
      ((BootargsSize <= 0) || (ExistingBootargs[BootargsSize - 1] != '\0')))
  {
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_COMPROMISED_DATA;
  }

  NormalizedBootargs = AllocateZeroPool (6144);
  if (NormalizedBootargs == NULL) {
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_OUT_OF_RESOURCES;
  }

  if (ExistingBootargs != NULL) {
    if ((UINTN)BootargsSize > 6144) {
      FreePool (NormalizedBootargs);
      FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
      return EFI_BUFFER_TOO_SMALL;
    }
    CopyMem (NormalizedBootargs, ExistingBootargs, (UINTN)BootargsSize);
  }

  Status = NormalizeNormalBootArgs (NormalizedBootargs, 6144);
  if (EFI_ERROR (Status)) {
    FreePool (NormalizedBootargs);
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return Status;
  }

  FdtStatus = FdtSetProp (
                WorkingFdt,
                Chosen,
                "bootargs",
                NormalizedBootargs,
                (UINT32)AsciiStrSize (NormalizedBootargs)
                );
  FreePool (NormalizedBootargs);
  if (FdtStatus != 0) {
    Print (L"[LinuxLoader] Direct S-Boot DTB could not update /chosen/bootargs: %d (%a).\\n",
           FdtStatus, FdtStrerror (FdtStatus));
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_DEVICE_ERROR;
  }

  if (InitrdBuffer != NULL) {
    InitrdStart = (UINT64)(UINTN)InitrdBuffer;
    if (InitrdStart > MAX_UINT64 - InitrdSize) {
      FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
      return EFI_INVALID_PARAMETER;
    }
    InitrdEnd = InitrdStart + InitrdSize;

    FdtStatus = FdtSetPropU64 (WorkingFdt, Chosen, "linux,initrd-start", InitrdStart);
    if (FdtStatus == 0) {
      FdtStatus = FdtSetPropU64 (WorkingFdt, Chosen, "linux,initrd-end", InitrdEnd);
    }
    if (FdtStatus != 0) {
      Print (L"[LinuxLoader] Direct live DTB could not update /chosen initrd bounds: %d (%a).\\n",
             FdtStatus, FdtStrerror (FdtStatus));
      FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
      return EFI_BUFFER_TOO_SMALL;
    }
  } else {
    FdtDelProp (WorkingFdt, Chosen, "linux,initrd-start");
    FdtDelProp (WorkingFdt, Chosen, "linux,initrd-end");
  }

  FdtStatus = FdtPack (WorkingFdt);
  if (FdtStatus != 0) {
    Print (L"[LinuxLoader] FdtPack failed for direct S-Boot DTB: %d (%a).\\n",
           FdtStatus, FdtStrerror (FdtStatus));
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_DEVICE_ERROR;
  }

  if (FdtCheckHeader (WorkingFdt) != 0) {
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_COMPROMISED_DATA;
  }

  PackedSize = FdtTotalSize (WorkingFdt);
  if ((PackedSize < FDT_HEADER_SIZE) || (PackedSize > LiveFdtCapacity)) {
    FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));
    return EFI_BAD_BUFFER_SIZE;
  }

  // Preserve the original DTB physical address; normalize bootargs and update
  // initrd bounds in a scratch tree before copying the packed result back in place.
  CopyMem (LiveFdt, WorkingFdt, PackedSize);
  *FinalFdtSize = PackedSize;
  FreePages (WorkingFdt, EFI_SIZE_TO_PAGES (LiveFdtCapacity));

  Print (L"[LinuxLoader] Direct S-Boot DTB updated in place at 0x%lx; normal bootargs and initrd bounds updated, totalsize=0x%x.\\n",
         (UINT64)(UINTN)LiveFdt, (UINT32)PackedSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
PrepareAndBootKernel (
  IN EFI_HANDLE   ImageHandle,
  IN VOID         *KernelBuf,
  IN UINTN        KernelSize,
  IN VOID         *RawFdt,
  IN UINTN        RawFdtAvailableSize,
  IN VOID         *DtbOverlay,
  IN UINTN        DtbOverlayAvailableSize,
  IN VOID         *LiveFdt,
  IN VOID         *InitrdBuf,
  IN UINTN        InitrdSize,
  IN CONST CHAR8  *ExtraCmdline,
  IN BOOLEAN      ReplaceCmdline,
  IN CONST CHAR8  *DtbSource,
  IN CONST CHAR8  *VendorDtbDiagnostic,
  IN CONST CHAR8  *DtboDiagnostic
  )
{
  EFI_STATUS  Status;
  VOID        *KernelImage;
  UINTN       KernelMemorySize;
  UINT64      TextOffset;
  UINT64      ImageSize;
  UINT64      KernelBase;
  UINTN       InitrdAllocationSize = 0;
  UINTN       DtbAllocationSize = 0;
  VOID        *PlacedInitrdBuf = NULL;
  UINTN       RawFdtSize;
  UINTN       OverlayFdtSize = 0;
#if !SKIP_DTBO_APPLY
  UINTN       OverlaySliceSize = 0;
  VOID        *OverlayScratch = NULL;
#endif
  UINTN       NewFdtSize;
  UINTN       FdtBufferSize;
  UINTN       LiveFdtSize = 0;
  VOID        *Fdt;
  BOOLEAN     OverlayApplied = FALSE;
  CONST CHAR8 *EffectiveDtbSource = DtbSource;
  CHAR8       EffectiveDtboDiagnostic[384];
  INTN        Chosen;
  UINT64      InitrdStart = 0;
  UINT64      InitrdEnd = 0;
  UINT64      CurrentEl;
  EFI_PHYSICAL_ADDRESS FrameBufferBase = 0;
  BOOLEAN     LiveMemoryFound = FALSE;
  BOOLEAN     LiveReservedMemoryFound = FALSE;
  BOOLEAN     LiveBootargsFound = FALSE;
  BOOLEAN     LiveMemoryCopied = FALSE;
  BOOLEAN     LiveReservedMemoryCopied = FALSE;
  BOOLEAN     LiveBootargsCopied = FALSE;
  INTN        LiveChosenNode;
  INT32       LiveBootargsSize = 0;
  CONST CHAR8 *LiveBootargsProperty;
  UINT8       *LiveMagic;
  UINT32      FrameBufferWidth = 0;
  UINT32      FrameBufferHeight = 0;
  UINT32      FrameBufferBpp = 0;
  UINTN       FrameBufferSize = 0;

  LiveFdt = FindValidFdt (LiveFdt, SBOOT_LIVE_DTB_MAX);
  if (LiveFdt == NULL) {
    LiveFdt = LocateSbootLiveFdt ();
  }
  if (LiveFdt == NULL) {
    Print (L"[LinuxLoader] Refusing Exynos 2100 handoff without S-Boot's runtime DTB.\n");
    return EFI_NOT_FOUND;
  }

  if (USE_SBOOT_LIVE_DTB_DIRECTLY != 0) {
    RawFdt = LiveFdt;
    RawFdtAvailableSize = FdtTotalSize (LiveFdt);
    EffectiveDtbSource = "S-Boot live DTB (direct A/B)";
  }

  if ((RawFdt == NULL) || (FdtCheckHeader (RawFdt) != 0)) {
    Print (L"[LinuxLoader] Invalid input DTB.\n");
    return EFI_INVALID_PARAMETER;
  }

  LiveMemoryFound = (FindFdtMemoryNode (LiveFdt) >= 0);
  LiveReservedMemoryFound = (FdtSubnodeOffset (LiveFdt, 0, "reserved-memory") >= 0);
  LiveChosenNode = FdtSubnodeOffset (LiveFdt, 0, "chosen");
  LiveBootargsProperty = (LiveChosenNode >= 0) ?
                         FdtGetProp (LiveFdt, LiveChosenNode, "bootargs", &LiveBootargsSize) :
                         NULL;
  LiveBootargsFound = (LiveBootargsProperty != NULL) && (LiveBootargsSize > 0);

  RawFdtSize = FdtTotalSize (RawFdt);
  if ((RawFdtAvailableSize < FDT_HEADER_SIZE) ||
      (RawFdtSize < FDT_HEADER_SIZE) ||
      (RawFdtSize > RawFdtAvailableSize))
  {
    Print (L"[LinuxLoader] DTB size invalid for selected slice: total=0x%x available=0x%lx.\n",
           (UINT32)RawFdtSize, (UINT64)RawFdtAvailableSize);
    return EFI_BAD_BUFFER_SIZE;
  }

  if (DtbOverlay != NULL) {
    if ((DtbOverlayAvailableSize < FDT_HEADER_SIZE) ||
        (FdtCheckHeader (DtbOverlay) != 0))
    {
      Print (L"[LinuxLoader] Selected DTBO is not a valid raw FDT overlay.\n");
      return EFI_COMPROMISED_DATA;
    }

    OverlayFdtSize = FdtTotalSize (DtbOverlay);
    if ((OverlayFdtSize < FDT_HEADER_SIZE) ||
        (OverlayFdtSize > DtbOverlayAvailableSize))
    {
      Print (L"[LinuxLoader] DTBO totalsize=0x%x exceeds selected dt_size=0x%lx.\n",
             (UINT32)OverlayFdtSize, (UINT64)DtbOverlayAvailableSize);
      return EFI_BAD_BUFFER_SIZE;
    }
  }

  LiveFdtSize = FdtTotalSize (LiveFdt);
  if ((LiveFdtSize < FDT_HEADER_SIZE) || (LiveFdtSize > SBOOT_LIVE_DTB_MAX)) {
    Print (L"[LinuxLoader] S-Boot live FDT size is outside the reserved DTB window.\n");
    return EFI_COMPROMISED_DATA;
  }

  if (USE_SBOOT_LIVE_DTB_DIRECTLY != 0) {
    NewFdtSize = LiveFdtSize;
  } else {
    // Both complete trees contribute data. Reserve space for vendor_boot,
    // S-Boot's live runtime tree, an optional overlay, and FDT node/property growth.
    if (RawFdtSize > MAX_UINTN - LiveFdtSize) {
      return EFI_BAD_BUFFER_SIZE;
    }
    NewFdtSize = RawFdtSize + LiveFdtSize;
    if (OverlayFdtSize > MAX_UINTN - NewFdtSize) {
      return EFI_BAD_BUFFER_SIZE;
    }
    NewFdtSize += OverlayFdtSize;
    if (NewFdtSize > MAX_UINTN - FDT_OVERLAY_EXTRA_SPACE) {
      return EFI_BAD_BUFFER_SIZE;
    }
    NewFdtSize += FDT_OVERLAY_EXTRA_SPACE;
  }

  if ((NewFdtSize > 0x00200000U) || (NewFdtSize > MAX_INT32)) {
    Print (L"[LinuxLoader] Expanded DTB needs 0x%lx bytes; exceeds the 2MiB handoff limit.\n",
           (UINT64)NewFdtSize);
    return EFI_BAD_BUFFER_SIZE;
  }

  FdtBufferSize = EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (NewFdtSize));
  AsciiSPrint (EffectiveDtboDiagnostic, sizeof (EffectiveDtboDiagnostic), "%a",
               (DtboDiagnostic != NULL) ? DtboDiagnostic : "no DTBO diagnostic");

  Status = AllocateLinuxKernelImage (
             KernelBuf,
             KernelSize,
             &KernelImage,
             &KernelMemorySize,
             &TextOffset,
             &ImageSize,
             &KernelBase
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Keep the initrd out of the UEFI/S-Boot 0x90000000-0x9fffffff window.
  // Copy the caller-owned ramdisk into its fixed low-DRAM Linux slot.
  if ((InitrdBuf == NULL) != (InitrdSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  if (InitrdBuf != NULL) {
    if ((InitrdSize > (O1S_LINUX_DTB_BASE - O1S_LINUX_INITRD_BASE)) ||
        (InitrdSize > MAX_UINTN - (EFI_PAGE_SIZE - 1)))
    {
      Print (L"[LinuxLoader] Initrd is too large for the fixed 0x84000000 slot.\n");
      return EFI_BAD_BUFFER_SIZE;
    }

    Status = AllocateFixedConventionalPages (
               O1S_LINUX_INITRD_BASE,
               InitrdSize,
               &PlacedInitrdBuf,
               &InitrdAllocationSize
               );
    if (EFI_ERROR (Status)) {
      Print (L"[LinuxLoader] Could not reserve fixed initrd slot 0x%lx: %r\n",
             O1S_LINUX_INITRD_BASE, Status);
      return Status;
    }

    if ((InitrdAllocationSize > (O1S_LINUX_DTB_BASE - O1S_LINUX_INITRD_BASE)) ||
        ((UINT64)(UINTN)PlacedInitrdBuf + InitrdAllocationSize > O1S_LINUX_DTB_BASE))
    {
      Print (L"[LinuxLoader] Page-rounded initrd allocation would overlap the DTB slot.\n");
      return EFI_ACCESS_DENIED;
    }

    CopyMem (PlacedInitrdBuf, InitrdBuf, InitrdSize);
    InitrdBuf = PlacedInitrdBuf;
    Print (L"[LinuxLoader] Relocated initrd to [0x%lx,0x%lx) (allocated=0x%lx)\n",
           (UINT64)(UINTN)InitrdBuf,
           (UINT64)(UINTN)InitrdBuf + InitrdSize,
           (UINT64)InitrdAllocationSize);
  }

  if (USE_SBOOT_LIVE_DTB_DIRECTLY != 0) {
    UINTN LiveFdtCapacity;

    Fdt = LiveFdt;
    LiveFdtCapacity = mSbootLiveDtbCapacity;
    if (LiveFdtCapacity < LiveFdtSize) {
      LiveFdtCapacity = LiveFdtSize;
    }
    if (LiveFdtCapacity == 0) {
      Print (L"[LinuxLoader] No writable capacity is known for the S-Boot live DTB.\n");
      return EFI_BAD_BUFFER_SIZE;
    }

    Status = UpdateLiveDtbInitrdBoundsDirect (
               LiveFdt,
               LiveFdtCapacity,
               InitrdBuf,
               InitrdSize,
               &FdtBufferSize
               );
    if (EFI_ERROR (Status)) {
      return Status;
    }

    EffectiveDtbSource = "S-Boot live DTB (direct A/B)";
    AsciiSPrint (EffectiveDtboDiagnostic, sizeof (EffectiveDtboDiagnostic),
                 "direct S-Boot live DTB; vendor_boot merged_base_0.dtb bypassed");
    Print (L"[LinuxLoader] Direct A/B mode: FinalDtbAddr is the original LiveDtbAddr; vendor_boot DTB bypassed, normal bootargs and initrd bounds updated in place.\n");
  } else {
    // The live S-Boot FDT itself remains untouched at 0x9de40000. The patched
    // copy is placed at a separate 2MiB-aligned low-DRAM address.
    Status = AllocateFixedConventionalPages (
               O1S_LINUX_DTB_BASE,
               FdtBufferSize,
               &Fdt,
               &DtbAllocationSize
               );
    if (EFI_ERROR (Status)) {
      Print (L"[LinuxLoader] Could not reserve fixed DTB slot 0x%lx: %r\n",
             O1S_LINUX_DTB_BASE, Status);
      return Status;
    }
    if ((DtbAllocationSize != FdtBufferSize) ||
        (((UINTN)Fdt & (ARM64_KERNEL_ALIGNMENT - 1)) != 0))
    {
      Print (L"[LinuxLoader] Fixed DTB slot is not page/2MiB aligned or correctly sized.\n");
      return EFI_INVALID_PARAMETER;
    }
    ZeroMem (Fdt, FdtBufferSize);
  
    Print (L"[LinuxLoader] Copying selected raw FDT slice: available_dt_size=0x%lx meaningful_totalsize=0x%x destination=0x%lx\n",
           (UINT64)RawFdtAvailableSize, (UINT32)RawFdtSize, (UINT64)(UINTN)Fdt);
    if (FdtOpenInto (RawFdt, Fdt, (INT32)NewFdtSize) != 0) {
      Print (L"[LinuxLoader] FdtOpenInto failed for base DTB.\n");
      return EFI_INVALID_PARAMETER;
    }
  
  #if SKIP_DTBO_APPLY
    AsciiSPrint (EffectiveDtboDiagnostic, sizeof (EffectiveDtboDiagnostic),
                 "runtime FdtOverlayApply compiled out; using offline-merged vendor_boot DTB");
    Print (L"[linuxloader] FdtOverlayApply is compiled out (SKIP_DTBO_APPLY=1).\n");
  #else
    if (DtbOverlay != NULL) {
      if (SKIP_DTBO_APPLY) {
        Print (L"[linuxloader] skipping dtbo apply (test mode)\n");
        AsciiSPrint (EffectiveDtboDiagnostic, sizeof (EffectiveDtboDiagnostic),
                     "%a; DTBO apply skipped by SKIP_DTBO_APPLY test mode",
                     (DtboDiagnostic != NULL) ? DtboDiagnostic : "DTBO selected");
      } else {
        INT32 OverlayStatus;
  
        Print (L"[LinuxLoader] Applying selected DTBO: slice=0x%lx overlay_totalsize=0x%x working_capacity=0x%lx.\n",
               (UINT64)DtbOverlayAvailableSize, (UINT32)OverlayFdtSize, (UINT64)NewFdtSize);
        OverlaySliceSize = DtbOverlayAvailableSize;
        Status = gBS->AllocatePool (EfiBootServicesData, OverlaySliceSize, &OverlayScratch);
        if (EFI_ERROR (Status) || (OverlayScratch == NULL)) {
          Print (L"[LinuxLoader] Could not allocate 0x%lx-byte DTBO scratch buffer: %r.\n",
                 (UINT64)OverlaySliceSize, Status);
          return EFI_OUT_OF_RESOURCES;
        }
        if (((UINTN)OverlayScratch & 7U) != 0) {
          Print (L"[LinuxLoader] DTBO scratch buffer is not 8-byte aligned: 0x%lx.\n",
                 (UINT64)(UINTN)OverlayScratch);
          FreePool (OverlayScratch);
          OverlayScratch = NULL;
          return EFI_INVALID_PARAMETER;
        }
        CopyMem (OverlayScratch, DtbOverlay, OverlaySliceSize);
        OverlayStatus = FdtOverlayApply (Fdt, OverlayScratch);
        Print (L"[linuxloader] fdt_overlay_apply ret=%d\n", OverlayStatus);
        FreePool (OverlayScratch);
        OverlayScratch = NULL;
        if (OverlayStatus == 0) {
          OverlayApplied = TRUE;
          AsciiSPrint (EffectiveDtboDiagnostic, sizeof (EffectiveDtboDiagnostic),
                       "%a; FdtOverlayApply=0", (DtboDiagnostic != NULL) ? DtboDiagnostic : "DTBO selected");
          Print (L"[LinuxLoader] FdtOverlayApply succeeded; current DTB header totalsize=0x%x.\n",
                 (UINT32)FdtTotalSize (Fdt));
        } else {
          Print (L"[LinuxLoader] FdtOverlayApply failed: %d (%a); restoring S-Boot's live merged FDT.\n",
                 OverlayStatus, FdtStrerror (OverlayStatus));
          if ((LiveFdt == NULL) || (FdtCheckHeader (LiveFdt) != 0) ||
              (FdtOpenInto (LiveFdt, Fdt, (INT32)NewFdtSize) != 0))
          {
            Print (L"[LinuxLoader] No valid S-Boot live FDT fallback is available after DTBO failure.\n");
            return EFI_DEVICE_ERROR;
          }
  
          EffectiveDtbSource = "S-Boot (DTBO apply fallback)";
          AsciiSPrint (EffectiveDtboDiagnostic, sizeof (EffectiveDtboDiagnostic),
                       "FdtOverlayApply failed: %d (%a); using live S-Boot FDT with overlays",
                       OverlayStatus, FdtStrerror (OverlayStatus));
        }
      }
    }
  #endif
  
    // Root cell widths determine how Linux interprets memory and carveout reg
    // tuples. Copy S-Boot's widths before merging its runtime memory topology.
    Status = MergeLiveFdtRootCellProperties (Fdt, LiveFdt);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  
    // Restore S-Boot's DRAM topology and secure carveouts before editing /chosen.
    Status = MergeLiveFdtMemoryNode (Fdt, LiveFdt);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    LiveMemoryCopied = TRUE;
  
    if (FdtSubnodeOffset (LiveFdt, 0, "reserved-memory") < 0) {
      Print (L"[LinuxLoader] S-Boot live FDT has no /reserved-memory carveout node; refusing to boot.\n");
      return EFI_NOT_FOUND;
    }
    Status = MergeLiveFdtRootNode (Fdt, LiveFdt, "reserved-memory", TRUE);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    LiveReservedMemoryCopied = TRUE;
  
    Status = MergeLiveFdtRootNode (Fdt, LiveFdt, "chosen", FALSE);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Status = MergeLiveFdtChosenBootargs (Fdt, LiveFdt);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    LiveBootargsCopied = TRUE;
  
    // Preserve S-Boot's runtime memory map and /reserved-memory (including ramoops).
    if (FindFdtMemoryNode (Fdt) < 0) {
      Print (L"[LinuxLoader] /memory absent after overlay and S-Boot merge; synthesizing it from the UEFI memory map.\n");
      Status = PatchMemoryNodeFromUefiMap (Fdt);
      if (EFI_ERROR (Status)) {
        Print (L"[LinuxLoader] Failed to patch /memory node: %r\n", Status);
        return Status;
      }
    }
  
    Chosen = FdtSubnodeOffset (Fdt, 0, "chosen");
    if (Chosen < 0) {
      Chosen = FdtAddSubnode (Fdt, 0, "chosen");
    }
    if (Chosen < 0) {
      return EFI_DEVICE_ERROR;
    }
  
    // Audit values from the selected input FDT. Existing bootargs and kaslr-seed
    // are preserved; stale initrd bounds are explicitly replaced below.
    LogChosenU64Property (Fdt, Chosen, "linux,initrd-start");
    LogChosenU64Property (Fdt, Chosen, "linux,initrd-end");
    INT32 KaslrSeedSize = 0;
    if (FdtGetProp (Fdt, Chosen, "kaslr-seed", &KaslrSeedSize) != NULL) {
      Print (L"[LinuxLoader] Preserving existing /chosen/kaslr-seed (%d bytes).\n", KaslrSeedSize);
    } else {
      Print (L"[LinuxLoader] /chosen/kaslr-seed: absent in selected FDT.\n");
    }
  
    CHAR8 *MergedCmdline = AllocateZeroPool (6144);
    if (MergedCmdline == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
  
    INT32       ExistingLen  = 0;
    CONST CHAR8 *ExistingArgs = FdtGetProp (Fdt, Chosen, "bootargs", &ExistingLen);
  
    if (!ReplaceCmdline && ExistingArgs != NULL && ExistingLen > 0) {
      Print (L"[LinuxLoader] Preserving and merging existing /chosen/bootargs (%d bytes).\n", ExistingLen);
      AsciiSPrint (
        MergedCmdline,
        6144,
        "%a %a",
        ExistingArgs,
        (ExtraCmdline != NULL) ? ExtraCmdline : ""
        );
    } else if (ExtraCmdline != NULL && ExtraCmdline[0] != '\0') {
      AsciiStrCpyS (MergedCmdline, 6144, ExtraCmdline);
    }
  
    Status = NormalizeNormalBootArgs (MergedCmdline, 6144);
    if (EFI_ERROR (Status)) {
      Print (L"[LinuxLoader] Failed to enforce normal boot arguments: %r\n", Status);
      return Status;
    }

    if (FdtSetProp (Fdt, Chosen, "bootargs", MergedCmdline,
                    (INT32)AsciiStrSize (MergedCmdline)) != 0)
    {
      Print (L"[LinuxLoader] Failed to set /chosen/bootargs.\n");
      return EFI_DEVICE_ERROR;
    }
  
    if ((InitrdBuf != NULL) && (InitrdSize > 0)) {
      UINT64 ExpectedValue;
      INT32 PropertySize;
      CONST VOID *Property;
  
      InitrdStart = (UINT64)(UINTN)InitrdBuf;
      if (InitrdStart > MAX_UINT64 - InitrdSize) {
        return EFI_INVALID_PARAMETER;
      }
      InitrdEnd = InitrdStart + InitrdSize;
  
      FdtDelProp (Fdt, Chosen, "linux,initrd-start");
      FdtDelProp (Fdt, Chosen, "linux,initrd-end");
      if ((FdtSetPropU64 (Fdt, Chosen, "linux,initrd-start", InitrdStart) != 0) ||
          (FdtSetPropU64 (Fdt, Chosen, "linux,initrd-end", InitrdEnd) != 0)) {
        Print (L"[LinuxLoader] Failed to set /chosen initrd bounds.\n");
        return EFI_DEVICE_ERROR;
      }
  
      Property = FdtGetProp (Fdt, Chosen, "linux,initrd-start", &PropertySize);
      ExpectedValue = CpuToFdt64 (InitrdStart);
      if ((Property == NULL) || (PropertySize != sizeof (UINT64)) ||
          (CompareMem (Property, &ExpectedValue, sizeof (UINT64)) != 0)) {
        Print (L"[LinuxLoader] /chosen/linux,initrd-start verification failed.\n");
        return EFI_DEVICE_ERROR;
      }
  
      Property = FdtGetProp (Fdt, Chosen, "linux,initrd-end", &PropertySize);
      ExpectedValue = CpuToFdt64 (InitrdEnd);
      if ((Property == NULL) || (PropertySize != sizeof (UINT64)) ||
          (CompareMem (Property, &ExpectedValue, sizeof (UINT64)) != 0)) {
        Print (L"[LinuxLoader] /chosen/linux,initrd-end verification failed.\n");
        return EFI_DEVICE_ERROR;
      }
      Print (L"[LinuxLoader] Initrd: [0x%lx, 0x%lx)\n", InitrdStart, InitrdEnd);
    } else {
      FdtDelProp (Fdt, Chosen, "linux,initrd-start");
      FdtDelProp (Fdt, Chosen, "linux,initrd-end");
    }
  
    Status = FdtPack (Fdt);
    if (Status != 0) {
      Print (L"[LinuxLoader] FdtPack failed after overlay/node/chosen merge: %d (%a).\n",
             Status, FdtStrerror (Status));
      return EFI_DEVICE_ERROR;
    }
    if (FdtCheckHeader (Fdt) != 0) {
      Print (L"[LinuxLoader] Final merged DTB failed FdtCheckHeader.\n");
      return EFI_COMPROMISED_DATA;
    }
    Print (L"[LinuxLoader] Final merged DTB: totalsize=0x%x allocated_slot=0x%lx overlay_applied=%u.\n",
           (UINT32)FdtTotalSize (Fdt), (UINT64)FdtBufferSize, OverlayApplied ? 1U : 0U);
  
  }

  Status = ValidatePayloadPlacement (
              KernelBase,
              TextOffset,
              KernelImage,
              KernelMemorySize,
              InitrdBuf,
              InitrdAllocationSize,
              Fdt,
              FdtBufferSize
              );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Print (L"[LinuxLoader] Raw ARM64 handoff: kernel=0x%lx dtb=0x%lx\n",
         (UINT64)(UINTN)KernelImage, (UINT64)(UINTN)Fdt);

  Status = GetDebugFramebuffer (
              &FrameBufferBase,
              &FrameBufferWidth,
              &FrameBufferHeight,
              &FrameBufferBpp,
              &FrameBufferSize
              );
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] Debug framebuffer unavailable: %r\n", Status);
    FrameBufferBase = 0;
    FrameBufferWidth = 0;
    FrameBufferHeight = 0;
    FrameBufferBpp = 0;
    FrameBufferSize = 0;
  } else {
    Print (L"[LinuxLoader] SimpleFbDxe framebuffer: base=0x%lx size=0x%lx mode=%ux%u bpp=%u\n",
           FrameBufferBase, (UINT64)FrameBufferSize,
           FrameBufferWidth, FrameBufferHeight, FrameBufferBpp);
  }

  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, Fdt);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] InstallConfigurationTable(FDT) failed: %r\n", Status);
    return Status;
  }

  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (CurrentEl));
  Print (L"\n[LinuxLoader] PRE-JUMP HANDOFF SUMMARY\n");
  Print (L"  DTB source : %a\n", (EffectiveDtbSource != NULL) ? EffectiveDtbSource : "unknown");
  Print (L"  vendor_boot: %a\n",
         (VendorDtbDiagnostic != NULL) ? VendorDtbDiagnostic : "not applicable");
  Print (L"  dtbo       : %a\n", EffectiveDtboDiagnostic);
  Print (L"  Exception  : %a (CurrentEL=0x%lx)\n",
         (CurrentEl == 0x8) ? "EL2" : ((CurrentEl == 0x4) ? "EL1" : "unknown"),
         CurrentEl);
  Print (L"  KernelBase : 0x%lx\n", KernelBase);
  Print (L"  text_offset: 0x%lx\n", TextOffset);
  Print (L"  image_size : 0x%lx\n", ImageSize);
  Print (L"  KernelEntry: 0x%lx\n", (UINT64)(UINTN)KernelImage);
  Print (L"  DtbAddr    : 0x%lx (totalsize=0x%x)\n",
         (UINT64)(UINTN)Fdt, (UINT32)FdtTotalSize (Fdt));
  Print (L"  InitrdStart: 0x%lx\n", InitrdStart);
  Print (L"  InitrdEnd  : 0x%lx\n", InitrdEnd);
  Print (L"  Safe DRAM  : [0x%lx,0x%lx) (reserved windows excluded)\n",
         O1S_LINUX_SAFE_DRAM_BASE, O1S_LINUX_SAFE_DRAM_LIMIT);
  LogAutomaticHandoff ();

  if ((FrameBufferBase != 0) && (FrameBufferSize > 0)) {
    WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)FrameBufferBase, FrameBufferSize);
  }

  LiveMagic = (UINT8 *)LiveFdt;
  Print (L"\n[LinuxLoader] PRE-ExitBootServices MEMORY / KERNEL DIAGNOSTICS\n");
  Print (L"  LiveDtbAddr : 0x%lx source=%a magic=0x%02x%02x%02x%02x (expected 0xd00dfeed)\n",
         (UINT64)(UINTN)LiveFdt, mSbootLiveDtbSource,
         (UINT32)LiveMagic[0], (UINT32)LiveMagic[1],
         (UINT32)LiveMagic[2], (UINT32)LiveMagic[3]);
  Print (L"  /memory           found=%a copied=%a\n",
         LiveMemoryFound ? "yes" : "no", LiveMemoryCopied ? "yes" : "no");
  Print (L"  /reserved-memory  found=%a copied=%a\n",
         LiveReservedMemoryFound ? "yes" : "no",
         LiveReservedMemoryCopied ? "yes" : "no");
  Print (L"  /chosen/bootargs  found=%a copied=%a\n",
         LiveBootargsFound ? "yes" : "no", LiveBootargsCopied ? "yes" : "no");
  Print (L"  KernelAlignedBase: 0x%lx\n", KernelBase);
  Print (L"  KernelEntry      : 0x%lx\n", (UINT64)(UINTN)KernelImage);
  Print (L"  ImageSize        : 0x%lx header / 0x%lx allocated\n",
         ImageSize, (UINT64)KernelMemorySize);
  Print (L"  FinalDtbAddr     : 0x%lx size=0x%lx\n",
         (UINT64)(UINTN)Fdt, (UINT64)FdtBufferSize);
  Print (L"  InitrdStart      : 0x%lx\n", InitrdStart);
  Print (L"  InitrdEnd        : 0x%lx\n", InitrdEnd);
  Print (L"  InitrdSize       : 0x%lx bytes (combined vendor_boot + boot ramdisks, including bootconfig when present)\n",
         (UINT64)InitrdSize);
  Print (L"  KernelEntry[0..7]: %02x %02x %02x %02x %02x %02x %02x %02x\n",
         (UINT32)((UINT8 *)KernelImage)[0], (UINT32)((UINT8 *)KernelImage)[1],
         (UINT32)((UINT8 *)KernelImage)[2], (UINT32)((UINT8 *)KernelImage)[3],
         (UINT32)((UINT8 *)KernelImage)[4], (UINT32)((UINT8 *)KernelImage)[5],
         (UINT32)((UINT8 *)KernelImage)[6], (UINT32)((UINT8 *)KernelImage)[7]);

  Print (L"[linuxloader] checkpoint: before ExitBootServices\n");
  gBS->Stall (3000000);
  Status = ExitBootServicesWithRetry (ImageHandle);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] ExitBootServices failed: %r\n", Status);
    return Status;
  }

  // From here until the kernel entry, use no console or Boot Services APIs.
  // Clean/invalidate all payload ranges after ExitBootServices and before the
  // assembly stub disables the MMU and caches.
  Arm64MaskInterrupts ();
  WriteBackInvalidateDataCacheRange (KernelImage, KernelMemorySize);
  if ((InitrdBuf != NULL) && (InitrdSize > 0)) {
    WriteBackInvalidateDataCacheRange (InitrdBuf, InitrdSize);
  }
  WriteBackInvalidateDataCacheRange (Fdt, FdtBufferSize);
  if ((FrameBufferBase != 0) && (FrameBufferSize > 0)) {
    WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)FrameBufferBase, FrameBufferSize);
  }

  Arm64LinuxBoot (
    KernelImage,
    Fdt,
    FrameBufferBase,
    FrameBufferWidth,
    FrameBufferHeight,
    FrameBufferBpp
    );
  CpuDeadLoop ();
  return EFI_DEVICE_ERROR;
}

STATIC
BOOLEAN
IsValidAndroidV3BootImg (
  IN VOID   *Buf,
  IN UINTN  BufSize
  )
{
  if (Buf == NULL || BufSize < sizeof (BOOT_IMG_HDR_V3) + 4096) {
    return FALSE;
  }

  BOOT_IMG_HDR_V3 *Hdr = (BOOT_IMG_HDR_V3 *)Buf;
  if (CompareMem (Hdr->Magic, ANDROID_BOOT_MAGIC, ANDROID_BOOT_MAGIC_SIZE) != 0 ||
      (Hdr->HeaderVersion < 3) || (Hdr->HeaderVersion > 4) ||
      (Hdr->HeaderSize < sizeof (BOOT_IMG_HDR_V3)) || (Hdr->HeaderSize > 4096) ||
      Hdr->KernelSize < 0x40 ||
      (4096 + (UINTN)Hdr->KernelSize) > BufSize)
  {
    return FALSE;
  }

  VOID *KernelPtr = (UINT8 *)Buf + 4096;
  return (*(UINT32 *)((UINT8 *)KernelPtr + 0x38) == ARM64_IMAGE_MAGIC);
}

STATIC
EFI_STATUS
BootFromAndroidBuffers (
  IN EFI_HANDLE ImageHandle,
  IN VOID   *BootPart,
  IN UINTN  BootPartSz,
  IN VOID   *VndrPart,
  IN UINTN  VndrPartSz,
  IN VOID   *DtboPart,
  IN UINTN  DtboPartSz
  )
{
  EFI_STATUS         Status;
  BOOT_IMG_HDR_V3    *BootHdr = (BOOT_IMG_HDR_V3 *)BootPart;
  VENDOR_BOOT_HDR_V3 *VndrHdr = (VENDOR_BOOT_HDR_V3 *)VndrPart;
  VENDOR_BOOT_HDR_V4 *VndrHdrV4 = (VENDOR_BOOT_HDR_V4 *)VndrPart;

  if (!IsValidAndroidV3BootImg (BootPart, BootPartSz)) {
    Print (L"[LinuxLoader] Invalid Android v3/v4 boot.img or non-ARM64 kernel\n");
    return EFI_UNSUPPORTED;
  }

  if (VndrPart == NULL || VndrPartSz < sizeof (VENDOR_BOOT_HDR_V3) ||
      CompareMem (VndrHdr->Magic, VENDOR_BOOT_MAGIC, VENDOR_BOOT_MAGIC_SIZE) != 0 ||
      (VndrHdr->HeaderVersion < 3) || (VndrHdr->HeaderVersion > 4))
  {
    Print (L"[LinuxLoader] Invalid vendor_boot header\n");
    return EFI_UNSUPPORTED;
  }

  UINTN PageSize;
  UINTN VndrPageSize;
  UINTN KernelOffset;
  UINTN BootRdOffset;
  UINTN VndrRdOffset;
  UINTN DtbOffset;
  UINTN VendorRamdiskTableOffset = 0;
  UINTN BootconfigOffset = 0;
  UINTN VendorRamdiskTableSize = 0;
  UINTN BootconfigSize = 0;
  UINTN RamdiskPayloadSize;
  UINTN BootconfigPaddedSize = 0;
  UINTN TotalRdSize;
  CHAR8 VendorDtbDiagnostic[320];

  ZeroMem (VendorDtbDiagnostic, sizeof (VendorDtbDiagnostic));

  if ((VndrHdr->PageSize == 0) ||
      ((VndrHdr->PageSize & (VndrHdr->PageSize - 1)) != 0) ||
      (VndrHdr->PageSize > 0x00100000U) ||
      (VndrHdr->HeaderSize < ((VndrHdr->HeaderVersion >= 4) ? sizeof (VENDOR_BOOT_HDR_V4) : sizeof (VENDOR_BOOT_HDR_V3))) ||
      (VndrHdr->HeaderSize > VndrPartSz)) {
    Print (L"[LinuxLoader] Invalid vendor_boot page/header size.\n");
    return EFI_UNSUPPORTED;
  }

  PageSize = 4096;
  VndrPageSize = VndrHdr->PageSize;
  Print (L"[LinuxLoader] vendor_boot header: version=%u page_size=0x%x header_size=0x%x vendor_ramdisk_size=0x%x dtb_size=0x%x dtb_addr=0x%lx partition_bytes=0x%lx\n",
         VndrHdr->HeaderVersion,
         VndrHdr->PageSize,
         VndrHdr->HeaderSize,
         VndrHdr->VendorRamdiskSize,
         VndrHdr->DtbSize,
         VndrHdr->DtbAddr,
         (UINT64)VndrPartSz);
  KernelOffset = PageSize;
  BootRdOffset = KernelOffset + ALIGN_VALUE (BootHdr->KernelSize, PageSize);
  VndrRdOffset = ALIGN_VALUE (VndrHdr->HeaderSize, VndrPageSize);

  if ((BootRdOffset > BootPartSz) ||
      (BootHdr->RamdiskSize > (BootPartSz - BootRdOffset)) ||
      (VndrRdOffset > VndrPartSz) ||
      (VndrHdr->VendorRamdiskSize > (VndrPartSz - VndrRdOffset))) {
    Print (L"[LinuxLoader] boot/vendor ramdisk lies outside its partition buffer.\n");
    return EFI_BAD_BUFFER_SIZE;
  }

  DtbOffset = VndrRdOffset + ALIGN_VALUE (VndrHdr->VendorRamdiskSize, VndrPageSize);
  if ((DtbOffset > VndrPartSz) || (VndrHdr->DtbSize > (VndrPartSz - DtbOffset))) {
    Print (L"[LinuxLoader] vendor_boot DTB lies outside its partition buffer.\n");
    return EFI_BAD_BUFFER_SIZE;
  }

  if (VndrHdr->HeaderVersion >= 4) {
    VendorRamdiskTableSize = VndrHdrV4->VendorRamdiskTableSize;
    BootconfigSize = VndrHdrV4->BootconfigSize;

    if (VndrHdr->DtbSize > MAX_UINTN - DtbOffset) {
      return EFI_BAD_BUFFER_SIZE;
    }
    VendorRamdiskTableOffset = DtbOffset + ALIGN_VALUE (VndrHdr->DtbSize, VndrPageSize);
    if ((VendorRamdiskTableOffset > VndrPartSz) ||
        (VendorRamdiskTableSize > (VndrPartSz - VendorRamdiskTableOffset)))
    {
      Print (L"[LinuxLoader] vendor_boot v4 ramdisk table lies outside its partition buffer.\n");
      return EFI_BAD_BUFFER_SIZE;
    }

    if (VendorRamdiskTableSize > MAX_UINTN - VendorRamdiskTableOffset) {
      return EFI_BAD_BUFFER_SIZE;
    }
    BootconfigOffset = VendorRamdiskTableOffset + ALIGN_VALUE (VendorRamdiskTableSize, VndrPageSize);
    if ((BootconfigOffset > VndrPartSz) ||
        (BootconfigSize > (VndrPartSz - BootconfigOffset)))
    {
      Print (L"[LinuxLoader] vendor_boot v4 bootconfig lies outside its partition buffer.\n");
      return EFI_BAD_BUFFER_SIZE;
    }
  }

  VOID  *KernelPtr = (UINT8 *)BootPart + KernelOffset;
  VOID  *BootRdPtr = (UINT8 *)BootPart + BootRdOffset;
  VOID  *VndrRdPtr = (UINT8 *)VndrPart + VndrRdOffset;
  VOID        *RawDtbPtr = NULL;
  UINTN       RawDtbAvailableSize = 0;
  VOID        *ValidLiveDtbPtr = LocateSbootLiveFdt ();
  CONST CHAR8 *DtbSource = NULL;
  UINT32      SelectedDtTableIndex = MAX_UINT32;
  VOID        *SelectedDtbo = NULL;
  UINTN       SelectedDtboSize = 0;
  UINT32      SelectedDtboIndex = MAX_UINT32;
  CHAR8       DtboDiagnostic[384];

  ZeroMem (DtboDiagnostic, sizeof (DtboDiagnostic));
  if (ValidLiveDtbPtr == NULL) {
    Print (L"[LinuxLoader] S-Boot live DTB is unavailable; Exynos reserved-memory restoration will fail closed.\n");
  }

  // Android vendor_boot v3/v4 places the DTB after the page-rounded header
  // and page-rounded vendor-ramdisk section. dtb_addr is a physical load
  // address from the header; it is not a byte offset within this partition.
  Print (L"[LinuxLoader] vendor_boot DTB file offset=0x%lx (ALIGN(header_size,page_size) + ALIGN(vendor_ramdisk_size,page_size)); dtb_addr=0x%lx is load-address metadata.\n",
         (UINT64)DtbOffset, VndrHdr->DtbAddr);

  if (USE_SBOOT_LIVE_DTB_DIRECTLY != 0) {
    if (ValidLiveDtbPtr == NULL) {
      Print (L"[LinuxLoader] Direct A/B mode requires S-Boot's original live DTB.\n");
      return EFI_NOT_FOUND;
    }

    RawDtbPtr = ValidLiveDtbPtr;
    RawDtbAvailableSize = FdtTotalSize (ValidLiveDtbPtr);
    DtbSource = "S-Boot live DTB (direct A/B)";
    AsciiSPrint (VendorDtbDiagnostic, sizeof (VendorDtbDiagnostic),
                 "vendor_boot DTB bypassed by USE_SBOOT_LIVE_DTB_DIRECTLY=1");
    Print (L"[LinuxLoader] Direct A/B mode selected LiveDtbAddr=0x%lx; vendor_boot DTB table is bypassed.\n",
           (UINT64)(UINTN)RawDtbPtr);
  } else {
    if (VndrHdr->DtbSize == 0) {
      AsciiSPrint (VendorDtbDiagnostic, sizeof (VendorDtbDiagnostic),
                   "v%u DTB rejected: dtb_size=0 (dtb_addr=0x%lx)",
                   VndrHdr->HeaderVersion, VndrHdr->DtbAddr);
    } else if (IsAndroidDtTable ((UINT8 *)VndrPart + DtbOffset, VndrHdr->DtbSize)) {
      EFI_STATUS DtTableStatus;
  
      DtTableStatus = SelectFdtFromAndroidDtTable (
                        "vendor_boot",
                        (UINT8 *)VndrPart + DtbOffset,
                        VndrHdr->DtbSize,
                        ValidLiveDtbPtr,
                        &RawDtbPtr,
                        &RawDtbAvailableSize,
                        &SelectedDtTableIndex,
                        VendorDtbDiagnostic,
                        sizeof (VendorDtbDiagnostic)
                        );
      if (EFI_ERROR (DtTableStatus)) {
        RawDtbPtr = NULL;
        RawDtbAvailableSize = 0;
        Print (L"[LinuxLoader] vendor_boot DT_TABLE selection failed: %a (%r)\n",
               VendorDtbDiagnostic, DtTableStatus);
      }
    } else {
      RawDtbPtr = FindValidFdt ((UINT8 *)VndrPart + DtbOffset, VndrHdr->DtbSize);
    }
  
    if (RawDtbPtr != NULL) {
      DtbSource = "vendor_boot base DTB";
    }
  
    // vendor_boot already contains the offline-merged DTB table. Use its
    // selected entry directly; never substitute an external merged.dtb file.
    if (RawDtbPtr == NULL) {
      Print (L"[LinuxLoader] No valid DTB was found in vendor_boot.\n");
      return EFI_NOT_FOUND;
    }
  
  }

#if SKIP_DTBO_APPLY
  if (USE_SBOOT_LIVE_DTB_DIRECTLY != 0) {
    DtbSource = "S-Boot live DTB (direct A/B)";
    AsciiSPrint (DtboDiagnostic, sizeof (DtboDiagnostic),
                 "direct live DTB selected; runtime DTBO application disabled");
    Print (L"[linuxloader] using S-Boot LiveDtbAddr directly: 0x%lx totalsize=0x%x; vendor_boot merged DTB bypassed.\n",
           (UINT64)(UINTN)RawDtbPtr, (UINT32)FdtTotalSize (RawDtbPtr));
  } else {
    DtbSource = "vendor_boot pre-merged DTB";
    AsciiSPrint (DtboDiagnostic, sizeof (DtboDiagnostic),
                 "vendor_boot DTB is pre-merged offline; runtime DTBO application disabled");
    Print (L"[linuxloader] using pre-merged vendor_boot DTB: table_index=%u available=0x%lx totalsize=0x%x; FdtOverlayApply disabled (SKIP_DTBO_APPLY=1)\n",
           SelectedDtTableIndex, (UINT64)RawDtbAvailableSize, (UINT32)FdtTotalSize (RawDtbPtr));
  }
  (VOID)DtboPart;
  (VOID)DtboPartSz;
  (VOID)SelectedDtboIndex;
#else
  {
    EFI_STATUS DtboStatus;

    if ((DtboPart == NULL) || (DtboPartSz < DT_TABLE_HEADER_MIN_SIZE)) {
      AsciiSPrint (DtboDiagnostic, sizeof (DtboDiagnostic),
                   "dtbo partition unavailable; clean vendor_boot base cannot be merged");
      DtboStatus = EFI_NOT_FOUND;
    } else if (!IsAndroidDtTable (DtboPart, DtboPartSz)) {
      AsciiSPrint (DtboDiagnostic, sizeof (DtboDiagnostic),
                   "dtbo partition does not start with Android DT_TABLE magic");
      DtboStatus = EFI_UNSUPPORTED;
    } else {
      Print (L"[LinuxLoader] Parsing dtbo partition DT_TABLE (partition_bytes=0x%lx).\n",
             (UINT64)DtboPartSz);
      DtboStatus = SelectFdtFromAndroidDtTable (
                     "dtbo",
                     DtboPart,
                     DtboPartSz,
                     ValidLiveDtbPtr,
                     &SelectedDtbo,
                     &SelectedDtboSize,
                     &SelectedDtboIndex,
                     DtboDiagnostic,
                     sizeof (DtboDiagnostic)
                     );
    }

    if (EFI_ERROR (DtboStatus) || (SelectedDtbo == NULL)) {
      Print (L"[LinuxLoader] DTBO selection failed (%a, %r); refusing to boot an unmerged vendor_boot base.\n",
             DtboDiagnostic, DtboStatus);
      return EFI_ERROR (DtboStatus) ? DtboStatus : EFI_NOT_FOUND;
    }

    Print (L"[LinuxLoader] Selected o1s DTBO index=%u slice_size=0x%lx; applying to clean vendor_boot base DTB.\n",
           SelectedDtboIndex, (UINT64)SelectedDtboSize);
  }
#endif

  if ((UINTN)VndrHdr->VendorRamdiskSize > MAX_UINTN - (UINTN)BootHdr->RamdiskSize) {
    return EFI_BAD_BUFFER_SIZE;
  }
  RamdiskPayloadSize = (UINTN)VndrHdr->VendorRamdiskSize + (UINTN)BootHdr->RamdiskSize;
  Print (L"[LinuxLoader] Initial ramdisk layout: vendor_boot=%u bytes at offset 0x0, boot generic=%u bytes at offset 0x%lx, concatenated payload=0x%lx bytes.\n",
         VndrHdr->VendorRamdiskSize,
         BootHdr->RamdiskSize,
         (UINT64)VndrHdr->VendorRamdiskSize,
         (UINT64)RamdiskPayloadSize);

  if (BootconfigSize > 0) {
    UINTN BootconfigEnd;
    UINTN AlignedBootconfigEnd;

    if (RamdiskPayloadSize > MAX_UINTN - (UINTN)BootconfigSize) {
      return EFI_BAD_BUFFER_SIZE;
    }
    BootconfigEnd = RamdiskPayloadSize + (UINTN)BootconfigSize;
    if (BootconfigEnd > MAX_UINTN - 3U) {
      return EFI_BAD_BUFFER_SIZE;
    }

    // The initrd + bootconfig + padding (not just bootconfig) is 4-byte aligned.
    AlignedBootconfigEnd = ALIGN_VALUE (BootconfigEnd, 4U);
    BootconfigPaddedSize = AlignedBootconfigEnd - RamdiskPayloadSize;
    if ((BootconfigPaddedSize > MAX_UINT32) ||
        (AlignedBootconfigEnd > MAX_UINTN - BOOTCONFIG_TRAILER_SIZE))
    {
      return EFI_BAD_BUFFER_SIZE;
    }
    TotalRdSize = AlignedBootconfigEnd + BOOTCONFIG_TRAILER_SIZE;
  } else {
    TotalRdSize = RamdiskPayloadSize;
  }

  VOID  *CombinedRd = NULL;
  if (TotalRdSize > 0) {
    CombinedRd = AllocatePages (EFI_SIZE_TO_PAGES (TotalRdSize));
    if (CombinedRd == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    if (VndrHdr->VendorRamdiskSize > 0) {
      CopyMem (CombinedRd, VndrRdPtr, VndrHdr->VendorRamdiskSize);
    }
    if (BootHdr->RamdiskSize > 0) {
      // Append generic boot ramdisk immediately after the complete vendor_boot
      // ramdisk; linux,initrd-start/end below cover both as one contiguous span.
      CopyMem ((UINT8 *)CombinedRd + (UINTN)VndrHdr->VendorRamdiskSize,
               BootRdPtr,
               BootHdr->RamdiskSize);
    }

    if (BootconfigSize > 0) {
      UINT8  *Bootconfig = (UINT8 *)CombinedRd + RamdiskPayloadSize;
      UINT8  *Trailer = Bootconfig + BootconfigPaddedSize;
      UINT32 Checksum;

      CopyMem (Bootconfig, (UINT8 *)VndrPart + BootconfigOffset, BootconfigSize);
      if (BootconfigPaddedSize > BootconfigSize) {
        ZeroMem (Bootconfig + BootconfigSize, BootconfigPaddedSize - BootconfigSize);
      }

      Checksum = CalculateBootconfigChecksum (Bootconfig, BootconfigPaddedSize);
      WriteLittleEndian32 (Trailer, (UINT32)BootconfigPaddedSize);
      WriteLittleEndian32 (Trailer + sizeof (UINT32), Checksum);
      CopyMem (Trailer + 2 * sizeof (UINT32), BOOTCONFIG_MAGIC, BOOTCONFIG_MAGIC_SIZE);

      Print (L"[LinuxLoader] vendor_boot v4 bootconfig: source=%u B padded=%u B checksum=0x%08x\n",
             (UINT32)BootconfigSize, (UINT32)BootconfigPaddedSize, Checksum);
    }
  }

  // Fixed-size Android command-line arrays are not guaranteed to be NUL-terminated.
  VndrHdr->Cmdline[sizeof (VndrHdr->Cmdline) - 1] = '\0';
  BootHdr->Cmdline[sizeof (BootHdr->Cmdline) - 1] = '\0';

  CHAR8 *ExtraCmdline = AllocateZeroPool (4096);
  if (ExtraCmdline == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  if ((VndrHdr->Cmdline[0] != '\0') && (BootHdr->Cmdline[0] != '\0')) {
    AsciiSPrint (ExtraCmdline, 4096, "%a %a", VndrHdr->Cmdline, BootHdr->Cmdline);
  } else if (VndrHdr->Cmdline[0] != '\0') {
    AsciiStrCpyS (ExtraCmdline, 4096, VndrHdr->Cmdline);
  } else if (BootHdr->Cmdline[0] != '\0') {
    AsciiStrCpyS (ExtraCmdline, 4096, BootHdr->Cmdline);
  }

  if ((BootconfigSize > 0) && !CmdlineContainsToken (ExtraCmdline, "bootconfig")) {
    Status = AppendCmdlineToken (ExtraCmdline, 4096, "bootconfig");
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  Print (L"[LinuxLoader] Kernel: %u B | Ramdisk: %u B (vendor=%u + generic=%u + bootconfig/trailer=%u) | DTB: %u B\n",
         BootHdr->KernelSize, (UINT32)TotalRdSize,
         VndrHdr->VendorRamdiskSize, BootHdr->RamdiskSize,
         (UINT32)(TotalRdSize - RamdiskPayloadSize),
         FdtTotalSize (RawDtbPtr));

  return PrepareAndBootKernel (
           ImageHandle,
           KernelPtr,
           BootHdr->KernelSize,
           RawDtbPtr,
           RawDtbAvailableSize,
           SelectedDtbo,
           SelectedDtboSize,
           ValidLiveDtbPtr,
           CombinedRd,
           TotalRdSize,
           ExtraCmdline,
           FALSE,
           DtbSource,
           VendorDtbDiagnostic,
           DtboDiagnostic
           );
}

STATIC
EFI_STATUS
RunLoader (
  IN EFI_HANDLE ImageHandle
  )
{
  EFI_STATUS  Status;
  VOID        *KernelBuf  = NULL;
  UINTN       KernelSize  = 0;
  VOID        *DtbBuf     = NULL;
  UINTN       DtbSize     = 0;
  VOID        *InitrdBuf  = NULL;
  UINTN       InitrdSize  = 0;
  VOID        *CmdBuf     = NULL;
  UINTN       CmdSize     = 0;
  VOID        *BootPart   = NULL;
  UINTN       BootPartSz  = 0;
  VOID        *VndrPart   = NULL;
  UINTN       VndrPartSz  = 0;
  VOID        *DtboPart   = NULL;
  UINTN       DtboPartSz  = 0;

  ConnectAllStorageControllers ();
  DumpAvailableGptPartitions ();

  // 1. Check FAT32 / USB for unpacked \EFI\Linux\Image + o1s.dtb
  if (!EFI_ERROR (ReadFileFromAnyFs (L"\\EFI\\Linux\\Image", &KernelBuf, &KernelSize)) &&
      !EFI_ERROR (ReadFileFromAnyFs (L"\\EFI\\Linux\\o1s.dtb", &DtbBuf, &DtbSize)))
  {
    VOID *ValidDtb = FindValidFdt (DtbBuf, DtbSize);
    if (ValidDtb != NULL) {
      Print (L"[LinuxLoader] Booting unpacked FAT32 \\EFI\\Linux\\Image\n");
      ReadFileFromAnyFs (L"\\EFI\\Linux\\initrd.img", &InitrdBuf, &InitrdSize);
      ReadFileFromAnyFs (L"\\EFI\\Linux\\cmdline.txt", &CmdBuf, &CmdSize);
      return PrepareAndBootKernel (
               ImageHandle,
               KernelBuf,
               KernelSize,
               ValidDtb,
               DtbSize - (UINTN)((UINT8 *)ValidDtb - (UINT8 *)DtbBuf),
               NULL,
               0,
               NULL,
               InitrdBuf,
               InitrdSize,
               (CONST CHAR8 *)CmdBuf,
               TRUE,
               "FAT32 o1s.dtb",
               "vendor_boot not used for unpacked FAT32 boot",
               "dtbo not used for unpacked FAT32 boot"
               );
    }
  }

  // Locate vendor_boot (FAT32 override first, otherwise UFS 'vendor_boot' partition)
  if (EFI_ERROR (ReadFileFromAnyFs (L"\\EFI\\Linux\\vendor_boot.img", &VndrPart, &VndrPartSz))) {
    Status = ReadGptPartition (L"vendor_boot", 64 * SIZE_1MB, &VndrPart, &VndrPartSz);
    if (EFI_ERROR (Status)) {
      Print (L"[LinuxLoader] Failed to locate 'vendor_boot': %r\n", Status);
      return Status;
    }
  }

#if SKIP_DTBO_APPLY
  Print (L"[linuxloader] skipping dtbo partition read (SKIP_DTBO_APPLY=1)\n");
#else
  Status = ReadGptPartition (L"dtbo", 64 * SIZE_1MB, &DtboPart, &DtboPartSz);
  if (EFI_ERROR (Status)) {
    DtboPart = NULL;
    DtboPartSz = 0;
    Print (L"[LinuxLoader] dtbo GPT partition unavailable: %r; S-Boot live FDT remains the safe fallback.\n",
           Status);
  } else {
    Print (L"[LinuxLoader] Read dtbo GPT partition: 0x%lx bytes.\n", (UINT64)DtboPartSz);
  }

#endif

  // 2. Check FAT32 / USB for \EFI\Linux\boot.img
  if (!EFI_ERROR (ReadFileFromAnyFs (L"\\EFI\\Linux\\boot.img", &BootPart, &BootPartSz))) {
    Print (L"[LinuxLoader] Booting FAT32 \\EFI\\Linux\\boot.img + vendor_boot\n");
    return BootFromAndroidBuffers (ImageHandle, BootPart, BootPartSz, VndrPart, VndrPartSz, DtboPart, DtboPartSz);
  }

  // 3. Check alternate UFS partitions (never 'boot', since UEFI resides there)
  // Prefer the recovery boot image, then force first-stage init into normal
  // Android mode so it mounts super instead of entering recovery mode.
  CONST CHAR16 *AltPartitions[] = { L"recovery", L"linux", L"boot_a" };
  for (UINTN i = 0; i < ARRAY_SIZE (AltPartitions); i++) {
    BootPart   = NULL;
    BootPartSz = 0;
    if (!EFI_ERROR (ReadGptPartition (AltPartitions[i], 64 * SIZE_1MB, &BootPart, &BootPartSz))) {
      if (IsValidAndroidV3BootImg (BootPart, BootPartSz)) {
        Print (L"[LinuxLoader] Booting UFS '%s' + vendor_boot\n", AltPartitions[i]);
        return BootFromAndroidBuffers (ImageHandle, BootPart, BootPartSz, VndrPart, VndrPartSz, DtboPart, DtboPartSz);
      }
      Print (L"[LinuxLoader] Partition '%s' does not contain an Android v3 ARM64 Image.\n", AltPartitions[i]);
      FreePages (BootPart, EFI_SIZE_TO_PAGES (BootPartSz));
    }
  }

  Print (L"[LinuxLoader] No valid boot.img found in FAT32 or recovery/linux/boot_a.\n");
  return EFI_NOT_FOUND;
}

EFI_STATUS
EFIAPI
LinuxLoaderMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS Status;

  (VOID)SystemTable;
  Status = RunLoader (ImageHandle);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] Exiting with %r in 5 seconds...\n", Status);
    gBS->Stall (5000000);
  }
  return Status;
}
