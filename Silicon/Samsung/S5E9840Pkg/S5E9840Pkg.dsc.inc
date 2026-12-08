## @file
#  Copyright (c) 2021 - 2026, Project-Silicium. All rights reserved.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

[Defines]
  DEFINE SOC_NAME = S5E9840

[LibraryClasses.common]
  PlatformMemoryMapLib|S5E9840Pkg/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.inf
  PlatformPeiLib|S5E9840Pkg/Library/PlatformPeiLib/PlatformPeiLib.inf
  SoCPlatformLib|S5E9840Pkg/Library/SoCPlatformLib/SoCPlatformLib.inf

[PcdsFixedAtBuild.common]
  # CPU Topology: 1x X1 + 3x A78 + 4x A55 (8 cores total)
  gArmPlatformTokenSpaceGuid.PcdCoreCount|8
  gArmPlatformTokenSpaceGuid.PcdClusterCount|3

  # GICv3 Base Addresses (S5E9840 / Exynos 2100)
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x10400000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x10440000

  # ARM Generic Timer
  gArmTokenSpaceGuid.PcdArmArchTimerFreqInHz|26000000

  # Framebuffer Dimensions (Galaxy S21 5G FHD+ 1080x2400)
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferWidth|1080
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferHeight|2400
  gSiliciumPkgTokenSpaceGuid.PcdMipiFrameBufferPixelBpp|32

[Components.common]
  # Simple Framebuffer DXE for S-Boot Splash Handoff
  SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf

!include SiliciumPkg/SiliciumPkg.dsc.inc
!include SamsungPkg/SamsungPkg.dsc.inc
