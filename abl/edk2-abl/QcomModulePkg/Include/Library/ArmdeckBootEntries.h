/**
  LK 风格启动选项：扫描 FAT 分区里的 Linux 引导目录与所有 .EFI，生成一条
  可选列表，并负责用 FatFs 读文件后启动。

  Copyright (c) 2026. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef _ARMDECK_BOOT_ENTRIES_H_
#define _ARMDECK_BOOT_ENTRIES_H_

#include <Uefi.h>
#include <Library/DrawUI.h>

/* 主菜单「启动选项」当前选中的引导类型，对应主菜单「启动系统」。 */
typedef enum {
  ARMDECK_BOOT_SELECTION_ANDROID = 0,
  ARMDECK_BOOT_SELECTION_LAST
} ARMDECK_BOOT_SELECTION;

/* 分区浏览页选中的文件类型（保存成「启动选项」里的已选文件项）。 */
typedef enum {
  ARMDECK_PICK_FILE_EFI = 0,
  ARMDECK_PICK_FILE_LINUX,
  ARMDECK_PICK_FILE_BOOTIMG
} ARMDECK_PICK_FILE_KIND;

/** 打开/重画「启动选项」页（主菜单进入，也用于滚动后重画）。**/
EFI_STATUS
ArmdeckBootOptionsShow (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  );

/**
  当前页的上下移动（Delta = -1 上 / +1 下）。由按键处理在应用上下文调用，
  内部只更新窗口并重画页面。
**/
VOID
ArmdeckBootOptionsScroll (
  IN OPTION_MENU_INFO  *OptionMenuInfo,
  IN INTN               Delta
  );

/** 把当前高亮条目提交为"上次启动"记录（只写记录，不启动）。**/
VOID
ArmdeckBootOptionsCommitSelection (
  VOID
  );

/**
  直接从菜单动作里启动当前高亮条目（EFI / Linux / KERNEL），不退出菜单事件。
  这是和「浏览分区文件」相同的直启路径：EFI 不再经过 ExitMenuKeysDetection。
**/
VOID
ArmdeckBootOptionsBootNow (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  );

/**
  启动选项页（下拉 UI 预览）确认键：展开/收起或选中当前项，只更新 UI，
  不触发实际启动流程。返回 TRUE 表示已处理；返回 FALSE 时调用方按原动作
  处理（例如选中「返回主菜单」）。
**/
BOOLEAN
ArmdeckBootOptionsUiConfirm (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  );

/** 预扫描启动选项条目（在主菜单绘制前调用，避免点击下拉时扫描导致界面黑屏）。 */
VOID
ArmdeckBootOptionsPrepare (VOID);

/** 主菜单行内「启动选项」下拉控件（UI 预览，不接启动流程）。 */
BOOLEAN
ArmdeckBootOptionsInlineActive (VOID);

VOID
ArmdeckBootOptionsInlineOpen (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  );

VOID
ArmdeckBootOptionsInlineScroll (
  IN INTN  Delta
  );

BOOLEAN
ArmdeckBootOptionsInlineConfirm (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  );

VOID
ArmdeckBootOptionsInlineClose (
  VOID
  );

CONST CHAR8 *
ArmdeckBootOptionsInlineLabel (VOID);

/** 当前「启动选项」选择：Android / 已提交的 Linux/EFI 启动项。 */
ARMDECK_BOOT_SELECTION
ArmdeckBootOptionsSelection (VOID);

/** 分区浏览页选中文件：保存为启动选项里唯一的「已选文件」项，不启动。 */
BOOLEAN
ArmdeckBootOptionsPickFile (
  IN UINT32                 VolKind,
  IN UINT32                 Part,
  IN UINT64                 VolBytes,
  IN CONST CHAR8           *VolLabel,
  IN ARMDECK_PICK_FILE_KIND Kind,
  IN CONST CHAR8           *Dir,
  IN CONST CHAR8           *FileName,
  IN CONST CHAR8           *DisplayName
  );

/**
  从「上次启动」记录启动。在 LinuxLoader 的应用上下文调用；成功时不会返回，
  失败时返回错误，由调用方提示并回菜单。
**/
EFI_STATUS
ArmdeckBootEntriesBootLast (
  VOID
  );

/** 校验「上次启动」记录是否仍然存在且可解析。**/
BOOLEAN
ArmdeckBootEntriesLastValid (
  VOID
  );

/** 读取「上次启动」记录的条目名称（entry label）。成功返回 TRUE。**/
BOOLEAN
ArmdeckBootEntriesLastName (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  );

/** 校验失败的原因（给菜单/日志用），无失败时返回 NULL。**/
CONST CHAR8 *
ArmdeckBootEntriesLastError (
  VOID
  );

/** 清除「上次启动」记录。**/
VOID
ArmdeckBootEntriesClearLast (
  VOID
  );


/** 调试：把启动选项卷/条目扫描结果按行写入 Out，返回写入长度。 */
UINTN
ArmdeckBootOptionsDebugDump (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  );

#endif /* _ARMDECK_BOOT_ENTRIES_H_ */
