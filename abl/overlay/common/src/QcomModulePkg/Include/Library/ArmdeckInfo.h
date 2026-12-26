/** @file ArmdeckInfo.h
   最小移植的「系统信息」页（除 SD 卡诊断与 RPMh 供电外）。
**/
#ifndef __ARMDECK_INFO_H__
#define __ARMDECK_INFO_H__

#include <Uefi.h>
#include <Library/DrawUI.h>

VOID
ArmdeckInfoShowScreen (OPTION_MENU_INFO *OptionMenuInfo);

#endif // __ARMDECK_INFO_H__
