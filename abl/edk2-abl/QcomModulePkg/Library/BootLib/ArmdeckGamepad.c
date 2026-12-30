/** @file
  Armdeck ABL gamepad input driver (Qualcomm rsinput / UART15 MCU).

  Minimal UI-only implementation for AYN Odin 3 (SM8750):
    - power/enable the controller MCU through TLMM GPIO83/85;
    - bring up UART15 (QUPv3 wrapper 2 SE7) directly through GENI registers;
    - fall back to the firmware HSUART protocol if the direct path is not usable;
    - send rsinput version/parameter init frames;
    - parse CMD_STATUS key bitmaps and expose D-pad + A/B edges.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PrintLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/EFIHSUart.h>
#include <Library/ArmdeckGamepad.h>
#include <Library/ArmdeckModel.h>
#include <Library/ArmdeckPcie.h>

extern UINT32 ArmdeckBoardChipId (VOID);

#define GP_CHIP_SM8750       0x26Au
#define GP_CHIP_SM8550       0x207u
#define GP_CHIP_SM8550B      0x259u
#define GP_CHIP_SM8650       0x22Du
#define GP_CHIP_SM8750B      0x2C2u

/* TLMM */
#define GP_TLMM_BASE         0x0F100000UL
#define GP_TLMM_STRIDE       0x1000U
#define GP_TLMM_IO_OFF       0x4U
#define GP_TLMM_CTL_MUX_MASK (0x7U << 2)
#define GP_TLMM_CTL_OE       BIT9
#define GP_TLMM_IO_OUT       BIT1

#define GP_PIN_NONE          0xFFU

#define GP_STAGE_NEED_MODEL  20U
#define GP_STAGE_USB_HID     21U
#define GP_STAGE_SPI_MCU     22U
#define GP_STAGE_SOC_MISMATCH 23U
#define GP_STAGE_USB_PCIE_FAIL 24U
#define GP_STAGE_USB_START_FAIL 25U
#define GP_STAGE_USB_NO_DEV 26U
#define GP_STAGE_USB_READY 27U

typedef enum {
  GP_FAM_NONE = 0,
  GP_FAM_RSINPUT,
  GP_FAM_SPIMCU,
  GP_FAM_USBHID
} GP_FAMILY;

/* Odin 3 (SM8750) pin/clock profile. */
#define GP_PIN_MCU_PWR       83U
#define GP_PIN_MCU_EN        85U
#define GP_PIN_UART_TX       30U
#define GP_PIN_UART_RX       31U
#define GP_UART_FUNC         1U
#define GP_GCC_BASE          0x00100000UL
#define GP_GCC_QUPV3_VOTE    (GP_GCC_BASE + 0x52010UL)
#define GP_GCC_S7_SRC_CMD    (GP_GCC_BASE + 0x001E8B8UL)
#define GP_QUPV3_2_BASE      0x008C0000UL
#define GP_UART15_BASE       0x0089C000UL

/* SM8550 (Odin2/Thor/RP6/Nova) rsinput profile. */
#define GP8550_PIN_MCU_EN    12U
#define GP8550_PIN_UART_TX   74U
#define GP8550_PIN_UART_RX   75U
#define GP8550_UART_FUNC     2U
#define GP8550_GCC_RCG       (GP_GCC_BASE + 0x001E898UL)

/* SM8750 KONKR Pocket FIT Elite SPI MCU gamepad. */
#define GP_SPI_BASE          0x00A84000UL
#define GP_SPI_QUP_BASE      0x00AC0000UL
#define GP_SPI_GCC_RCG       (GP_GCC_BASE + 0x00018150UL)
#define GP_SPI_GCC_VOTE      (GP_GCC_BASE + 0x00052008UL)
#define GP_SPI_GCC_MASK      0x00BC0000U
#define GP_SPI_PIN_POWER     125U
#define GP_SPI_PIN_EN        92U
#define GP_SPI_PIN_IRQ       47U
#define GP_STAGE_SPI_READY   30U

#define GP_SPI_CPHA          0x224U
#define GP_SPI_LOOPBACK      0x22cU
#define GP_SPI_CPOL          0x230U
#define GP_SPI_DEMUX_INV     0x24cU
#define GP_SPI_DEMUX_SEL     0x250U
#define GP_SPI_TRANS_CFG     0x25cU
#define GP_SPI_WORD_LEN      0x268U
#define GP_SPI_TX_LEN        0x26cU
#define GP_SPI_RX_LEN        0x270U
#define GP_SPI_SLAVE_EN      0x2bcU

typedef struct {
  CONST CHAR8 *Model;
  UINT8        Nintendo;
  UINT8        IsUsb;
} GP8550_MODEL;

STATIC CONST GP8550_MODEL mGp8550Models[] = {
  { "AYN Odin 2",               1, 0 },
  { "AYN Odin 2 Portal",        0, 0 },
  { "AYN Odin 2 Mini",          0, 0 },
  { "AYN Thor",                 1, 0 },
  { "Retroid Pocket 6",         1, 0 },
  { "Retroid Pocket 6 TOP-DPAD",1, 0 },
  { "Retroid Pocket Nova",      1, 0 },
  { "AYANEO Pocket ACE",        0, 1 },
  { "AYANEO Pocket DS",         0, 1 },
  { "AYANEO Pocket DMG",        0, 1 },
  { "AYANEO Pocket EVO",        0, 1 },
  { "AYANEO Pocket S 1K",       0, 1 },
  { "AYANEO Pocket S 2K",       0, 1 },
  { "AYANEO Pocket S Mini",     0, 1 },
};

#define GP_REG_GENI_OUTPUT_CTRL        0x024U
#define GP_REG_GENI_FORCE_DEFAULT      0x020U
#define GP_REG_GENI_STATUS             0x040U
#define GP_REG_GENI_SER_M_CLK_CFG      0x048U
#define GP_REG_GENI_SER_S_CLK_CFG      0x04CU
#define GP_REG_GENI_FW_REVISION        0x068U
#define GP_REG_GENI_CLK_SEL            0x07CU
#define GP_REG_GENI_CGC_CTRL           0x028U
#define GP_REG_GENI_M_CMD0             0x600U
#define GP_REG_GENI_M_CMD_CTRL         0x604U
#define GP_REG_GENI_M_IRQ_STATUS       0x610U
#define GP_REG_GENI_M_IRQ_EN           0x614U
#define GP_REG_GENI_M_IRQ_CLEAR        0x618U
#define GP_REG_GENI_S_CMD0             0x630U
#define GP_REG_GENI_S_CMD_CTRL         0x634U
#define GP_REG_GENI_S_IRQ_STATUS       0x640U
#define GP_REG_GENI_S_IRQ_EN           0x644U
#define GP_REG_GENI_S_IRQ_CLEAR        0x648U
#define GP_REG_GENI_TX_FIFO            0x700U
#define GP_REG_GENI_RX_FIFO            0x780U
#define GP_REG_GENI_TX_FIFO_STATUS     0x800U
#define GP_REG_GENI_RX_FIFO_STATUS     0x804U
#define GP_REG_GENI_TX_WATERMARK       0x80CU
#define GP_REG_GENI_RX_WATERMARK       0x810U
#define GP_REG_GENI_RX_RFR_WATERMARK   0x814U
#define GP_REG_GENI_DMA_MODE_EN        0x258U
#define GP_REG_GENI_BYTE_GRAN          0x254U
#define GP_REG_GENI_TX_PACK_CFG0       0x260U
#define GP_REG_GENI_TX_PACK_CFG1       0x264U
#define GP_REG_GENI_RX_PACK_CFG0       0x284U
#define GP_REG_GENI_RX_PACK_CFG1       0x288U
#define GP_REG_GENI_HW_PARAM_0         0xE24U
#define GP_REG_GENI_HW_PARAM_1         0xE28U
#define GP_REG_GENI_DMA_GENERAL_CFG    0xE30U
#define GP_REG_GENI_GSI_EVENT_EN       0xE18U
#define GP_REG_GENI_IRQ_EN             0xE1CU
#define GP_REG_GENI_DMA_TX_IRQ_CLR     0xC44U
#define GP_REG_GENI_DMA_RX_IRQ_CLR     0xD44U
#define GP_REG_QUPV3_HW_VER            0x004U

#define GP_REG_UART_LOOPBACK_CFG       0x22CU
#define GP_REG_UART_TX_TRANS_CFG       0x25CU
#define GP_REG_UART_TX_WORD_LEN        0x268U
#define GP_REG_UART_TX_STOP_BIT_LEN    0x26CU
#define GP_REG_UART_TX_TRANS_LEN       0x270U
#define GP_REG_UART_RX_TRANS_CFG       0x280U
#define GP_REG_UART_RX_WORD_LEN        0x28CU
#define GP_REG_UART_RX_STALE_CNT       0x294U
#define GP_REG_UART_TX_PARITY_CFG      0x2A4U
#define GP_REG_UART_RX_PARITY_CFG      0x2A8U

#define GP_GENI_STATUS_M_ACTIVE        BIT0
#define GP_GENI_STATUS_S_ACTIVE        BIT12
#define GP_IRQ_M_CMD_DONE              BIT0
#define GP_IRQ_M_CMD_CANCEL            BIT4
#define GP_IRQ_M_CMD_ABORT             BIT5
#define GP_IRQ_M_ILLEGAL_CMD           BIT2
#define GP_IRQ_M_CMD_FAILURE           BIT3
#define GP_IRQ_M_TX_WATERMARK          BIT30
#define GP_IRQ_S_CMD_DONE              BIT0
#define GP_IRQ_S_CMD_CANCEL            BIT4
#define GP_IRQ_S_CMD_ABORT             BIT5
#define GP_IRQ_S_RX_WATERMARK          BIT26
#define GP_IRQ_S_RX_LAST               BIT27
#define GP_RX_FIFO_WC_MASK             0x01FFFFFFU
#define GP_RX_LAST                     BIT31
#define GP_RX_LAST_BYTE_VALID_SHIFT    28U
#define GP_RX_LAST_BYTE_VALID_MASK     0x7U
#define GP_CMD_START_TX                (1U << 27)
#define GP_CMD_START_READ              (1U << 27)
#define GP_IRQ_M_COMMON                0x33C0007EU
#define GP_IRQ_S_COMMON                0x03003E3EU

#define GP_SEQ_LEN           256U

STATIC BOOLEAN                    mGpTried;
STATIC BOOLEAN                    mGpReady;
STATIC BOOLEAN                    mGpUseGeni;
STATIC EFI_QTI_HSUART_PROTOCOL   *mGpHs;
STATIC UINT8                      mGpSeq;
STATIC UINT8                      mGpRx[512];
STATIC UINTN                      mGpRxLen;
STATIC UINT16                     mGpKeys;
STATIC UINT16                     mGpPrevKeys;
STATIC UINT32                     mGpChipId;
STATIC UINT32                     mGpStage;
STATIC UINT32                     mGpRxTotal;
STATIC UINT32                     mGpFwProto;
STATIC UINT32                     mGpCtl85;
STATIC UINT32                     mGpCtl30;
STATIC UINT32                     mGpCtl31;
STATIC UINT32                     mGpTxStatus;
STATIC UINT32                     mGpLastMStatus;
STATIC UINT32                     mGpLastSStatus;
STATIC UINT8                      mGpFamily;
STATIC UINT8                      mGpNintendo;
STATIC CHAR8                      mGpModel[48];
STATIC UINT32                     mGpUsbVid;
STATIC UINT32                     mGpUsbPid;
STATIC UINT8                      mGpRaw[64];
STATIC BOOLEAN                    mGpSpiReady;
STATIC UINTN                      mGpRawLen;
STATIC BOOLEAN                    mGpBusy;
STATIC UINT32                     mGpPendingEdges;
STATIC UINT32                     mGpTxFrames;
STATIC UINT32                     mGpFramesOk;
STATIC UINT32                     mGpFramesBad;
STATIC UINT32                     mGpLastSeq;
STATIC UINT8                      mGpLastCmd;
STATIC UINT32                     mGpLastLen;
STATIC CHAR8                      mGpMcuVer[48];
STATIC UINT16                     mGpTrigL;
STATIC UINT16                     mGpTrigR;
STATIC INT16                      mGpAxes[4];

STATIC
BOOLEAN
GpWaitBits (
  IN UINTN   Reg,
  IN UINT32  Mask,
  IN UINT32  Value,
  IN UINT32  TimeoutUs
  )
{
  UINT32 Left = TimeoutUs;

  while (Left > 0) {
    if ((MmioRead32 (Reg) & Mask) == Value) {
      return TRUE;
    }
    gBS->Stall (10);
    Left = (Left > 10) ? (Left - 10) : 0;
  }
  return ((MmioRead32 (Reg) & Mask) == Value);
}

STATIC VOID
GpSetOutputHigh (
  IN UINT32  Pin
  )
{
  UINTN  Ctl = GP_TLMM_BASE + (UINTN)Pin * GP_TLMM_STRIDE;
  UINTN  Io  = Ctl + GP_TLMM_IO_OFF;
  UINT32 V;

  /* GPIO function (mux 0), no pull, output high. */
  V = MmioRead32 (Ctl);
  V &= ~GP_TLMM_CTL_MUX_MASK;
  MmioWrite32 (Ctl, V);

  V = MmioRead32 (Io);
  V |= GP_TLMM_IO_OUT;
  MmioWrite32 (Io, V);

  V = MmioRead32 (Ctl);
  V |= GP_TLMM_CTL_OE;
  MmioWrite32 (Ctl, V);
}

STATIC VOID
GpSetUartPins (
  VOID
  )
{
  UINTN  Ctl;
  UINT32 V;

  /* GPIO30 TX, GPIO31 RX: function qup2_se7, drive strength 2, pull-up. */
  V = (GP_UART_FUNC << 2) | (2U << 6) | 3U;
  Ctl = GP_TLMM_BASE + GP_PIN_UART_TX * GP_TLMM_STRIDE;
  MmioWrite32 (Ctl, V);
  Ctl = GP_TLMM_BASE + GP_PIN_UART_RX * GP_TLMM_STRIDE;
  MmioWrite32 (Ctl, V);
}

/* 7.3728MHz from GPLL0 even (384/15625), source select 6. */
STATIC VOID
GpGeniClocksAt (
  IN UINTN  Rcg
  )
{
  UINT32 Cmd;
  UINT32 Vote;

  /* M/N/D registers first, then enable root, apply CFG, clear force enable. */
  MmioWrite32 (Rcg + 0x08, 384U);
  MmioWrite32 (Rcg + 0x0C, (~(15625U - 384U)) & 0xFFFFU);
  MmioWrite32 (Rcg + 0x10, (~15625U) & 0xFFFFU);

  Cmd = MmioRead32 (Rcg);
  MmioWrite32 (Rcg, Cmd | BIT1);
  (VOID)GpWaitBits (Rcg, BIT31, 0, 5000);

  /* CFG: pre-div=1, src=6 (GPLL0 even), dual-edge m/n mode. */
  MmioWrite32 (Rcg + 0x04, (6U << 8) | (2U << 12) | 1U);

  Cmd = MmioRead32 (Rcg);
  MmioWrite32 (Rcg, Cmd | BIT0);
  (VOID)GpWaitBits (Rcg, BIT0, 0, 5000);

  Cmd = MmioRead32 (Rcg);
  MmioWrite32 (Rcg, Cmd & ~BIT1);

  Vote  = MmioRead32 (GP_GCC_QUPV3_VOTE);
  Vote |= BIT0 | BIT1 | BIT2 | BIT3 | BIT17;
  MmioWrite32 (GP_GCC_QUPV3_VOTE, Vote);
  gBS->Stall (100);
}

STATIC VOID
GpGeniClocks (
  VOID
  )
{
  GpGeniClocksAt (GP_GCC_S7_SRC_CMD);
}

STATIC VOID
GpGeniIrqClear (
  VOID
  )
{
  UINTN Base = GP_UART15_BASE;

  MmioWrite32 (Base + GP_REG_GENI_GSI_EVENT_EN, 0);
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_IRQ_EN, 0);
}

STATIC UINT32
GpGeniFifoDepth (
  IN UINT32  HwParam
  )
{
  UINT32 Ver = MmioRead32 (GP_QUPV3_2_BASE + GP_REG_QUPV3_HW_VER);
  UINT32 Major = (Ver >> 28) & 0xFU;
  UINT32 Minor = (Ver >> 16) & 0xFFFU;
  UINT32 Depth;

  if (((Major == 3U) && (Minor >= 10U)) || (Major > 3U)) {
    Depth = (HwParam >> 16) & 0xFFU;
  } else {
    Depth = (HwParam >> 16) & 0x3FU;
  }
  if (Depth < 4U) {
    Depth = 16U;
  }
  if (Depth > 64U) {
    Depth = 64U;
  }
  return Depth;
}

STATIC BOOLEAN
GpGeniInit (
  VOID
  )
{
  UINTN  Base = GP_UART15_BASE;
  UINT32 Ver;
  UINT32 QupHw;
  UINT32 Sampling;
  UINT32 BaudClk;
  UINT32 ClkDiv;
  UINT32 SerCfg;
  UINT32 Val;
  UINT32 MStatus;
  UINT32 SStatus;
  UINT32 Tmp;
  UINT32 Rc;

  Ver = MmioRead32 (Base + GP_REG_GENI_FW_REVISION);
  mGpFwProto = (Ver >> 8) & 0xFFU;
  if (mGpFwProto != 2U) {
    return FALSE;
  }

  /* Stop any sequencer activity left by XBL. */
  MmioWrite32 (Base + GP_REG_GENI_M_CMD_CTRL, BIT1 | BIT2);
  MmioWrite32 (Base + GP_REG_GENI_S_CMD_CTRL, BIT1 | BIT2);
  gBS->Stall (100);

  GpGeniIrqClear ();

  Val  = MmioRead32 (Base + GP_REG_GENI_CGC_CTRL);
  Val |= 0x7FU;
  MmioWrite32 (Base + GP_REG_GENI_CGC_CTRL, Val);

  Val  = MmioRead32 (Base + GP_REG_GENI_DMA_GENERAL_CFG);
  Val |= 0x0FU;
  MmioWrite32 (Base + GP_REG_GENI_DMA_GENERAL_CFG, Val);

  MmioWrite32 (Base + GP_REG_GENI_OUTPUT_CTRL, 0x7FU);
  MmioWrite32 (Base + GP_REG_GENI_FORCE_DEFAULT, BIT0);

  /* FIFO mode; keep SE IRQ lines masked (we poll raw status registers). */
  Val = MmioRead32 (Base + GP_REG_GENI_DMA_MODE_EN);
  Val &= ~BIT0;
  MmioWrite32 (Base + GP_REG_GENI_DMA_MODE_EN, Val);
  MmioWrite32 (Base + GP_REG_GENI_GSI_EVENT_EN, 0);

  Rc = GpGeniFifoDepth (MmioRead32 (Base + GP_REG_GENI_HW_PARAM_1));
  MmioWrite32 (Base + GP_REG_UART_RX_STALE_CNT, 160U);

  /* 8-bit characters, 4 per FIFO word, TX and RX packing identical. */
  MmioWrite32 (Base + GP_REG_GENI_TX_PACK_CFG0, 0x0004380EU);
  MmioWrite32 (Base + GP_REG_GENI_TX_PACK_CFG1, 0x000C3E0EU);
  MmioWrite32 (Base + GP_REG_GENI_RX_PACK_CFG0, 0x0004380EU);
  MmioWrite32 (Base + GP_REG_GENI_RX_PACK_CFG1, 0x000C3E0EU);
  MmioWrite32 (Base + GP_REG_GENI_BYTE_GRAN, 0);

  GpGeniIrqClear ();
  Val = MmioRead32 (Base + GP_REG_GENI_DMA_MODE_EN);
  Val &= ~BIT0;
  MmioWrite32 (Base + GP_REG_GENI_DMA_MODE_EN, Val);
  MmioWrite32 (Base + GP_REG_GENI_GSI_EVENT_EN, 0);
  MmioWrite32 (Base + GP_REG_GENI_RX_WATERMARK, 2U);
  MmioWrite32 (Base + GP_REG_GENI_RX_RFR_WATERMARK, Rc - 2U);
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_EN, 0);
  MmioWrite32 (Base + GP_REG_GENI_S_IRQ_EN, 0);

  /* Set 115200 baud from the 7.3728MHz SE clock. */
  QupHw    = MmioRead32 (GP_QUPV3_2_BASE + GP_REG_QUPV3_HW_VER);
  Sampling = (QupHw >= 0x20050000U) ? 16U : 32U;
  BaudClk  = 115200U * Sampling;
  ClkDiv   = (7372800U + BaudClk - 1U) / BaudClk;
  SerCfg   = BIT0 | (ClkDiv << 4);
  MmioWrite32 (Base + GP_REG_GENI_SER_M_CLK_CFG, SerCfg);
  MmioWrite32 (Base + GP_REG_GENI_SER_S_CLK_CFG, SerCfg);
  MmioWrite32 (Base + GP_REG_GENI_CLK_SEL, 0);

  Tmp = MmioRead32 (Base + GP_REG_UART_TX_TRANS_CFG);
  Tmp &= ~BIT0;       /* no parity */
  Tmp |= BIT1;        /* ignore CTS */
  MmioWrite32 (Base + GP_REG_UART_TX_TRANS_CFG, Tmp);
  Tmp = MmioRead32 (Base + GP_REG_UART_RX_TRANS_CFG);
  Tmp &= ~BIT4;       /* no parity */
  MmioWrite32 (Base + GP_REG_UART_RX_TRANS_CFG, Tmp);
  MmioWrite32 (Base + GP_REG_UART_TX_PARITY_CFG, 0);
  MmioWrite32 (Base + GP_REG_UART_RX_PARITY_CFG, 0);
  MmioWrite32 (Base + GP_REG_UART_TX_WORD_LEN, 8U);
  MmioWrite32 (Base + GP_REG_UART_RX_WORD_LEN, 8U);
  MmioWrite32 (Base + GP_REG_UART_TX_STOP_BIT_LEN, 0);
  MmioWrite32 (Base + GP_REG_UART_LOOPBACK_CFG, 0);
  MmioWrite32 (Base + GP_REG_GENI_TX_WATERMARK, 2U);

  /* Start RX sequencer; interrupts stay masked, status is polled. */
  MmioWrite32 (Base + GP_REG_GENI_S_CMD0, GP_CMD_START_READ);
  MmioWrite32 (Base + GP_REG_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);

  MStatus = MmioRead32 (Base + GP_REG_GENI_M_IRQ_STATUS);
  SStatus = MmioRead32 (Base + GP_REG_GENI_S_IRQ_STATUS);
  mGpLastMStatus = MStatus;
  mGpLastSStatus = SStatus;

  return TRUE;
}

STATIC BOOLEAN
GpGeniWrite (
  IN CONST UINT8  *Buf,
  IN UINTN         Len
  )
{
  UINTN  Base = GP_UART15_BASE;
  UINTN  i;
  UINTN  Words;
  UINT32 Word;
  UINT32 Shift;
  UINT32 Status;

  if ((Buf == NULL) || (Len == 0) || (Len > 64)) {
    return FALSE;
  }

  /* Make sure previous TX finished and FIFO is empty. */
  if (!GpWaitBits (Base + GP_REG_GENI_STATUS, GP_GENI_STATUS_M_ACTIVE, 0, 20000) ||
      !GpWaitBits (Base + GP_REG_GENI_TX_FIFO_STATUS, 0xFFFFFFFFU, 0, 20000)) {
    MmioWrite32 (Base + GP_REG_GENI_M_CMD_CTRL, BIT1 | BIT2);
    gBS->Stall (100);
    MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  }

  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_UART_TX_TRANS_LEN, (UINT32)Len);
  MmioWrite32 (Base + GP_REG_GENI_M_CMD0, GP_CMD_START_TX);

  /* Wait until the sequencer requests FIFO data. */
  if (!GpWaitBits (Base + GP_REG_GENI_M_IRQ_STATUS, GP_IRQ_M_TX_WATERMARK,
                   GP_IRQ_M_TX_WATERMARK, 20000)) {
    mGpTxStatus = MmioRead32 (Base + GP_REG_GENI_M_IRQ_STATUS);
    return FALSE;
  }

  Words = (Len + 3) / 4;
  for (i = 0; i < Words; i++) {
    Word = 0;
    Shift = 0;
    while ((Shift < 4) && ((i * 4 + Shift) < Len)) {
      Word |= ((UINT32)Buf[i * 4 + Shift]) << (Shift * 8);
      Shift++;
    }
    MmioWrite32 (Base + GP_REG_GENI_TX_FIFO, Word);
  }
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, GP_IRQ_M_TX_WATERMARK);

  if (!GpWaitBits (Base + GP_REG_GENI_M_IRQ_STATUS, GP_IRQ_M_CMD_DONE,
                   GP_IRQ_M_CMD_DONE, 100000)) {
    MmioWrite32 (Base + GP_REG_GENI_M_CMD_CTRL, BIT1);
    Status = MmioRead32 (Base + GP_REG_GENI_M_IRQ_STATUS);
    mGpTxStatus = Status;
    MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    return FALSE;
  }

  Status = MmioRead32 (Base + GP_REG_GENI_M_IRQ_STATUS);
  mGpTxStatus = Status;
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, GP_IRQ_M_CMD_DONE);
  return TRUE;
}

STATIC VOID
GpRxAppend (
  IN UINT8  Byte
  )
{
  if (mGpRxLen < sizeof (mGpRx)) {
    mGpRx[mGpRxLen++] = Byte;
  }
  if (mGpRawLen < sizeof (mGpRaw)) {
    mGpRaw[mGpRawLen++] = Byte;
  }
}

STATIC VOID
GpGeniRxDrain (
  VOID
  )
{
  UINTN  Base = GP_UART15_BASE;
  UINT32 SStatus;
  UINT32 FifoStatus;
  UINT32 Words;
  UINT32 LastBytes;
  UINT32 Total;
  UINT32 Done = 0;
  UINT32 Word;
  UINT32 i;

  if (!(MmioRead32 (Base + GP_REG_GENI_STATUS) & GP_GENI_STATUS_S_ACTIVE)) {
    MmioWrite32 (Base + GP_REG_GENI_S_CMD0, GP_CMD_START_READ);
  }

  SStatus = MmioRead32 (Base + GP_REG_GENI_S_IRQ_STATUS);
  if (SStatus != 0) {
    mGpLastSStatus = SStatus;
    MmioWrite32 (Base + GP_REG_GENI_S_IRQ_CLEAR, SStatus);
  }

  FifoStatus = MmioRead32 (Base + GP_REG_GENI_RX_FIFO_STATUS);
  Words = FifoStatus & GP_RX_FIFO_WC_MASK;
  if (Words == 0) {
    return;
  }

  LastBytes = (FifoStatus >> GP_RX_LAST_BYTE_VALID_SHIFT) &
              GP_RX_LAST_BYTE_VALID_MASK;
  Total = 4U * (Words - 1U);
  if ((FifoStatus & GP_RX_LAST) && (LastBytes != 0)) {
    Total += LastBytes;
  } else {
    Total += 4U;
  }

  while (Done < Words) {
    Word = MmioRead32 (Base + GP_REG_GENI_RX_FIFO);
    Done++;
    for (i = 0; (i < 4U) && (Total > 0); i++) {
      GpRxAppend ((UINT8)((Word >> (i * 8U)) & 0xFFU));
      Total--;
      mGpRxTotal++;
    }
  }
}

STATIC UINT8
GpChecksum (
  IN CONST UINT8  *Frame,
  IN UINTN         Len
  )
{
  UINT8 Sum = 0;
  UINTN i;

  for (i = 4; i + 1 < Len; i++) {
    Sum ^= Frame[i];
  }
  return Sum;
}

STATIC BOOLEAN
GpSendCommand (
  IN UINT8        Cmd,
  IN CONST UINT8  *Data,
  IN UINTN        DataLen
  )
{
  UINT8 Frame[64];
  UINTN Len = 0;
  UINTN Sent;

  if (DataLen > 48) {
    return FALSE;
  }
  Frame[Len++] = 0xA5;
  Frame[Len++] = 0xD3;
  Frame[Len++] = 0x5A;
  Frame[Len++] = 0x3D;
  Frame[Len++] = mGpSeq++;
  Frame[Len++] = Cmd;
  Frame[Len++] = (UINT8)(DataLen & 0xFF);
  Frame[Len++] = (UINT8)((DataLen >> 8) & 0xFF);
  if ((Data != NULL) && (DataLen != 0)) {
    CopyMem (Frame + Len, Data, DataLen);
    Len += DataLen;
  }
  Frame[Len] = GpChecksum (Frame, Len + 1);
  Len++;

  if (mGpUseGeni) {
    if (GpGeniWrite (Frame, Len)) {
      mGpTxFrames++;
      return TRUE;
    }
    return FALSE;
  }
  if ((mGpHs == NULL) || (mGpHs->write == NULL)) {
    return FALSE;
  }
  Sent = mGpHs->write (Frame, Len);
  if (Sent == Len) {
    mGpTxFrames++;
    return TRUE;
  }
  return FALSE;
}

STATIC BOOLEAN
GpHsInit (
  VOID
  )
{
  EFI_STATUS Status;

  Status = gBS->LocateProtocol (&gQtiHSUartProtocolGuid, NULL, (VOID **)&mGpHs);
  if (EFI_ERROR (Status) || (mGpHs == NULL) || (mGpHs->open == NULL) ||
      (mGpHs->write == NULL) || (mGpHs->read == NULL)) {
    DEBUG ((EFI_D_INFO, "ArmdeckGamepad: HSUART protocol unavailable (%r)\n",
            Status));
    mGpStage = 2;
    mGpHs = NULL;
    return FALSE;
  }
  if (EFI_ERROR (mGpHs->open ())) {
    mGpStage = 3;
    mGpHs = NULL;
    return FALSE;
  }
  if ((mGpHs->set_baudrate != NULL) &&
      EFI_ERROR (mGpHs->set_baudrate (115200))) {
    mGpStage = 4;
    mGpHs = NULL;
    return FALSE;
  }
  return TRUE;
}

STATIC VOID
GpSpiOutputLevel (
  IN UINT32 Pin,
  IN BOOLEAN High
  )
{
  UINTN Ctl = GP_TLMM_BASE + (UINTN)Pin * GP_TLMM_STRIDE;
  UINTN Io = Ctl + GP_TLMM_IO_OFF;
  UINT32 V = MmioRead32 (Ctl);
  V &= ~GP_TLMM_CTL_MUX_MASK;
  MmioWrite32 (Ctl, V);
  V = MmioRead32 (Io);
  if (High) V |= GP_TLMM_IO_OUT; else V &= ~GP_TLMM_IO_OUT;
  MmioWrite32 (Io, V);
  V = MmioRead32 (Ctl) | GP_TLMM_CTL_OE;
  MmioWrite32 (Ctl, V);
}

STATIC VOID
GpSpiInitPins (
  VOID
  )
{
  UINTN i;
  UINT32 V = (1U << 2) | (6U << 6); /* qup1_se1 on gpio36..39, drive 6, no pull */
  for (i = 36; i <= 39; i++) {
    MmioWrite32 (GP_TLMM_BASE + i * GP_TLMM_STRIDE, V);
  }
  /* gpio47: gpio function input pull-up */
  V = MmioRead32 (GP_TLMM_BASE + GP_SPI_PIN_IRQ * GP_TLMM_STRIDE);
  V &= ~GP_TLMM_CTL_MUX_MASK;
  V &= ~GP_TLMM_CTL_OE;
  V = (V & ~0x3U) | 3U;
  MmioWrite32 (GP_TLMM_BASE + GP_SPI_PIN_IRQ * GP_TLMM_STRIDE, V);
}

STATIC VOID
GpSpiClocks (
  VOID
  )
{
  UINTN Rcg = GP_SPI_GCC_RCG;
  UINT32 Cmd, Vote;
  MmioWrite32 (Rcg + 0x08, 384U);
  MmioWrite32 (Rcg + 0x0C, (~(15625U - 384U)) & 0xFFFFU);
  MmioWrite32 (Rcg + 0x10, (~15625U) & 0xFFFFU);
  Cmd = MmioRead32 (Rcg);
  MmioWrite32 (Rcg, Cmd | BIT1);
  (VOID)GpWaitBits (Rcg, BIT31, 0, 5000);
  MmioWrite32 (Rcg + 0x04, (6U << 8) | (2U << 12) | 1U);
  Cmd = MmioRead32 (Rcg);
  MmioWrite32 (Rcg, Cmd | BIT0);
  (VOID)GpWaitBits (Rcg, BIT0, 0, 5000);
  Cmd = MmioRead32 (Rcg);
  MmioWrite32 (Rcg, Cmd & ~BIT1);
  Vote = MmioRead32 (GP_SPI_GCC_VOTE);
  Vote |= GP_SPI_GCC_MASK;
  MmioWrite32 (GP_SPI_GCC_VOTE, Vote);
  gBS->Stall (100);
}

STATIC BOOLEAN
GpSpiInit (
  VOID
  )
{
  UINTN Base = GP_SPI_BASE;
  UINT32 Ver, Val, Depth, Width;
  if (((MmioRead32 (Base + GP_REG_GENI_FW_REVISION) >> 8) & 0xFFU) != 1U) {
    return FALSE;
  }
  MmioWrite32 (Base + GP_REG_GENI_M_CMD_CTRL, BIT1 | BIT2);
  MmioWrite32 (Base + GP_REG_GENI_S_CMD_CTRL, BIT1 | BIT2);
  gBS->Stall (100);
  MmioWrite32 (Base + GP_REG_GENI_GSI_EVENT_EN, 0);
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_REG_GENI_IRQ_EN, 0);
  Val = MmioRead32 (Base + GP_REG_GENI_CGC_CTRL) | 0x7FU;
  MmioWrite32 (Base + GP_REG_GENI_CGC_CTRL, Val);
  Val = MmioRead32 (Base + GP_REG_GENI_DMA_GENERAL_CFG) | 0x0FU;
  MmioWrite32 (Base + GP_REG_GENI_DMA_GENERAL_CFG, Val);
  MmioWrite32 (Base + GP_REG_GENI_OUTPUT_CTRL, 0x7FU);
  MmioWrite32 (Base + GP_REG_GENI_FORCE_DEFAULT, BIT0);
  Val = MmioRead32 (Base + GP_REG_GENI_DMA_MODE_EN) & ~BIT0;
  MmioWrite32 (Base + GP_REG_GENI_DMA_MODE_EN, Val);
  MmioWrite32 (Base + GP_REG_GENI_GSI_EVENT_EN, 0);
  Val = MmioRead32 (Base + GP_REG_GENI_HW_PARAM_0);
  Depth = (Val >> 16) & 0xFFU; if (Depth < 4) Depth = 16;
  Width = (Val >> 24) & 0x3FU; if (Width < 16) Width = 32;
  /* packing for 16-bit msb-first, two words per 32-bit FIFO word */
  MmioWrite32 (Base + GP_REG_GENI_TX_PACK_CFG0, 0x0003F9FEU);
  MmioWrite32 (Base + GP_REG_GENI_TX_PACK_CFG1, 0x000BFFFEU);
  MmioWrite32 (Base + GP_REG_GENI_RX_PACK_CFG0, 0x0003F9FEU);
  MmioWrite32 (Base + GP_REG_GENI_RX_PACK_CFG1, 0x000BFFFEU);
  MmioWrite32 (Base + GP_REG_GENI_BYTE_GRAN, 16U / 16U);
  MmioWrite32 (Base + GP_REG_GENI_RX_WATERMARK, Depth - 3U);
  MmioWrite32 (Base + GP_REG_GENI_RX_RFR_WATERMARK, Depth - 2U);
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_EN, 0);
  MmioWrite32 (Base + GP_REG_GENI_S_IRQ_EN, 0);
  MmioWrite32 (Base + GP_REG_GENI_SER_M_CLK_CFG, 0x21U);
  MmioWrite32 (Base + GP_REG_GENI_CLK_SEL, 0);
  MmioWrite32 (Base + GP_SPI_WORD_LEN, 12U); /* 16 bits - 4 */
  MmioWrite32 (Base + GP_SPI_CPHA, 1U);
  MmioWrite32 (Base + GP_SPI_CPOL, BIT2);
  MmioWrite32 (Base + GP_SPI_LOOPBACK, 0);
  MmioWrite32 (Base + GP_SPI_DEMUX_SEL, 0);
  MmioWrite32 (Base + GP_SPI_DEMUX_INV, 0);
  Val = MmioRead32 (Base + GP_SPI_TRANS_CFG) & ~BIT1;
  MmioWrite32 (Base + GP_SPI_TRANS_CFG, Val);
  MmioWrite32 (Base + GP_SPI_SLAVE_EN, 0);
  (VOID)GpWaitBits (Base + GP_REG_GENI_STATUS, 0xFFFFFFFFU, 0, 2000);
  return TRUE;
}

STATIC BOOLEAN
GpSpiWord (
  IN  UINT16  Tx,
  OUT UINT16 *Rx
  )
{
  UINTN Base = GP_SPI_BASE;
  UINT32 Word = Tx;
  if (!GpWaitBits (Base + GP_REG_GENI_STATUS, 1U, 0, 20000) ||
      !GpWaitBits (Base + GP_REG_GENI_TX_FIFO_STATUS, 0xFFFFFFFFU, 0, 20000)) {
    MmioWrite32 (Base + GP_REG_GENI_M_CMD_CTRL, BIT1 | BIT2);
    gBS->Stall (50);
  }
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  MmioWrite32 (Base + GP_SPI_TX_LEN, 1U);
  MmioWrite32 (Base + GP_SPI_RX_LEN, 1U);
  MmioWrite32 (Base + GP_REG_GENI_M_CMD0, (7U << 27));
  MmioWrite32 (Base + GP_REG_GENI_TX_FIFO, Word);
  if (!GpWaitBits (Base + GP_REG_GENI_M_IRQ_STATUS, BIT0, BIT0, 30000)) {
    MmioWrite32 (Base + GP_REG_GENI_M_CMD_CTRL, BIT1);
    MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    return FALSE;
  }
  if (Rx != NULL) {
    *Rx = (UINT16)(MmioRead32 (Base + GP_REG_GENI_RX_FIFO) & 0xFFFFU);
  }
  MmioWrite32 (Base + GP_REG_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
  gBS->Stall (20);
  return TRUE;
}

STATIC CONST UINT16 mGpSpiAddrs[9] = {
  0x8083, 0x8084, 0x8085, 0x8086, 0x8087, 0x8088, 0x8080, 0x8081, 0x8082
};

STATIC BOOLEAN
GpSpiPoll (
  VOID
  )
{
  UINT16 Regs[9];
  UINTN i;
  if (!mGpSpiReady) return FALSE;
  for (i = 0; i <= 9; i++) {
    UINT16 Rx;
    if (!GpSpiWord ((i < 9) ? mGpSpiAddrs[i] : 0, &Rx)) return FALSE;
    if (i > 0) Regs[i - 1] = Rx;
  }
  (VOID)GpSpiWord (0x7f01, NULL);
  if (Regs[6] != 0x4159 || Regs[7] != 0x414E || Regs[8] != 0x454F) return FALSE;
  {
    UINT16 Key = Regs[0];
    UINT16 Mapped = 0;
    if (Key & BIT4) Mapped |= BIT0; /* up */
    if (Key & BIT5) Mapped |= BIT1; /* down */
    if (Key & BIT6) Mapped |= BIT2; /* left */
    if (Key & BIT7) Mapped |= BIT3; /* right */
    if (Key & BIT1) Mapped |= BIT6; /* xbox B = east */
    if (Key & BIT0) Mapped |= BIT7; /* xbox A = south */
    mGpKeys = Mapped;
    mGpTrigL = (UINT16)(Regs[5] & 0xFF);
    mGpTrigR = (UINT16)(Regs[5] >> 8);
    mGpAxes[0] = (INT16)Regs[1];
    mGpAxes[1] = (INT16)~Regs[2];
    mGpAxes[2] = (INT16)Regs[3];
    mGpAxes[3] = (INT16)~Regs[4];
    mGpFramesOk++;
  }
  return TRUE;
}

STATIC VOID
GpInitSpiMcu (
  IN UINT32 ChipId
  )
{
  UINT16 Regs[3];
  UINTN i;
  mGpChipId = ChipId;
  mGpFamily = GP_FAM_SPIMCU;
  mGpNintendo = 0;
  AsciiStrCpyS (mGpModel, sizeof (mGpModel), "KONKR Pocket FIT Elite");

  GpSpiOutputLevel (GP_SPI_PIN_EN, FALSE);
  GpSpiOutputLevel (GP_SPI_PIN_POWER, FALSE);
  gBS->Stall (100 * 1000);
  GpSpiOutputLevel (GP_SPI_PIN_POWER, TRUE);
  gBS->Stall (3000);
  GpSpiOutputLevel (GP_SPI_PIN_EN, TRUE);
  gBS->Stall (50 * 1000);
  GpSpiInitPins ();
  gBS->Stall (600 * 1000);
  GpSpiClocks ();
  if (!GpSpiInit ()) {
    mGpStage = 7;
    return;
  }
  /* stock: optional header read, then 0x7000, 0x7f01 */
  for (i = 0; i <= 3; i++) {
    UINT16 Rx;
    (VOID)GpSpiWord ((i < 3) ? (UINT16)(0x8080 + i) : 0, &Rx);
    if (i > 0 && i <= 3) Regs[i - 1] = Rx;
  }
  (VOID)GpSpiWord (0x7000, NULL);
  (VOID)GpSpiWord (0x7f01, NULL);
  mGpSpiReady = TRUE;
  mGpReady = TRUE;
  mGpUseGeni = FALSE;
  mGpStage = GP_STAGE_SPI_READY;
  mGpKeys = 0; mGpPrevKeys = 0; mGpPendingEdges = 0;
  mGpTrigL = 0; mGpTrigR = 0; ZeroMem (mGpAxes, sizeof (mGpAxes));
}

STATIC VOID
GpUsbHidPoll (
  VOID
  )
{
  UINT8  Rep[64];
  UINTN  Len = 16;
  UINT16 Keys = 0;
  UINT16 Btn;
  UINT8  Hat;

  ZeroMem (Rep, sizeof (Rep));
  if (!ArmdeckPcieUsbPollReport (Rep, &Len, 20) || (Len < 14)) {
    return;
  }
  mGpFramesOk++;
  mGpRxTotal += (UINT32)Len;
  mGpLastLen = (UINT32)Len;
  mGpLastCmd = 0x02;
  mGpLastSeq++;
  if (Len > sizeof (mGpRaw)) Len = sizeof (mGpRaw);
  CopyMem (mGpRaw, Rep, Len);
  mGpRawLen = Len;

  /*
   * Linux 的 armdeck-device-quirks 会把 Pocket MCU 切到 Xbox 360 模式，
   * 枚举为 045e:028e，报告是标准 xpad (Xbox 360 wired) 布局；不能按
   * AYANEO 原生 16 字节报告解析，否则 D-pad/A/B 全部错位。
   * Linux armdeck-device-quirks switches Pocket MCU to Xbox 360 mode,
   * enumerating as 045e:028e with the standard xpad report layout.
   */
  if ((mGpUsbVid == 0x045EU) && (mGpUsbPid == 0x028EU)) {
    UINT8 Dpad;

    if (Rep[0] != 0x00) {
      return;
    }
    Dpad = (UINT8)(Rep[2] & 0x0F);
    if (Dpad & BIT0) Keys |= BIT0;  /* up */
    if (Dpad & BIT1) Keys |= BIT1;  /* down */
    if (Dpad & BIT2) Keys |= BIT2;  /* left */
    if (Dpad & BIT3) Keys |= BIT3;  /* right */
    /* data[3]: bit4=A (south, physical down), bit5=B (east, physical right) */
    if (Rep[3] & BIT4) Keys |= BIT7;
    if (Rep[3] & BIT5) Keys |= BIT6;
    mGpKeys = Keys;

    mGpTrigL = Rep[4];
    mGpTrigR = Rep[5];
    mGpAxes[0] = (INT16)(Rep[6] | ((UINT16)Rep[7] << 8));
    mGpAxes[1] = (INT16)(~((INT16)(Rep[8] | ((UINT16)Rep[9] << 8))));
    mGpAxes[2] = (INT16)(Rep[10] | ((UINT16)Rep[11] << 8));
    mGpAxes[3] = (INT16)(~((INT16)(Rep[12] | ((UINT16)Rep[13] << 8))));
    return;
  }

  Hat = (UINT8)(Rep[8] & 0x0F);
  switch (Hat) {
    case 1: Keys |= BIT0; break;                 /* up */
    case 2: Keys |= BIT0 | BIT3; break;          /* up-right */
    case 3: Keys |= BIT3; break;                 /* right */
    case 4: Keys |= BIT1 | BIT3; break;          /* down-right */
    case 5: Keys |= BIT1; break;                 /* down */
    case 6: Keys |= BIT1 | BIT2; break;          /* down-left */
    case 7: Keys |= BIT2; break;                 /* left */
    case 8: Keys |= BIT0 | BIT2; break;          /* up-left */
    default: break;
  }
  Btn = (UINT16)((Rep[8] >> 4) & 0x0F);
  Btn |= (UINT16)((UINT16)Rep[9] << 4);
  Btn |= (UINT16)(((UINT16)Rep[10] & 0x07) << 12);
  /* HID button 1 = physical down (A), button 2 = physical right (B). */
  if (Btn & BIT0) Keys |= BIT7;
  if (Btn & BIT1) Keys |= BIT6;
  mGpKeys = Keys;

  mGpTrigL = Rep[12];
  mGpTrigR = Rep[13];
  mGpAxes[0] = (INT16)(Rep[0] | ((UINT16)Rep[1] << 8));
  mGpAxes[1] = (INT16)(Rep[2] | ((UINT16)Rep[3] << 8));
  mGpAxes[2] = (INT16)(Rep[4] | ((UINT16)Rep[5] << 8));
  mGpAxes[3] = (INT16)(Rep[6] | ((UINT16)Rep[7] << 8));
}

STATIC BOOLEAN
GpUsbHidModelAllowed (
  IN UINT32       ChipId,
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
  if ((ChipId == GP_CHIP_SM8550) || (ChipId == GP_CHIP_SM8550B)) {
    for (i = 0; i < ARRAY_SIZE (m8550UsbModels); i++) {
      if (AsciiStrCmp (Model, m8550UsbModels[i]) == 0) return TRUE;
    }
  } else if (ChipId == GP_CHIP_SM8650) {
    for (i = 0; i < ARRAY_SIZE (m8650UsbModels); i++) {
      if (AsciiStrCmp (Model, m8650UsbModels[i]) == 0) return TRUE;
    }
  }
  return FALSE;
}

STATIC VOID
GpInitUsbHid (
  IN UINT32 ChipId
  )
{
  ARMDECK_USB_INFO U;

  mGpChipId = ChipId;
  mGpFamily = GP_FAM_USBHID;
  mGpNintendo = 0;
  mGpUseGeni = FALSE;
  mGpReady = FALSE;
  mGpStage = GP_STAGE_USB_HID;

  /* Strict chip+model gate: only known AYANEO USB HID models may touch
   * PCIe1/Renesas/xHCI on their matching SoC family. */
  if (!GpUsbHidModelAllowed (ChipId, mGpModel)) {
    return;
  }
  if (!ArmdeckPcieInit ()) {
    mGpStage = GP_STAGE_USB_PCIE_FAIL;
    return;
  }
  if (!ArmdeckPcieUsbStart ()) {
    mGpStage = GP_STAGE_USB_START_FAIL;
    return;
  }
  ArmdeckPcieUsbGetInfo (&U);
  mGpUsbVid = U.AyaneoVid;
  mGpUsbPid = U.AyaneoPid;
  if ((U.AyaneoVid == 0) || (U.IntEp == 0)) {
    mGpStage = GP_STAGE_USB_NO_DEV;
    return;
  }
  mGpReady = TRUE;
  mGpStage = GP_STAGE_USB_READY;
  mGpKeys = 0;
  mGpPrevKeys = 0;
  mGpPendingEdges = 0;
  mGpRxTotal = 0;
  mGpRawLen = 0;
  mGpFramesOk = 0;
  mGpFramesBad = 0;
  mGpLastSeq = 0;
  mGpLastCmd = 0;
  mGpLastLen = 0;
  mGpTrigL = 0;
  mGpTrigR = 0;
  ZeroMem (mGpAxes, sizeof (mGpAxes));
}

STATIC VOID
GpInit8650 (
  IN UINT32  ChipId
  )
{
  CHAR8  Model[64];
  UINTN  i;
  STATIC CONST CHAR8 *m8650UsbModels[] = {
    "AYANEO Pocket S2 (Pro)", "KONKR Pocket FIT"
  };

  mGpChipId = ChipId;
  mGpModel[0] = '\0';
  ArmdeckModelGetSelectedNv (Model, sizeof (Model));
  if (Model[0] == '\0') {
    (VOID)ArmdeckModelDetectInternal (Model, sizeof (Model));
  }
  for (i = 0; i < ARRAY_SIZE (m8650UsbModels); i++) {
    if (AsciiStrCmp (Model, m8650UsbModels[i]) == 0) {
      AsciiStrCpyS (mGpModel, sizeof (mGpModel), Model);
      GpInitUsbHid (ChipId);
      return;
    }
  }
  mGpStage = GP_STAGE_NEED_MODEL;
}

STATIC VOID
GpInit8550 (
  IN UINT32  ChipId
  )
{
  CHAR8  Model[64];
  UINTN  i;
  CONST GP8550_MODEL *Ent = NULL;
  CONST UINT8 VersionReq[1] = { 0x02 };
  CONST UINT8 Params[10] = { 0x05, 0x01, 0x00, 0x00, 0x00, 0x28,
                             0x00, 0x00, 0x00, 0x07 };
  UINTN  Ctl;
  UINT32 V;

  mGpChipId = ChipId;
  mGpModel[0] = '\0';
  ArmdeckModelGetSelectedNv (Model, sizeof (Model));
  if (Model[0] == '\0') {
    (VOID)ArmdeckModelDetectInternal (Model, sizeof (Model));
  }
  for (i = 0; i < ARRAY_SIZE (mGp8550Models); i++) {
    if (AsciiStrCmp (Model, mGp8550Models[i].Model) == 0) {
      Ent = &mGp8550Models[i];
      break;
    }
  }
  if (Ent == NULL) {
    mGpStage = GP_STAGE_NEED_MODEL;
    return;
  }
  AsciiStrCpyS (mGpModel, sizeof (mGpModel), Ent->Model);
  if (Ent->IsUsb) {
    GpInitUsbHid (ChipId);
    return;
  }
  /* 机型已从机型表精确匹配且 SoC 为 SM8550：只走该机型对应的 rsinput 路径。 */
  mGpFamily = GP_FAM_RSINPUT;
  mGpNintendo = Ent->Nintendo;

  GpSetOutputHigh (GP8550_PIN_MCU_EN);
  gBS->Stall (100 * 1000);
  V = (GP8550_UART_FUNC << 2) | (2U << 6) | 3U;
  Ctl = GP_TLMM_BASE + GP8550_PIN_UART_TX * GP_TLMM_STRIDE;
  MmioWrite32 (Ctl, V);
  Ctl = GP_TLMM_BASE + GP8550_PIN_UART_RX * GP_TLMM_STRIDE;
  MmioWrite32 (Ctl, V);
  mGpCtl85 = MmioRead32 (GP_TLMM_BASE + GP8550_PIN_MCU_EN * GP_TLMM_STRIDE);
  mGpCtl30 = MmioRead32 (GP_TLMM_BASE + GP8550_PIN_UART_TX * GP_TLMM_STRIDE);
  mGpCtl31 = MmioRead32 (GP_TLMM_BASE + GP8550_PIN_UART_RX * GP_TLMM_STRIDE);
  GpGeniClocksAt (GP8550_GCC_RCG);
  mGpFwProto = (MmioRead32 (GP_UART15_BASE + GP_REG_GENI_FW_REVISION) >> 8) & 0xFFU;
  if (!GpGeniInit ()) {
    mGpStage = (mGpFwProto != 2U) ? 6 : 7;
    return;
  }
  mGpUseGeni = TRUE;
  mGpReady = TRUE;
  mGpStage = 10;

  mGpSeq = 0;
  mGpRxLen = 0;
  mGpKeys = 0;
  mGpPrevKeys = 0;
  mGpPendingEdges = 0;
  mGpRxTotal = 0;
  mGpRawLen = 0;
  mGpTxFrames = 0;
  mGpFramesOk = 0;
  mGpFramesBad = 0;
  mGpLastSeq = 0;
  mGpLastCmd = 0;
  mGpLastLen = 0;
  mGpMcuVer[0] = '\0';
  mGpTrigL = 0;
  mGpTrigR = 0;
  ZeroMem (mGpAxes, sizeof (mGpAxes));
  (VOID)GpSendCommand (0x01, VersionReq, sizeof (VersionReq));
  gBS->Stall (100 * 1000);
  (VOID)GpSendCommand (0x01, Params, sizeof (Params));
}

STATIC VOID
GpInit (
  VOID
  )
{
  UINT32 ChipId = ArmdeckBoardChipId ();
  CONST UINT8 VersionReq[1] = { 0x02 };
  CONST UINT8 Params[10] = { 0x05, 0x01, 0x00, 0x00, 0x00, 0x28,
                             0x00, 0x00, 0x00, 0x07 };

  if (mGpTried) {
    return;
  }
  mGpTried = TRUE;
  mGpReady = FALSE;
  mGpUseGeni = FALSE;
  mGpFamily = GP_FAM_RSINPUT;
  mGpUsbVid = 0;
  mGpUsbPid = 0;
  mGpNintendo = 1;
  AsciiStrCpyS (mGpModel, sizeof (mGpModel), "AYN Odin 3");
  mGpChipId = ChipId;

  if ((ChipId == GP_CHIP_SM8550) || (ChipId == GP_CHIP_SM8550B)) {
    GpInit8550 (ChipId);
    return;
  }
  if (ChipId == GP_CHIP_SM8650) {
    GpInit8650 (ChipId);
    return;
  }
  if ((ChipId != GP_CHIP_SM8750) && (ChipId != GP_CHIP_SM8750B)) {
    mGpStage = 1;
    return;
  }

  /* 安全门：SM8750 只允许明确确认的 Odin3 / Odin3 Portal 使用这套引脚，
   * 其它 SM8750 机型（如 SPI MCU 的 KONKR）绝不能碰 GPIO83/85/30/31。 */
  {
    CHAR8 Det[64];
    ArmdeckModelGetSelectedNv (Det, sizeof (Det));
    if (Det[0] == '\0') {
      (VOID)ArmdeckModelDetectInternal (Det, sizeof (Det));
    }
    if (AsciiStrCmp (Det, "AYN Odin 3") == 0) {
      mGpNintendo = 1;
    } else if (AsciiStrCmp (Det, "AYN Odin 3 Portal") == 0) {
      mGpNintendo = 0;
    } else if (AsciiStrCmp (Det, "KONKR Pocket FIT Elite") == 0) {
      GpInitSpiMcu (ChipId);
      return;
    } else {
      mGpStage = GP_STAGE_NEED_MODEL;
      return;
    }
    AsciiStrCpyS (mGpModel, sizeof (mGpModel), Det);
  }

  GpSetOutputHigh (GP_PIN_MCU_PWR);
  gBS->Stall (100 * 1000);
  GpSetOutputHigh (GP_PIN_MCU_EN);
  gBS->Stall (100 * 1000);
  GpSetUartPins ();
  mGpCtl85 = MmioRead32 (GP_TLMM_BASE + GP_PIN_MCU_EN * GP_TLMM_STRIDE);
  mGpCtl30 = MmioRead32 (GP_TLMM_BASE + GP_PIN_UART_TX * GP_TLMM_STRIDE);
  mGpCtl31 = MmioRead32 (GP_TLMM_BASE + GP_PIN_UART_RX * GP_TLMM_STRIDE);
  GpGeniClocks ();

  mGpFwProto = (MmioRead32 (GP_UART15_BASE + GP_REG_GENI_FW_REVISION) >> 8) & 0xFFU;

  if (GpGeniInit ()) {
    mGpUseGeni = TRUE;
    mGpReady = TRUE;
    mGpStage = 10;
  } else if (mGpFwProto != 2U) {
    mGpStage = 6;
    if (GpHsInit ()) {
      mGpReady = TRUE;
      mGpStage = 5;
    }
  } else {
    mGpStage = 7;
    if (GpHsInit ()) {
      mGpReady = TRUE;
      mGpStage = 5;
    }
  }

  if (!mGpReady) {
    return;
  }

  mGpSeq = 0;
  mGpRxLen = 0;
  mGpKeys = 0;
  mGpPrevKeys = 0;
  mGpPendingEdges = 0;
  mGpRxTotal = 0;
  mGpRawLen = 0;
  mGpTxFrames = 0;
  mGpFramesOk = 0;
  mGpFramesBad = 0;
  mGpLastSeq = 0;
  mGpLastCmd = 0;
  mGpLastLen = 0;
  mGpMcuVer[0] = '\0';
  mGpTrigL = 0;
  mGpTrigR = 0;
  ZeroMem (mGpAxes, sizeof (mGpAxes));
  (VOID)GpSendCommand (0x01, VersionReq, sizeof (VersionReq));
  gBS->Stall (100 * 1000);
  (VOID)GpSendCommand (0x01, Params, sizeof (Params));
  DEBUG ((EFI_D_INFO, "ArmdeckGamepad: Odin3 rsinput initialized (geni=%u)\n",
          mGpUseGeni ? 1U : 0U));
}

STATIC VOID
GpProcessRx (
  VOID
  )
{
  UINTN Pos = 0;

  while ((mGpRxLen >= 9) && (Pos + 9 <= mGpRxLen)) {
    UINTN PayloadLen;
    UINTN FrameLen;
    UINT8 Cmd;

    if ((mGpRx[Pos] != 0xA5) || (mGpRx[Pos + 1] != 0xD3) ||
        (mGpRx[Pos + 2] != 0x5A) || (mGpRx[Pos + 3] != 0x3D)) {
      Pos++;
      continue;
    }
    PayloadLen = (UINTN)mGpRx[Pos + 6] | ((UINTN)mGpRx[Pos + 7] << 8);
    FrameLen = 9 + PayloadLen;
    if ((FrameLen > sizeof (mGpRx)) || (Pos + FrameLen > mGpRxLen)) {
      break;
    }
    if (GpChecksum (mGpRx + Pos, FrameLen) != mGpRx[Pos + FrameLen - 1]) {
      mGpFramesBad++;
      Pos++;
      continue;
    }
    Cmd = mGpRx[Pos + 5];
    mGpFramesOk++;
    mGpLastSeq = mGpRx[Pos + 4];
    mGpLastCmd = Cmd;
    mGpLastLen = (UINT32)PayloadLen;
    if (Cmd == 0x01) {
      /* CMD_COMMOD: payload[0]==0x02 version response, rest is ASCII. */
      if ((PayloadLen >= 2) && (mGpRx[Pos + 8] == 0x02)) {
        UINTN i;
        UINTN n = 0;
        for (i = 1; (i < PayloadLen) && (n < sizeof (mGpMcuVer) - 1); i++) {
          UINT8 Ch = mGpRx[Pos + 8 + i];
          if ((Ch < 0x20) || (Ch > 0x7E)) {
            break;
          }
          mGpMcuVer[n++] = (CHAR8)Ch;
        }
        mGpMcuVer[n] = '\0';
      }
    } else if ((Cmd == 0x02) && (PayloadLen >= 6)) {
      CONST UINT8 *D = mGpRx + Pos + 8;
      mGpKeys = (UINT16)(D[0] | ((UINT16)D[1] << 8));
      if (PayloadLen >= 14) {
        mGpTrigL = (UINT16)(D[2] | ((UINT16)D[3] << 8));
        mGpTrigR = (UINT16)(D[4] | ((UINT16)D[5] << 8));
        mGpAxes[0] = (INT16)(-(INT16)(D[6] | ((UINT16)D[7] << 8)));
        mGpAxes[1] = (INT16)(-(INT16)(D[8] | ((UINT16)D[9] << 8)));
        mGpAxes[2] = (INT16)(-(INT16)(D[10] | ((UINT16)D[11] << 8)));
        mGpAxes[3] = (INT16)(-(INT16)(D[12] | ((UINT16)D[13] << 8)));
      }
    }
    Pos += FrameLen;
  }
  if (Pos != 0) {
    if (Pos < mGpRxLen) {
      CopyMem (mGpRx, mGpRx + Pos, mGpRxLen - Pos);
      mGpRxLen -= Pos;
    } else {
      mGpRxLen = 0;
    }
  }
  if (mGpRxLen > (sizeof (mGpRx) - 64)) {
    mGpRxLen = 0;
  }
}

VOID
ArmdeckGamepadReload (
  VOID
  )
{
  mGpTried = FALSE;
  mGpReady = FALSE;
  mGpUseGeni = FALSE;
}

VOID
ArmdeckGamepadInit (
  VOID
  )
{
  if (mGpBusy) {
    return;
  }
  mGpBusy = TRUE;
  if (!mGpTried) {
    GpInit ();
  }
  mGpBusy = FALSE;
}

VOID
ArmdeckGamepadService (
  VOID
  )
{
  UINT16 NewKeys;
  UINTN  Guard = 0;

  if (mGpBusy) {
    return;
  }
  mGpBusy = TRUE;
  if (!mGpTried) {
    GpInit ();
  }
  if (!mGpReady) {
    mGpBusy = FALSE;
    return;
  }

  if (mGpFamily == GP_FAM_USBHID) {
    GpUsbHidPoll ();
  } else if (mGpFamily == GP_FAM_SPIMCU) {
    GpSpiPoll ();
  } else if (mGpUseGeni) {
    GpGeniRxDrain ();
    GpProcessRx ();
  } else {
    while ((Guard++ < 64) && (mGpHs != NULL) && (mGpHs->poll != NULL) &&
           mGpHs->poll ()) {
      UINT8 Tmp[32];
      UINTN Got;

      if (mGpHs->read == NULL) {
        break;
      }
      Got = mGpHs->read (Tmp, sizeof (Tmp));
      if (Got == 0) {
        break;
      }
      if (Got > sizeof (mGpRx) - mGpRxLen) {
        mGpRxLen = 0;
      }
      CopyMem (mGpRx + mGpRxLen, Tmp, Got);
      mGpRxLen += Got;
      mGpRxTotal += (UINT32)Got;
      GpProcessRx ();
    }
  }

  NewKeys = mGpKeys;
  {
    UINT16 Edges = (UINT16)(NewKeys & (UINT16)~mGpPrevKeys);
    if (Edges & BIT0) mGpPendingEdges |= ARMDECK_GP_UP;
    if (Edges & BIT1) mGpPendingEdges |= ARMDECK_GP_DOWN;
    if (Edges & BIT2) mGpPendingEdges |= ARMDECK_GP_LEFT;
    if (Edges & BIT3) mGpPendingEdges |= ARMDECK_GP_RIGHT;
    /* Physical bit6=right, bit7=down; menu A/B follows the layout. */
    if (Edges & BIT6) mGpPendingEdges |= mGpNintendo ? ARMDECK_GP_A : ARMDECK_GP_B;
    if (Edges & BIT7) mGpPendingEdges |= mGpNintendo ? ARMDECK_GP_B : ARMDECK_GP_A;
  }
  mGpPrevKeys = NewKeys;
  mGpBusy = FALSE;
}

UINT32
ArmdeckGamepadPoll (
  VOID
  )
{
  UINT32 Pressed = mGpPendingEdges;

  /* 只消费应用上下文 Service() 锁存的边沿；菜单定时器(TPL_CALLBACK)里
   * 不做变量读取/硬件初始化。 */
  mGpPendingEdges = 0;
  return Pressed;
}

UINT16
ArmdeckGamepadKeyState (
  VOID
  )
{
  return mGpKeys;
}

VOID
ArmdeckGamepadResetRaw (
  VOID
  )
{
  mGpRawLen = 0;
}

VOID
ArmdeckGamepadDebugString (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  )
{
  if ((Out == NULL) || (Size == 0)) {
    return;
  }
  AsciiSPrint (Out, Size, "GP c%x s%u fw%u rx%u k%x tx%x",
               mGpChipId, mGpStage, mGpFwProto, mGpRxTotal, (UINT32)mGpKeys,
               mGpTxStatus);
}

VOID
ArmdeckGamepadDebugDetail (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  )
{
  if ((Out == NULL) || (Size == 0)) {
    return;
  }
  AsciiSPrint (Out, Size, "c85=%x ms=%x ss=%x",
               mGpCtl85, mGpLastMStatus, mGpLastSStatus);
}

STATIC VOID
GpDiagLine (
  IN OUT CHAR8  *Out,
  IN     UINTN   Size,
  IN     CHAR8  *Line
  )
{
  AsciiStrnCatS (Out, Size, Line, AsciiStrLen (Line));
  AsciiStrnCatS (Out, Size, "\n", 1);
}

VOID
ArmdeckGamepadDiag (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  )
{
  CHAR8  Line[80];
  CHAR8  HexLine[60];
  UINTN  i;
  UINTN  j;
  UINTN  Pos;
  UINT32 C83;
  UINT32 I83;
  UINT32 C85;
  UINT32 I85;
  UINT32 C30;
  UINT32 I30;
  UINT32 C31;
  UINT32 I31;
  UINT32 GSt;
  UINT32 GTx;
  UINT32 GRx;
  UINT32 GM;
  UINT32 GS;
  UINT32 FwRev;
  UINT32 QupHw;
  UINT32 Hw0;
  UINT32 Hw1;
  UINT32 TxCfg;
  UINT32 RxCfg;
  UINT32 TxStop;
  UINT32 ClkCmd;
  UINT32 ClkCfg;
  UINT32 ClkM;
  UINT32 ClkN;
  UINT32 ClkD;
  UINT32 SerM;
  UINT32 SerS;
  UINT32 ClkSel;
  UINT32 Vote;
  CONST CHAR8 Hex[] = "0123456789abcdef";

  UINTN UartBase = GP_UART15_BASE;
  UINTN QupBase = GP_QUPV3_2_BASE;
  UINTN RcgBase = GP_GCC_S7_SRC_CMD;
  UINT32 VoteReg = GP_GCC_QUPV3_VOTE;

  if ((Out == NULL) || (Size == 0)) {
    return;
  }
  Out[0] = '\0';

  AsciiSPrint (Line, sizeof (Line), "GP chip=%x stage=%u fw=%u geni=%u",
               mGpChipId, mGpStage, mGpFwProto, mGpUseGeni ? 1U : 0U);
  GpDiagLine (Out, Size, Line);
  AsciiSPrint (Line, sizeof (Line), "model=%a fam=%u layout=%u",
               mGpModel[0] ? mGpModel : "(none)", (UINT32)mGpFamily,
               (UINT32)mGpNintendo);
  GpDiagLine (Out, Size, Line);
  (void)UartBase; (void)QupBase; (void)RcgBase; (void)VoteReg;

  AsciiSPrint (Line, sizeof (Line), "TX frames=%u RX bytes=%u", mGpTxFrames, mGpRxTotal);
  GpDiagLine (Out, Size, Line);
  AsciiSPrint (Line, sizeof (Line), "Frames ok=%u bad=%u", mGpFramesOk, mGpFramesBad);
  GpDiagLine (Out, Size, Line);
  AsciiSPrint (Line, sizeof (Line), "KEYS=%04x PENDING=%08x",
               (UINT32)mGpKeys, mGpPendingEdges);
  GpDiagLine (Out, Size, Line);
  AsciiSPrint (Line, sizeof (Line), "TRIG L=%u R=%u", mGpTrigL, mGpTrigR);
  GpDiagLine (Out, Size, Line);
  AsciiSPrint (Line, sizeof (Line), "AX L=%d,%d R=%d,%d",
               (INT32)mGpAxes[0], (INT32)mGpAxes[1],
               (INT32)mGpAxes[2], (INT32)mGpAxes[3]);
  GpDiagLine (Out, Size, Line);
  AsciiSPrint (Line, sizeof (Line), "LAST seq=%u cmd=%x len=%u",
               mGpLastSeq, (UINT32)mGpLastCmd, mGpLastLen);
  GpDiagLine (Out, Size, Line);

  if (mGpMcuVer[0] != '\0') {
    AsciiSPrint (Line, sizeof (Line), "MCU %a", mGpMcuVer);
    GpDiagLine (Out, Size, Line);
  }

  if (mGpFamily == GP_FAM_USBHID) {
    ARMDECK_USB_INFO U;

    ArmdeckPcieUsbGetInfo (&U);
    AsciiSPrint (Line, sizeof (Line), "USB vid=%x pid=%x int=%u ep=%x",
                 U.AyaneoVid, U.AyaneoPid, U.Interface, U.IntEp);
    GpDiagLine (Out, Size, Line);
    AsciiSPrint (Line, sizeof (Line), "USB max=%u dev=%u st=%u bus=%x",
                 U.IntMax, U.Devices, U.Started, U.BusStatus);
    GpDiagLine (Out, Size, Line);
  } else {
    C83 = MmioRead32 (GP_TLMM_BASE + 83U * GP_TLMM_STRIDE);
    I83 = MmioRead32 (GP_TLMM_BASE + 83U * GP_TLMM_STRIDE + GP_TLMM_IO_OFF);
    C85 = MmioRead32 (GP_TLMM_BASE + 85U * GP_TLMM_STRIDE);
    I85 = MmioRead32 (GP_TLMM_BASE + 85U * GP_TLMM_STRIDE + GP_TLMM_IO_OFF);
    C30 = MmioRead32 (GP_TLMM_BASE + 30U * GP_TLMM_STRIDE);
    I30 = MmioRead32 (GP_TLMM_BASE + 30U * GP_TLMM_STRIDE + GP_TLMM_IO_OFF);
    C31 = MmioRead32 (GP_TLMM_BASE + 31U * GP_TLMM_STRIDE);
    I31 = MmioRead32 (GP_TLMM_BASE + 31U * GP_TLMM_STRIDE + GP_TLMM_IO_OFF);
    AsciiSPrint (Line, sizeof (Line), "GPIO83 c=%x i=%x 85 c=%x i=%x",
                 C83, I83, C85, I85);
    GpDiagLine (Out, Size, Line);
    AsciiSPrint (Line, sizeof (Line), "GPIO30 c=%x i=%x 31 c=%x i=%x",
                 C30, I30, C31, I31);
    GpDiagLine (Out, Size, Line);

    GSt = MmioRead32 (UartBase + GP_REG_GENI_STATUS);
    GTx = MmioRead32 (UartBase + GP_REG_GENI_TX_FIFO_STATUS);
    GRx = MmioRead32 (UartBase + GP_REG_GENI_RX_FIFO_STATUS);
    GM  = MmioRead32 (UartBase + GP_REG_GENI_M_IRQ_STATUS);
    GS  = MmioRead32 (UartBase + GP_REG_GENI_S_IRQ_STATUS);
    FwRev = MmioRead32 (UartBase + GP_REG_GENI_FW_REVISION);
    QupHw = MmioRead32 (GP_QUPV3_2_BASE + GP_REG_QUPV3_HW_VER);
    Hw0 = MmioRead32 (UartBase + GP_REG_GENI_HW_PARAM_0);
    Hw1 = MmioRead32 (UartBase + GP_REG_GENI_HW_PARAM_1);
    TxCfg = MmioRead32 (UartBase + GP_REG_UART_TX_TRANS_CFG);
    RxCfg = MmioRead32 (UartBase + GP_REG_UART_RX_TRANS_CFG);
    TxStop = MmioRead32 (UartBase + GP_REG_UART_TX_STOP_BIT_LEN);
    AsciiSPrint (Line, sizeof (Line), "GENI st=%x tx=%x rx=%x", GSt, GTx, GRx);
    GpDiagLine (Out, Size, Line);
    AsciiSPrint (Line, sizeof (Line), "GENI m=%x s=%x", GM, GS);
    GpDiagLine (Out, Size, Line);
    AsciiSPrint (Line, sizeof (Line), "GENI hw=%x fwrev=%x", QupHw, FwRev);
    GpDiagLine (Out, Size, Line);
    AsciiSPrint (Line, sizeof (Line), "GENI fifo0=%x fifo1=%x", Hw0, Hw1);
    GpDiagLine (Out, Size, Line);
    AsciiSPrint (Line, sizeof (Line), "GENI txcfg=%x rxcfg=%x stop=%x",
                 TxCfg, RxCfg, TxStop);
    GpDiagLine (Out, Size, Line);

    ClkCmd = MmioRead32 (RcgBase);
    ClkCfg = MmioRead32 (RcgBase + 4);
    ClkM   = MmioRead32 (RcgBase + 8);
    ClkN   = MmioRead32 (RcgBase + 0xC);
    ClkD   = MmioRead32 (RcgBase + 0x10);
    SerM   = MmioRead32 (UartBase + GP_REG_GENI_SER_M_CLK_CFG);
    SerS   = MmioRead32 (UartBase + GP_REG_GENI_SER_S_CLK_CFG);
    ClkSel = MmioRead32 (UartBase + GP_REG_GENI_CLK_SEL);
    Vote   = MmioRead32 (VoteReg);
    AsciiSPrint (Line, sizeof (Line), "CLK cmd=%x cfg=%x m=%x n=%x d=%x",
                 ClkCmd, ClkCfg, ClkM, ClkN, ClkD);
    GpDiagLine (Out, Size, Line);
    AsciiSPrint (Line, sizeof (Line), "CLK ser=%x/%x sel=%x vote=%x",
                 SerM, SerS, ClkSel, Vote);
    GpDiagLine (Out, Size, Line);
  }

  if (mGpRawLen == 0) {
    AsciiSPrint (Line, sizeof (Line), "RAW none");
    GpDiagLine (Out, Size, Line);
  } else {
    for (i = 0; i < mGpRawLen; i += 16) {
      Pos = 0;
      HexLine[Pos++] = 'R';
      HexLine[Pos++] = 'A';
      HexLine[Pos++] = 'W';
      HexLine[Pos++] = ' ';
      for (j = 0; (j < 16) && ((i + j) < mGpRawLen); j++) {
        HexLine[Pos++] = Hex[(mGpRaw[i + j] >> 4) & 0xF];
        HexLine[Pos++] = Hex[mGpRaw[i + j] & 0xF];
      }
      HexLine[Pos] = '\0';
      GpDiagLine (Out, Size, HexLine);
    }
  }
}

VOID
ArmdeckGamepadSnapshot (
  OUT ARMDECK_GP_SNAPSHOT  *Snap
  )
{
  if (Snap == NULL) {
    return;
  }
  ZeroMem (Snap, sizeof (*Snap));
  Snap->ChipId       = mGpChipId;
  Snap->Family       = mGpFamily;
  Snap->Nintendo     = mGpNintendo;
  Snap->Stage        = mGpStage;
  Snap->FwProto      = mGpFwProto;
  Snap->UseGeni      = mGpUseGeni ? 1U : 0U;
  Snap->Ready        = mGpReady ? 1U : 0U;
  Snap->TxFrames     = mGpTxFrames;
  Snap->RxBytes      = mGpRxTotal;
  Snap->FramesOk     = mGpFramesOk;
  Snap->FramesBad    = mGpFramesBad;
  Snap->Keys         = mGpKeys;
  Snap->PendingEdges = mGpPendingEdges;
  Snap->TrigL        = mGpTrigL;
  Snap->TrigR        = mGpTrigR;
  Snap->Axes[0]      = mGpAxes[0];
  Snap->Axes[1]      = mGpAxes[1];
  Snap->Axes[2]      = mGpAxes[2];
  Snap->Axes[3]      = mGpAxes[3];
  Snap->LastSeq      = mGpLastSeq;
  Snap->LastCmd      = mGpLastCmd;
  Snap->LastLen      = mGpLastLen;
  AsciiStrCpyS (Snap->McuVer, sizeof (Snap->McuVer), mGpMcuVer);
  AsciiStrCpyS (Snap->Model, sizeof (Snap->Model), mGpModel);
}
