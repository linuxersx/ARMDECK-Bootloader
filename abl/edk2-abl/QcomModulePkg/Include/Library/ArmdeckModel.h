/*
  机型选择页（ROCKNIX 兼容）：从各卷 \KERNEL（Android boot image）内嵌 FDT
  或 \boot\grub\*.dtb 里读出 model 字符串，列出供选择；选中的机型存 NV，
  引导 Linux 时按它匹配 DTB 装进 gFdtTableGuid。

  Copyright (c) 2026. All rights reserved.
*/

#ifndef __ARMDECK_MODEL_H__
#define __ARMDECK_MODEL_H__

#include <Uefi.h>
#include <Library/DrawUI.h>

VOID
ArmdeckModelShowScreen (OPTION_MENU_INFO *OptionMenuInfo);

VOID
ArmdeckModelPickAction (OPTION_MENU_INFO *OptionMenuInfo);

VOID
ArmdeckModelScroll (OPTION_MENU_INFO *OptionMenuInfo, INTN Delta);

/* b415: 滚动请求的应用上下文消费（只重画列表窗口/滚动条）。 */
VOID
ArmdeckModelServiceRepaint (VOID);

VOID
ArmdeckModelGetSelected (CHAR8 *Out, UINTN Size);

/* 只读 NV（不触发 misc/块设备探测），供高频/菜单早期路径使用。 */
VOID
ArmdeckModelGetSelectedNv (CHAR8 *Out, UINTN Size);

/* 自动探测：扫描原厂 init_boot_a 里的 model=/fingerprint 项目名并映射到机型。 */
BOOLEAN
ArmdeckModelDetectInternal (OUT CHAR8 *Out, IN UINTN Size);

/* 清掉"当前有效机型"的全部来源：本 ABL 的 ArmdeckModel NV，以及 boot 链回退
   消费的 OpenABL 原生 ModelSelection（两个 GUID），并清内存选中态。供「还原
   ABL 为默认状态」调用，保证还原后启动链不再按旧机型挑 DTB。 */
VOID
ArmdeckModelClearSelected (VOID);

VOID
ArmdeckModelSetSelected (IN CONST CHAR8 *Model);

#endif /* __ARMDECK_MODEL_H__ */
