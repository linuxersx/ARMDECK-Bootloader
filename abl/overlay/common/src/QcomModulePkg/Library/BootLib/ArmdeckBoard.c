/** @file
  Per-SoC policy measured on the six supported SoCs.

  All six signed ELFs share LOAD 0x3D000 @ 0x9FA00000. Quirks are runtime
  chipid (BoardPlatformRawChipId), not the pack layout. QCOM_ID values:

    0x164 SM8250, 0x1BC SM6115, 0x207/0x25B SM8550, 0x212 SM4450,
    0x22D SM8650, 0x26A/0x2C2 SM8750.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/Board.h>
#include <Library/DebugLib.h>

#define ARMDECK_CHIP_SM8250   0x164u
#define ARMDECK_CHIP_SM6115   0x1BCu
#define ARMDECK_CHIP_SM8550   0x207u
#define ARMDECK_CHIP_SM4450   0x212u
#define ARMDECK_CHIP_SM8650   0x22Du
#define ARMDECK_CHIP_SM8550B  0x25Bu
#define ARMDECK_CHIP_SM8750   0x26Au
#define ARMDECK_CHIP_SM8750B  0x2C2u

UINT32
ArmdeckBoardChipId (
  VOID
  )
{
  return BoardPlatformRawChipId ();
}

BOOLEAN
ArmdeckBoardUsbBootAllowed (
  VOID
  )
{
  /* SM4450 USB boot off (measured). */
  return ArmdeckBoardChipId () != ARMDECK_CHIP_SM4450;
}

BOOLEAN
ArmdeckBoardUsbPatchDt (
  VOID
  )
{
  UINT32 ChipId;

  ChipId = ArmdeckBoardChipId ();
  /* SM6115 PE has no UsbBoot DT strings; it uses in-ABL Xhci. */
  if (ChipId == ARMDECK_CHIP_SM6115) {
    return FALSE;
  }

  return ArmdeckBoardUsbBootAllowed ();
}

BOOLEAN
ArmdeckBoardQscratchApply (
  VOID
  )
{
  /* SM6115 PE: "QSCRATCH valid : HS ... SS ..." plus forcehost. */
  return ArmdeckBoardChipId () == ARMDECK_CHIP_SM6115;
}

BOOLEAN
ArmdeckBoardQscratchSkipLog (
  VOID
  )
{
  UINT32 ChipId;

  ChipId = ArmdeckBoardChipId ();
  /* SM8550/SM8650/SM8750 PEs log the skip. SM8250 is XBL native, silent. */
  return (ChipId == ARMDECK_CHIP_SM8550) ||
         (ChipId == ARMDECK_CHIP_SM8550B) ||
         (ChipId == ARMDECK_CHIP_SM8650) ||
         (ChipId == ARMDECK_CHIP_SM8750) ||
         (ChipId == ARMDECK_CHIP_SM8750B);
}

BOOLEAN
ArmdeckBoardFatCacheFix (
  VOID
  )
{
  /* PE FatCacheFix: chipid 0x164 only (SM8250). No-op on SM8750. */
  return ArmdeckBoardChipId () == ARMDECK_CHIP_SM8250;
}

BOOLEAN
ArmdeckBoardGptClobber (
  VOID
  )
{
  /* GPT repair bypass; same chipid as FatCache. */
  return ArmdeckBoardChipId () == ARMDECK_CHIP_SM8250;
}

BOOLEAN
ArmdeckBoardSm4450Sdcc (
  VOID
  )
{
  return ArmdeckBoardChipId () == ARMDECK_CHIP_SM4450;
}


VOID
ArmdeckBoardClampBootSource (
  IN OUT ARMDECK_ABL_BOOT_SOURCE *Source
  )
{
  if ((Source == NULL) || ArmdeckBoardUsbBootAllowed ()) {
    return;
  }

  if (*Source == ArmdeckSourceUsb) {
    DEBUG ((EFI_D_ERROR,
            "USB boot disabled on this SoC - clamping BootSource USB -> Auto\n"));
    *Source = ArmdeckSourceAuto;
  }
}
