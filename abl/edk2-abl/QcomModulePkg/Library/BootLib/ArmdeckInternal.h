/** @file
  ArmdeckLib internals.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#ifndef ARMDECK_INTERNAL_H_
#define ARMDECK_INTERNAL_H_

#include <PiDxe.h>
#include <Library/ArmdeckLib.h>

#define ARMDECK_MENU_TIMEOUT_SEC  10

typedef enum {
  ArmdeckChoiceStart = 0,
  ArmdeckChoiceFastboot,
  ArmdeckChoiceRecovery,
  ArmdeckChoiceEmergency,
  ArmdeckChoiceSetModel,
  ArmdeckChoiceSwitchBootMode,
  ArmdeckChoiceSwitchAblMode,
  ArmdeckChoiceSwitchAltVolUp,
  ArmdeckChoiceSwitchBootSource,
  ArmdeckChoiceSwitchOffmode,
  ArmdeckChoiceUninstall,
  ArmdeckChoicePowerOff,
  ArmdeckChoiceAltSlot,
  ArmdeckChoiceTimeoutStart,
  ArmdeckChoiceSelectGrub,
  ArmdeckChoiceUserspaceFastboot
} ARMDECK_MENU_CHOICE;

EFI_STATUS
ArmdeckLoadSettings (
  OUT ARMDECK_ABL_SETTINGS *Settings
  );

EFI_STATUS
ArmdeckSaveSettings (
  IN CONST ARMDECK_ABL_SETTINGS *Settings
  );

EFI_STATUS
ArmdeckRunBootMenu (
  IN OUT ARMDECK_ABL_SETTINGS    *Settings,
  OUT    ARMDECK_MENU_CHOICE *Choice
  );

EFI_STATUS
ArmdeckGetModelSelection (
  OUT CHAR8 *Buf,
  IN  UINTN  BufSize
  );

VOID
ArmdeckRunModelMenu (
  IN CONST ARMDECK_ABL_SETTINGS *Settings
  );

VOID
ArmdeckRunGrubMenu (
  IN CONST ARMDECK_ABL_SETTINGS *Settings
  );

VOID
ArmdeckRunUninstallMenu (
  VOID
  );

BOOLEAN
ArmdeckNameEndsWithDtb (
  IN CONST CHAR16 *Name
  );

VOID
ArmdeckFatCacheFix (
  VOID
  );

BOOLEAN
ArmdeckBootSourceIsUsb (
  IN ARMDECK_ABL_BOOT_SOURCE Source
  );

UINT32
ArmdeckBoardChipId (
  VOID
  );

BOOLEAN
ArmdeckBoardUsbBootAllowed (
  VOID
  );

BOOLEAN
ArmdeckBoardUsbPatchDt (
  VOID
  );

BOOLEAN
ArmdeckBoardQscratchApply (
  VOID
  );

BOOLEAN
ArmdeckBoardQscratchSkipLog (
  VOID
  );

BOOLEAN
ArmdeckBoardFatCacheFix (
  VOID
  );

BOOLEAN
ArmdeckBoardGptClobber (
  VOID
  );

BOOLEAN
ArmdeckBoardSm4450Sdcc (
  VOID
  );

VOID
ArmdeckBoardClampBootSource (
  IN OUT ARMDECK_ABL_BOOT_SOURCE *Source
  );

VOID
ArmdeckUsbSetDtPatch (
  IN BOOLEAN Enable
  );

VOID
ArmdeckUsbPatchLoadedFdt (
  IN OUT VOID *Fdt
  );

EFI_STATUS
ArmdeckReadPath (
  IN  EFI_HANDLE  FsHandle,
  IN  CONST CHAR16 *Path,
  OUT VOID        **Buffer,
  OUT UINTN       *BufferSize
  );

VOID
ArmdeckConnectStorage (
  VOID
  );

VOID
ArmdeckConnectControllers (
  VOID
  );

BOOLEAN
ArmdeckHandleIsUsb (
  IN EFI_HANDLE Handle
  );

/**
  USB host + VBUS bring-up (FUN_0004a33c).

  Force=TRUE: FUN_0004b60c (model menu).
  4a33c(0) starts host only if BootSource=USB or AltVolumeUp+reason.
  BootCFW USB leaves the host UP.
**/
VOID
ArmdeckAblUsbHostBringUp (
  IN BOOLEAN Force
  );

VOID
ArmdeckAblUsbHostTeardown (
  VOID
  );

VOID
ArmdeckMmioFixes (
  VOID
  );

typedef struct {
  CHAR8   Soc[256];
  CHAR8   StorageType[32];
  CHAR8   StorageSize[32];
  CHAR8   SdCard[32];
  CHAR8   Display[32];
  CHAR8   Model[64];
  BOOLEAN ModelVisible;
} ARMDECK_SYSTEM_STATS;

VOID
ArmdeckCollectSystemStats (
  IN  CONST ARMDECK_ABL_SETTINGS *Settings,
  OUT ARMDECK_SYSTEM_STATS   *Stats
  );

/**
  Fatal splash + key + reboot (FUN_000014c0).

  Silent: draw the lines. Verbose: log "Press any key to reboot!".
  Does not return.
**/
VOID
ArmdeckFatalWaitReboot (
  IN CONST CHAR8 * CONST *Lines,
  IN UINTN                LineCount,
  IN UINT32               FgColor
  );

VOID
ArmdeckFatalModelNotSet (
  VOID
  );

VOID
ArmdeckFatalBootCfwFailed (
  IN EFI_STATUS BootStatus
  );

VOID
ArmdeckDisplayPrepare (
  VOID
  );

BOOLEAN
ArmdeckCfwInstalledInternal (
  VOID
  );

EFI_STATUS
ArmdeckGetGrubSelection (
  OUT CHAR16 *Buf,
  IN  UINTN   BufSize
  );

VOID
ArmdeckShowScanIndicator (
  IN CONST CHAR8 *Message
  );

VOID
ArmdeckSignalBootCfwEvents (
  VOID
  );

VOID
ArmdeckEnsureFonts (
  VOID
  );

/* 按「选择机型」的 model，扫卷 \boot\grub\*.dtb / boot image 内嵌 DTB，装进
 * gFdtTableGuid。装不上返回错误（ArmdeckBootCfw.c 定义）。 */
EFI_STATUS
ArmdeckInstallMatchingFdt (
  IN EFI_HANDLE  FsHandle
  );

/* 从一段内存 blob（单个 DTB 或 dtbs.img 容器）里按当前机型挑一份 FDT，装进
 * gFdtTableGuid。找不到匹配机型时返回 EFI_NOT_FOUND，不擅自挑别的 DTB。 */
EFI_STATUS
ArmdeckInstallMatchingFdtFromBuffer (
  IN VOID   *Buffer,
  IN UINTN  Size
  );

/* 只查询、不安装：用当前机型在 blob（单 DTB / dtbs.img）里试匹配一份 FDT，
 * 成功时返回该 FDT 的 model 和 DTBO 条目 tag（没有 tag 时为空）。
 * 说明卡用它显示“会命中哪一份”，避免和真正启动逻辑出现两套判断。 */
EFI_STATUS
ArmdeckDescribeMatchingFdt (
  IN  VOID   *Buffer,
  IN  UINTN  Size,
  OUT CHAR8  *Model,
  IN  UINTN  ModelSize,
  OUT CHAR8  *Tag,
  IN  UINTN  TagSize
  );

/* 取回当前已安装到 gFdtTableGuid 的 FDT（单份 FDT，不是 dtbs.img 容器）。 */
EFI_STATUS
ArmdeckGetInstalledFdt (
  OUT VOID   **Fdt,
  OUT UINTN  *FdtSize
  );

/* 把一段保留内存 promote 成可写回缓存的 SystemMemory（ArmdeckBootCfw.c 定义）。 */
VOID
ArmdeckPromoteRamRange (
  IN UINT64 Phys,
  IN UINT64 Size
  );

/* 跳 EFI 前的内存回收：promote SoC carveout + 释放 Kernel 暂存区（避开 DTB 窗口）
 * + 释放 6 个固件标签区；返回 reclaim 来源串。 */
VOID
ArmdeckLoadEfiReclaimBeforeStart (
  OUT CONST CHAR8 **ReclaimSource
  );

/* StartImage 返回（交接未成功）时，把 BeforeStart 释放的 Kernel 暂存区重新 reserve。 */
VOID
ArmdeckLoadEfiReclaimAfterStart (
  VOID
  );

#endif
