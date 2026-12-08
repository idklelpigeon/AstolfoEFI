#include <Library/BaseLib.h>
#include <Library/PlatformMemoryMapLib.h>

static ARM_MEMORY_REGION_DESCRIPTOR_EX gDeviceMemoryDescriptorEx[] = {
  /* Name               Address     Length      HobOption        ResourceAttribute    ArmAttributes               ResourceType          MemoryType */

  // DDR Memory Regions (Exynos 2100 8GB RAM map, avoiding TZASC / EL3 monitor carveouts)
  {"RAM Partition 0",   0x80000000, 0x3AC00000, AddMem,          SYS_MEM_CAP,         WRITE_BACK_XN,              EFI_RESOURCE_SYSTEM_MEMORY, EfiConventionalMemory},
  // 0xBAC00000 - 0xC0000000: EL3 / TZASC / Secure Monitor carveout (DO NOT MAP)
  {"RAM Partition 1",   0xC0000000, 0x31000000, AddMem,          SYS_MEM_CAP,         WRITE_BACK_XN,              EFI_RESOURCE_SYSTEM_MEMORY, EfiConventionalMemory},
  {"Display Reserved",  0xF1000000, 0x01800000, AddMem,          SYS_MEM_CAP,         WRITE_THROUGH_XN,           EFI_RESOURCE_MEMORY_RESERVED, EfiReservedMemoryType},
  {"RAM Partition 2",   0xF2800000, 0x0D800000, AddMem,          SYS_MEM_CAP,         WRITE_BACK_XN,              EFI_RESOURCE_SYSTEM_MEMORY, EfiConventionalMemory},

  // SoC Peripheral MMIO (GICv3, CMU, PMU, DECON/DPU, UFS, USB)
  {"Peripherals",       0x10000000, 0x10000000, AddDev,          MMIO_CAP,            UNCACHED_UNBUFFERED_XN,     EFI_RESOURCE_MEMORY_MAPPED_IO, EfiMemoryMappedIO},

  // Terminator
  {"Terminator", 0, 0, 0, 0, 0, 0, 0}
};

ARM_MEMORY_REGION_DESCRIPTOR_EX *
GetPlatformMemoryMap (
  VOID
  )
{
  return gDeviceMemoryDescriptorEx;
}
