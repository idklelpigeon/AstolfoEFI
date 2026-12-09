[Defines]
  PLATFORM_NAME                  = o1s
  PLATFORM_GUID                  = 4b7a8c90-2e41-4f8a-9c3d-1e5f7a9b2c4d
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/o1sPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Platforms/Samsung/o1sPkg/o1s.fdf
  DEVICE_DXE_FV_COMPONENTS       = Platforms/Samsung/o1sPkg/o1s.fdf.inc

!include Silicon/Samsung/S5E9830Pkg/S5E9830Pkg.dsc

[LibraryClasses.common]
  MemoryMapLib|Platforms/Samsung/o1sPkg/Library/MemoryMapLib/MemoryMapLib.inf

[PcdsFixedAtBuild.common]
  # Exynos 2100 (S5E9840) GICv3 Base Addresses
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x10200000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x10240000

  # Display Geometry (1080x2400 ARGB8888)
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferWidth|1080
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferHeight|2400
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferVisibleWidth|1080
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferVisibleHeight|2400
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferPixelBpp|32

  # Device Metadata & Boot Timeout
  gEfiMdeModulePkgTokenSpaceGuid.PcdFirmwareVendor|L"Samsung"
  gEfiMdeModulePkgTokenSpaceGuid.PcdFirmwareVersionString|L"G991N"
  gEfiMdePkgTokenSpaceGuid.PcdPlatformBootTimeOut|5
