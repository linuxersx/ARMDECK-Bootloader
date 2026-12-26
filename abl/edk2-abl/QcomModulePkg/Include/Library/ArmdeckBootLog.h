/**
  图形化启动日志：把 ABL 的 DEBUG()/ArmdeckLog() 输出直接画在 Armdeck UI 的
  「正在启动」卡片页上（样式对齐 LK 的 bm_menu_gui_message 加载提示）。

  - 标题固定「正在启动」，副标题是选中的条目
  - 卡片第一行是「正在加载 ...」，下面滚动显示最近几行 ABL 日志
  - 失败时保留日志页，在最下面追加红色失败原因
  - 菜单/启动选项页出现时关闭

  Copyright (c) 2026. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef _ARMDECK_BOOT_LOG_H_
#define _ARMDECK_BOOT_LOG_H_

#include <Uefi.h>

/**
  打开/更新「正在启动」页。
  @param[in] EntryLabel   当前条目，如 "SD:KERNEL"；NULL/空显示 "准备启动…"
  @param[in] LoadingText  卡片第一行，如 "正在加载 KERNEL…"
**/
VOID
ArmdeckBootLogBegin (
  IN CONST CHAR8  *EntryLabel,
  IN CONST CHAR8  *LoadingText
  );

/** 更新进度条（0..100）和加载文字；日志关闭时仍显示进度。 **/
VOID
ArmdeckBootLogProgress (
  IN UINT32        Percent,
  IN CONST CHAR8  *Text
  );

/** 在日志末尾追加红色失败原因，并把底栏切成“失败，返回菜单”。 **/
VOID
ArmdeckBootLogFail (
  IN CONST CHAR8  *Reason
  );

/** 关闭日志页（菜单/提示页接管屏幕时调用）。 **/
VOID
ArmdeckBootLogDisable (
  VOID
  );

BOOLEAN
ArmdeckBootLogActive (
  VOID
  );

/** DebugLib 的图形日志钩子（内部使用，由 ArmdeckBootLogBegin 注册）。 **/
VOID
ArmdeckBootLogDebugHook (
  IN UINTN         ErrorLevel,
  IN CONST CHAR8  *Text
  );

#endif /* _ARMDECK_BOOT_LOG_H_ */
