#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/UfsHostBridge.h>

#include <Protocol/EFIGpio.h>

#define UFS_SCLK                       166000000UL
#define CNT_VAL_1US_MASK               0x3FFU
#define UFSHCI_VS_1US_TO_CNT_VAL       0x110CU
#define UFSHCI_VS_UFSHCI_V2P1_CTRL     0x118CU
#define IA_TICK_SEL                    (1U << 16)

#define EXYNOS9840_UFS_BASE            0x13100000
#define EXYNOS9840_UFS_VS_BASE         (EXYNOS9840_UFS_BASE + 0x1100)
#define EXYNOS9840_PHY_PMA_BASE        (EXYNOS9840_UFS_BASE + 0x4000)
#define EXYNOS9840_UNIPRO_BASE         (EXYNOS9840_UFS_BASE + 0x80000)

#define EXYNOS9840_PMU_BASE            0x15860000
#define EXYNOS9840_PMU_UFS_PHY_CONTROL (EXYNOS9840_PMU_BASE + 0x724)

#define EXYNOS9840_PERIC1_BASE         0x10730000
#define EXYNOS9840_GPG1_BASE           (EXYNOS9840_PERIC1_BASE + 0x00C0)
#define EXYNOS9840_GPG1_DAT            (EXYNOS9840_GPG1_BASE + 0x0004)

STATIC EFI_GPIO_PROTOCOL *mGpioProtocol;

STATIC
VOID
UfsVsSet1usToCnt (struct UfsHost *Ufs)
{
  UINT32 nVal = MmioRead32((UINTN)(Ufs->IoAddr + UFSHCI_VS_UFSHCI_V2P1_CTRL));
  nVal |= IA_TICK_SEL;
  MmioWrite32((UINTN)(Ufs->IoAddr + UFSHCI_VS_UFSHCI_V2P1_CTRL), nVal);
  MmioWrite32((UINTN)(Ufs->IoAddr + UFSHCI_VS_1US_TO_CNT_VAL), (UFS_SCLK / 1000000) & CNT_VAL_1US_MASK);
}

STATIC
VOID
UfsSetUniProClk (struct UfsHost *Ufs)
{
  /* S-Boot already initialized CLKCMU_UFS_EMBD before handing off to UEFI */
  UfsVsSet1usToCnt (Ufs);
}

EFI_STATUS
UfsBoardInit (struct UfsHost *Ufs)
{
  UINT32 Register;
  EFI_STATUS Status;

  Status = gBS->LocateProtocol (&gEfiGpioProtocolGuid, NULL, (VOID *)&mGpioProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to Locate GPIO Protocol! Status = %r\n", Status));
    return Status;
  }

  DEBUG ((EFI_D_INFO, "UFS: Board init\n"));

  /* UFS Addrs */
  Ufs->IoAddr = (VOID *)(UINTN)EXYNOS9840_UFS_BASE;
  Ufs->VsAddr = (VOID *)(UINTN)EXYNOS9840_UFS_VS_BASE;
  Ufs->UniProAddr = (VOID *)(UINTN)EXYNOS9840_UNIPRO_BASE;
  Ufs->PhyPma = (VOID *)(UINTN)EXYNOS9840_PHY_PMA_BASE;

  /* PMU UFS_PHY_CONTROL is 0x15860724; bit 0 releases MPHY isolation. */
  Ufs->DevPwrAddr = (VOID *)(UINTN)EXYNOS9840_GPG1_DAT;
  Ufs->DevPwrShift = 0;
  Ufs->PhyIsoAddr = (VOID *)(UINTN)EXYNOS9840_PMU_UFS_PHY_CONTROL;

  Register = MmioRead32 ((UINTN)Ufs->PhyIsoAddr);
  if ((Register & 1U) == 0) {
    Register |= 1U;
    MmioWrite32 ((UINTN)Ufs->PhyIsoAddr, Register);
    Register = MmioRead32 ((UINTN)Ufs->PhyIsoAddr);
  }

  if ((Register & 1U) == 0) {
    DEBUG ((EFI_D_ERROR, "S5E9840 UFS PHY isolation release failed at 0x15860724\n"));
    return EFI_DEVICE_ERROR;
  }

  Ufs->MclkRate = 166 * 1000 * 1000;
  Ufs->GearMode = 4;

  UfsSetUniProClk (Ufs);

  /*
   * S-Boot already initialized UFS and configured GPF2[0] (RST_N),
   * GPF2[1] (REFCLK), and SYSREG_HSI1 I/O coherency before locking
   * HSI1 GPIO/SYSREG registers in TrustZone.
   */

  /* XBOOTLDO GPG1[0] */
  Status = mGpioProtocol->SetFunction(BANK_ID_G, 1, 0, FUNCTION_OUTPUT);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to configure GPG1-0! Status = %r\n", Status));
    return Status;
  }

  return EFI_SUCCESS;
}
