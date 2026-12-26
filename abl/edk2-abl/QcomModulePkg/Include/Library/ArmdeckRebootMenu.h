/** @file ArmdeckRebootMenu.h

  b383: 主菜单「重启…」打开的单选弹框。

  把原来主菜单上几个独立的重启项（Recovery / EDL / 重启）收进
  一个图形化单选页，选项本身只负责选，按下电源键后仍然复用
  UpdateDeviceStatus() 里现成的 RESTART/RECOVER/BOOT_EDL 分支。
  「返回」走 ARMDECK_BACK（回主菜单）。实现在 ArmdeckRebootMenu.c。
**/

#ifndef __ARMDECK_REBOOT_MENU_H__
#define __ARMDECK_REBOOT_MENU_H__

#include <Uefi.h>
#include <Library/DrawUI.h>

/* 弹框里的选项数（重启 / 恢复模式 / EDL / 返回）。 */
#define ARMDECK_REBOOT_ITEM_COUNT 4

/* 打开单选弹框，并把 OptionMenuInfo 接到 DISPLAY_MENU_ARMDECK_REBOOT。 */
VOID
ArmdeckRebootMenuShowScreen (OPTION_MENU_INFO *OptionMenuInfo);

/* 高亮换行后重画右侧说明卡（由 UpdateBackground 的 GUI 分支调用）。 */
VOID
ArmdeckRebootMenuHighlight (UINT32 Index);

/* 丢掉本页 STATIC 状态（返回主菜单/放弃时调用）。 */
VOID
ArmdeckRebootMenuReset (VOID);

#endif /* __ARMDECK_REBOOT_MENU_H__ */
