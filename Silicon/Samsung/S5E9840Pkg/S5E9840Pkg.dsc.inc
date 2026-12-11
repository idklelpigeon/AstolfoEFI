[LibraryClasses.common]
  GpioBankLib|S5E9840Pkg/Library/GpioBankLib/GpioBankLib.inf
  PlatformUfsLib|S5E9840Pkg/Library/PlatformUfsLib/PlatformUfsLib.inf
  PlatformPrePiLib|S5E9840Pkg/Library/PlatformPrePiLib/PlatformPrePiLib.inf
  SocInfoLib|S5E9840Pkg/Library/SocInfoLib/SocInfoLib.inf

[PcdsFixedAtBuild.common]
  # System Memory & FD
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x80000000

  # CPU Topology (1x Cortex-X1, 3x Cortex-A78, 4x Cortex-A55)
  gArmPlatformTokenSpaceGuid.PcdCoreCount|8
  gArmPlatformTokenSpaceGuid.PcdClusterCount|3

  # GICv3
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x10200000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x10240000

  # ARM Generic Timer (26 MHz)
  gArmTokenSpaceGuid.PcdArmArchTimerFreqInHz|26000000

  # S5E9840 GPIO Controllers (28 bytes / 7 controllers):
  # 0: 0x10430000 (PERIC0)
  # 1: 0x10730000 (PERIC1)
  # 2: 0x13030000 (HSI1 - UFS RST_N)
  # 3: 0x13C30000 (HSI2)
  # 4: 0x15580000 (CMGP)
  # 5: 0x15850000 (ALIVE)
  # 6: 0x15C30000 (VTS)
  gSamsungPkgTokenSpaceGuid.PcdGpioCtrlAddr|{ 0x00, 0x00, 0x43, 0x10, 0x00, 0x00, 0x73, 0x10, 0x00, 0x00, 0x03, 0x13, 0x00, 0x00, 0xC3, 0x13, 0x00, 0x00, 0x58, 0x15, 0x00, 0x00, 0x85, 0x15, 0x00, 0x00, 0xC3, 0x15 }

  # UFS HCI Base
  gSamsungPkgTokenSpaceGuid.PcdUfsBaseAddr|0x13100000
