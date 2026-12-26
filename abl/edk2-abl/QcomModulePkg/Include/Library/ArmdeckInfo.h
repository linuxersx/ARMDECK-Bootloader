/** @file ArmdeckInfo.h
   最小移植的「系统信息」页（除 SD 卡诊断与 RPMh 供电外）。
**/
#ifndef __ARMDECK_INFO_H__
#define __ARMDECK_INFO_H__

#include <Uefi.h>
#include <Library/DrawUI.h>

VOID
ArmdeckInfoShowScreen (OPTION_MENU_INFO *OptionMenuInfo);

/* b485: 系统信息页装不下时（小屏）按行滚动；Delta < 0 向上、> 0 向下。 */
VOID
ArmdeckInfoScroll (INTN Delta);

/* 构建 tag（ArmdeckInfo.c 里的 ARMDECK_BUILD_TAG，构建脚本每次发版改写）。
 * 主菜单的设备信息卡用它显示 ABL 版本。 */
CONST CHAR8 *
ArmdeckInfoBuildTag (VOID);

#endif // __ARMDECK_INFO_H__
