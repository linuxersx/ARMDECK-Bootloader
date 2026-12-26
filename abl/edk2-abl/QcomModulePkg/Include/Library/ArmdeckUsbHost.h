/** @file
  ARMDECK USB host bring-up（照 ROCKNIX 序列，见 ArmdeckUsbHost.c）。

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#ifndef __ARMDECK_USB_HOST_H__
#define __ARMDECK_USB_HOST_H__

#include <Uefi.h>

/**
  把 USB 从 device 切成 host + 上 VBUS，并等 XBL 枚举出 U 盘
  （SimpleFileSystem 卷数增加）。ROCKNIX 同款四步序列。

  @retval TRUE   调用已执行（不代表一定插了 U 盘）。
  @retval FALSE  没有 UsbConfig protocol。
**/
BOOLEAN
ArmdeckUsbHostBringUp (VOID);

/** 自己 locate UsbConfig 取 XhciBase，再清 DWC3 DCTL 的 RUN_STOP（交接前用）。 */
VOID
ArmdeckUsbClearDwc3RunNow (VOID);

/**
  「只复位控制器」：把 USB 控制器从 fastboot 的 device 模式重新配成 host
  （PreConfig + ConfigUsb(HOST_XHCI) + StartController）。**不加载 ADSP、不动
  VBUS、不做 ConnectController/枚举轮询**（那几样在没插数据线时会空转卡死），
  用于「浏览 ESP」进页。ADSP 的关闭由交接前的 `ArmdeckUsbAdspShutdownForce()` 负责。
**/
BOOLEAN
ArmdeckUsbControllerReset (VOID);

/**
 * 交接给 OS 前把为 USB/board VBUS 载入的 ADSP 关闭复位（走 PIL）。
 * 必须在 BootLinux 之前同步调用：内核 remoteproc 会重新 PAS 载 adsp.mbn，
 * 若 ADSP 仍以「已加载」状态存在就会卡死。RockNix 亦在 BootLinux 里直接调。
 */
VOID
ArmdeckUsbAdspShutdown (VOID);

/**
 * 强制关 ADSP（不看是否由我们加载过）。用于「浏览 ESP → 选 KERNEL」交接前 ——
 * 我们可能没主动 Load ADSP，但 XBL / 菜单 fastboot 栈会把它留着。
 */
VOID
ArmdeckUsbAdspShutdownForce (VOID);

VOID
ArmdeckUsbHostTeardown (VOID);

#endif /* __ARMDECK_USB_HOST_H__ */
