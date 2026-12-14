#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>
#include <Library/FdtLib.h>
#include <Library/FileHandleLib.h>

#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/LoadedImage.h>
#include <Guid/Fdt.h>

#define ANDROID_BOOT_MAGIC       "ANDROID!"
#define ANDROID_BOOT_MAGIC_SIZE  8
#define VENDOR_BOOT_MAGIC        "VNDRBOOT"
#define VENDOR_BOOT_MAGIC_SIZE   8
#define ARM64_IMAGE_MAGIC        0x644d5241U
#define SAMSUNG_DT_HEADER_SIZE   64
#define FDT_EXTRA_SPACE          0x3000
#define SBOOT_LIVE_DTB_ADDR      0x9DE40000ULL
#define SBOOT_LIVE_DTB_MAX       0x00100000U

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
  MEMMAP_DEVICE_PATH        Node1;
  EFI_DEVICE_PATH_PROTOCOL  End;
} KERNEL_MEM_DEVICE_PATH;
#pragma pack()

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
FindValidFdt (
  IN  VOID   *Blob,
  IN  UINTN  BlobSize
  )
{
  if (Blob == NULL || BlobSize < 40) {
    return NULL;
  }

  if (FdtCheckHeader (Blob) == 0) {
    return Blob;
  }

  if (BlobSize > SAMSUNG_DT_HEADER_SIZE + 40) {
    VOID *OffsetBlob = (UINT8 *)Blob + SAMSUNG_DT_HEADER_SIZE;
    if (FdtCheckHeader (OffsetBlob) == 0) {
      return OffsetBlob;
    }
  }

  return NULL;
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
PrepareAndBootKernel (
  IN VOID         *KernelBuf,
  IN UINTN        KernelSize,
  IN VOID         *RawFdt,
  IN VOID         *InitrdBuf,
  IN UINTN        InitrdSize,
  IN CONST CHAR8  *ExtraCmdline,
  IN BOOLEAN      ReplaceCmdline
  )
{
  EFI_STATUS  Status;

  if (KernelSize < 0x40 || *(UINT32 *)((UINT8 *)KernelBuf + 0x38) != ARM64_IMAGE_MAGIC) {
    Print (L"[LinuxLoader] ERROR: Kernel is not an uncompressed ARM64 Image.\n");
    return EFI_UNSUPPORTED;
  }

  UINTN NewFdtSize = (UINTN)FdtTotalSize (RawFdt) + FDT_EXTRA_SPACE;
  VOID  *Fdt       = AllocatePages (EFI_SIZE_TO_PAGES (NewFdtSize));
  if (Fdt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (FdtOpenInto (RawFdt, Fdt, (INT32)NewFdtSize) != 0) {
    return EFI_INVALID_PARAMETER;
  }

  // Preserve S-Boot's runtime memory map when the input DTB already has /memory.
  if (FdtSubnodeOffset (Fdt, 0, "memory") < 0) {
    Status = PatchMemoryNodeFromUefiMap (Fdt);
    if (EFI_ERROR (Status)) {
      Print (L"[LinuxLoader] Failed to patch /memory node: %r\n", Status);
      return Status;
    }
  }

  INTN Chosen = FdtSubnodeOffset (Fdt, 0, "chosen");
  if (Chosen < 0) {
    Chosen = FdtAddSubnode (Fdt, 0, "chosen");
  }
  if (Chosen < 0) {
    return EFI_DEVICE_ERROR;
  }

  CHAR8 *MergedCmdline = AllocateZeroPool (6144);
  if (MergedCmdline == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  INT32       ExistingLen  = 0;
  CONST CHAR8 *ExistingArgs = FdtGetProp (Fdt, Chosen, "bootargs", &ExistingLen);

  if (!ReplaceCmdline && ExistingArgs != NULL && ExistingLen > 0) {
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

  if (MergedCmdline[0] != '\0') {
    FdtSetProp (Fdt, Chosen, "bootargs", MergedCmdline, (INT32)AsciiStrSize (MergedCmdline));
  }

  if (InitrdBuf != NULL && InitrdSize > 0) {
    FdtSetPropU64 (Fdt, Chosen, "linux,initrd-start", (UINT64)(UINTN)InitrdBuf);
    FdtSetPropU64 (Fdt, Chosen, "linux,initrd-end", (UINT64)(UINTN)InitrdBuf + InitrdSize);
  } else {
    FdtDelProp (Fdt, Chosen, "linux,initrd-start");
    FdtDelProp (Fdt, Chosen, "linux,initrd-end");
  }

  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, Fdt);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] InstallConfigurationTable(FDT) failed: %r\n", Status);
    return Status;
  }

  KERNEL_MEM_DEVICE_PATH KernelDp = {
    {
      { HARDWARE_DEVICE_PATH, HW_MEMMAP_DP, { sizeof (MEMMAP_DEVICE_PATH), 0 } },
      EfiLoaderCode,
      (EFI_PHYSICAL_ADDRESS)(UINTN)KernelBuf,
      (EFI_PHYSICAL_ADDRESS)(UINTN)KernelBuf + KernelSize
    },
    { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
  };

  EFI_HANDLE KernelHandle = NULL;
  Status = gBS->LoadImage (
                  TRUE,
                  gImageHandle,
                  (EFI_DEVICE_PATH_PROTOCOL *)&KernelDp,
                  KernelBuf,
                  KernelSize,
                  &KernelHandle
                  );
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] LoadImage failed: %r\n", Status);
    return Status;
  }

  if (MergedCmdline[0] != '\0') {
    EFI_LOADED_IMAGE_PROTOCOL *LoadedImage = NULL;
    if (!EFI_ERROR (gBS->HandleProtocol (KernelHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage))) {
      UINTN  OptLen  = AsciiStrLen (MergedCmdline) + 1;
      CHAR16 *OptStr = AllocateZeroPool (OptLen * sizeof (CHAR16));
      if (OptStr != NULL) {
        AsciiStrToUnicodeStrS (MergedCmdline, OptStr, OptLen);
        LoadedImage->LoadOptions     = OptStr;
        LoadedImage->LoadOptionsSize = (UINT32)(StrLen (OptStr) * sizeof (CHAR16));
      }
    }
  }

  Print (L"[LinuxLoader] Jumping to Linux ARM64 EFI Stub...\n");
  return gBS->StartImage (KernelHandle, NULL, NULL);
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
      Hdr->HeaderVersion < 3 ||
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
  IN VOID   *BootPart,
  IN UINTN  BootPartSz,
  IN VOID   *VndrPart,
  IN UINTN  VndrPartSz
  )
{
  BOOT_IMG_HDR_V3    *BootHdr = (BOOT_IMG_HDR_V3 *)BootPart;
  VENDOR_BOOT_HDR_V3 *VndrHdr = (VENDOR_BOOT_HDR_V3 *)VndrPart;

  if (!IsValidAndroidV3BootImg (BootPart, BootPartSz)) {
    Print (L"[LinuxLoader] Invalid Android v3/v4 boot.img or non-ARM64 kernel\n");
    return EFI_UNSUPPORTED;
  }

  if (VndrPart == NULL || VndrPartSz < sizeof (VENDOR_BOOT_HDR_V3) ||
      CompareMem (VndrHdr->Magic, VENDOR_BOOT_MAGIC, VENDOR_BOOT_MAGIC_SIZE) != 0 ||
      VndrHdr->HeaderVersion < 3)
  {
    Print (L"[LinuxLoader] Invalid vendor_boot header\n");
    return EFI_UNSUPPORTED;
  }

  UINTN PageSize     = 4096;
  UINTN VndrPageSize = VndrHdr->PageSize;
  UINTN KernelOffset = PageSize;
  UINTN BootRdOffset = KernelOffset + ALIGN_VALUE (BootHdr->KernelSize, PageSize);
  UINTN VndrRdOffset = ALIGN_VALUE (VndrHdr->HeaderSize, VndrPageSize);
  UINTN DtbOffset    = VndrRdOffset + ALIGN_VALUE (VndrHdr->VendorRamdiskSize, VndrPageSize);

  VOID  *KernelPtr = (UINT8 *)BootPart + KernelOffset;
  VOID  *BootRdPtr = (UINT8 *)BootPart + BootRdOffset;
  VOID  *VndrRdPtr = (UINT8 *)VndrPart + VndrRdOffset;
  VOID  *RawDtbPtr = NULL;
  VOID  *LiveDtbPtr = (VOID *)(UINTN)SBOOT_LIVE_DTB_ADDR;

  // Prefer S-Boot's live DTB, but never read beyond the reserved 1 MiB copy.
  if ((FdtCheckHeader (LiveDtbPtr) == 0) &&
      (FdtTotalSize (LiveDtbPtr) <= SBOOT_LIVE_DTB_MAX))
  {
    RawDtbPtr = LiveDtbPtr;
    Print (L"[LinuxLoader] Using S-Boot live DTB at 0x9DE40000\n");
  } else {
    RawDtbPtr = FindValidFdt ((UINT8 *)VndrPart + DtbOffset, VndrHdr->DtbSize);
  }

  if (RawDtbPtr == NULL) {
    Print (L"[LinuxLoader] No valid FDT found in vendor_boot DTB section!\n");
    return EFI_NOT_FOUND;
  }

  UINTN TotalRdSize = VndrHdr->VendorRamdiskSize + BootHdr->RamdiskSize;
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
      CopyMem ((UINT8 *)CombinedRd + VndrHdr->VendorRamdiskSize, BootRdPtr, BootHdr->RamdiskSize);
    }
  }

  CHAR8 *ExtraCmdline = AllocateZeroPool (4096);
  if (ExtraCmdline == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  AsciiSPrint (ExtraCmdline, 4096, "%a %a", VndrHdr->Cmdline, BootHdr->Cmdline);

  Print (L"[LinuxLoader] Kernel: %u B | Ramdisk: %u B | DTB: %u B\n",
         BootHdr->KernelSize, (UINT32)TotalRdSize, FdtTotalSize (RawDtbPtr));

  return PrepareAndBootKernel (
           KernelPtr,
           BootHdr->KernelSize,
           RawDtbPtr,
           CombinedRd,
           TotalRdSize,
           ExtraCmdline,
           FALSE
           );
}

STATIC
EFI_STATUS
RunLoader (
  VOID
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
      return PrepareAndBootKernel (KernelBuf, KernelSize, ValidDtb, InitrdBuf, InitrdSize, (CONST CHAR8 *)CmdBuf, TRUE);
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

  // 2. Check FAT32 / USB for \EFI\Linux\boot.img
  if (!EFI_ERROR (ReadFileFromAnyFs (L"\\EFI\\Linux\\boot.img", &BootPart, &BootPartSz))) {
    Print (L"[LinuxLoader] Booting FAT32 \\EFI\\Linux\\boot.img + vendor_boot\n");
    return BootFromAndroidBuffers (BootPart, BootPartSz, VndrPart, VndrPartSz);
  }

  // 3. Check alternate UFS partitions (never 'boot', since UEFI resides there)
  CONST CHAR16 *AltPartitions[] = { L"linux", L"boot_a", L"recovery" };
  for (UINTN i = 0; i < ARRAY_SIZE (AltPartitions); i++) {
    BootPart   = NULL;
    BootPartSz = 0;
    if (!EFI_ERROR (ReadGptPartition (AltPartitions[i], 64 * SIZE_1MB, &BootPart, &BootPartSz))) {
      if (IsValidAndroidV3BootImg (BootPart, BootPartSz)) {
        Print (L"[LinuxLoader] Booting UFS '%s' + vendor_boot\n", AltPartitions[i]);
        return BootFromAndroidBuffers (BootPart, BootPartSz, VndrPart, VndrPartSz);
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
  EFI_STATUS Status = RunLoader ();
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] Exiting with %r in 5 seconds...\n", Status);
    gBS->Stall (5000000);
  }
  return Status;
}
