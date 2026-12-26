/** @file
  Public Armdeck API (LinuxLoaderEntry wrap).

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#ifndef ARMDECK_LIB_H_
#define ARMDECK_LIB_H_

#include <Uefi.h>

#define ARMDECK_VERSION_STRING  "0.1.0"

/** Vendor BootLinux.c reads this to skip Android DTBO overlays. */
extern BOOLEAN gArmdeckSkipDtbo;

/** TRUE while booting a Linux/CFW image; UpdateCmdLine.c strips Android-only
    cmdline tokens (androidboot.*, silent_boot.mode=, mem.drv., display0=). */
extern BOOLEAN gArmdeckLinuxBoot;

/** UpdateCmdLine.c: if FALSE, skip androidboot.mode=charger. */
extern BOOLEAN gArmdeckOffmodeCharging;

/**
  从最终 cmdline 里删掉 Android/Qualcomm 专用 token，只保留 Linux 需要的
  （ostree= / root= / rd.* / systemd.* …）。仅在 gArmdeckLinuxBoot 为真时动作。
**/
VOID
ArmdeckStripAndroidCmdline (
  IN OUT CHAR8 **FinalCmdLine
  );

typedef enum {
  ArmdeckBootModeLinux = 0,
  ArmdeckBootModeAndroid
} ARMDECK_ABL_BOOT_MODE;

typedef enum {
  ArmdeckAblSilent = 0,
  ArmdeckAblVerbose
} ARMDECK_ABL_MODE;

typedef enum {
  ArmdeckSourceInternal = 0,
  ArmdeckSourceAuto,
  ArmdeckSourceUsb,
  ArmdeckSourceSd
} ARMDECK_ABL_BOOT_SOURCE;

typedef struct {
  ARMDECK_ABL_BOOT_MODE   BootMode;
  ARMDECK_ABL_MODE    AblMode;
  BOOLEAN             AltVolumeUp;
  ARMDECK_ABL_BOOT_SOURCE BootSource;
  BOOLEAN             OffmodeCharging;
} ARMDECK_ABL_SETTINGS;

/**
  直接引导内存里的一份 Android boot image（挑机型 DTB + LoadImageAndAuth +
  BootLinux），不走 Scan。用于「浏览 ESP」选中 KERNEL。Buffer 由调用方释放。
**/
EFI_STATUS
ArmdeckBootKernelBuffer (
  IN VOID        *Buffer,
  IN UINTN        Size,
  IN EFI_HANDLE   FsHandle
  );

#endif
