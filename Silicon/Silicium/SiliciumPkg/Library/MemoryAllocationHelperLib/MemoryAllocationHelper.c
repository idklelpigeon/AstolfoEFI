/**
  Copyright (c) 2015-2018, 2020, The Linux Foundation. All rights reserved.
  Copyright (c) 2022. Sunflower2333. All rights reserved.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions are met:

  - Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.

  - Redistributions in binary form must reproduce the above
    copyright notice, this list of conditions and the following
    disclaimer in the documentation and/or other materials provided
    with the distribution.

  - Neither the name of The Linux Foundation nor the names of its
    contributors may be used to endorse or promote products derived
    from this software without specific prior written permission.

  THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
  WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
  MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
  ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
  BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
  BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
  WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
  OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
  IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**/

#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationHelperLib.h>
#include <Library/ArmMmuLib.h>

EFI_STATUS
MapMemoryRegion (
  IN EFI_PHYSICAL_ADDRESS Address,
  IN UINT64               Length,
  IN EFI_MEMORY_TYPE      Type)
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_TYPE              MemoryType;
  EFI_PHYSICAL_ADDRESS             BaseAddress;
  UINT64                           MappingLength;
  ARM_MEMORY_REGION_ATTRIBUTES    ArmAttribute;

  if (Length == 0) {
    return EFI_INVALID_PARAMETER;
  }

  BaseAddress   = Address;
  MappingLength = Length;

  // Set Memory Region Details
  switch (Type) {
    case EfiConventionalMemory:
      MemoryType   = EfiGcdMemoryTypeSystemMemory;
      ArmAttribute = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
      break;

    case EfiMemoryMappedIO:
      MemoryType   = EfiGcdMemoryTypeMemoryMappedIo;
      ArmAttribute = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
      break;

    default:
      return EFI_UNSUPPORTED;
  }

  //
  // PEI may already have described this region through a resource HOB.
  // Reuse its GCD descriptor, but still set the CPU memory-space
  // attributes below. SetMemorySpaceAttributes() is what asks the
  // registered CPU architectural protocol to apply the mapping/attributes.
  //
  {
    EFI_GCD_MEMORY_SPACE_DESCRIPTOR GcdDescriptor;

    Status = gDS->GetMemorySpaceDescriptor (Address, &GcdDescriptor);
    if (EFI_ERROR (Status)) {
      if (Status != EFI_NOT_FOUND) {
        DEBUG ((EFI_D_ERROR, "GetMemorySpaceDescriptor(0x%llx) failed: %r\n",
          Address, Status));
        return Status;
      }

      Status = gDS->AddMemorySpace (MemoryType, Address, Length, 0xF);
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR, "AddMemorySpace(0x%llx, 0x%llx) failed: %r\n",
          Address, Length, Status));
        return Status;
      }
    } else {
      if (GcdDescriptor.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
        Status = gDS->AddMemorySpace (MemoryType, Address, Length, 0xF);
        if (EFI_ERROR (Status)) {
          DEBUG ((EFI_D_ERROR, "AddMemorySpace(0x%llx, 0x%llx) failed: %r\n",
            Address, Length, Status));
          return Status;
        }
      } else if (GcdDescriptor.GcdMemoryType != MemoryType) {
        DEBUG ((EFI_D_ERROR, "GCD type mismatch at 0x%llx: expected %u got %u\n",
          Address, MemoryType, GcdDescriptor.GcdMemoryType));
        return EFI_ACCESS_DENIED;
      } else if ((Address < GcdDescriptor.BaseAddress) ||
                 (Length > GcdDescriptor.Length) ||
                 ((Address - GcdDescriptor.BaseAddress) > (GcdDescriptor.Length - Length))) {
        DEBUG ((EFI_D_ERROR, "GCD descriptor 0x%llx+0x%llx does not cover 0x%llx+0x%llx\n",
          GcdDescriptor.BaseAddress, GcdDescriptor.Length, Address, Length));
        return EFI_ACCESS_DENIED;
      } else {
        // Apply attributes to the complete existing descriptor, not only
        // the first page requested by the caller.
        BaseAddress   = GcdDescriptor.BaseAddress;
        MappingLength = GcdDescriptor.Length;
      }
    }
  }

  //
  // Always update the GCD/CPU mapping, including when the GCD descriptor
  // already existed from PEI. For MMIO this must be EFI_MEMORY_UC.
  //
  if (Type == EfiMemoryMappedIO) {
    Status = gDS->SetMemorySpaceAttributes (BaseAddress, MappingLength, EFI_MEMORY_UC);
  } else {
    Status = gDS->SetMemorySpaceAttributes (BaseAddress, MappingLength, EFI_MEMORY_WB);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "SetMemorySpaceAttributes(0x%llx, 0x%llx) failed: %r\n",
      BaseAddress, MappingLength, Status));
    return Status;
  }

  DEBUG ((EFI_D_INFO, "GCD memory attributes applied: base=0x%llx length=0x%llx type=%u\n",
    BaseAddress, MappingLength, MemoryType));

  // Keep the ARM MMU attribute in sync with the GCD CPU attribute.
  Status = ArmSetMemoryAttributes (BaseAddress, MappingLength, ArmAttribute, 0);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ArmSetMemoryAttributes(0x%llx, 0x%llx) failed: %r\n",
      BaseAddress, MappingLength, Status));
    return Status;
  }

  return EFI_SUCCESS;
}
