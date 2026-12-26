/** @file
  LinuxLoaderEntry wrap (FUN_000019f4).

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/DebugLib.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/ShutdownServices.h>
#include <Recovery.h>
#include <Protocol/SimpleTextIn.h>

BOOLEAN gArmdeckSkipDtbo = FALSE;
BOOLEAN gArmdeckOffmodeCharging = FALSE;
/* 正在启动 Linux/CFW 镜像（而非 Android）。为真时，UpdateCmdLine 会把 Android
 * 专用 token（androidboot.* 等）从最终 cmdline 里过滤掉，贴近 ROCKNIX 的 Linux
 * 启动命令线。 */
BOOLEAN gArmdeckLinuxBoot = FALSE;
