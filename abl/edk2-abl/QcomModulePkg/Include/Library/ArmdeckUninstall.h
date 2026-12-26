/** @file
  ARMDECK 卸载内部存储上的 Linux（CFW）。

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#ifndef __ARMDECK_UNINSTALL_H__
#define __ARMDECK_UNINSTALL_H__

#include <Uefi.h>
#include <Library/DrawUI.h>

#define ARMDECK_PART_NAME_MAX  40
#define ARMDECK_PART_MAX       24

/* b372: 内部存储上一个分区的简要信息（给卸载确认页列表用）。 */
typedef struct {
  CHAR8    Name[ARMDECK_PART_NAME_MAX];
  UINT64   Bytes;
  BOOLEAN  WillDelete;   /* userdata 及其之后：执行时会删/扩，别的不动 */
} ARMDECK_INTERNAL_PART;

/* 内部存储上是否装了 CFW（userdata 之后还有分区）。 */
BOOLEAN
ArmdeckUninstallCfwInstalled (VOID);

/* b372: 列出内部存储上能读出名字的分区（跳过空名/乱码）。返回填充数量。 */
UINT32
ArmdeckListInternalParts (
  OUT ARMDECK_INTERNAL_PART  *Out,
  IN  UINT32              Max
  );

/* 删除 userdata 之后的分区并把 userdata 扩到磁盘末尾，然后重启。
 * 不可逆；失败时不做任何破坏。 */
VOID
ArmdeckUninstallCfw (VOID);

/* 卸载页 UI（实现在 ArmdeckUninstallMenu.c）。 */
VOID
ArmdeckMenuShowUninstallScreen (OPTION_MENU_INFO *OptionMenuInfo);

VOID
ArmdeckMenuShowUninstallListScreen (OPTION_MENU_INFO *OptionMenuInfo);

#endif /* __ARMDECK_UNINSTALL_H__ */
