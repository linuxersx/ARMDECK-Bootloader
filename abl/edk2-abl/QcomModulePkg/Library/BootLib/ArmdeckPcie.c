/** @file
  Armdeck PCIe1 / Renesas uPD720201 bring-up for AYANEO Pocket ACE (SM8550).

  Minimal port of the Linux pcie-qcom (SM8550 / IP 1.9.0) and QMP gen4x2 PHY
  initialization sequence plus DW PCIe root complex setup.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Pi/PiDxeCis.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/ArmdeckPcie.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckModel.h>
#include <Library/DxeServicesTableLib.h>

extern UINT32 ArmdeckBoardChipId (VOID);

#define PCIE_CHIP_SM8550 0x207U
#define PCIE_CHIP_SM8550B 0x259U
#define PCIE_CHIP_SM8650 0x22DU

#define PCIE_GCC_BASE    0x00100000UL
#define PCIE_TCSR_BASE   0x01FC0000UL
#define PCIE_PARF_BASE   0x01C08000UL
#define PCIE_PHY_BASE    0x01C0E000UL
#define PCIE_DBI_BASE    0x40000000UL
#define PCIE_ATU_BASE    0x40001000UL
#define PCIE_ELBI_BASE   0x40000F20UL
#define PCIE_CFG_BASE    0x40100000UL
#define PCIE_TLMM_BASE   0x0F100000UL
#define PCIE_TLMM_STRIDE 0x1000U

/* PARF */
#define PARF_SYS_CTRL        0x000
#define PARF_PM_CTRL         0x020
#define PARF_PHY_CTRL        0x040
#define PARF_DBI_BASE_ADDR_V2 0x350
#define PARF_DBI_BASE_ADDR_V2_HI 0x354
#define PARF_SLV_SIZE_V2     0x358
#define PARF_SLV_SIZE_V2_HI  0x35c
#define PARF_ATU_BASE_ADDR   0x634
#define PARF_ATU_BASE_ADDR_HI 0x638
#define PARF_DEVICE_TYPE     0x1000
#define PARF_MHI_RESET       0x174
#define PARF_AXI_HALT_V2     0x1a8
#define PARF_LTSSM           0x1b0

/* GCC */
#define GCC_PCIE1_GDSCR      0x8D004
#define GCC_PCIE1_PHY_GDSCR  0x8E000
#define GCC_PCIE1_VOTE       0x52000
#define GCC_PCIE1_COLLAPSE   0x52020
#define GCC_PCIE1_BCR        0x8D000
#define GCC_PCIE1_PHY_BCR    0x8E01C
#define GCC_PCIE1_NOCSR_BCR  0x8E020
#define GCC_PCIE1_LINKDOWN   0x8E014
#define GCC_PCIE1_AUX_RCG    0x8D07C
#define GCC_PCIE1_RCHNG_RCG  0x8D060
#define GCC_PCIE1_PHYAUX_MUX 0x8D094
#define GCC_PCIE1_PIPE_MUX   0x8D078

/* SM8550 TLMM */
#define TLMM_PIN_PCIEPWR     52U
#define TLMM_PIN_UPD33       10U
#define TLMM_PIN_UPD10       13U
#define TLMM_PIN_UPD18       18U
/* SM8650 TLMM */
#define TLMM8650_PIN_PCIEPWR 28U
#define TLMM8650_PIN_UPD33   121U
#define TLMM8650_PIN_UPD10   122U
#define TLMM8650_PIN_UPD18   123U
#define TLMM_PIN_PERST       97U
#define TLMM_PIN_CLKREQ      98U
#define TLMM_PIN_WAKE        99U

/* QMP offsets */
#define PHY_SERDES   0x1000
#define PHY_TX       0x0000
#define PHY_TX2      0x0800
#define PHY_RX       0x0200
#define PHY_RX2      0x0A00
#define PHY_LNSHRD   0x0E00
#define PHY_PCS      0x1200
#define PHY_PCS_MISC 0x1400

#define PCS_SW_RESET        0x000
#define PCS_PCS_STATUS1     0x014
#define PCS_POWER_DOWN      0x040
#define PCS_START_CONTROL   0x044

typedef struct { UINT16 Off; UINT16 Val; } PCIE_PHY_REG;


// SERDES 0x1000
STATIC CONST PCIE_PHY_REG gPciePhy_serdes[] = {
  { 0x0000, 0x26 },
  { 0x0004, 0x03 },
  { 0x0010, 0x06 },
  { 0x0014, 0x16 },
  { 0x0018, 0x36 },
  { 0x001c, 0x04 },
  { 0x0020, 0x0a },
  { 0x0024, 0x1a },
  { 0x0028, 0x68 },
  { 0x0030, 0xab },
  { 0x0034, 0xaa },
  { 0x0038, 0x02 },
  { 0x003c, 0x12 },
  { 0x0060, 0xf8 },
  { 0x0064, 0x01 },
  { 0x0070, 0x06 },
  { 0x0074, 0x16 },
  { 0x0078, 0x36 },
  { 0x007c, 0x0a },
  { 0x0080, 0x04 },
  { 0x0084, 0x0d },
  { 0x0088, 0x41 },
  { 0x0090, 0xab },
  { 0x0094, 0xaa },
  { 0x0098, 0x01 },
  { 0x009c, 0x00 },
  { 0x00bc, 0x0a },
  { 0x00c0, 0x01 },
  { 0x00cc, 0x62 },
  { 0x00d0, 0x02 },
  { 0x00d8, 0x40 },
  { 0x00dc, 0x14 },
  { 0x00e0, 0x90 },
  { 0x00e4, 0x82 },
  { 0x00f4, 0x0f },
  { 0x0110, 0x08 },
  { 0x0120, 0x46 },
  { 0x0124, 0x04 },
  { 0x0140, 0x14 },
  { 0x0164, 0x34 },
  { 0x0170, 0xa0 },
  { 0x0174, 0x06 },
  { 0x0184, 0x88 },
  { 0x0188, 0x14 },
  { 0x0198, 0x0f },
};
STATIC CONST UINT16 gPciePhy_serdesBase = 0x1000;

// LNSHRD 0x0e00
STATIC CONST PCIE_PHY_REG gPciePhy_ln_shrd[] = {
  { 0x00a0, 0x01 },
  { 0x00b4, 0x00 },
  { 0x00c4, 0x02 },
  { 0x00c8, 0x0d },
  { 0x00d4, 0x12 },
  { 0x00d8, 0x12 },
  { 0x00dc, 0xdb },
  { 0x00e0, 0x9a },
  { 0x00e4, 0x38 },
  { 0x00e8, 0xb6 },
  { 0x00ec, 0x64 },
  { 0x00f0, 0x1f },
  { 0x00f4, 0x1f },
  { 0x00f8, 0x1f },
  { 0x00fc, 0x1f },
  { 0x0100, 0x1f },
  { 0x0104, 0x1f },
  { 0x010c, 0x1f },
  { 0x0114, 0x1f },
  { 0x011c, 0x1f },
  { 0x0128, 0x5b },
};
STATIC CONST UINT16 gPciePhy_ln_shrdBase = 0x0e00;

// TX 0x0000
STATIC CONST PCIE_PHY_REG gPciePhy_tx[] = {
  { 0x0030, 0x1d },
  { 0x0034, 0x03 },
  { 0x0078, 0x01 },
  { 0x007c, 0x00 },
  { 0x0080, 0x51 },
  { 0x00ac, 0x34 },
};
STATIC CONST UINT16 gPciePhy_txBase = 0x0000;

// RX 0x0200
STATIC CONST PCIE_PHY_REG gPciePhy_rx[] = {
  { 0x0008, 0x0c },
  { 0x000c, 0x0a },
  { 0x0018, 0x04 },
  { 0x0020, 0x16 },
  { 0x0034, 0x00 },
  { 0x009c, 0x80 },
  { 0x00a0, 0x7c },
  { 0x00b4, 0x05 },
  { 0x00d4, 0x10 },
  { 0x00e8, 0x0a },
  { 0x010c, 0x0d },
  { 0x0120, 0x0b },
  { 0x0148, 0x1c },
  { 0x0188, 0x20 },
  { 0x0194, 0x30 },
  { 0x01dc, 0x09 },
  { 0x01f4, 0x14 },
  { 0x01f8, 0xb3 },
  { 0x01fc, 0x58 },
  { 0x0200, 0x9a },
  { 0x0204, 0x26 },
  { 0x0208, 0xb6 },
  { 0x020c, 0xee },
  { 0x0210, 0xdb },
  { 0x0214, 0xdb },
  { 0x0218, 0xa0 },
  { 0x021c, 0xdf },
  { 0x0220, 0x78 },
  { 0x0224, 0x76 },
  { 0x0228, 0xff },
  { 0x00e0, 0x00 },
};
STATIC CONST UINT16 gPciePhy_rxBase = 0x0200;
STATIC CONST PCIE_PHY_REG gPciePhy_rx_sm8650[] = {
  { 0x0008, 0x0a },
  { 0x000c, 0x0a },
  { 0x0020, 0x16 },
  { 0x0034, 0x00 },
  { 0x009c, 0x82 },
  { 0x00b4, 0x05 },
  { 0x00e8, 0x0a },
  { 0x010c, 0x0d },
  { 0x0120, 0x0b },
  { 0x0148, 0x1c },
  { 0x0188, 0x20 },
  { 0x0194, 0x38 },
  { 0x01f4, 0xd3 },
  { 0x01f8, 0xd3 },
  { 0x01fc, 0x00 },
  { 0x0200, 0x9a },
  { 0x0204, 0x06 },
  { 0x0208, 0xb6 },
  { 0x020c, 0xee },
  { 0x0210, 0x23 },
  { 0x0214, 0x9b },
  { 0x0218, 0x60 },
  { 0x021c, 0xdf },
  { 0x0220, 0x43 },
  { 0x0224, 0x76 },
  { 0x0228, 0xff },
};

// PCS 0x1200
STATIC CONST PCIE_PHY_REG gPciePhy_pcs[] = {
  { 0x0170, 0x17 },
  { 0x0178, 0x2e },
  { 0x0190, 0xcc },
  { 0x01f8, 0x00 },
  { 0x01fc, 0x22 },
  { 0x01dc, 0x04 },
  { 0x01e0, 0x02 },
};
STATIC CONST UINT16 gPciePhy_pcsBase = 0x1200;

// PCSMISC 0x1400
STATIC CONST PCIE_PHY_REG gPciePhy_pcs_misc[] = {
  { 0x001c, 0xc1 },
  { 0x0090, 0x00 },
  { 0x00a0, 0x16 },
  { 0x00f0, 0x27 },
  { 0x00f4, 0x27 },
  { 0x0108, 0x02 },
  { 0x015c, 0x2e },
  { 0x017c, 0x03 },
  { 0x0184, 0x28 },
  { 0x0018, 0xc0 },
  { 0x000c, 0x1d },
  { 0x018c, 0x0f },
  { 0x01ac, 0xf2 },
  { 0x01c0, 0xf2 },
};
STATIC CONST UINT16 gPciePhy_pcs_miscBase = 0x1400;

STATIC VOID
PcieMapMmio (
  IN EFI_PHYSICAL_ADDRESS Base,
  IN UINTN Size
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Gcd;
  EFI_STATUS Status;
  if (gDS == NULL) {
    return;
  }
  Status = gDS->GetMemorySpaceDescriptor (Base, &Gcd);
  if (EFI_ERROR (Status)) {
    return;
  }
  if (Gcd.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) {
    if (Gcd.GcdMemoryType != EfiGcdMemoryTypeNonExistent) {
      (VOID)gDS->RemoveMemorySpace (Base, Size);
    }
    (VOID)gDS->AddMemorySpace (EfiGcdMemoryTypeReserved, Base, Size, EFI_MEMORY_UC);
    (VOID)gDS->SetMemorySpaceAttributes (Base, Size, EFI_MEMORY_UC);
  }
}

STATIC VOID
PcieMapAll (
  VOID
  )
{
  /* PCIe1 controller PARF/MHI, QMP PHY and DW DBI/ELBI/ATU/ECAM windows.
   * XBL does not enable or map PCIe1 on AYANEO Pocket, so UEFI page tables
   * must be told about these MMIO ranges before any access. */
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS) PCIE_PARF_BASE, 0x4000);
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS) PCIE_PHY_BASE, 0x2000);
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS) 0x40000000UL, 0x200000);
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS) 0x0C400000UL, 0x200000);
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS) 0x17A00000UL, 0x40000);
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS) 0x01FC0000UL, 0x40000);
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS) 0x15000000UL, 0x100000);
}

STATIC VOID PcieSmmuAllowPcie1 (VOID);

STATIC UINT32 mPcieStage;
STATIC UINT32 mPcieChip;
STATIC UINT32 mPcieLinkStatus;
STATIC UINT32 mPcieRootVid;
STATIC UINT32 mPcieRootDid;
STATIC UINT32 mPcieDevVid;
STATIC UINT32 mPcieDevDid;
STATIC UINT32 mPcieDevClass;
STATIC UINT32 mPcieLtssm;
STATIC UINT32 mPciePhyRaw;
STATIC UINT32 mPcieParfLtssm;
STATIC BOOLEAN mPcieInited;
STATIC UINT32 mPcieStopStep = 0;

STATIC BOOLEAN
PcieModelAllowed (
  IN UINT32       Chip,
  IN CONST CHAR8 *Model
  )
{
  UINTN i;
  STATIC CONST CHAR8 *m8550UsbModels[] = {
    "AYANEO Pocket ACE", "AYANEO Pocket DS", "AYANEO Pocket DMG",
    "AYANEO Pocket EVO", "AYANEO Pocket S 1K", "AYANEO Pocket S 2K",
    "AYANEO Pocket S Mini"
  };
  STATIC CONST CHAR8 *m8650UsbModels[] = {
    "AYANEO Pocket S2 (Pro)", "KONKR Pocket FIT"
  };
  if (Model == NULL) return FALSE;
  if ((Chip == PCIE_CHIP_SM8550) || (Chip == PCIE_CHIP_SM8550B)) {
    for (i = 0; i < ARRAY_SIZE (m8550UsbModels); i++) {
      if (AsciiStrCmp (Model, m8550UsbModels[i]) == 0) return TRUE;
    }
  } else if (Chip == PCIE_CHIP_SM8650) {
    for (i = 0; i < ARRAY_SIZE (m8650UsbModels); i++) {
      if (AsciiStrCmp (Model, m8650UsbModels[i]) == 0) return TRUE;
    }
  }
  return FALSE;
}

STATIC BOOLEAN
PcieBoardAllowed (
  IN UINT32 Chip
  )
{
  CHAR8 Model[64];
  Model[0] = '\0';
  ArmdeckModelGetSelectedNv (Model, sizeof (Model));
  if (Model[0] == '\0') {
    (VOID)ArmdeckModelDetectInternal (Model, sizeof (Model));
  }
  return PcieModelAllowed (Chip, Model);
}

STATIC VOID
PcieGpioOut (
  IN UINT32 Pin,
  IN BOOLEAN High
  )
{
  UINTN Ctl = PCIE_TLMM_BASE + (UINTN)Pin * PCIE_TLMM_STRIDE;
  UINTN Io = Ctl + 0x4;
  UINT32 V = MmioRead32 (Ctl);
  V &= ~(0xFFU << 2);
  V &= ~BIT9;
  MmioWrite32 (Ctl, V);
  V = MmioRead32 (Io);
  if (High) V |= BIT1; else V &= ~BIT1;
  MmioWrite32 (Io, V);
  V = MmioRead32 (Ctl) | BIT9;
  MmioWrite32 (Ctl, V);
}

STATIC VOID
PcieGpioInput (
  IN UINT32 Pin,
  IN BOOLEAN PullUp
  )
{
  UINTN Ctl = PCIE_TLMM_BASE + (UINTN)Pin * PCIE_TLMM_STRIDE;
  UINT32 V = MmioRead32 (Ctl);
  V &= ~(0xFFU << 2);
  V &= ~(3U << 0);
  if (PullUp) V |= 3U;
  V &= ~BIT9;
  MmioWrite32 (Ctl, V);
}

STATIC VOID
PcieGpioMux (
  IN UINT32 Pin,
  IN UINT32 Func
  )
{
  UINTN Ctl = PCIE_TLMM_BASE + (UINTN)Pin * PCIE_TLMM_STRIDE;
  UINT32 V = MmioRead32 (Ctl);
  V &= ~(0xFFU << 2);
  V |= (Func << 2);
  if (Func == 63U) {
    V |= (3U << 0);
  }
  MmioWrite32 (Ctl, V);
}

STATIC VOID
PciePhyApply (
  IN UINTN Base,
  IN CONST PCIE_PHY_REG *Tbl,
  IN UINTN Num
  )
{
  UINTN i;
  for (i = 0; i < Num; i++) {
    MmioWrite32 (Base + Tbl[i].Off, Tbl[i].Val);
  }
}

STATIC VOID
PcieConfigRcg (
  IN UINTN CmdAddr,
  IN UINT32 Cfg
  )
{
  UINT32 V;
  MmioWrite32 (CmdAddr + 0x4, Cfg);
  MmioWrite32 (CmdAddr + 0x8, 0);
  MmioWrite32 (CmdAddr + 0xC, 0);
  MmioWrite32 (CmdAddr + 0x10, 0);
  /* Force root enable while updating */
  V = MmioRead32 (CmdAddr);
  MmioWrite32 (CmdAddr, V | BIT1);
  gBS->Stall (10);
  MmioWrite32 (CmdAddr, BIT1 | BIT0);
  while (MmioRead32 (CmdAddr) & BIT0) {
    gBS->Stall (1);
  }
  V = MmioRead32 (CmdAddr);
  MmioWrite32 (CmdAddr, V & ~BIT1);
}

STATIC BOOLEAN
PcieClockInit (
  VOID
  )
{
  UINT32 V;
  UINTN i;
  UINT32 ClkRefOff = (mPcieChip == PCIE_CHIP_SM8650) ? 0x31114U : 0x15114U;
  UINT32 CollapseReg = (mPcieChip == PCIE_CHIP_SM8650) ? 0x5214CU : GCC_PCIE1_COLLAPSE;
  /* TCSR PCIe1 refclk enable */
  V = MmioRead32 (PCIE_TCSR_BASE + ClkRefOff);
  MmioWrite32 (PCIE_TCSR_BASE + ClkRefOff, V | BIT0);

  /* Clear GDSC collapse requests so both PCIe1 and PHY domains stay on */
  V = MmioRead32 (PCIE_GCC_BASE + CollapseReg);
  V &= ~((BIT1) | (BIT4));
  MmioWrite32 (PCIE_GCC_BASE + CollapseReg, V);
  gBS->Stall (10);

  /* Wait for both GDSC power-up complete bits (CFG_GDSCR bit16). */
  for (i = 0; i < 1000; i++) {
    if ((MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_GDSCR + 4) & BIT16) &&
        (MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_PHY_GDSCR + 4) & BIT16)) {
      break;
    }
    gBS->Stall (100);
  }
  if (i >= 1000) {
    return FALSE;
  }

  (VOID)ArmdeckPcieRpmhL3c ();

  /* PHY domain is powered: assert PHY+NOCSR resets, wait, release PHY BCR
   * before enabling the PHY clocks. NOCSR stays asserted until tables are
   * written in PciePhyInit. */
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_PHY_BCR, BIT0);
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_NOCSR_BCR, BIT0);
  gBS->Stall (300);
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_PHY_BCR, 0);

  /* RCGs and PHY aux mux before enabling branch votes */
  PcieConfigRcg (PCIE_GCC_BASE + GCC_PCIE1_AUX_RCG, (0U << 8) | 1U);
  PcieConfigRcg (PCIE_GCC_BASE + GCC_PCIE1_RCHNG_RCG, (6U << 8) | 5U);
  /* Bootstrap PHY aux clock from TCXO (source 2) before PLL locks. */
  V = MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_PHYAUX_MUX);
  V = (V & ~3U) | 2U;
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_PHYAUX_MUX, V);

  /* Branch votes: aux, cfg_ahb, mstr_axi, slv_axi, slv_q2a, phy_aux, rchng.
   * pipe clock is voted later in PciePhyInit (matches Linux power_on order). */
  V = MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE);
  V |= ((BIT29) | (BIT28) | (BIT27) | (BIT26) | (BIT25) | (BIT24) | (BIT23));
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE, V);
  if ((mPcieStopStep == 0) || (mPcieStopStep >= 32)) {
    V = MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE);
    V |= BIT19;
    MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE, V);
  }
  if ((mPcieStopStep == 0) || (mPcieStopStep >= 33)) {
    V = MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE);
    V |= BIT12;
    MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE, V);
  }
  if ((mPcieStopStep == 0) || (mPcieStopStep >= 34)) {
    V = MmioRead32 (PCIE_GCC_BASE + 0x52008);
    V |= BIT6;
    MmioWrite32 (PCIE_GCC_BASE + 0x52008, V);
  }


  return TRUE;
}

STATIC BOOLEAN
PciePhyInit (
  VOID
  )
{
  UINT32 V;
  UINTN Pcs = PCIE_PHY_BASE + PHY_PCS;
  UINTN i;

  /* power down control: SW_PWRDN | REFCLK_DRV_DSBL */
  V = MmioRead32 (Pcs + PCS_POWER_DOWN);
  V |= BIT0 | BIT1;
  MmioWrite32 (Pcs + PCS_POWER_DOWN, V);

  /* tables */
  PciePhyApply (PCIE_PHY_BASE + PHY_SERDES, gPciePhy_serdes, ARRAY_SIZE (gPciePhy_serdes));
  PciePhyApply (PCIE_PHY_BASE + PHY_TX, gPciePhy_tx, ARRAY_SIZE (gPciePhy_tx));
  if (mPcieChip == PCIE_CHIP_SM8650) {
    PciePhyApply (PCIE_PHY_BASE + PHY_RX, gPciePhy_rx_sm8650, ARRAY_SIZE (gPciePhy_rx_sm8650));
  } else {
    PciePhyApply (PCIE_PHY_BASE + PHY_RX, gPciePhy_rx, ARRAY_SIZE (gPciePhy_rx));
  }
  PciePhyApply (PCIE_PHY_BASE + PHY_TX2, gPciePhy_tx, ARRAY_SIZE (gPciePhy_tx));
  if (mPcieChip == PCIE_CHIP_SM8650) {
    PciePhyApply (PCIE_PHY_BASE + PHY_RX2, gPciePhy_rx_sm8650, ARRAY_SIZE (gPciePhy_rx_sm8650));
  } else {
    PciePhyApply (PCIE_PHY_BASE + PHY_RX2, gPciePhy_rx, ARRAY_SIZE (gPciePhy_rx));
  }
  PciePhyApply (PCIE_PHY_BASE + PHY_PCS, gPciePhy_pcs, ARRAY_SIZE (gPciePhy_pcs));
  PciePhyApply (PCIE_PHY_BASE + PHY_PCS_MISC, gPciePhy_pcs_misc, ARRAY_SIZE (gPciePhy_pcs_misc));
  PciePhyApply (PCIE_PHY_BASE + PHY_LNSHRD, gPciePhy_ln_shrd, ARRAY_SIZE (gPciePhy_ln_shrd));

  /* Enable pipe clock branch and select PHY source before releasing nocsr */
  V = MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE);
  V |= BIT30;
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_VOTE, V);
  V = MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_PIPE_MUX);
  V = (V & ~3U) | 0U;
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_PIPE_MUX, V);

  /* deassert nocsr reset */
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_NOCSR_BCR, 0);
  gBS->Stall (10);

  /* clear SW_RESET and start SerDes/PCS */
  V = MmioRead32 (Pcs + PCS_SW_RESET);
  V &= ~BIT0;
  MmioWrite32 (Pcs + PCS_SW_RESET, V);
  V = MmioRead32 (Pcs + PCS_START_CONTROL);
  V |= BIT0 | BIT1;
  MmioWrite32 (Pcs + PCS_START_CONTROL, V);
  gBS->Stall (1200);

  /* poll PHYSTATUS_4_20 (BIT7 of PCS_STATUS1) */
  for (i = 0; i < 1000; i++) {
    mPciePhyRaw = MmioRead32 (Pcs + PCS_PCS_STATUS1);
    if (!(mPciePhyRaw & BIT7)) {
      break;
    }
    gBS->Stall (100);
  }
  if (i >= 1000) {
    return FALSE;
  }

  /* switch GCC pipe mux to PHY source */
  V = MmioRead32 (PCIE_GCC_BASE + GCC_PCIE1_PIPE_MUX);
  V = (V & ~3U) | 0U;
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_PIPE_MUX, V);
  gBS->Stall (1000);
  return TRUE;
}

STATIC UINT32
PcieDbiRead32 (
  IN UINT32 Off
  )
{
  if (Off & 3U) {
    return (MmioRead32 (PCIE_DBI_BASE + (Off & ~3U)) >> ((Off & 3U) * 8U)) |
           (MmioRead32 (PCIE_DBI_BASE + (Off & ~3U) + 4U) << ((4U - (Off & 3U)) * 8U));
  }
  return MmioRead32 (PCIE_DBI_BASE + Off);
}

STATIC UINT16
PcieDbiRead16 (
  IN UINT32 Off
  )
{
  UINT32 W = PcieDbiRead32 (Off & ~3U);
  return (UINT16)(W >> ((Off & 3U) * 8U));
}

STATIC VOID
PcieDbiWrite32 (
  IN UINT32 Off,
  IN UINT32 Val
  )
{
  MmioWrite32 (PCIE_DBI_BASE + Off, Val);
}

STATIC UINT32
PcieFindExpCap (
  VOID
  )
{
  UINT8 Ptr = (UINT8)((PcieDbiRead32 (0x34) >> 0) & 0xFF);
  UINTN Guard;
  for (Guard = 0; Guard < 48; Guard++) {
    UINT32 Val;
    UINT8 Id;
    if (Ptr < 0x40) {
      break;
    }
    Val = PcieDbiRead32 (Ptr);
    Id = (UINT8)(Val & 0xFF);
    if (Id == 0x10) {
      return Ptr;
    }
    Ptr = (UINT8)((Val >> 8) & 0xFF);
  }
  return 0;
}

STATIC VOID
PcieApllyDbiSetup (
  VOID
  )
{
  UINT32 Val;
  UINT32 Exp = PcieFindExpCap ();

  /* DBI read-only write enable */
  PcieDbiWrite32 (0x8BC, PcieDbiRead32 (0x8BC) | BIT0);

  Val = PcieDbiRead32 (0x710);
  Val &= ~BIT7;
  Val |= BIT5;
  Val &= ~(0x3FU << 16);
  Val |= (3U << 16); /* 2 lanes */
  PcieDbiWrite32 (0x710, Val);

  Val = PcieDbiRead32 (0x80C);
  Val &= ~(0x3FU);
  Val |= 0x10;
  PcieDbiWrite32 (0x80C, Val);

  /* RC BARs / interrupt / bus numbers / command */
  PcieDbiWrite32 (0x10, 0x00000004);
  PcieDbiWrite32 (0x14, 0x00000000);
  Val = PcieDbiRead32 (0x3C);
  Val = (Val & 0xFFFF00FFU) | 0x00000100U;
  PcieDbiWrite32 (0x3C, Val);
  Val = PcieDbiRead32 (0x18);
  Val = (Val & 0xFF000000U) | 0x00FF0100U;
  PcieDbiWrite32 (0x18, Val);
  Val = PcieDbiRead32 (0x04);
  Val = (Val & 0xFFFF0000U) | 0x0007U;
  PcieDbiWrite32 (0x04, Val);
  PcieDbiWrite32 (0x10, 0);
  Val = PcieDbiRead32 (0x08);
  Val = (Val & 0x0000FFFFU) | (0x060400U << 16);
  PcieDbiWrite32 (0x08, Val);
  if (Exp != 0) {
    Val = PcieDbiRead32 (0x80C);
    Val |= BIT21;
    PcieDbiWrite32 (0x80C, Val);
  }
  PcieDbiWrite32 (0x8BC, PcieDbiRead32 (0x8BC) & ~BIT0);
}

STATIC VOID
PcieAtuSetupConfig (
  IN UINT32 Bus,
  IN UINT32 Dev,
  IN UINT32 Fn
  )
{
  UINT32 Target = ((Bus & 0xFF) << 24) | ((Dev & 0x1F) << 19) | ((Fn & 0x7) << 16);
  /* select outbound region 0 */
  PcieDbiWrite32 (0x900, 0);
  MmioWrite32 (PCIE_ATU_BASE + 0x008, PCIE_CFG_BASE);
  MmioWrite32 (PCIE_ATU_BASE + 0x00C, 0);
  MmioWrite32 (PCIE_ATU_BASE + 0x010, PCIE_CFG_BASE + 0xFFFFF);
  MmioWrite32 (PCIE_ATU_BASE + 0x014, Target);
  MmioWrite32 (PCIE_ATU_BASE + 0x018, 0);
  MmioWrite32 (PCIE_ATU_BASE + 0x000, 0x04); /* CFG0 */
  MmioWrite32 (PCIE_ATU_BASE + 0x004, BIT31);
  gBS->Stall (100);
}

BOOLEAN
ArmdeckPcieInit (
  VOID
  )
{
  UINT32 Chip;
  UINT32 Val;
  UINT32 Exp;
  UINTN i;

  if (mPcieInited) {
    return (mPcieStage == 6);
  }
  mPcieInited = TRUE;
  mPcieStage = 1;
  Chip = ArmdeckBoardChipId ();
  mPcieChip = Chip;
  if ((Chip != PCIE_CHIP_SM8550) && (Chip != PCIE_CHIP_SM8550B) &&
      (Chip != PCIE_CHIP_SM8650)) {
    mPcieStage = 2;
    return FALSE;
  }
  if (!PcieBoardAllowed (Chip)) {
    mPcieStage = 3;
    return FALSE;
  }

  PcieMapAll ();
  /* power rails and reset pin */
  if (Chip == PCIE_CHIP_SM8650) {
    PcieGpioOut (TLMM8650_PIN_PCIEPWR, TRUE);
    PcieGpioOut (TLMM8650_PIN_UPD18, TRUE);
    PcieGpioOut (TLMM8650_PIN_UPD10, TRUE);
    PcieGpioOut (TLMM8650_PIN_UPD33, TRUE);
  } else {
    PcieGpioOut (TLMM_PIN_PCIEPWR, TRUE);
    PcieGpioOut (TLMM_PIN_UPD18, TRUE);
    PcieGpioOut (TLMM_PIN_UPD10, TRUE);
    PcieGpioOut (TLMM_PIN_UPD33, TRUE);
  }
  /* PERST# active low: assert (low) */
  PcieGpioOut (TLMM_PIN_PERST, FALSE);
  PcieGpioInput (TLMM_PIN_WAKE, TRUE);
  PcieGpioMux (TLMM_PIN_CLKREQ, 63U);
  gBS->Stall (1000);

  mPcieStage = 11;
  if ((mPcieStopStep != 0) && (mPcieStopStep <= 1)) { return TRUE; }

  /* controller resets: assert then deassert */
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_BCR, BIT0);
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_LINKDOWN, BIT0);
  gBS->Stall (1000);
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_BCR, 0);
  MmioWrite32 (PCIE_GCC_BASE + GCC_PCIE1_LINKDOWN, 0);
  gBS->Stall (1000);
  mPcieStage = 12;
  if ((mPcieStopStep != 0) && (mPcieStopStep <= 2)) { return TRUE; }

  if (!PcieClockInit ()) {
    mPcieStage = 10;
    return FALSE;
  }
  mPcieStage = 13;
  if ((mPcieStopStep != 0) && (mPcieStopStep <= 3)) { return TRUE; }
  if ((mPcieStopStep >= 31) && (mPcieStopStep <= 34)) {
    mPcieStage = mPcieStopStep;
    return TRUE;
  }

  /* controller init sequence */
  MmioWrite32 (PCIE_PARF_BASE + PARF_DEVICE_TYPE, 4); /* RC */
  mPcieStage = 41;
  if (mPcieStopStep == 41) { return TRUE; }
  Val = MmioRead32 (PCIE_PARF_BASE + PARF_PHY_CTRL);
  Val &= ~BIT0;
  MmioWrite32 (PCIE_PARF_BASE + PARF_PHY_CTRL, Val);
  mPcieStage = 42;
  if (mPcieStopStep == 42) { return TRUE; }
  MmioWrite32 (PCIE_PARF_BASE + PARF_DBI_BASE_ADDR_V2, PCIE_DBI_BASE);
  MmioWrite32 (PCIE_PARF_BASE + PARF_DBI_BASE_ADDR_V2_HI, 0);
  MmioWrite32 (PCIE_PARF_BASE + PARF_ATU_BASE_ADDR, PCIE_ATU_BASE);
  MmioWrite32 (PCIE_PARF_BASE + PARF_ATU_BASE_ADDR_HI, 0);
  mPcieStage = 43;
  if (mPcieStopStep == 43) { return TRUE; }
  MmioWrite32 (PCIE_PARF_BASE + PARF_SLV_SIZE_V2, 0);
  MmioWrite32 (PCIE_PARF_BASE + PARF_SLV_SIZE_V2_HI, 0x80000000U);
  mPcieStage = 44;
  if (mPcieStopStep == 44) { return TRUE; }
  Val = MmioRead32 (PCIE_PARF_BASE + PARF_SYS_CTRL);
  Val &= ~BIT29;
  MmioWrite32 (PCIE_PARF_BASE + PARF_SYS_CTRL, Val);
  mPcieStage = 45;
  if (mPcieStopStep == 45) { return TRUE; }
  Val = MmioRead32 (PCIE_PARF_BASE + PARF_MHI_RESET);
  Val |= BIT4;
  MmioWrite32 (PCIE_PARF_BASE + PARF_MHI_RESET, Val);
  mPcieStage = 46;
  if (mPcieStopStep == 46) { return TRUE; }
  Val = MmioRead32 (PCIE_PARF_BASE + PARF_PM_CTRL);
  Val &= ~BIT5;
  MmioWrite32 (PCIE_PARF_BASE + PARF_PM_CTRL, Val);
  mPcieStage = 47;
  if (mPcieStopStep == 47) { return TRUE; }
  Val = MmioRead32 (PCIE_PARF_BASE + PARF_AXI_HALT_V2);
  Val |= BIT31;
  MmioWrite32 (PCIE_PARF_BASE + PARF_AXI_HALT_V2, Val);
  mPcieStage = 48;
  if (mPcieStopStep == 48) { return TRUE; }

  mPcieStage = 14;
  if ((mPcieStopStep != 0) && (mPcieStopStep <= 4)) { return TRUE; }
  if (!PciePhyInit ()) {
    mPcieStage = 4;
    return FALSE;
  }
  mPcieStage = 15;
  if ((mPcieStopStep != 0) && (mPcieStopStep <= 5)) { return TRUE; }

  /* Allow PERST# to deassert after >=100ms */
  gBS->Stall (100 * 1000);
  PcieGpioOut (TLMM_PIN_PERST, TRUE);
  gBS->Stall (1000);
  mPcieStage = 51;
  if (mPcieStopStep == 51) { return TRUE; }

  /* DW root complex setup */
  PcieApllyDbiSetup ();
  mPcieStage = 52;
  if (mPcieStopStep == 52) { return TRUE; }

  /* enable link training */
  Val = MmioRead32 (PCIE_PARF_BASE + PARF_LTSSM);
  Val |= BIT8;
  MmioWrite32 (PCIE_PARF_BASE + PARF_LTSSM, Val);
  mPcieStage = 53;
  if (mPcieStopStep == 53) { return TRUE; }

  /* wait for link */
  mPcieStage = 16;
  if ((mPcieStopStep != 0) && (mPcieStopStep <= 6)) { return TRUE; }
  Exp = PcieFindExpCap ();
  for (i = 0; i < 1000; i++) {
    mPcieParfLtssm = MmioRead32 (PCIE_PARF_BASE + PARF_LTSSM) & 0x3F;
    if (Exp != 0) {
      UINT32 Lnk = PcieDbiRead16 (Exp + 0x12);
      mPcieLinkStatus = Lnk;
      if (Lnk & 0x2000) {
        break;
      }
    }
    gBS->Stall (1000);
  }
  if (i >= 1000) {
    mPcieStage = 7;
    return FALSE;
  }
  mPcieStage = 54;
  if (mPcieStopStep == 54) { return TRUE; }

  mPcieRootVid = PcieDbiRead32 (0x00) & 0xFFFF;
  mPcieRootDid = (PcieDbiRead32 (0x00) >> 16) & 0xFFFF;

  /* Probe bus 1 dev 0 fn 0 (Renesas) through ATU window */
  PcieAtuSetupConfig (1, 0, 0);
  mPcieDevVid = MmioRead32 (PCIE_CFG_BASE + 0x00) & 0xFFFF;
  mPcieDevDid = (MmioRead32 (PCIE_CFG_BASE + 0x00) >> 16) & 0xFFFF;
  mPcieDevClass = MmioRead32 (PCIE_CFG_BASE + 0x08);
  if ((mPcieDevVid == 0xFFFF) || (mPcieDevVid == 0x0000)) {
    mPcieStage = 9;
    return FALSE;
  }
  mPcieStage = 55;
  if (mPcieStopStep == 55) { return TRUE; }
  mPcieStage = 6;
  return TRUE;
}

UINT32
ArmdeckPcieSpmiVersion (
  VOID
  )
{
  PcieMapAll ();
  return MmioRead32 (0x0C400000UL);
}

STATIC UINT32
PcieSpmiFindApid (
  IN UINT8 Sid,
  IN UINT16 Addr
  )
{
  UINTN Core = 0x0C400000UL;
  UINTN Cnfg = 0x0C42D000UL;
  UINT32 Count = MmioRead32 (Core + 4) & 0x7FFU;
  UINT16 PpId = ((UINT16)Sid << 8) | ((Addr >> 8) & 0xFFU);
  UINT32 Apid;
  UINT32 Found = 0xFFFFFFFFU;
  for (Apid = 0; Apid < Count; Apid++) {
    UINT32 Map = MmioRead32 (Core + 0x2000 + 4 * Apid);
    UINT32 Owner;
    if (Map == 0) {
      continue;
    }
    if (((Map >> 8) & 0xFFFU) != PpId) {
      continue;
    }
    Owner = MmioRead32 (Cnfg + 4 * Apid) & 0x7U;
    if (Owner == 0) {
      Found = Apid;
    }
  }
  return Found;
}

BOOLEAN
ArmdeckPcieSpmiRead (
  IN  UINT8  Sid,
  IN  UINT16 Addr,
  OUT UINT8  *Val
  )
{
  UINTN Core = 0x0C400000UL;
  UINTN Rd = 0x0C440000UL;
  UINT32 Apid;
  UINT32 Cmd;
  UINT32 Status;
  UINTN i;
  PcieMapAll ();
  if ((MmioRead32 (Core) < 0x70000000U) || (Val == NULL)) {
    return FALSE;
  }
  Apid = PcieSpmiFindApid (Sid, Addr);
  if (Apid == 0xFFFFFFFFU) {
    return FALSE;
  }
  Cmd = (15U << 27) | ((Addr & 0xFFU) << 4) | 0U;
  MmioWrite32 (Rd + 0x20 * Apid + 0x00, Cmd);
  for (i = 0; i < 10000; i++) {
    Status = MmioRead32 (Rd + 0x20 * Apid + 0x08);
    if (Status & BIT0) {
      if (Status & (BIT1 | BIT2 | BIT3)) {
        return FALSE;
      }
      *Val = (UINT8)(MmioRead32 (Rd + 0x20 * Apid + 0x18) & 0xFF);
      return TRUE;
    }
    gBS->Stall (1);
  }
  return FALSE;
}

BOOLEAN
ArmdeckPcieSpmiWrite (
  IN UINT8 Sid,
  IN UINT16 Addr,
  IN UINT8 Val
  )
{
  UINTN Core = 0x0C400000UL;
  UINTN Wr = 0x0C500000UL;
  UINT32 Apid;
  UINT32 Cmd;
  UINT32 Status;
  UINTN i;
  PcieMapAll ();
  if (MmioRead32 (Core) < 0x70000000U) {
    return FALSE;
  }
  Apid = PcieSpmiFindApid (Sid, Addr);
  if (Apid == 0xFFFFFFFFU) {
    return FALSE;
  }
  MmioWrite32 (Wr + 0x1000 * Apid + 0x10, Val);
  Cmd = (14U << 27) | ((Addr & 0xFFU) << 4) | 0U;
  MmioWrite32 (Wr + 0x1000 * Apid + 0x00, Cmd);
  for (i = 0; i < 10000; i++) {
    Status = MmioRead32 (Wr + 0x1000 * Apid + 0x08);
    if (Status & BIT0) {
      return !(Status & (BIT1 | BIT2 | BIT3));
    }
    gBS->Stall (1);
  }
  return FALSE;
}

STATIC UINT8
PcieRamRead8 (
  IN UINTN Addr
  )
{
  UINT32 W = MmioRead32 (Addr & ~3U);
  return (UINT8)(W >> ((Addr & 3U) * 8U));
}

STATIC UINT16
PcieRamRead16 (
  IN UINTN Addr
  )
{
  return (UINT16)PcieRamRead8 (Addr) | ((UINT16)PcieRamRead8 (Addr + 1) << 8);
}

STATIC UINT32
PcieRamRead32 (
  IN UINTN Addr
  )
{
  return (UINT32)PcieRamRead8 (Addr) |
         ((UINT32)PcieRamRead8 (Addr + 1) << 8) |
         ((UINT32)PcieRamRead8 (Addr + 2) << 16) |
         ((UINT32)PcieRamRead8 (Addr + 3) << 24);
}

UINT32
ArmdeckPcieCmdDbAddr (
  IN CONST CHAR8 *Name
  )
{
  UINTN Base = 0x81C60000UL;
  UINTN Data;
  UINTN i, j;
  if (Name == NULL) return 0;
  if (PcieRamRead32 (Base + 4) != 0x0C0330DBU) {
    return 0;
  }
  Data = Base + 0x90;
  for (i = 0; i < 8; i++) {
    UINTN Rh = Base + 8 + i * 16;
    UINT16 Slv = PcieRamRead16 (Rh);
    UINT16 HdrOff, Cnt;
    if (Slv == 0) break;
    HdrOff = PcieRamRead16 (Rh + 2);
    Cnt = PcieRamRead16 (Rh + 6);
    if (Cnt > 512) Cnt = 512;
    for (j = 0; j < Cnt; j++) {
      UINTN Ent = Data + HdrOff + j * 24;
      UINT8 Q[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
      UINTN k;
      BOOLEAN Match = TRUE;
      for (k = 0; k < 8; k++) {
        if (Name[k] != '\0') Q[k] = (UINT8)Name[k];
        if (Q[k] != PcieRamRead8 (Ent + k)) {
          Match = FALSE;
          break;
        }
      }
      if (Match) {
        return PcieRamRead32 (Ent + 16);
      }
    }
  }
  return 0;
}

STATIC UINT32
PcieRpmhSendOne (
  IN UINT32 ResAddr,
  IN UINT32 Data
  )
{
  UINTN DrvBase = 0x17A20000UL;
  UINTN TcsBase = DrvBase + 0xD00;
  UINT32 Ver = MmioRead32 (DrvBase + 0x00);
  UINT32 Major = (Ver >> 16) & 0xFFU;
  UINT32 CmdStride = (Major >= 3) ? 24U : 20U;
  UINT32 RegWait = (Major >= 3) ? 0x20U : 0x10U;
  UINT32 RegCtrl = (Major >= 3) ? 0x24U : 0x14U;
  UINT32 RegEnable = (Major >= 3) ? 0x2CU : 0x1CU;
  UINT32 RegMsgId = (Major >= 3) ? 0x34U : 0x30U;
  UINT32 RegAddr = (Major >= 3) ? 0x38U : 0x34U;
  UINT32 RegData = (Major >= 3) ? 0x3CU : 0x38U;
  UINT32 RegStatus = (Major >= 3) ? 0x40U : 0x3CU;
  UINT32 RegIrqClr = (Major >= 3) ? 0x08U : 0x08U;
  UINTN Tcs;
  UINT32 TcsId;
  UINT32 Val, Status;
  UINTN i;

  if (Major == 0 || Major > 4) {
    return 0xFFFFFFFFU;
  }
  for (TcsId = 0; TcsId < 3; TcsId++) {
    Tcs = TcsBase + 0x2A0UL * TcsId;
    if ((MmioRead32 (Tcs + RegEnable) & 0x1U) == 0) {
      break;
    }
  }
  if (TcsId >= 3) {
    return 0xFFFFFFFEU;
  }
  Tcs = TcsBase + 0x2A0UL * TcsId;

  /* Clear AMC trigger/enable first. */
  Val = MmioRead32 (Tcs + RegCtrl);
  Val &= ~BIT24;
  MmioWrite32 (Tcs + RegCtrl, Val);
  for (i = 0; i < 10000 && MmioRead32 (Tcs + RegCtrl) != Val; i++) gBS->Stall (1);
  Val &= ~BIT16;
  MmioWrite32 (Tcs + RegCtrl, Val);
  for (i = 0; i < 10000 && MmioRead32 (Tcs + RegCtrl) != Val; i++) gBS->Stall (1);

  /* One write command slot 0. */
  MmioWrite32 (Tcs + RegMsgId, BIT16 | BIT8 | 8U);
  MmioWrite32 (Tcs + RegAddr, ResAddr);
  MmioWrite32 (Tcs + RegData, Data);
  MmioWrite32 (Tcs + RegEnable, 1U);

  /* Trigger. */
  MmioWrite32 (Tcs + RegCtrl, BIT16);
  for (i = 0; i < 10000 && MmioRead32 (Tcs + RegCtrl) != BIT16; i++) gBS->Stall (1);
  MmioWrite32 (Tcs + RegCtrl, BIT16 | BIT24);

  /* Poll completion. */
  Status = 0;
  for (i = 0; i < 100000; i++) {
    Status = MmioRead32 (Tcs + CmdStride * 0 + RegStatus);
    if (Status & BIT16) {
      break;
    }
    gBS->Stall (1);
  }

  /* Cleanup TCS. */
  Val = MmioRead32 (Tcs + RegCtrl);
  Val &= ~BIT24;
  MmioWrite32 (Tcs + RegCtrl, Val);
  Val &= ~BIT16;
  MmioWrite32 (Tcs + RegCtrl, Val);
  MmioWrite32 (Tcs + RegEnable, 0);
  MmioWrite32 (TcsBase + RegIrqClr, BIT0 << TcsId);
  if (i >= 100000) {
    return 0xFFFFFFFDU;
  }
  return Status;
}

STATIC BOOLEAN
PcieRpmhEnableRail (
  IN CONST CHAR8 *Name,
  IN UINT32       MilliVolts,
  IN UINT32       FallbackAddr
  )
{
  UINT32 Addr = ArmdeckPcieCmdDbAddr (Name);
  UINT32 St;
  if (Addr == 0) Addr = FallbackAddr;
  if (Addr == 0) return FALSE;
  St = PcieRpmhSendOne (Addr + 0, MilliVolts);
  if (St == 0xFFFFFFFFU || St == 0xFFFFFFFEU || St == 0xFFFFFFFDU) return FALSE;
  St = PcieRpmhSendOne (Addr + 8, 7);
  if (St == 0xFFFFFFFFU || St == 0xFFFFFFFEU || St == 0xFFFFFFFDU) return FALSE;
  St = PcieRpmhSendOne (Addr + 4, 1);
  if (St == 0xFFFFFFFFU || St == 0xFFFFFFFEU || St == 0xFFFFFFFDU) return FALSE;
  return TRUE;
}

BOOLEAN
ArmdeckPcieRpmhL3c (
  VOID
  )
{
  if (mPcieChip == PCIE_CHIP_SM8650) {
    BOOLEAN Ok = TRUE;
    /* SM8650: ldoe3 = PCIe1 PHY 0.9V, ldoi1 = QREF 0.9V, ldoi3 = PLL 1.2V. */
    if (!PcieRpmhEnableRail ("ldoe3", 900, 0)) Ok = FALSE;
    if (!PcieRpmhEnableRail ("ldoi1", 900, 0)) Ok = FALSE;
    if (!PcieRpmhEnableRail ("ldoi3", 1200, 0)) Ok = FALSE;
    return Ok;
  }
  /* SM8550: ldoc3 = PCIe1 PHY 0.9V. */
  return PcieRpmhEnableRail ("ldoc3", 900, 0x42C00U);
}

extern CONST UINT32 gArmdeckRenesasFw[];
extern CONST UINT32 gArmdeckRenesasFwWords;

STATIC UINT8 PcieCfgRead8 (UINT32 Off) { return MmioRead8 (PCIE_CFG_BASE + Off); }
STATIC UINT16 PcieCfgRead16 (UINT32 Off) { return MmioRead16 (PCIE_CFG_BASE + Off); }
STATIC UINT32 PcieCfgRead32 (UINT32 Off) { return MmioRead32 (PCIE_CFG_BASE + Off); }
STATIC VOID PcieCfgWrite8 (UINT32 Off, UINT8 Val) { MmioWrite8 (PCIE_CFG_BASE + Off, Val); }
STATIC VOID PcieCfgWrite16 (UINT32 Off, UINT16 Val) { MmioWrite16 (PCIE_CFG_BASE + Off, Val); }
STATIC VOID PcieCfgWrite32 (UINT32 Off, UINT32 Val) { MmioWrite32 (PCIE_CFG_BASE + Off, Val); }

BOOLEAN
ArmdeckPcieRenesasLoadFw (
  VOID
  )
{
  UINT8 St;
  UINT32 i, j;
  UINT32 Words;
  if (gArmdeckRenesasFwWords == 0) return FALSE;
  Words = gArmdeckRenesasFwWords;

  /* Make sure ATU maps bus1/dev0/fn0 config space. */
  PcieAtuSetupConfig (1, 0, 0);
  if (PcieCfgRead32 (0x00) != 0x00141912U) {
    return FALSE;
  }
  /* No external ROM expected on uPD720201; if FW already running, skip. */
  St = PcieCfgRead8 (0xF4);
  if (St & 0x02U) { /* LOCK */
    if (St & 0x10U) return TRUE; /* SUCCESS */
    return FALSE;
  }
  if ((St & 0x70U) == 0x10U) {
    return TRUE;
  }
  if (St & 0x01U) {
    return FALSE; /* stale download enable */
  }

  /* Firmware header check: 0x55aa. */
  {
    UINT16 Magic = (UINT16)(gArmdeckRenesasFw[0] & 0xFFFFU);
    if (Magic != 0xAA55U) {
      /* file bytes 55 aa -> little endian u16 0xaa55 */
    }
  }

  /* Enable FW download. */
  PcieCfgWrite8 (0xF4, 0x01U);

  for (i = 0; i < Words; i++) {
    BOOLEAN Data1 = ((i & 1U) == 1U);
    UINT8 Bit = Data1 ? 0x02U : 0x01U;
    for (j = 0; j < 50000U; j++) {
      St = PcieCfgRead8 (0xF5);
      if (!(St & Bit)) break;
      gBS->Stall (10);
    }
    if (j >= 50000U) {
      PcieCfgWrite8 (0xF4, 0);
      return FALSE;
    }
    PcieCfgWrite32 (Data1 ? 0xFCU : 0xF8U, gArmdeckRenesasFw[i]);
    gBS->Stall (100);
    PcieCfgWrite8 (0xF5, Bit);
  }

  /* Wait last data accepted. */
  for (j = 0; j < 50000U; j++) {
    St = PcieCfgRead8 (0xF5);
    if (!(St & 0x03U)) break;
    gBS->Stall (10);
  }

  /* Clear download enable and wait for SUCCESS. */
  PcieCfgWrite8 (0xF4, 0x00U);
  for (j = 0; j < 50000U; j++) {
    St = PcieCfgRead8 (0xF4);
    if (St & 0x20U) return FALSE;
    if (St & 0x10U) return TRUE;
    gBS->Stall (10);
  }
  return FALSE;
}

UINT32
ArmdeckPcieRenesasStatus (
  VOID
  )
{
  PcieAtuSetupConfig (1, 0, 0);
  return (UINT32)PcieCfgRead32 (0x00) |
         ((UINT32)PcieCfgRead8 (0xF4) << 24);
}

VOID
ArmdeckPcieAtuSetupMem (
  IN UINT32 CpuAddr,
  IN UINT32 PciAddr,
  IN UINT32 Size
  )
{
  /* SM8550 iATU is unrolled: region 1 outbound starts at ATU + 1*0x200. */
  UINTN Atu = PCIE_ATU_BASE + 0x200;
  MmioWrite32 (Atu + 0x008, CpuAddr);
  MmioWrite32 (Atu + 0x00C, 0);
  MmioWrite32 (Atu + 0x010, CpuAddr + Size - 1);
  MmioWrite32 (Atu + 0x014, PciAddr);
  MmioWrite32 (Atu + 0x018, 0);
  MmioWrite32 (Atu + 0x000, 0x00); /* MEM RD/WR */
  MmioWrite32 (Atu + 0x004, BIT31);
  gBS->Stall (100);
}

UINT32
ArmdeckPcieRenesasSetupXhci (
  IN UINT32 BarCpu,
  IN UINT32 BarPci,
  IN UINT32 Size
  )
{
  PcieAtuSetupConfig (1, 0, 0);
  if (PcieCfgRead32 (0x00) != 0x00141912U) {
    return 0;
  }
  PcieCfgWrite32 (0x10, BarPci);
  PcieCfgWrite32 (0x14, 0);
  PcieCfgWrite16 (0x04, (UINT16)(PcieCfgRead16 (0x04) | 0x0406U));
  gBS->Stall (10);
  if ((ArmdeckBoardChipId () == PCIE_CHIP_SM8550) ||
      (ArmdeckBoardChipId () == PCIE_CHIP_SM8550B) ||
      (ArmdeckBoardChipId () == PCIE_CHIP_SM8650)) {
    PcieSmmuAllowPcie1 ();
  }
  ArmdeckPcieAtuSetupMem (BarCpu, BarPci, Size);
  /* Inbound iATU region 0 (unrolled offset +0x100): map device DMA
   * 0x80000000..0xffffffff identity to system RAM for xHCI rings/buffers. */
  {
    UINTN Atu = PCIE_ATU_BASE + 0x100;
    MmioWrite32 (Atu + 0x008, 0x80000000UL);
    MmioWrite32 (Atu + 0x00C, 0);
    MmioWrite32 (Atu + 0x010, 0xFFFFFFFFUL);
    MmioWrite32 (Atu + 0x014, 0x80000000UL);
    MmioWrite32 (Atu + 0x018, 0);
    MmioWrite32 (Atu + 0x000, 0x00); /* MEM RD/WR */
    MmioWrite32 (Atu + 0x004, BIT31);
  }
  PcieMapMmio ((EFI_PHYSICAL_ADDRESS)BarCpu, Size);
  return (UINT32)MmioRead8 (BarCpu);
}

STATIC VOID
PcieSmmuBypassStream (
  IN UINT32 Sid
  )
{
  UINTN Base = 0x15000000UL;
  UINT32 Id0 = MmioRead32 (Base + 0x20);
  UINT32 Id1 = MmioRead32 (Base + 0x24);
  UINT32 NumSmr = Id0 & 0xFFU;
  UINT32 NumCb = Id1 & 0xFFU;
  UINT32 PgShift = (Id1 & BIT31) ? 16U : 12U;
  UINT32 Size = 1U << (((Id1 >> 28) & 0x7U) + 1U);
  UINT32 Cb = (NumCb > 0) ? (NumCb - 1U) : 0U;
  UINTN Gr1 = Base + (1UL << PgShift);
  UINTN CbBase = Base + ((UINTN)(Size + Cb) << PgShift);
  UINT32 i;
  UINT32 Free = 0xFFFFFFFFU;

  if (NumCb == 0) return;
  /* Program the reserved last context bank as S1 trans / S2 bypass. */
  MmioWrite32 (CbBase + 0x0, 0);
  MmioWrite32 (Gr1 + 4 * Cb, 1U << 16);
  for (i = 0; i < NumSmr; i++) {
    UINT32 Smr = MmioRead32 (Base + 0x800 + 4 * i);
    if ((Smr & BIT31) && ((Smr & 0xFFFFU) == Sid)) {
      Free = i;
      break;
    }
    if ((Smr & BIT31) == 0) {
      Free = i;
      break;
    }
  }
  if (Free == 0xFFFFFFFFU) return;
  MmioWrite32 (Base + 0xC00 + 4 * Free, (Cb & 0xFFU)); /* TRANS -> bypass CB */
  MmioWrite32 (Base + 0x800 + 4 * Free, BIT31 | (Sid & 0xFFFFU));
  /* Invalidate non-secure TLB to apply stream mapping. */
  MmioWrite32 (Base + 0x68, 0);
  gBS->Stall (10);
}

STATIC VOID
PcieSmmuAllowPcie1 (
  VOID
  )
{
  /* SM8550/SM8650 apps_smmu at 0x15000000 has the Qualcomm S2CR bypass
   * quirk. Allow the PCIe1 root port and the Renesas downstream streams. */
  PcieSmmuBypassStream (0x1480);
  PcieSmmuBypassStream (0x1481);
}

VOID
ArmdeckPcieGetInfo (
  OUT ARMDECK_PCIE_INFO *Info
  )
{
  if (Info == NULL) return;
  ZeroMem (Info, sizeof (*Info));
  Info->Stage = mPcieStage;
  Info->Chip = mPcieChip;
  Info->LinkStatus = mPcieLinkStatus;
  Info->RootVid = mPcieRootVid;
  Info->RootDid = mPcieRootDid;
  Info->DevVid = mPcieDevVid;
  Info->DevDid = mPcieDevDid;
  Info->DevClass = mPcieDevClass;
  Info->Ltssm = mPcieParfLtssm;
  Info->PhyRaw = mPciePhyRaw;
}

VOID
ArmdeckPcieSetMaxStep (
  IN UINT32 Step
  )
{
  if (Step == 0) {
    mPcieStopStep = 0;
  } else if ((Step <= 6) || ((Step >= 31) && (Step <= 34)) ||
             ((Step >= 41) && (Step <= 48)) || ((Step >= 51) && (Step <= 55))) {
    mPcieStopStep = Step;
  } else {
    mPcieStopStep = 6;
  }
  mPcieInited = FALSE;
  mPcieStage = 0;
}
