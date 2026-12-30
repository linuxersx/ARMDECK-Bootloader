/** @file
  Armdeck ABL gamepad input (Qualcomm handheld MCU / rsinput protocol).

  Only Odin 3 (SM8750) is wired up initially: MCU on UART15, 115200 baud,
  rsinput frame protocol. Polling is non-blocking and fails quietly when the
  controller firmware/HSUART protocol is absent.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __ARMDECK_GAMEPAD_H__
#define __ARMDECK_GAMEPAD_H__

#include <Uefi.h>

#define ARMDECK_GP_UP      BIT0
#define ARMDECK_GP_DOWN    BIT1
#define ARMDECK_GP_LEFT    BIT2
#define ARMDECK_GP_RIGHT   BIT3
#define ARMDECK_GP_A       BIT4
#define ARMDECK_GP_B       BIT5

/**
  Initialize the controller UART/MCU once (idempotent). Safe to call before
  the first menu frame so diagnostics reflect actual hardware state.
**/
VOID
ArmdeckGamepadInit (
  VOID
  );

/**
  Service RX FIFO and latch key edges. Safe to call frequently from the
  application idle loop (20ms) so quick taps are not missed by the 50ms
  menu key timer.
**/
VOID
ArmdeckGamepadService (
  VOID
  );

/**
  Poll controller RX and return newly-pressed menu actions in ARMDECK_GP_*
  bits (edge triggered, accumulated since last call). Returns 0 when no
  controller is available.
**/
UINT32
ArmdeckGamepadPoll (
  VOID
  );

/** 临时诊断：返回手柄初始化状态字符串（主菜单页脚显示）。 */
VOID
ArmdeckGamepadDebugString (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  );

VOID
ArmdeckGamepadDebugDetail (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  );

/** 当前按键位图（不清边沿）。 */
UINT16
ArmdeckGamepadKeyState (
  VOID
  );

/** 清空原始 RX 抓包缓冲（保留统计计数）。 */
VOID
ArmdeckGamepadResetRaw (
  VOID
  );

/** 多行诊断快照，用 '\n' 分隔；每行不超过 60 字符。 */
VOID
ArmdeckGamepadDiag (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  );

typedef struct {
  UINT32 ChipId;
  UINT32 Family;
  UINT32 Nintendo;
  CHAR8  Model[48];
  UINT32 Stage;
  UINT32 FwProto;
  UINT32 UseGeni;
  UINT32 Ready;
  UINT32 TxFrames;
  UINT32 RxBytes;
  UINT32 FramesOk;
  UINT32 FramesBad;
  UINT16 Keys;
  UINT32 PendingEdges;
  UINT16 TrigL;
  UINT16 TrigR;
  INT16  Axes[4];
  UINT32 LastSeq;
  UINT8  LastCmd;
  UINT32 LastLen;
  CHAR8  McuVer[48];
} ARMDECK_GP_SNAPSHOT;

/** 重新解析机型/协议（用户切换机型后调用）。 */
VOID
ArmdeckGamepadReload (
  VOID
  );

/** 拷贝当前手柄状态快照（供 fastboot 调试后端按字段查询）。 */
VOID
ArmdeckGamepadSnapshot (
  OUT ARMDECK_GP_SNAPSHOT  *Snap
  );

#endif /* __ARMDECK_GAMEPAD_H__ */
