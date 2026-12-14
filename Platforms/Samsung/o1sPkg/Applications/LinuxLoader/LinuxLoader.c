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

#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Guid/Fdt.h>

#define ANDROID_BOOT_MAGIC       "ANDROID!"
#define ANDROID_BOOT_MAGIC_SIZE  8
#define VENDOR_BOOT_MAGIC        "VNDRBOOT"
#define VENDOR_BOOT_MAGIC_SIZE   8
#define ARM64_IMAGE_MAGIC        0x644d5241U
#define SAMSUNG_DT_HEADER_SIZE   64
#define FDT_EXTRA_SPACE                 0x3000U
#define SBOOT_LIVE_DTB_ADDR             0x9DE40000ULL
#define SBOOT_LIVE_DTB_MAX              0x00100000U
#define ARM64_IMAGE_HEADER_SIZE         64U
#define ARM64_KERNEL_ALIGNMENT         0x00200000ULL
#define ARM64_INITRD_WINDOW_ALIGNMENT  0x40000000ULL
#define ARM64_INITRD_WINDOW_MAX_SIZE   0x800000000ULL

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

VOID EFIAPI Arm64MaskInterrupts (VOID);
VOID EFIAPI Arm64LinuxBoot (IN VOID *KernelEntry, IN VOID *DeviceTree);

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

  if ((FdtCheckHeader (Blob) == 0) && (FdtTotalSize (Blob) <= BlobSize)) {
    return Blob;
  }

  if (BlobSize > SAMSUNG_DT_HEADER_SIZE + 40) {
    VOID *OffsetBlob = (UINT8 *)Blob + SAMSUNG_DT_HEADER_SIZE;
    if ((FdtCheckHeader (OffsetBlob) == 0) &&
        (FdtTotalSize (OffsetBlob) <= BlobSize - SAMSUNG_DT_HEADER_SIZE))
    {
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
  UINT64 RequiredImageSize, AllocationSize, AllocationBytes;
  UINT64 DramBase, BestBase, RegionStart, RegionEnd, CandidateBase;
  EFI_PHYSICAL_ADDRESS AllocationBase;
  EFI_MEMORY_DESCRIPTOR *MemoryMap;
  UINTN MapSize, MapKey, DescriptorSize, EntryCount, Pages, Index;
  UINT32 DescriptorVersion;

  if ((SourceImage == NULL) || (KernelImage == NULL) ||
      (KernelMemorySize == NULL) || (TextOffset == NULL) ||
      (ImageSize == NULL) || (KernelBase == NULL) ||
      (SourceSize < ARM64_IMAGE_HEADER_SIZE)) {
    return EFI_INVALID_PARAMETER;
  }

  Header = (ARM64_IMAGE_HEADER *)(UINTN)SourceImage;
  if (Header->Magic != ARM64_IMAGE_MAGIC) {
    Print (L"[LinuxLoader] Invalid ARM64 Image magic: 0x%08x\n", Header->Magic);
    return EFI_UNSUPPORTED;
  }

  *TextOffset = Header->TextOffset;
  *ImageSize = Header->ImageSize;
  if (*ImageSize == 0) {
    Print (L"[LinuxLoader] image_size=0 legacy Image cannot be safely sized for BSS.\n");
    return EFI_UNSUPPORTED;
  }
  if ((Header->Flags & BIT0) != 0) {
    Print (L"[LinuxLoader] Big-endian ARM64 kernel is unsupported.\n");
    return EFI_UNSUPPORTED;
  }
  if ((*TextOffset & (EFI_PAGE_SIZE - 1)) != 0) {
    Print (L"[LinuxLoader] Invalid text_offset alignment: 0x%lx\n", *TextOffset);
    return EFI_UNSUPPORTED;
  }

  RequiredImageSize = (*ImageSize > SourceSize) ? *ImageSize : SourceSize;
  if (*TextOffset > MAX_UINT64 - RequiredImageSize) {
    return EFI_BAD_BUFFER_SIZE;
  }
  AllocationSize = *TextOffset + RequiredImageSize;
  if (AllocationSize > (MAX_UINTN - EFI_PAGE_SIZE)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Pages = (UINTN)((AllocationSize + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE);
  if (Pages == 0) {
    return EFI_BAD_BUFFER_SIZE;
  }
  AllocationBytes = (UINT64)Pages * EFI_PAGE_SIZE;
  DramBase = FixedPcdGet64 (PcdSystemMemoryBase);
  BestBase = MAX_UINT64;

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
  Status = gBS->GetMemoryMap (&MapSize, MemoryMap, &MapKey, &DescriptorSize, &DescriptorVersion);
  if (EFI_ERROR (Status) || (DescriptorSize < sizeof (EFI_MEMORY_DESCRIPTOR))) {
    FreePool (MemoryMap);
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  EntryCount = MapSize / DescriptorSize;
  for (Index = 0; Index < EntryCount; Index++) {
    EFI_MEMORY_DESCRIPTOR *Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)MemoryMap + Index * DescriptorSize);
    if ((Descriptor->Type != EfiConventionalMemory) || (Descriptor->NumberOfPages == 0) ||
        (Descriptor->NumberOfPages > (MAX_UINT64 / EFI_PAGE_SIZE))) {
      continue;
    }

    RegionStart = (Descriptor->PhysicalStart > DramBase) ? Descriptor->PhysicalStart : DramBase;
    RegionEnd = Descriptor->PhysicalStart + Descriptor->NumberOfPages * EFI_PAGE_SIZE;
    if ((RegionEnd < Descriptor->PhysicalStart) ||
        (RegionStart > MAX_UINT64 - (ARM64_KERNEL_ALIGNMENT - 1))) {
      continue;
    }

    CandidateBase = (RegionStart + ARM64_KERNEL_ALIGNMENT - 1) & ~(ARM64_KERNEL_ALIGNMENT - 1);
    if ((CandidateBase < RegionStart) || (CandidateBase > RegionEnd) ||
        (AllocationBytes > RegionEnd - CandidateBase)) {
      continue;
    }
    if (CandidateBase < BestBase) {
      BestBase = CandidateBase;
    }
  }

  FreePool (MemoryMap);
  if (BestBase == MAX_UINT64) {
    Print (L"[LinuxLoader] No conventional DRAM range can hold the kernel allocation.\n");
    return EFI_OUT_OF_RESOURCES;
  }

  AllocationBase = BestBase;
  Status = gBS->AllocatePages (AllocateAddress, EfiLoaderData, Pages, &AllocationBase);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] AllocateAddress(0x%lx, %u pages) failed: %r\n", BestBase, (UINT32)Pages, Status);
    return Status;
  }

  *KernelImage = (VOID *)(UINTN)(AllocationBase + *TextOffset);
  CopyMem (*KernelImage, SourceImage, SourceSize);
  if (*ImageSize > SourceSize) {
    ZeroMem ((UINT8 *)*KernelImage + SourceSize, (UINTN)(*ImageSize - SourceSize));
  }

  *KernelMemorySize = (UINTN)RequiredImageSize;
  *KernelBase = BestBase;
  Print (L"[LinuxLoader] ARM64 Image: text_offset=0x%lx image_size=0x%lx flags=0x%lx\n",
         *TextOffset, *ImageSize, Header->Flags);
  Print (L"[LinuxLoader] Kernel placement: 2MiB base=0x%lx Image=0x%lx reserved=0x%lx\n",
         BestBase, (UINT64)(UINTN)*KernelImage, RequiredImageSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ValidateInitrdPlacement (
  IN EFI_PHYSICAL_ADDRESS KernelAddress,
  IN UINTN KernelSize,
  IN VOID *InitrdBuffer,
  IN UINTN InitrdSize
  )
{
  UINT64 KernelEnd, InitrdStart, InitrdEnd, WindowBase, RangeEnd, InitrdWindowBase;

  if ((KernelSize == 0) || (KernelAddress > MAX_UINT64 - KernelSize)) {
    return EFI_INVALID_PARAMETER;
  }
  KernelEnd = KernelAddress + KernelSize;
  WindowBase = KernelAddress & ~(ARM64_INITRD_WINDOW_ALIGNMENT - 1);
  if ((InitrdBuffer == NULL) || (InitrdSize == 0)) {
    return EFI_SUCCESS;
  }

  InitrdStart = (UINT64)(UINTN)InitrdBuffer;
  if (InitrdStart > MAX_UINT64 - InitrdSize) {
    return EFI_INVALID_PARAMETER;
  }
  InitrdEnd = InitrdStart + InitrdSize;
  InitrdWindowBase = InitrdStart & ~(ARM64_INITRD_WINDOW_ALIGNMENT - 1);
  if (InitrdWindowBase < WindowBase) {
    WindowBase = InitrdWindowBase;
  }

  RangeEnd = (KernelEnd > InitrdEnd) ? KernelEnd : InitrdEnd;
  if ((RangeEnd < WindowBase) || ((RangeEnd - WindowBase) > ARM64_INITRD_WINDOW_MAX_SIZE)) {
    Print (L"[LinuxLoader] Kernel/initrd exceed the ARM64 1GiB-aligned, <=32GiB window.\n");
    return EFI_UNSUPPORTED;
  }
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
      return EFI_SUCCESS;
    }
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
PrepareAndBootKernel (
  IN EFI_HANDLE   ImageHandle,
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
  VOID        *KernelImage;
  UINTN       KernelMemorySize;
  UINT64      TextOffset;
  UINT64      ImageSize;
  UINT64      KernelBase;
  UINTN       RawFdtSize;
  UINTN       NewFdtSize;
  UINTN       FdtBufferSize;
  VOID        *Fdt;
  INTN        Chosen;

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

  if ((RawFdt == NULL) || (FdtCheckHeader (RawFdt) != 0)) {
    Print (L"[LinuxLoader] Invalid input DTB.\n");
    return EFI_INVALID_PARAMETER;
  }

  RawFdtSize = FdtTotalSize (RawFdt);
  if ((RawFdtSize < 40) || (RawFdtSize > (0x00200000U - FDT_EXTRA_SPACE))) {
    Print (L"[LinuxLoader] DTB size is invalid or exceeds the 2MiB ARM64 limit: 0x%x\n", (UINT32)RawFdtSize);
    return EFI_BAD_BUFFER_SIZE;
  }

  NewFdtSize = RawFdtSize + FDT_EXTRA_SPACE;
  FdtBufferSize = EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (NewFdtSize));
  Fdt = AllocatePages (EFI_SIZE_TO_PAGES (NewFdtSize));
  if (Fdt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (FdtOpenInto (RawFdt, Fdt, (INT32)NewFdtSize) != 0) {
    Print (L"[LinuxLoader] FdtOpenInto failed.\n");
    return EFI_INVALID_PARAMETER;
  }

  if (((UINTN)Fdt & 7U) != 0) {
    Print (L"[LinuxLoader] Allocated DTB is not 8-byte aligned.\n");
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

  Chosen = FdtSubnodeOffset (Fdt, 0, "chosen");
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
    if (FdtSetProp (Fdt, Chosen, "bootargs", MergedCmdline, (INT32)AsciiStrSize (MergedCmdline)) != 0) {
      Print (L"[LinuxLoader] Failed to set /chosen/bootargs.\n");
      return EFI_DEVICE_ERROR;
    }
  }

  if ((InitrdBuf != NULL) && (InitrdSize > 0)) {
    UINT64 InitrdStart, InitrdEnd, ExpectedValue;
    INT32 PropertySize;
    CONST VOID *Property;

    Status = ValidateInitrdPlacement ((EFI_PHYSICAL_ADDRESS)(UINTN)KernelImage,
                                      KernelMemorySize, InitrdBuf, InitrdSize);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    InitrdStart = (UINT64)(UINTN)InitrdBuf;
    if (InitrdStart > MAX_UINT64 - InitrdSize) {
      return EFI_INVALID_PARAMETER;
    }
    InitrdEnd = InitrdStart + InitrdSize;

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

  Print (L"[LinuxLoader] Raw ARM64 handoff: kernel=0x%lx dtb=0x%lx\n",
         (UINT64)(UINTN)KernelImage, (UINT64)(UINTN)Fdt);

  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, Fdt);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] InstallConfigurationTable(FDT) failed: %r\n", Status);
    return Status;
  }

  Status = ExitBootServicesWithRetry (ImageHandle);
  if (EFI_ERROR (Status)) {
    Print (L"[LinuxLoader] ExitBootServices failed: %r\n", Status);
    return Status;
  }

  Arm64MaskInterrupts ();
  WriteBackInvalidateDataCacheRange (KernelImage, KernelMemorySize);
  if ((InitrdBuf != NULL) && (InitrdSize > 0)) {
    WriteBackInvalidateDataCacheRange (InitrdBuf, InitrdSize);
  }
  WriteBackInvalidateDataCacheRange (Fdt, FdtBufferSize);

  Arm64LinuxBoot (KernelImage, Fdt);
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
  IN EFI_HANDLE ImageHandle,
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

  UINTN PageSize;
  UINTN VndrPageSize;
  UINTN KernelOffset;
  UINTN BootRdOffset;
  UINTN VndrRdOffset;
  UINTN DtbOffset;

  if ((VndrHdr->PageSize == 0) ||
      ((VndrHdr->PageSize & (VndrHdr->PageSize - 1)) != 0) ||
      (VndrHdr->PageSize > 0x00100000U) ||
      (VndrHdr->HeaderSize < sizeof (VENDOR_BOOT_HDR_V3)) ||
      (VndrHdr->HeaderSize > VndrPartSz)) {
    Print (L"[LinuxLoader] Invalid vendor_boot page/header size.\n");
    return EFI_UNSUPPORTED;
  }

  PageSize = 4096;
  VndrPageSize = VndrHdr->PageSize;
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
           ImageHandle,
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
      return PrepareAndBootKernel (ImageHandle, KernelBuf, KernelSize, ValidDtb, InitrdBuf, InitrdSize, (CONST CHAR8 *)CmdBuf, TRUE);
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
    return BootFromAndroidBuffers (ImageHandle, BootPart, BootPartSz, VndrPart, VndrPartSz);
  }

  // 3. Check alternate UFS partitions (never 'boot', since UEFI resides there)
  CONST CHAR16 *AltPartitions[] = { L"linux", L"boot_a", L"recovery" };
  for (UINTN i = 0; i < ARRAY_SIZE (AltPartitions); i++) {
    BootPart   = NULL;
    BootPartSz = 0;
    if (!EFI_ERROR (ReadGptPartition (AltPartitions[i], 64 * SIZE_1MB, &BootPart, &BootPartSz))) {
      if (IsValidAndroidV3BootImg (BootPart, BootPartSz)) {
        Print (L"[LinuxLoader] Booting UFS '%s' + vendor_boot\n", AltPartitions[i]);
        return BootFromAndroidBuffers (ImageHandle, BootPart, BootPartSz, VndrPart, VndrPartSz);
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
