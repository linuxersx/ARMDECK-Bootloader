/*
 * Copyright (c) 2009, Google Inc.
 * All rights reserved.
 *
 * Copyright (c) 2009-2021, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of The Linux Foundation nor
 *       the names of its contributors may be used to endorse or promote
 *       products derived from this software without specific prior written
 *       permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NON-INFRINGEMENT ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 * ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 */

/*
 *  Changes from Qualcomm Innovation Center are provided under the following license:
 *
 *  Copyright (c) 2022 - 2025 Qualcomm Innovation Center, Inc. All rights
 *  reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted (subject to the limitations in the
 *  disclaimer below) provided that the following conditions are met:
 *
 *      * Redistributions of source code must retain the above copyright
 *        notice, this list of conditions and the following disclaimer.
 *
 *      * Redistributions in binary form must reproduce the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer in the documentation and/or other materials provided
 *        with the distribution.
 *
 *      * Neither the name of Qualcomm Innovation Center, Inc. nor the names of its
 *        contributors may be used to endorse or promote products derived
 *        from this software without specific prior written permission.
 *
 *  NO EXPRESS OR IMPLIED LICENSES TO ANY PARTY'S PATENT RIGHTS ARE
 *  GRANTED BY THIS LICENSE. THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT
 *  HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED
 *  WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 *  MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 *  IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 *  ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
 *  GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
 *  IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *  OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 *  IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "AutoGen.h"
#include "BootLinux.h"
#include "BootStats.h"
#include "KeyPad.h"
#include "LinuxLoaderLib.h"
#include <FastbootLib/FastbootCmds.h>
#include <FastbootLib/FastbootMain.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckBootEntries.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/ShutdownServices.h>
#include <Library/StackCanary.h>
#include "Library/ThreadStack.h"
#include <Library/HypervisorMvCalls.h>
#include <Library/UpdateCmdLine.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/ArmdeckLib.h>
#include <Library/ArmdeckLog.h>
#include <Library/BootESP.h>
#include <Library/MenuKeysDetection.h>
#include <Library/VerifiedBootMenu.h>
#include <Protocol/EFICardInfo.h>

#define MAX_APP_STR_LEN 64
#define MAX_NUM_FS 10
#define DEFAULT_STACK_CHK_GUARD 0xc0c0c0c0

#if HIBERNATION_SUPPORT_NO_AES
VOID BootIntoHibernationImage (BootInfo *Info,
                               BOOLEAN *SetRotAndBootStateAndVBH);
#endif

BccParams_t BccParamsRecvdFromAVB = {{0}};
STATIC BOOLEAN BootReasonAlarm = FALSE;
STATIC BOOLEAN BootIntoFastboot = FALSE;
STATIC BOOLEAN BootIntoRecovery = FALSE;
UINT64 FlashlessBootImageAddr = 0;
STATIC DeviceInfo DevInfo;
STATIC UINT32 BootDeviceType = EFI_MAX_FLASH_TYPE;

// This function is used to Deactivate MDTP by entering recovery UI
STATIC EFI_STATUS MdtpDisable (VOID)
{
  BOOLEAN MdtpActive = FALSE;
  EFI_STATUS Status = EFI_SUCCESS;
  QCOM_MDTP_PROTOCOL *MdtpProtocol;

  if (FixedPcdGetBool (EnableMdtpSupport)) {
    Status = IsMdtpActive (&MdtpActive);

    if (EFI_ERROR (Status))
      return Status;

    if (MdtpActive) {
      Status = gBS->LocateProtocol (&gQcomMdtpProtocolGuid, NULL,
                                    (VOID **)&MdtpProtocol);
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR, "Failed to locate MDTP protocol, Status=%r\n",
                Status));
        return Status;
      }
      /* Perform Local Deactivation of MDTP */
      Status = MdtpProtocol->MdtpDeactivate (MdtpProtocol, FALSE);
    }
  }

  return Status;
}

STATIC UINT8
GetRebootReason (UINT32 *ResetReason)
{
  EFI_RESETREASON_PROTOCOL *RstReasonIf;
  EFI_STATUS Status;

  Status = gBS->LocateProtocol (&gEfiResetReasonProtocolGuid, NULL,
                                (VOID **)&RstReasonIf);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error locating the reset reason protocol\n"));
    return Status;
  }

  RstReasonIf->GetResetReason (RstReasonIf, ResetReason, NULL, NULL);
  ArmdeckLog ("[ABL] boot: reset reason=%u\n", *ResetReason);
  if (RstReasonIf->Revision >= EFI_RESETREASON_PROTOCOL_REVISION)
    RstReasonIf->ClearResetReason (RstReasonIf);
  return Status;
}

STATIC VOID
SetDefaultAudioFw ()
{
  CHAR8 AudioFW[MAX_AUDIO_FW_LENGTH];
  STATIC CHAR8* Src;
  STATIC CHAR8* AUDIOFRAMEWORK;
  STATIC UINT32 Length;
  EFI_STATUS Status;

  AUDIOFRAMEWORK = GetAudioFw ();
  Status = ReadAudioFrameWork (&Src, &Length);
  if ((AsciiStrCmp (Src, "audioreach") == 0) ||
                              (AsciiStrCmp (Src, "elite") == 0) ||
                              (AsciiStrCmp (Src, "awe") == 0)) {
    if (Status == EFI_SUCCESS) {
      if (AsciiStrLen (Src) == 0) {
        if (AsciiStrLen (AUDIOFRAMEWORK) > 0) {
          AsciiStrnCpyS (AudioFW, MAX_AUDIO_FW_LENGTH, AUDIOFRAMEWORK,
          AsciiStrLen (AUDIOFRAMEWORK));
          StoreAudioFrameWork (AudioFW, AsciiStrLen (AUDIOFRAMEWORK));
        }
      }
    }
    else {
      DEBUG ((EFI_D_ERROR, "AUDIOFRAMEWORK is NOT updated length =%d, %a\n",
      Length, AUDIOFRAMEWORK));
    }
  }
  else {
    if (Src != NULL) {
      Status =
      ReadWriteDeviceInfo (READ_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "Unable to Read Device Info: %r\n", Status));
       }
      gBS->SetMem (DevInfo.AudioFramework, sizeof (DevInfo.AudioFramework), 0);
      gBS->CopyMem (DevInfo.AudioFramework, AUDIOFRAMEWORK,
                                      AsciiStrLen (AUDIOFRAMEWORK));
      Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "Unable to store audio framework: %r\n", Status));
        return;
      }
    }
  }
}

BOOLEAN IsABRetryCountUpdateRequired (VOID)
{
 BOOLEAN BatteryStatus;

 /* Check power off charging */
 TargetPauseForBatteryCharge (&BatteryStatus);

 /* Do not decrement bootable retry count in below states:
 * fastboot, fastbootd, charger, recovery
 */
 if ((BatteryStatus &&
 IsChargingScreenEnable ()) ||
 BootIntoFastboot ||
 BootIntoRecovery) {
  return FALSE;
 }
  return TRUE;
}

/**
  This function is used to check for boot type:
    FlashlessBoot, NetworkBoot, Fastboot.
 **/

UINT32 GetBootDeviceType ()
{
  UINTN  DataSize = sizeof (BootDeviceType);
  EFI_STATUS Status = EFI_SUCCESS;

  if (BootDeviceType == EFI_MAX_FLASH_TYPE) {
    Status = gRT->GetVariable (L"SharedImemBootCfgVal",
               &gQcomTokenSpaceGuid, NULL, &DataSize, &BootDeviceType);
    if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "Failed to get boot device type, %r\n", Status));
    }
  }

  return BootDeviceType;
}

/**
  Linux Loader Application EntryPoint

  @param[in] ImageHandle    The firmware allocated handle for the EFI image.
  @param[in] SystemTable    A pointer to the EFI System Table.

  @retval EFI_SUCCESS       The entry point is executed successfully.
  @retval other             Some error occurs when executing this entry point.

 **/

/* 引导失败的统一处理：面板提示 → 清 unbootable → 跳回主菜单（不进 fastboot）。 */
STATIC VOID
ArmdeckBootFailPrompt (
  IN CONST CHAR8  *Text
  )
{
  CHAR8         Buf[MAX_MSG_SIZE];

  AsciiStrCpyS (Buf, sizeof (Buf), Text);
  gST->ConOut->ClearScreen (gST->ConOut);
  DrawMenuInit ();
  ArmdeckUiMessageShow (ArmdeckMenuLangIsEnglish () ? "Notice" : "提示",
                        ArmdeckUiAccent (BGR_YELLOW), Buf,
                        ArmdeckMenuLangIsEnglish ()
                            ? "Back to the menu in 3 s"
                            : "3 秒后返回菜单");
  gBS->Stall (3 * 1000 * 1000);
}

/* 引导失败 → 提示 + 清 unbootable + 回主菜单（MenuRequested/Alt/Auto 在函数内）。 */
#define ARMDECK_BOOT_FAIL_TO_MENU(txt)                                 \
  do {                                                                 \
    ArmdeckBootFailPrompt (txt);                                       \
    (VOID)ClearUnbootable ();                                          \
    ArmdeckMenuSetOneShotBootSource (ARMDECK_BOOT_SOURCE_ANDROID);      \
    MenuRequested = TRUE;                                              \
    AltBootRequested = FALSE;                                          \
    AutoBootRequested = FALSE;                                         \
    goto boot_menu;                                                    \
  } while (0)

EFI_STATUS EFIAPI  __attribute__ ( (no_sanitize ("safe-stack")))
LinuxLoaderEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  UINT32 BootReason = NORMAL_MODE;
  UINT32 KeyPressed = SCAN_NULL;
  /* SilentMode Boot */
  CHAR8 SilentBootMode = NON_SILENT_MODE;
  /* MultiSlot Boot */
  BOOLEAN MultiSlotBoot = FALSE;
  /* Flashless Boot */
  BOOLEAN FlashlessBoot = FALSE;
  EFI_MEM_CARDINFO_PROTOCOL *CardInfo = NULL;
  /* set ROT, BootState and VBH only once per boot*/
  BOOLEAN SetRotAndBootStateAndVBH = FALSE;
  BOOLEAN FDRDetected = FALSE;
  /* v50: TRUE when the user held volume-down at power-on to ask for the menu. */
  BOOLEAN MenuRequested = FALSE;
  BOOLEAN MenuUsbService = FALSE;
  /* v58: TRUE while the menu owns the fastboot USB stack. Fastboot stays
   * reachable from the ABL menu so a host can flash without rebooting. */
  /* v166: TRUE when the user held volume-up at power-on and the settings page
   * mapped that key to a boot source. Skips the menu and boots it directly. */
  BOOLEAN AltBootRequested = FALSE;
  /* v166: TRUE when the settings page mapped "自动启动" to a boot source and no
   * key was held. Skips the menu and boots that source directly. */
  BOOLEAN AutoBootRequested = FALSE;

  DEBUG ((EFI_D_INFO, "Loader Build Info: %a %a\n", __DATE__, __TIME__));
  DEBUG ((EFI_D_VERBOSE, "LinuxLoader Load Address to debug ABL: 0x%llx\n",
         (UINTN)LinuxLoaderEntry & (~ (0xFFF))));
  DEBUG ((EFI_D_VERBOSE, "LinuxLoaderEntry Address: 0x%llx\n",
         (UINTN)LinuxLoaderEntry));

  /* v51: prove the entry point ran even if everything after it dies silently.
   * Printed to the panel unconditionally, so a black/logo-only screen now
   * means the ABL never got this far. */
  ArmdeckLogEnsureInit ();
  ArmdeckLog ("[ABL] LinuxLoaderEntry b59\n");

  BootStatsSetInitTimeStamp ();

  Status = InitThreadUnsafeStack ();

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Allocate memory for Unsafe Stack: %r\n",
            Status));
    goto stack_guard_update_default;
  }

  StackGuardChkSetup ();

  BootStatsSetTimeStamp (BS_BL_START);

  /* Check if memory card is present; goto flashless if not */
  Status = gBS->LocateProtocol (&gEfiMemCardInfoProtocolGuid, NULL,
                                  (VOID **)&CardInfo);
  if (EFI_ERROR (Status)) {
    FlashlessBootImageAddr = BASE_ADDRESS;
    FlashlessBoot = TRUE;
    /* In flashless boot avoid all access to secondary storage during boot */
    goto flashless_boot;
  }

  // Initialize verified boot & Read Device Info
  Status = DeviceInfoInit ();
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Initialize the device info failed: %r\n", Status));
    goto stack_guard_update_default;
  }

  Status = EnumeratePartitions ();

  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "LinuxLoader: Could not enumerate partitions: %r\n",
            Status));
    goto stack_guard_update_default;
  }

  UpdatePartitionEntries ();
  /*Check for multislot boot support*/
  MultiSlotBoot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");
  if (MultiSlotBoot) {
    DEBUG ((EFI_D_VERBOSE, "Multi Slot boot is supported\n"));
    FindPtnActiveSlot ();
  }

  Status = GetKeyPress (&KeyPressed);
  if (Status == EFI_SUCCESS) {
    /* v299: 从 misc 读回菜单设置 —— UEFI 变量要等 ExitBootServices 才落盘，
     * 重启读不到刚写的值，只有 misc 里的副本可靠。必须在下面用到"长按音量加"
     * 之前、且 UFS 就绪之后完成。 */
    ArmdeckMenuLoadPersistedSettings ();

    /* v50: volume-down asks for the boot menu instead of going straight to
     * fastboot. Without it the device boots Android on its own, like the
     * stock firmware; the menu (and fastboot/recovery/EDL from it) is only
     * reachable by holding volume-down through power-on. "reboot fastboot"
     * still works because GetRebootReason() sets BootIntoFastboot below. */
    if (KeyPressed == SCAN_DOWN)
      MenuRequested = TRUE;
    if (KeyPressed == SCAN_UP) {
      /* v166: 设置页的"长按音量加"配置了来源时，音量加不再进 Recovery，而是直接
       * 启动那个来源（不显示菜单）；没有配置时保持原行为。 */
      ARMDECK_BOOT_SOURCE AltSource = ArmdeckMenuGetHoldVolUpSource ();

      if (AltSource != ARMDECK_BOOT_SOURCE_MAX) {
        ArmdeckMenuSetOneShotBootSource (AltSource);
        AltBootRequested = TRUE;
      } else {
        BootIntoRecovery = TRUE;
      }
    }
    if (KeyPressed == SCAN_ESC)
      RebootDevice (EMERGENCY_DLOAD);
  } else if (Status == EFI_DEVICE_ERROR) {
    DEBUG ((EFI_D_ERROR, "Error reading key status: %r\n", Status));
    goto stack_guard_update_default;
  }

  SetDefaultAudioFw ();

  // check for reboot mode
  Status = GetRebootReason (&BootReason);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Failed to get Reboot reason: %r\n", Status));
    goto stack_guard_update_default;
  }

  switch (BootReason) {
  case FASTBOOT_MODE:
    /* 保留 fastboot 入口（adb reboot bootloader / reboot fastboot）。之前误把
     * 它当成残留 reset reason 忽略，结果进不了 fastboot；实测正常启动时
     * reset reason 就是 0（NORMAL），不会误触发，所以按 overlay 原版恢复。 */
    BootIntoFastboot = TRUE;
    break;
  case RECOVERY_MODE:
    BootIntoRecovery = TRUE;
    break;
  case ALARM_BOOT:
    BootReasonAlarm = TRUE;
    break;
  case DM_VERITY_ENFORCING:
    // write to device info
    Status = EnableEnforcingMode (TRUE);
    if (Status != EFI_SUCCESS)
      goto stack_guard_update_default;
    break;
  case DM_VERITY_LOGGING:
    /* Disable MDTP if it's Enabled through Local Deactivation */
    Status = MdtpDisable ();
    if (EFI_ERROR (Status) && Status != EFI_NOT_FOUND) {
      DEBUG ((EFI_D_ERROR, "MdtpDisable Returned error: %r\n", Status));
      goto stack_guard_update_default;
    }
    // write to device info
    Status = EnableEnforcingMode (FALSE);
    if (Status != EFI_SUCCESS)
      goto stack_guard_update_default;

    break;
  case DM_VERITY_KEYSCLEAR:
    Status = ResetDeviceState ();
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "VB Reset Device State error: %r\n", Status));
      goto stack_guard_update_default;
    }
    break;
  case SILENT_MODE:
    SilentBootMode = SILENT_MODE;
    break;
  case NON_SILENT_MODE:
    SilentBootMode = NON_SILENT_MODE;
    break;
  case FORCED_SILENT:
    SilentBootMode = FORCED_SILENT;
    break;
  case FORCED_NON_SILENT:
    SilentBootMode = FORCED_NON_SILENT;
    break;
  default:
    if (BootReason != NORMAL_MODE) {
      DEBUG ((EFI_D_ERROR,
             "Boot reason: 0x%x not handled, defaulting to Normal Boot\n",
             BootReason));
    }
    break;
  }

  Status = RecoveryInit (&BootIntoRecovery);
  if (Status != EFI_SUCCESS)
    DEBUG ((EFI_D_VERBOSE, "RecoveryInit failed ignore: %r\n", Status));

   if (BootIntoRecovery) {
    Status = DetectFDR (&FDRDetected);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "DetectFDR failed: %r\n", Status));
    }
    if (FDRDetected) {
      DEBUG ((EFI_D_INFO, "LinuxloaderEntry: FDRDetected\n"));
      Status = SetFDRFlag ();
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "SetFDRFlag failed: %r\n", Status));
      }
    }
  }

flashless_boot:
  /* Populate board data required for fastboot, dtb selection and cmd line */
  Status = BoardInit ();
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error finding board information: %r\n", Status));
    return Status;
  }

  DEBUG ((EFI_D_INFO, "KeyPress:%u, BootReason:%u\n", KeyPressed, BootReason));
  DEBUG ((EFI_D_INFO, "Fastboot=%d, Recovery:%d\n",
                                          BootIntoFastboot, BootIntoRecovery));
  DEBUG ((EFI_D_INFO, "SilentBoot Mode:%u\n", SilentBootMode));

  /* 早期参数：一次把本 boot 的输入条件打全，和 ROCKNIX 那种逐行 boot log 对齐，
   * 但用我们自己的字段名。 */
  {
    UINT64  DdrBytes = 0;

    (VOID)GetDdrSize (&DdrBytes);
    ArmdeckLog ("[ABL] param: ddr=0x%Lx keypress=%u bootreason=%u\n",
                DdrBytes, (UINT32)KeyPressed, (UINT32)BootReason);
  }
  ArmdeckLog ("[ABL] param: fastboot=%u recovery=%u alarm=%u\n",
              (UINT32)BootIntoFastboot, (UINT32)BootIntoRecovery,
              (UINT32)BootReasonAlarm);
  ArmdeckLog ("[ABL] param: silent=%u flashless=%u multislot=%u\n",
              (UINT32)SilentBootMode, (UINT32)FlashlessBoot,
              (UINT32)MultiSlotBoot);
  if (!GetVmData ()) {
    DEBUG ((EFI_D_ERROR, "VM Hyp calls not present\n"));
  }

  /* b515: 不再进 fastboot 界面。所有 fastboot 请求（adb reboot bootloader /
   * fastboot reboot bootloader / 菜单「重启…→Fastboot」）都拦截回 ABL 主菜单。
   * 主菜单本来就会在后台起 fastboot USB 栈，主机仍然能 fastboot devices / flash。 */
  if (BootIntoFastboot) {
    ArmdeckLog ("[ABL] cfg: fastboot request -> ABL menu\n");
    BootIntoFastboot = FALSE;
    MenuRequested = TRUE;
  }

  if (BootIntoFastboot) {
      goto fastboot;
  }
  else {
  boot_menu: ;
    /* ArmDeck: one-shot reboot-to-android from misc BCB. Override keys,
     * auto-boot setting and reset reason for this boot only. */
    if (gArmdeckBootAndroid) {
      ArmdeckLog ("[ABL] boot: misc reboot-to-android override\n");
      BootIntoFastboot = FALSE;
      BootIntoRecovery = FALSE;
      BootReasonAlarm = FALSE;
      MenuRequested = FALSE;
      AltBootRequested = FALSE;
      AutoBootRequested = FALSE;
    }
    BootInfo Info = {0};
    Info.MultiSlotBoot = MultiSlotBoot;
    /* b497: LoadImageAndAuth 用 Info.Pname 找分区（"boot_a"/"boot_b"）。
     * 移植时这条赋值丢了 -> Pname 为空 -> avb 判不出 slot 后缀 ->
     * EFI_INVALID_PARAMETER -> "系统镜像加载/校验失败"。 */
    {
      Slot CurSlotName = GetCurrentSlotSuffix ();

      StrnCpyS (Info.Pname, ARRAY_SIZE (Info.Pname), L"boot",
                StrLen (L"boot") + 1);
      if (MultiSlotBoot && (CurSlotName.Suffix[0] != L'\0')) {
        StrnCatS (Info.Pname, ARRAY_SIZE (Info.Pname), CurSlotName.Suffix,
                  StrLen (CurSlotName.Suffix));
      }
      ArmdeckLog ("[ABL] sys: pname=%a\n", "set");
    }
    Info.BootIntoRecovery = BootIntoRecovery;
    Info.BootReasonAlarm = BootReasonAlarm;
    Info.FlashlessBoot = FlashlessBoot;
    Info.SilentBootMode = SilentBootMode;
  #if HIBERNATION_SUPPORT_NO_AES
    BootIntoHibernationImage (&Info, &SetRotAndBootStateAndVBH);
  #endif

    /* b378: ESP 启动失败会置一次性"下次开机进菜单"标记，这里消费掉并强制进
     * 菜单（不按键也能进），避免失败重启后又直接进 Android。 */
    /* b378(consume force-menu) not ported to this tree. */

    /* v50: only show the menu when volume-down was held at power-on. The rest
     * of the time the device goes straight to Android, which is what the stock
     * firmware does; the menu never continues on its own, so waiting in it
     * would look like a hung boot. */
    /* v166: 设置页的"自动启动"配置了来源时，不按任何键就直接走那个来源并跳过
     * 菜单。显式的 reboot 请求（fastboot/recovery/EDL）和闹钟启动优先，不被
     * 覆盖；音量加/音量下已经表态时也不再干预。 */
    if (!gArmdeckBootAndroid &&
        !MenuRequested && !AltBootRequested && !BootIntoRecovery &&
        !BootReasonAlarm && BootReason == NORMAL_MODE) {
      ARMDECK_BOOT_SOURCE AutoSource;

    ArmdeckMenuLoadPersistedSettings ();

    /* b375: 这里 UFS 已就绪、菜单还没画 —— 顺便恢复「启动 ESP」的选定（读 misc，
     * 幂等）。之后主菜单绘制只用内存状态，不再碰 UFS，所以既能显示真实路径又
     * 不会卡菜单（b371 就是在菜单每帧绘制时才读 misc 才卡的）。 */
    BootEspRestoreSelection ();
      AutoSource = ArmdeckMenuGetAutoBootSource ();

      ArmdeckLog ("[ABL] cfg: auto source=%u\n", (UINT32)AutoSource);
      if (AutoSource != ARMDECK_BOOT_SOURCE_MAX) {
        ArmdeckMenuSetOneShotBootSource (AutoSource);
        AutoBootRequested = TRUE;
        ArmdeckLog ("[ABL] cfg: one-shot -> %u\n",
                    (UINT32)ArmdeckMenuGetBootSource ());
      } else {
        /* v304: "自动启动：ABL" —— 不自动引导，停在这个菜单里等用户按键。 */
        ArmdeckLog ("[ABL] cfg: auto = ABL menu\n");
        MenuRequested = TRUE;
      }
    }

    if (MenuRequested || AltBootRequested || AutoBootRequested) {
      if (MenuRequested) {
        /* b381: 进主菜单前再恢复一次「启动 ESP」的选定 —— 主菜单要画它的路径
         * 标签。此时 UFS 已就绪（上面 LoadPersistedSettings 已成功读过 misc），
         * 之前那次（按键刚判完）可能因 misc 分区还没枚举出来而失败。 */
        BootEspRestoreSelection ();

        /* b476: 先把 SD 卡唤醒（含 ConnectController 风暴）做完，再起
         * fastboot。子菜单之后只做 FAT 挂载/扫描，不再 ConnectController，
         * 不会把运行中的 USB 设备栈搞挂（症状：子菜单里 fastboot 能连上、
         * 命令却全部超时）。
         * b484: 这一步必须排在画主菜单之前 —— 右侧「设备信息」卡里的 SD 容量
         * 读的是 mSdXblBytes，以前菜单先画、SD 后唤醒，第一屏永远显示 "-"，
         * 要进一次子菜单再回来才有值。 */
        (VOID)ArmdeckSdBringUp ();

        DisplayVerifiedBootMainMenu ();

        /* v58: bring up the fastboot USB stack alongside the menu, so the host
         * can still run "fastboot devices"/"fastboot flash" while the device
         * sits in the ABL menu. WaitForExitKeysDetection() services it; both the
         * key timer and the USB stack run off the same event loop, so the menu
         * stays responsive. */
        /* b202：恢复菜单 fastboot 起/停（与 b127 一致）。 */
        /* b390: 曾为定位卡死临时固定 FALSE；b409 恢复 —— 说明卡底栏（换项
         * 重画）问题已修，菜单里的 fastboot 由 WaitForExitKeysDetection()
         * 的事件循环服务。启动失败也不影响菜单（下面按成功与否决定 Stop）。 */
        MenuUsbService = (FastbootUsbDeviceStart () == EFI_SUCCESS);
        if (MenuUsbService) {
          StoreRootDeviceType ();
        }
        /* b386: USB 栈起来了，右上角状态从"未启用"变"等待连线"（只重画 header）。 */
        ArmdeckUiRefreshUsbStatus ();

        WaitForExitKeysDetection ();

        if (MenuUsbService) {
          /* b204：只 FreeBuffers，不调 FastbootCmdsUnInit()（它会
           * UsbDeviceProtocol->Stop()，踩坑 #8 → 撤销内核要的 USB 状态）。 */
          FastbootUsbDeviceStop ();
        }

        /* 菜单返回后不再立刻关旋转 —— 让后面的 [ABL] 文字日志（boot 源、
         * ESP 尝试等）继续按旋转后的方向输出。真正要加载系统镜像/交接内核时
         * 才关（见下面 LoadImageAndAuth 前）。ESP 链式加载自己会在跳 GRUB 前
         * 关（ArmdeckEspBrowse.c）。 */

        ArmdeckLogMark (ARMDECK_STEP_MENU_RETURNED, 0);
      }

      switch (ArmdeckMenuGetBootSource ()) {
      case ARMDECK_BOOT_SOURCE_ESP:
        ArmdeckLog ("[ABL] boot: EFI chainload path\n");
        ArmdeckLogMark (ARMDECK_STEP_ESP_ATTEMPT, 0);
        Status = BootESP ();
        /* v306: 从 GRUB 切回 Android 的接口。
         *
         * GRUB 是这里用 StartImage() 起来的，所以它主动退出（GRUB 里的 `exit`
         * 命令会调 Exit(image_handle, EFI_SUCCESS)）时，控制权就回到这里，
         * BootESP() 返回 EFI_SUCCESS。那就继续往下走 Android 引导 ——
         * 不需要任何持久化标志，GRUB 只要 `exit` 即可。
         *
         * 真失败（找不到 ESP 镜像、StartImage 报错）在 BootESP 内部已经打印提示、
         * 等按键并 RebootDevice，不会带错误码返回；这里仍然保留 fastboot 兜底。 */
        if (Status == EFI_SUCCESS) {
          ArmdeckLog ("[ABL] boot: ESP app exited on its own, "
                      "continuing to Android\n");
          break;
        }
        ArmdeckLog ("[ABL] boot: EFI chainload failed %r, back to menu\n",
                    Status);
        ARMDECK_BOOT_FAIL_TO_MENU (ArmdeckMenuLangIsEnglish ()
            ? "Failed to start ESP app. Back to menu."
            : "启动 ESP 失败，返回主菜单");
      case ARMDECK_BOOT_SOURCE_LAST:
      {
        CONST CHAR8 *Err;

        ArmdeckLog ("[ABL] boot: last-boot entry\n");
        Status = ArmdeckBootEntriesBootLast ();
        ArmdeckLog ("[ABL] boot: last-boot returned %r\n", Status);
        if (!EFI_ERROR (Status)) {
          break;
        }
        /* 自动启动失败：显示「上次启动」的具体错误，然后进 ABL 菜单。
         * 不设置 one-shot=Android，避免失败后自动回退到 Android。 */
        Err = ArmdeckBootEntriesLastError ();
        if ((Err != NULL) && (Err[0] != '\0')) {
          ArmdeckBootFailPrompt (Err);
        } else {
          CHAR8 Msg[96];
          AsciiSPrint (Msg, sizeof (Msg), "Last boot failed (0x%x)",
                       (UINT32)Status);
          ArmdeckBootFailPrompt (Msg);
        }
        MenuRequested = TRUE;
        AltBootRequested = FALSE;
        AutoBootRequested = FALSE;
        goto boot_menu;
      }
      default:
        ArmdeckLog ("[ABL] boot: system (Android) path\n");
        break;
      }
    }

    ArmdeckLogMark (ARMDECK_STEP_LOADIMG_ENTER, 0);
    /* v305: "日志写到SD卡"开着时，把目前为止的整段引导日志写进卡上的
     * ABLLOG.TXT（这是进 Android 前的最后一份快照）。默认关闭，函数自己
     * 会先检查开关，关着就直接返回。 */
    /* ROCKNIX calls this as LoadImageAndAuth(&Info, FALSE, 0, NULL). The BCC
     * parameter is an output only reachable through PopulateBccParams() when
     * Info->HasPvmFw is set, and that requires the PVMFW_BCC build define this
     * image does not have, so NULL is what ROCKNIX passes and what the rest of
     * the hand-off here already behaves like. */
    ArmdeckLog ("[ABL] sys: LoadImageAndAuth ...\n");
    /* 加载系统镜像 / 交接内核要真实面板几何，这里才把旋转关掉；上面的日志
     * 之前都保持旋转方向输出。失败回菜单时菜单会重新挂上旋转。 */
    GopRotateDisable ();
    Status = LoadImageAndAuth (&Info, FALSE, SetRotAndBootStateAndVBH
  #ifndef USE_DUMMY_BCC
                               , NULL
  #endif
                              );
    if (Status != EFI_SUCCESS) {
      ArmdeckLog ("[ABL] sys: LoadImageAndAuth failed %r, back to menu\n",
                  Status);
      ArmdeckLogMark (ARMDECK_STEP_LOADIMG_FAIL, (UINT64)Status);
      DEBUG ((EFI_D_ERROR, "LoadImageAndAuth failed: %r\n", Status));
      {
        CHAR8 Msg[192];
        CONST CHAR8 *SlotName;

        /* b498/b500: 把 EFI_STATUS / AVB 进度 / 槽位属性打到屏幕上。 */
        extern UINT32 gArmdeckAvbResult;
        extern UINT32 gArmdeckAvbSlotData;
        extern UINT32 gArmdeckAvbVer;
        extern UINT32 gArmdeckAvbStep;
        extern UINT32 gArmdeckAvbHdr;
        extern UINT32 gArmdeckAvbVb;
        extern UINT32 gArmdeckSlotActive;
        extern UINT32 gArmdeckSlotVerdict;
        extern UINT64 gArmdeckSlotAttrA;
        extern UINT64 gArmdeckSlotAttrB;

        SlotName = (gArmdeckSlotActive == 0) ? "_a"
                 : ((gArmdeckSlotActive == 1) ? "_b" : "?");

        AsciiSPrint (Msg, sizeof (Msg),
                     "LA 0x%x  avbver=%u step=%u\n"
                     "avb=%u sd=%u hdr=%u vb=%u\n"
                     "slot=%a vd=%u attr A=%lx B=%lx",
                     (UINT32)Status, gArmdeckAvbVer, gArmdeckAvbStep,
                     gArmdeckAvbResult, gArmdeckAvbSlotData,
                     gArmdeckAvbHdr, gArmdeckAvbVb,
                     SlotName, gArmdeckSlotVerdict,
                     gArmdeckSlotAttrA, gArmdeckSlotAttrB);
        ARMDECK_BOOT_FAIL_TO_MENU (Msg);
      }
    }
    ArmdeckLog ("[ABL] sys: image ready, handing off to kernel\n");
    ArmdeckLogMark (ARMDECK_STEP_LOADIMG_OK, 0);

    ArmdeckLogMark (ARMDECK_STEP_BOOTLINUX_ENTER, 0);
    BootLinux (&Info);
    /* BootLinux does not return on success. Reaching here means the hand-off
     * failed; record it so the next boot can show where it stopped. */
    ArmdeckLog ("[ABL] BootLinux returned unexpectedly, back to menu\n");
    ARMDECK_BOOT_FAIL_TO_MENU (ArmdeckMenuLangIsEnglish ()
        ? "Kernel handoff failed. Back to menu."
        : "内核交接失败，返回主菜单");
  }

fastboot:
  ArmdeckLogMark (ARMDECK_STEP_FASTBOOT, 0);
#ifdef AUTO_VIRT_ABL
  DEBUG ((EFI_D_INFO, "Rebooting the device.\n"));
  RebootDevice (NORMAL_MODE);
#endif
  if (FlashlessBoot) {
    DEBUG ((EFI_D_ERROR, "No fastboot support for flashless chipsets,"
                               " Infinte loop\n"));
    while (1);
  }
  DEBUG ((EFI_D_INFO, "Launching fastboot\n"));
  Status = FastbootInitialize ();
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to Launch Fastboot App: %d\n", Status));
    /* b389: 失败不能只停在开机 logo 上（看起来就是"进不去 fastboot"）。
     * 画一张消息页说明原因，给用户一个明确的下一步。
     * 注意：FastbootInitialize 失败时 DisplayFastbootMenu/DrawMenuInit 可能
     * 还没跑过，先把显示链路初始化好再画。 */
    DrawMenuInit ();
    ArmdeckUiMessageShow (
        "FASTBOOT", ArmdeckUiAccent (BGR_RED),
        ArmdeckMenuLangIsEnglish ()
            ? "Fastboot failed to start (USB device stack). Power-cycle the "
              "device and try again."
            : "Fastboot 启动失败（USB 设备栈没有起来）。请长按电源键关机后重试。",
        ArmdeckMenuLangIsEnglish () ? "Device needs a restart"
                                    : "设备需要重启");
    gBS->Stall (5 * 1000 * 1000);
    goto stack_guard_update_default;
  }

stack_guard_update_default:
  /*Update stack check guard with defualt value then return*/
  __stack_chk_guard = DEFAULT_STACK_CHK_GUARD;

  DeInitThreadUnsafeStack ();

  return Status;
}
