/**
  ARMDECK 设置页：主菜单「设置」进入的子页（切换槽位 / 调试日志 / SD卡日志 /
  自动启动 / 长按音量加 / 语言），以及菜单设置的持久化（NV 优先 + misc 分区
  倒数第二块兜底）。

  移植自 AYANEO Pocket Ace（SM8550）ABL 的 ArmdeckMenu.c，按骁龙 8 Elite
  (SM8750) 引导链裁剪：只保留设置页与引导来源相关的部分。

  Copyright (c) 2026. All rights reserved.
**/

#ifndef _ARMDECKSETTINGS_H_
#define _ARMDECKSETTINGS_H_

#include <Uefi.h>
#include <Library/DrawUI.h>

/* 引导来源。设置页的「自动启动 / 长按音量加」选择它；主菜单项（启动 ESP /
 * 启动系统）通过 ArmdeckMenuSetOneShotBootSource() 只改本次启动。 */
typedef enum {
  ARMDECK_BOOT_SOURCE_ANDROID = 0,
  /* 「上次启动」：持久化的引导项（Linux / EFI / boot.img）。 */
  ARMDECK_BOOT_SOURCE_LAST,
  /* ESP 只保留给「长按音量加」直接启动 EFI。 */
  ARMDECK_BOOT_SOURCE_ESP,
  ARMDECK_BOOT_SOURCE_MAX
} ARMDECK_BOOT_SOURCE;

/* 长按音量加可选项数（Recovery / ESP / Android）。 */
#define ARMDECK_HOLDVOLUP_COUNT 3

/**
  读写 misc 分区倒数第 BlockFromEnd 块（页对齐缓冲）。块设备就绪后才能调用。
  BootESP 用它持久化"上次选定的 EFI"（写最后一块，设置用倒数第二块）。
**/
BOOLEAN
ArmdeckSettingsMiscBlockIo (IN BOOLEAN Write, IN UINT32 BlockFromEnd,
                            IN OUT VOID *Buf, IN UINTN Size);

/**
  b483: 机型持久化兜底（misc 配置块里的 Model[]）。
  NV 变量在部分 XBL 上不落盘，选完机型重启又会丢；这两条 API 让机型跟着
  菜单设置一起存进 misc。块设备就绪后才能调用。
**/
BOOLEAN
ArmdeckSettingsSaveModel (IN CONST CHAR8 *Model);

BOOLEAN
ArmdeckSettingsLoadModel (OUT CHAR8 *Buf, IN UINTN Size);

/**
  b504: 清除 misc 开头的 QMMI / FFBM 标记（Android bootloader_message 的
  command 字段，前 32 字节）。块设备就绪后才能调用。
  @retval TRUE  原来有标记，已清零。
  @retval FALSE 没有标记，或读写失败。
**/
BOOLEAN
ArmdeckMiscClearQmmi (VOID);


/* 打开并绘制设置页。 */
EFI_STATUS
ArmdeckMenuShowSettingsScreen (OPTION_MENU_INFO *OptionMenuInfo);

/* 设置页「还原 ABL 为默认状态」：显示二次确认页 / 执行复位。
 * 复位内容：清零 ABL 写进 misc 的设置块与 ESP 选定块、删除 ABL 自己的 NV
 * 变量、内存态恢复静态默认（自动启动 = Android）。需在块设备就绪后的应用
 * 上下文里调用。 */
VOID
ArmdeckMenuShowResetScreen (OPTION_MENU_INFO *OptionMenuInfo);

VOID
ArmdeckMenuResetToDefaults (VOID);

/* 设置页各项的循环切换（均立即持久化）。 */
VOID
ArmdeckMenuCycleAutoBoot (VOID);

VOID
ArmdeckMenuCycleHoldVolUp (VOID);

VOID
ArmdeckMenuToggleActiveSlot (VOID);

VOID
ArmdeckMenuCycleSdLog (VOID);

VOID
ArmdeckMenuCycleDebugLog (VOID);

/* 引导流程：从 misc 读回菜单设置（进程内幂等），应用日志开关并修正冲突。
 * 在 UFS/块设备就绪之后、判断"自动启动"之前调用。 */
VOID
ArmdeckMenuLoadPersistedSettings (VOID);

/* 引导流程查询：配置了来源时返回它，未配置返回 ARMDECK_BOOT_SOURCE_MAX。 */
ARMDECK_BOOT_SOURCE
ArmdeckMenuGetAutoBootSource (VOID);

/* 主菜单「自动启动」右侧显示值：Android / ABL菜单 / 上次启动。 */
CONST CHAR8 *
ArmdeckMenuAutoBootLabel (VOID);

ARMDECK_BOOT_SOURCE
ArmdeckMenuGetHoldVolUpSource (VOID);

/* 本次启动的 one-shot 引导来源（主菜单「启动 ESP / 启动系统」设置）。 */
ARMDECK_BOOT_SOURCE
ArmdeckMenuGetBootSource (VOID);

VOID
ArmdeckMenuSetOneShotBootSource (ARMDECK_BOOT_SOURCE Source);


/* 菜单语言：TRUE = English，FALSE = 中文；切换并持久化。 */
BOOLEAN
ArmdeckMenuLangIsEnglish (VOID);

VOID
ArmdeckMenuCycleLanguage (VOID);

#endif /* _ARMDECKSETTINGS_H_ */
