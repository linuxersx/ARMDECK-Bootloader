/*
 * ARMDECK boot progress log.
 *
 * A ROCKNIX-style debug switch: when enabled, boot progress is written both to
 * the console (so it can be watched live on the panel) and to a UEFI variable
 * (so the last step survives a crash and can be read back from the menu).
 *
 * Not derived from Qualcomm sources; see abl/README.md.
 */

#ifndef _ARMDECKLOG_H_
#define _ARMDECKLOG_H_

#include <Uefi.h>

/*
 * Diagnostic switch. While this is non-zero the menu path is not allowed to
 * touch the UFS at all: no UEFI variable reads or writes, and no block device
 * or partition scan (including the ConnectController() sweep that binds the SD
 * controller). It exists to test one hypothesis - that I/O left pending by the
 * menu is what makes WaitForFlashFinished(), the first thing
 * ShutdownUefiBootServices() calls, hang forever - by running
 * ExitBootServices() against a platform the menu never touched.
 */
/*
 * v48: back to 0. The strip also removed the ArmdeckMark / ArmdeckLastLog
 * writes (see ArmdeckLogMark() and ArmdeckLog()), so from v44 on there was no
 * way to tell how far the boot got. The UFS/NV hypothesis it was introduced to
 * test has long been disproven, so full forensics are restored.
 */
#define ARMDECK_STRIP_MENU_IO  0

/*
 * v174: 按 ROCKNIX 的做法关掉 /mem-offline 内存裁剪。
 *
 * 我们的 ABL 保留了上游 Qualcomm 的 GetMemoryLimit()：当 DDR >= MEM_OFF_MIN
 * (0x180000000, 6GB) 且设备自己的 DT 里有 /mem-offline + offline-sizes 时，往
 * 内核 cmdline 追加 " mem=<N>B memhp_default_state=online movable_node"（若 boot
 * image 的 cmdline 已含 " mem=" 则追加 " mem_offline.nopasr=1"）。N 要么取 XBL
 * 发布的 RamPartitions 之和，要么由 DT 的 offline-sizes 表现算 —— 同一份代码在
 * 不同机器上会得出不同结果。
 *
 * ROCKNIX 官方 ABL 不实现这条路：它的镜像里没有 offline-sizes / " mem=" /
 * memhp_default_state / movable_node 任何一个字符串。Odin2 卡在 AYN logo、且屏幕
 * 日志显示 ABL 已走完并交接内核，正是「ABL 传给内核的 cmdline 与 rocknix 不同」这
 * 一类问题的表现。设为 1 时完全跳过该分支，让内核 cmdline 与 rocknix 一致。
 */
#define ARMDECK_SKIP_MEM_OFFLINE  1

/*
 * Boot milestones. The numeric value is what ends up in the "ArmdeckMark"
 * variable, so never renumber an existing entry: only append.
 */
typedef enum {
  ARMDECK_STEP_NONE = 0,
  ARMDECK_STEP_MENU_RETURNED = 1,   /* user left the menu                   */
  ARMDECK_STEP_CFW_ATTEMPT = 2,     /* BootCfwLoadImage() about to run      */
  ARMDECK_STEP_ESP_ATTEMPT = 3,     /* BootESP() about to run               */
  ARMDECK_STEP_LOADIMG_ENTER = 4,   /* LoadImageAndAuth() about to run      */
  ARMDECK_STEP_LOADIMG_OK = 5,      /* LoadImageAndAuth() returned success  */
  ARMDECK_STEP_LOADIMG_FAIL = 6,    /* LoadImageAndAuth() failed            */
  ARMDECK_STEP_BOOTLINUX_ENTER = 7, /* BootLinux() about to run             */
  ARMDECK_STEP_CMDLINE_DONE = 8,    /* UpdateCmdLine() returned             */
  ARMDECK_STEP_SHUTDOWN_ENTER = 9,  /* about to exit boot services          */
  ARMDECK_STEP_SHUTDOWN_DONE = 10,  /* boot services gone, kernel next      */
  ARMDECK_STEP_FASTBOOT = 11,       /* gave up and entered fastboot         */
  ARMDECK_STEP_RECOVERY = 12,       /* recovery boot path                   */
  ARMDECK_STEP_EBS_RETRY = 13,      /* ExitBootServices kept failing        */
  ARMDECK_STEP_MAX
} ARMDECK_BOOT_STEP;

/* Human readable name for a milestone, for the System Info page. */
CONST CHAR8 *
ArmdeckStepName (IN UINT32 Step);

/*
 * Turn logging on or off and persist the choice. Called from the boot menu.
 */
VOID
ArmdeckLogSetEnabled (
  IN BOOLEAN Enabled
  );

/* Read the persisted setting and enable/disable logging accordingly. Runs at
 * most once; safe to call from anywhere. */
VOID
ArmdeckLogEnsureInit (
  VOID
  );

/* TRUE when logging is currently enabled. */
BOOLEAN
ArmdeckLogIsEnabled (
  VOID
  );

/*
 * Stop or resume writing UEFI variables without turning logging off: the
 * console copy keeps going either way. Used around ExitBootServices(), where
 * an in-flight UFS write from SetVariable() makes the firmware hang.
 */
VOID
ArmdeckLogNvSilent (
  IN BOOLEAN Silent
  );

/*
 * Write out the marks and lines that were produced while NV output was silent.
 * Call it once ExitBootServices() has returned, so the UFS is idle again;
 * this keeps the whole hand-off free of variable writes.
 */
VOID
ArmdeckLogFlushNv (
  VOID
  );

/*
 * Record a milestone and an optional status code. Cheap, never fails: both the
 * console write and the variable update are best effort.
 */
VOID
ArmdeckLogMark (
  IN UINT32 Step,
  IN UINT64 Value
  );

/*
 * Print a formatted line to the console and remember it as the last message.
 * Format takes the usual ASCII specifiers (%a, %u, %x, %Lx, ...); %r is not
 * implemented by AsciiVSPrint, so pass status codes as 0x%x.
 */
VOID
ArmdeckLog (
  IN CONST CHAR8 *Format,
  ...
  );

/*
 * Mirror the in-RAM boot log to a file on the microSD card. Brings up the SD
 * stack (RPMH rails + driver) first, so it must run while boot services are
 * still alive. Best effort: does nothing when there is no card, the volume is
 * read-only, or the log is empty. Writing happens through the firmware FAT
 * driver, which is synchronous, so the card is idle again on return.
 */
VOID
ArmdeckLogDumpToSd (
  VOID
  );

/*
 * "Write the log to the SD card" switch, persisted in a UEFI variable. When
 * off, ArmdeckLogDumpToSd() does nothing. Defaults to on.
 */
BOOLEAN
ArmdeckLogSdEnabled (
  VOID
  );

VOID
ArmdeckLogSetSdEnabled (
  IN BOOLEAN Enabled
  );

/*
 * Read back what was recorded, for display on the System Info page. Any of the
 * out parameters may be NULL.
 */
VOID
ArmdeckLogGetStatus (
  OUT UINT32 *Step,
  OUT UINT64 *Value,
  OUT CHAR8  *Message,
  IN  UINTN   MessageSize
  );

#endif /* _ARMDECKLOG_H_ */
