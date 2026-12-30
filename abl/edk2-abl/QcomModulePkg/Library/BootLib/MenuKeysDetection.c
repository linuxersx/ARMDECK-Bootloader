/* Copyright (c) 2016-2020, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 * * Redistributions of source code must retain the above copyright
 *  notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above
 * copyright notice, this list of conditions and the following
 * disclaimer in the documentation and/or other materials provided
 *  with the distribution.
 *   * Neither the name of The Linux Foundation nor the names of its
 * contributors may be used to endorse or promote products derived
 * from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
 * OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Changes from Qualcomm Innovation Center are provided under the following license:
 *
 * Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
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
 *   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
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
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/DeviceInfo.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/FastbootMenu.h>
#include <Library/KeyPad.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/Recovery.h>
#include <Library/ShutdownServices.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UnlockMenu.h>
#include <Library/BootLinux.h>
#include <Library/ArmLib.h>
#include <Library/VerifiedBootMenu.h>
#include <Library/ArmdeckInfo.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckEspBrowse.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/ArmdeckUsbHost.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckModel.h>
#include <Library/ArmdeckRebootMenu.h>
#include <Library/ArmdeckUninstall.h>
#include <Library/ArmdeckBootEntries.h>
#include <Library/ArmdeckGamepad.h>
#include <Library/BootESP.h>
#include <Library/Board.h>
#include <FastbootLib/FastbootMain.h>
#include <Uefi.h>

#include <Protocol/EFIVerifiedBoot.h>

STATIC UINT64 StartTimer;
STATIC EFI_EVENT CallbackKeyDetection;

/* 「回主菜单」类动作（CONTINUE / 启动 ESP）是在按键定时器事件的通知函数
 * （MenuKeysHandler，TPL_CALLBACK，其上层栈帧就是 EDK2 的事件分发器）里发出的。
 * 在那里直接 gBS->CloseEvent() 掉"正在被派发的这个定时器事件"会破坏事件/定时器
 * 记账（见 docs/b138黑屏根因分析.md 与 VerifiedBootMenuRedrawMenu 的说明）。
 * 所以通知里只置这个请求标记，真正的销毁留给 WaitForExitKeysDetection()
 * （已经回到 TPL_APPLICATION 的普通调用上下文）。 */
STATIC BOOLEAN KeyDetectExitRequested;

/* b414: 主菜单等待策略。
 *   1（默认）= 20ms 周期定时器把 ArmCallWFI() 唤醒：两次轮询之间 CPU 真正睡眠；
 *   0        = 旧的 10ms 自旋（MicroSecondDelay），仅用于对比/回退。
 * 改这一个宏即可恢复忙等。 */
#ifndef ARMDECK_MENU_IDLE_WFI
#define ARMDECK_MENU_IDLE_WFI 1
#endif

/* 菜单轮询周期（ms）：USB 事件/右上角状态/说明卡重画。20ms 在“响应不劣化”
 * 与“CPU 不空转”之间取平衡；不要超过 50ms（按键/说明卡会变迟钝）。 */
#define ARMDECK_MENU_POLL_MS 20

#if ARMDECK_DESC_BISECT
/* b405 bisect：换项后的说明卡重画请求。按键通知里只置位，真正的绘制在应用
 * 上下文（WaitForExitKeysDetection 的轮询）里做。默认 0（静态卡）不参与。 */
STATIC BOOLEAN NeedDescRepaint;

VOID
ArmdeckMenuRequestDescRepaint (VOID)
{
  NeedDescRepaint = TRUE;
}

BOOLEAN
ArmdeckMenuConsumeDescRepaint (VOID)
{
  BOOLEAN Pending = NeedDescRepaint;

  NeedDescRepaint = FALSE;
  return Pending;
}
#endif

typedef VOID (*Keys_Action_Func) (OPTION_MENU_INFO *gMsgInfo);

/* Device's action when the volume or power key is pressed
 * Up_Action_Func:   The device's action when the volume up key is pressed
 * Down_Action_Func: The device's action when the volume down key is pressed
 * Enter_Action_Func: The device's action when the power up key is pressed
 */
typedef struct {
  Keys_Action_Func Up_Action_Func;
  Keys_Action_Func Down_Action_Func;
  Keys_Action_Func Enter_Action_Func;
} PAGES_ACTION;

/* Exit the key's detection */
VOID ExitMenuKeysDetection (VOID)
{
  if (IsEnableDisplayMenuFlagSupported ()) {
    /* Close the timer and event */
    if (CallbackKeyDetection) {
      gBS->SetTimer (CallbackKeyDetection, TimerCancel, 0);
      gBS->CloseEvent (CallbackKeyDetection);
      CallbackKeyDetection = NULL;
    }
    DEBUG ((EFI_D_VERBOSE, "Exit key detection timer\n"));

    /* Clear the screen */
    gST->ConOut->ClearScreen (gST->ConOut);

    /* Show boot logo */
    RestoreBootLogoBitBuffer ();
  }
}

/* Waiting for exit the menu keys' detection
 * The CallbackKeyDetection would be null when the device is timeout
 * or the user chooses to exit keys' detection.
 * Clear the screen and show the penguin on the screen
 */
VOID WaitForExitKeysDetection (VOID)
{
  if (IsEnableDisplayMenuFlagSupported ()) {
#if ARMDECK_MENU_IDLE_WFI
    EFI_EVENT  PollTimer = NULL;
    EFI_STATUS TimerStatus;

    /* b414: 周期定时器只负责"把 WFI 叫醒"，不挂通知回调（回调会跑在定时器
     * 中断的派发里，没必要）。20ms 一次 → 主循环 50Hz。 */
    TimerStatus = gBS->CreateEvent (EVT_TIMER, TPL_APPLICATION, NULL, NULL,
                                    &PollTimer);
    if (!EFI_ERROR (TimerStatus) && (PollTimer != NULL)) {
      TimerStatus = gBS->SetTimer (PollTimer, TimerPeriodic,
                                   (UINT64)ARMDECK_MENU_POLL_MS * 10000);
      if (EFI_ERROR (TimerStatus)) {
        gBS->CloseEvent (PollTimer);
        PollTimer = NULL;
      }
    } else {
      PollTimer = NULL;
    }
#endif

    /* Waiting for exit menu keys detection if there is no any usr action
    * otherwise it will do the action base on the keys detection event
    */
    while (CallbackKeyDetection && !KeyDetectExitRequested) {
      /* 手柄 RX 高频轮询并锁存边沿：快速按下不会卡在 50ms 按键定时器之间。 */
      ArmdeckGamepadService ();
      /* 菜单期间持续服务 fastboot USB 栈。 */
      HandleUsbEvents ();
      /* b412: USB 插拔后刷新右上角 "USB FASTBOOT" 三态。函数内部只有状态
       * 文本变化时才重画 header（未变化时几乎零开销）。必须在应用上下文，
       * 不能放回 500ms 按键通知里。 */
      ArmdeckUiRefreshUsbStatus ();
      /* b415: ESP/机型页的窗口滚动也只在这里画（按键通知里只置标志）。 */
      ArmdeckEspServiceRepaint ();
      ArmdeckModelServiceRepaint ();
#if ARMDECK_DESC_BISECT
      /* b405 bisect：说明卡重画在这里（应用上下文）消费，不在按键通知里做。 */
      if (ArmdeckMenuConsumeDescRepaint ()) {
        ArmdeckUiRedrawDesc ();
      }
#endif
#if ARMDECK_MENU_IDLE_WFI
      if (PollTimer != NULL) {
        /* 空闲 → WFI 睡眠。20ms 定时器中断（或按键/USB 中断）会把它叫醒；
         * 醒来后本轮继续，下次循环再 HandleUsbEvents()。 */
        ArmCallWFI ();
        (VOID)gBS->CheckEvent (PollTimer);   /* 消费掉本次定时器信号 */
      } else {
        /* 定时器创建失败：退回旧的 10ms 忙等，保证功能不受影响。 */
        MicroSecondDelay (10000);
      }
#else
      MicroSecondDelay (10000);
#endif
    }

#if ARMDECK_MENU_IDLE_WFI
    if (PollTimer != NULL) {
      gBS->SetTimer (PollTimer, TimerCancel, 0);
      gBS->CloseEvent (PollTimer);
    }
#endif

    /* 退出请求是在定时器事件通知里置的；这里已经回到应用上下文，才真正把
     * 事件销毁（不在通知函数里 CloseEvent）。 */
    if (KeyDetectExitRequested) {
      KeyDetectExitRequested = FALSE;
      ExitMenuKeysDetection ();
    }
  }
}

STATIC VOID
UpdateDeviceStatus (OPTION_MENU_INFO *MsgInfo, INTN Reason)
{
  CHAR8 FfbmPageBuffer[FFBM_MODE_BUF_SIZE] = "";
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_GUID Ptype = gEfiMiscPartitionGuid;
  MemCardType CardType = UNKNOWN;

  /* Clear the screen：主菜单行内「启动选项」下拉只叠加浮层，不能清屏，否则
   * 会把主菜单擦成黑底。 */
  if (Reason != ARMDECK_BOOT_OPTIONS) {
    gST->ConOut->ClearScreen (gST->ConOut);
  }

  CardType = CheckRootDeviceType ();

  switch (Reason) {
  case RECOVER:
    if (MsgInfo->Info.MenuType == DISPLAY_MENU_UNLOCK ||
        MsgInfo->Info.MenuType == DISPLAY_MENU_LOCK ||
        MsgInfo->Info.MenuType == DISPLAY_MENU_LOCK_CRITICAL ||
        MsgInfo->Info.MenuType == DISPLAY_MENU_UNLOCK_CRITICAL)
      ResetDeviceUnlockStatus (MsgInfo->Info.MenuType);

    RebootDevice (RECOVERY_MODE);
    break;
  case RESTART:
    RebootDevice (NORMAL_MODE);
    break;
  case POWEROFF:
    ShutdownDevice ();
    break;
  case FASTBOOT:
    /* 菜单里已不再提供 bootloader 项；保留这段只为兼容旧页面动作。 */
    RebootDevice (FASTBOOT_MODE);
    break;
  case BOOT_EDL:
    /* 重启到 EDL（高通紧急下载模式 9008，刷机用） */
    RebootDevice (EMERGENCY_DLOAD);
    break;
  case CONTINUE:
    /* 「启动系统」直接走「启动选项」当前选中的项目：
     * Android -> 正常启动；Linux/EFI/已选文件 -> 原来的「上次启动」直启路径。 */
    {
      ARMDECK_BOOT_SELECTION Sel = ArmdeckBootOptionsSelection ();

      if (Sel == ARMDECK_BOOT_SELECTION_LAST) {
        ArmdeckMenuSetOneShotBootSource (ARMDECK_BOOT_SOURCE_LAST);
      } else {
        ArmdeckMenuSetOneShotBootSource (ARMDECK_BOOT_SOURCE_ANDROID);
      }
      KeyDetectExitRequested = TRUE;
    }
    break;
  case BACK:
    VerifiedBootMenuShowScreen (MsgInfo, MsgInfo->LastMenuType);
    StartTimer = GetTimerCountms ();
    break;
  case FFBM:
    AsciiSPrint (FfbmPageBuffer, sizeof (FfbmPageBuffer), "ffbm-00");
    if (CardType == NAND) {
      Status = GetNandMiscPartiGuid (&Ptype);
    }
    if (Status == EFI_SUCCESS) {
      WriteToPartition (&Ptype, FfbmPageBuffer, sizeof (FfbmPageBuffer));
    }
    RebootDevice (NORMAL_MODE);
    break;
  case QMMI:
    AsciiSPrint (FfbmPageBuffer, sizeof (FfbmPageBuffer), "qmmi");
    if (CardType == NAND) {
      Status = GetNandMiscPartiGuid (&Ptype);
    }
    if (Status == EFI_SUCCESS) {
      WriteToPartition (&Ptype, FfbmPageBuffer, sizeof (FfbmPageBuffer));
    }
    RebootDevice (NORMAL_MODE);
    break;
  case ALTERNATESLOT:
    /* Force to boot from alternate slot */
    Status = HandleActiveSlotUnbootable (TRUE);
    DEBUG ((EFI_D_WARN,
          "Reset unbootable slots failed enter fastboot mode\n"));
    break;
  case ARMDECK_SETTINGS:
    /* 主菜单「设置」：显示设置页。 */
    ArmdeckMenuShowSettingsScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_TOGGLE_DEBUGLOG:
    ArmdeckMenuCycleDebugLog ();
    ArmdeckMenuShowSettingsScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_TOGGLE_AUTOBOOT:
    ArmdeckMenuCycleAutoBoot ();
    ArmdeckMenuShowSettingsScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_TOGGLE_HOLDVOLUP:
    ArmdeckMenuCycleHoldVolUp ();
    ArmdeckMenuShowSettingsScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_TOGGLE_SLOT:
    ArmdeckMenuToggleActiveSlot ();
    ArmdeckMenuShowSettingsScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_TOGGLE_SDLOG:
    ArmdeckMenuCycleSdLog ();
    ArmdeckMenuShowSettingsScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_TOGGLE_LANG:
    /* 主菜单「切换语言」：切换并持久化（NV + misc）后重绘主菜单。 */
    ArmdeckMenuCycleLanguage ();
    VerifiedBootMenuRedrawMenu (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_REBOOT_MENU:
    /* b383: 主菜单「重启…」→ 单选弹框（真正的重启动作还是上面的
     * RESTART/RECOVER/FASTBOOT/BOOT_EDL）。 */
    ArmdeckRebootMenuShowScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_INFO:
    /* 主菜单「系统信息」：显示系统信息页。 */
    ArmdeckInfoShowScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_ESP_BOOT:
    /* 「启动 ESP」：启动用户先前在 ESP 浏览器里选定的镜像；没有选定过时
     * BootESP() 仍会按默认路径 \EFI\BOOT\BOOTAA64.EFI 搜索。 */
    ArmdeckMenuSetOneShotBootSource (ARMDECK_BOOT_SOURCE_ESP);
    if (MsgInfo->LastMenuType == DISPLAY_MENU_FASTBOOT) {
      RebootDevice (NORMAL_MODE);
      break;
    }
    /* 只请求退出：真正的按键事件销毁放到 WaitForExitKeysDetection()
     * （应用上下文）里做，避免在自己的定时器通知里 CloseEvent 自己。 */
    KeyDetectExitRequested = TRUE;
    break;
  case ARMDECK_ESP_BROWSE:
    /* 旧「浏览 ESP」入口：保留给兼容路径，主菜单已改成「启动选项」。 */
    ArmdeckMenuShowEspFileScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_AUTOBOOT_MAIN:
    /* 主菜单「自动启动」：Android / ABL菜单 / 上次启动 循环并持久化。 */
    ArmdeckMenuCycleAutoBoot ();
    VerifiedBootMenuRedrawMenu (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_BOOT_OPTIONS:
    /* 主菜单「启动选项」：行内下拉控件，点开后在控件下方弹出小浮层（UI 预览）。 */
    ArmdeckBootOptionsInlineOpen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_BOOT_PICK:
    /* 选中 Linux/EFI 条目：直接从菜单动作启动，和「浏览分区文件」同一条路径。
     * 不再走 KeyDetectExitRequested -> LinuxLoader 的延迟路径（那条路径
     * ExitMenuKeysDetection 后 EFI 黑屏）。 */
    ArmdeckBootOptionsBootNow (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_BOOT_ANDROID:
    ArmdeckMenuSetOneShotBootSource (ARMDECK_BOOT_SOURCE_ANDROID);
    KeyDetectExitRequested = TRUE;
    break;
  case ARMDECK_BOOT_BROWSE:
    ArmdeckMenuShowEspFileScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_UNINSTALL:
    /* 「卸载内部储存Linux」：先进分区列表页，确认看清楚了再继续。 */
    ArmdeckMenuShowUninstallListScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_UNINSTALL_GO:
    /* 列表页「继续卸载」→ 二次确认页。 */
    ArmdeckMenuShowUninstallScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_UNINSTALL_CONFIRM:
    /* 二次确认：删 userdata 之后的分区 + 扩展 userdata + 重启（不可逆）。 */
    ArmdeckUninstallCfw ();
    break;
  case ARMDECK_MODEL_SELECT:
    /* 「选择机型(ROCKNIX兼容)」：扫描 \boot\grub\*.dtb 并列出 model。 */
    ArmdeckModelShowScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_MODEL_PICK:
    /* 机型列表里选中当前行（存 NV）。 */
    ArmdeckModelPickAction (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_ESP_DIR:
  case ARMDECK_ESP_UP:
  case ARMDECK_ESP_FILE:
  case ARMDECK_ESP_VOLSEL:
    /* 浏览器自己负责选卷、下钻目录、向上返回、回卷列表、启动选中镜像，并按需
     * 重绘页面。这段运行在 MenuKeysHandler 内部，所以只重绘页面，绝不重绘按键
     * 事件。 */
    ArmdeckMenuEspAction (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_BACK:
    /* 从子页返回主菜单（只重绘，不重建按键事件）。b383: 「重启…」弹框的
     * 「返回」也走这里 —— 先把弹框的 STATIC 状态和图形层页缓存清干净，再重画
     * 主菜单，避免下次进弹框继承旧的高亮/说明卡。 */
    ArmdeckRebootMenuReset ();
    ArmdeckSdSetBlockIo (NULL);
    VerifiedBootMenuRedrawMenu (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_CLEAR_QMMI:
    {
      BOOLEAN Cleared = ArmdeckMiscClearQmmi ();
      BOOLEAN En      = ArmdeckMenuLangIsEnglish ();

      ArmdeckUiMessageShow (
          "QMMI", ArmdeckUiAccent (BGR_GREEN),
          Cleared ? (En ? "QMMI/FFBM flag in misc cleared."
                        : "已清除 misc 里的 QMMI/FFBM 标记。")
                  : (En ? "No QMMI/FFBM flag in misc."
                        : "misc 里没有 QMMI/FFBM 标记。"),
          En ? "3 s -> settings" : "3 秒后返回设置");
      gBS->Stall (3 * 1000 * 1000);
      ArmdeckMenuShowSettingsScreen (MsgInfo);
      StartTimer = GetTimerCountms ();
      break;
    }
  case ARMDECK_RESET_DEFAULTS:
    /* 设置页「还原ABL为默认状态」：先显示二次确认页，避免误触。 */
    ArmdeckMenuShowResetScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  case ARMDECK_RESET_CONFIRM:
    /* 二次确认：清 misc + 删 ABL NV + 内存态复位，然后回设置页。
     * （取消项用现有的 ARMDECK_SETTINGS 动作，回设置页。） */
    ArmdeckMenuResetToDefaults ();
    ArmdeckMenuShowSettingsScreen (MsgInfo);
    StartTimer = GetTimerCountms ();
    break;
  }
}

STATIC VOID
UpdateBackground (OPTION_MENU_INFO *MenuInfo,
                  UINT32 LastIndex,
                  UINT32 CurentIndex)
{
  extern UINT32 mArmdeckMainMenuSel;

  /* 防御：下标/计数若被污染越界，绝不越界读 OptionItems[]。 */
  if (MenuInfo->Info.OptionNum == 0) {
    return;
  }
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_MORE_OPTION) {
    mArmdeckMainMenuSel = CurentIndex;
  }
  if (LastIndex >= MenuInfo->Info.OptionNum) {
    LastIndex = 0;
  }
  if (CurentIndex >= MenuInfo->Info.OptionNum) {
    CurentIndex = 0;
  }

  /* 先重画旧/新两行（+滚动条）；有每项描述的页面再请求说明卡重画。 */
  ArmdeckUiHighlightRows (LastIndex, CurentIndex);
#if ARMDECK_DESC_BISECT
  /* b409: 所有列表页都请求；渲染层用 mDescValid 判断本页有没有每项描述，
   * 没有（只有 PageDesc）就直接忽略，不重画。 */
  ArmdeckMenuRequestDescRepaint ();
#endif
}

/* Update select option's background when volume up key is pressed */
STATIC VOID
MenuVolumeUpFunc (OPTION_MENU_INFO *MenuInfo)
{
  UINT32 OptionItem = 0;

  if (ArmdeckBootOptionsInlineActive ()) {
    ArmdeckBootOptionsInlineScroll (-1);
    return;
  }
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_MODEL) {
    ArmdeckModelScroll (MenuInfo, -1);
    return;
  }
  /* b485: 系统信息页是纯卡片，没有选项；装不下时音量键滚动。 */
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_INFO) {
    ArmdeckInfoScroll (-1);
    return;
  }
  if (MenuInfo->Info.OptionNum == 0) {
    return;
  }

  UINT32 LastIndex = MenuInfo->Info.OptionIndex;
  /* b418: 环绕/边界统一走菜单核心（UiSelStep），行为与 b417 一致。 */
  UINT32 CurentIndex = ArmdeckUiOptionStep (MenuInfo->Info.OptionNum,
                                            LastIndex, -1);

  MenuInfo->Info.OptionIndex = CurentIndex;
  OptionItem = MenuInfo->Info.OptionItems[CurentIndex];

  (VOID)OptionItem;
  UpdateBackground (MenuInfo, LastIndex, CurentIndex);
}

/* Update select option's background when volume down key is pressed */
STATIC VOID
MenuVolumeDownFunc (OPTION_MENU_INFO *MenuInfo)
{
  UINT32 OptionItem = 0;

  if (ArmdeckBootOptionsInlineActive ()) {
    ArmdeckBootOptionsInlineScroll (1);
    return;
  }
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_MODEL) {
    ArmdeckModelScroll (MenuInfo, 1);
    return;
  }
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_INFO) {
    ArmdeckInfoScroll (1);
    return;
  }
  if (MenuInfo->Info.OptionNum == 0) {
    return;
  }

  UINT32 LastIndex = MenuInfo->Info.OptionIndex;
  /* b418: 环绕/边界统一走菜单核心（UiSelStep），行为与 b417 一致。 */
  UINT32 CurentIndex = ArmdeckUiOptionStep (MenuInfo->Info.OptionNum,
                                            LastIndex, 1);

  MenuInfo->Info.OptionIndex = CurentIndex;
  OptionItem = MenuInfo->Info.OptionItems[CurentIndex];

  (VOID)OptionItem;
  UpdateBackground (MenuInfo, LastIndex, CurentIndex);
}

/* Update device's status via select option */
STATIC VOID
PowerKeyFunc (OPTION_MENU_INFO *MenuInfo)
{
  int Reason = -1;
  UINT32 OptionIndex = MenuInfo->Info.OptionIndex;
  UINT32 OptionItem = 0;
  STATIC BOOLEAN IsRefresh;

  /* 主菜单行内「启动选项」下拉浮层：确认只做选中/收起（UI 预览）。 */
  if (ArmdeckBootOptionsInlineActive ()) {
    (VOID)ArmdeckBootOptionsInlineConfirm (MenuInfo);
    return;
  }

  /* 启动选项页当前是下拉 UI 预览：确认只做展开/收起/选中，不启动系统；
   * 「返回主菜单」条目仍交给原有 ARMDECK_BACK 分支处理。 */
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_BOOT_OPTIONS) {
    if (ArmdeckBootOptionsUiConfirm (MenuInfo)) {
      return;
    }
  }

  switch (MenuInfo->Info.MenuType) {
  case DISPLAY_MENU_YELLOW:
  case DISPLAY_MENU_ORANGE:
    if (!IsRefresh) {
      /* If the power key is pressed for the first time:
       * Update the warning message and recalculate the timeout
       */
      StartTimer = GetTimerCountms ();
      VerifiedBootMenuUpdateShowScreen (MenuInfo);
      IsRefresh = TRUE;
    } else {
      Reason = CONTINUE;
    }
    break;
  case DISPLAY_MENU_EIO:
    Reason = CONTINUE;
    break;
  /* b386: 系统信息页改成了纯 label/value 卡片（没有列表项），电源键语义
   * 仍是"返回主菜单"。 */
  case DISPLAY_MENU_ARMDECK_INFO:
    Reason = ARMDECK_BACK;
    break;
  case DISPLAY_MENU_MORE_OPTION:
  case DISPLAY_MENU_UNLOCK:
  case DISPLAY_MENU_UNLOCK_CRITICAL:
  case DISPLAY_MENU_LOCK:
  case DISPLAY_MENU_LOCK_CRITICAL:
  case DISPLAY_MENU_FASTBOOT:
  case DISPLAY_MENU_ARMDECK_SETTINGS:
  case DISPLAY_MENU_ARMDECK_BOOT_OPTIONS:
  case DISPLAY_MENU_ARMDECK_ESP_FILES:
  case DISPLAY_MENU_ARMDECK_MODEL:
  case DISPLAY_MENU_ARMDECK_UNINSTALL:
  case DISPLAY_MENU_ARMDECK_UNINSTALL_LIST:
  case DISPLAY_MENU_ARMDECK_RESET:
  /* b383: 「重启…」单选弹框：选中项的动作照样走 RESTART/RECOVER/FASTBOOT/
   * BOOT_EDL/ARMDECK_BACK，不需要在这里再分支。 */
  case DISPLAY_MENU_ARMDECK_REBOOT:
    if (OptionIndex < MenuInfo->Info.OptionNum) {      OptionItem = MenuInfo->Info.OptionItems[OptionIndex];
      Reason = MenuInfo->Info.MsgInfo[OptionItem].Action;
    }
    break;
  default:
    DEBUG ((EFI_D_ERROR, "Unsupported menu type\n"));
    break;
  }

  if (Reason != -1) {
    UpdateDeviceStatus (MenuInfo, Reason);
  }
}

STATIC PAGES_ACTION MenuPagesAction[] = {
        [DISPLAY_MENU_UNLOCK] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_UNLOCK_CRITICAL] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_LOCK] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_LOCK_CRITICAL] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_YELLOW] =
            {
                NULL, NULL, PowerKeyFunc,
            },
        [DISPLAY_MENU_ORANGE] =
            {
                NULL, NULL, PowerKeyFunc,
            },
        [DISPLAY_MENU_EIO] =
            {
                NULL, NULL, PowerKeyFunc,
            },
        [DISPLAY_MENU_MORE_OPTION] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_FASTBOOT] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_INFO] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_SETTINGS] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_BOOT_OPTIONS] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_ESP_FILES] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_UNINSTALL] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_UNINSTALL_LIST] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_MODEL] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_RESET] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_ARMDECK_REBOOT] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
};

/* Start key detection timer
 * The timer be signaled once after 50ms from the current time
 */
STATIC VOID
StartKeyDetectTimer ()
{
  EFI_STATUS Status;

  /* 事件已被关闭（或已请求退出菜单）时不要再对空句柄 arm 定时器 —— 否则会走
   * 到 ExitMenuKeysDetection()，在通知栈里再清一次屏/恢复 logo。 */
  if ((CallbackKeyDetection == NULL) || KeyDetectExitRequested) {
    return;
  }

  Status = gBS->SetTimer (CallbackKeyDetection, TimerRelative, 500000);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "ERROR: Failed to set keys detection Timer: %r\n",
            Status));
    ExitMenuKeysDetection ();
  }
}

/**
  Handle key detection's status
  @param[in] Event      The event of key's detection.
  @param[in] Context    The parameter of key's detection.
  @retval EFI_SUCCESS   The entry point is executed successfully.
  @retval other         Some error occurs when executing this entry point.
 **/

/* 浏览 ESP 页的音量键长按阈值：按住超过它才算长按（返回 / 重选分区）。 */
#define ARMDECK_ESP_LONG_MS  800

STATIC VOID EFIAPI
MenuKeysHandler (IN EFI_EVENT Event, IN VOID *Context)
{
  UINT64 TimerDiff;
  EFI_STATUS Status = EFI_SUCCESS;
  OPTION_MENU_INFO *MenuInfo = Context;
  UINT32 CurrentKey = SCAN_NULL;
  STATIC UINT32 LastKey = SCAN_NULL;
  STATIC UINT64 KeyPressStartTime;

  /* 已请求退出菜单：等主循环（应用上下文）收尾，这里不再读键/再触发动作。 */
  if (KeyDetectExitRequested) {
    return;
  }

  /* 手柄输入：与音量/电源键并行轮询，D-pad 上下、A 确认、B 返回。 */
  if (MenuInfo != NULL) {
    UINT32 Gp = ArmdeckGamepadPoll ();

    if (Gp != 0) {
      if ((Gp & ARMDECK_GP_UP) && !(Gp & ARMDECK_GP_DOWN)) {
        MenuVolumeUpFunc (MenuInfo);
      } else if ((Gp & ARMDECK_GP_DOWN) && !(Gp & ARMDECK_GP_UP)) {
        MenuVolumeDownFunc (MenuInfo);
      }
      if (!KeyDetectExitRequested && (Gp & ARMDECK_GP_A)) {
        PowerKeyFunc (MenuInfo);
      }
      if (!KeyDetectExitRequested && (Gp & ARMDECK_GP_B)) {
        if (ArmdeckBootOptionsInlineActive ()) {
          ArmdeckBootOptionsInlineClose ();
        } else if (MenuInfo->Info.MenuType != DISPLAY_MENU_MORE_OPTION) {
          UpdateDeviceStatus (MenuInfo, ARMDECK_BACK);
        }
      }
      if (KeyDetectExitRequested) {
        return;
      }
    }
  }

  if (MenuInfo->Info.TimeoutTime > 0) {
    TimerDiff = GetTimerCountms () - StartTimer;
    if (TimerDiff > (MenuInfo->Info.TimeoutTime) * 1000) {
      ExitMenuKeysDetection ();
      if ((MenuInfo->Info.MenuType == DISPLAY_MENU_EIO) ||
          ((MenuInfo->Info.MsgInfo->Action == POWEROFF) &&
           ((MenuInfo->Info.MenuType == DISPLAY_MENU_YELLOW) ||
            (MenuInfo->Info.MenuType == DISPLAY_MENU_ORANGE))))
        ShutdownDevice ();
      return;
    }
  }

  Status = GetKeyPress (&CurrentKey);
  if (Status != EFI_SUCCESS && Status != EFI_NOT_READY) {
    DEBUG ((EFI_D_ERROR, "Error reading key status: %r\n", Status));
    goto Exit;
  }

  /* 浏览 ESP 页单独处理：短按音量键 = 滚动列表；长按（>= ARMDECK_ESP_LONG_MS）
   * 音量上 = 返回主菜单、音量下 = 重选分区；电源键短按 = 确认。这样长按不会被
   * 通用逻辑当成"连续滚动"，也不会因快速连按被误判。 */
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_ESP_FILES) {
    STATIC BOOLEAN EspLongFired = FALSE;

    if (LastKey != CurrentKey) {
      /* 键发生变化（含刚松开 SCAN_NULL）：短按在松开时执行。 */
      if ((CurrentKey == SCAN_NULL) && (LastKey != SCAN_NULL)) {
        UINT64 Held = GetTimerCountms () - KeyPressStartTime;

        if (Held < ARMDECK_ESP_LONG_MS) {
          switch (LastKey) {
          case SCAN_UP:      ArmdeckEspScroll (MenuInfo, -1); break;
          case SCAN_DOWN:    ArmdeckEspScroll (MenuInfo, 1);  break;
          case SCAN_SUSPEND: PowerKeyFunc (MenuInfo);         break;
          default: break;
          }
        }
      }
      KeyPressStartTime = GetTimerCountms ();
      EspLongFired = FALSE;
      LastKey = CurrentKey;
      StartKeyDetectTimer ();
      return;
    }

    /* 同一键仍按住：到达长按阈值触发一次（不重复滚动）。 */
    if (((CurrentKey == SCAN_UP) || (CurrentKey == SCAN_DOWN)) &&
        (!EspLongFired) &&
        ((GetTimerCountms () - KeyPressStartTime) >= ARMDECK_ESP_LONG_MS)) {
      EspLongFired = TRUE;
      ArmdeckEspLongPress (MenuInfo, (CurrentKey == SCAN_UP) ? -1 : 1);
    }

    LastKey = CurrentKey;
    StartKeyDetectTimer ();
    return;
  }

  /* 「启动选项」页：短按音量键 = 列表滚动；长按音量上 = 返回主菜单。 */
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_BOOT_OPTIONS) {
    STATIC BOOLEAN BootLongFired = FALSE;

    if (LastKey != CurrentKey) {
      if ((CurrentKey == SCAN_NULL) && (LastKey != SCAN_NULL)) {
        UINT64 Held = GetTimerCountms () - KeyPressStartTime;

        if (Held < 1500) {
          switch (LastKey) {
          case SCAN_UP:
            ArmdeckBootOptionsScroll (MenuInfo, -1);
            break;
          case SCAN_DOWN:
            ArmdeckBootOptionsScroll (MenuInfo, 1);
            break;
          case SCAN_SUSPEND:
            PowerKeyFunc (MenuInfo);
            break;
          default:
            break;
          }
        }
      }
      KeyPressStartTime = GetTimerCountms ();
      BootLongFired = FALSE;
      LastKey = CurrentKey;
      StartKeyDetectTimer ();
      return;
    }

    if ((CurrentKey == SCAN_UP) && (!BootLongFired) &&
        ((GetTimerCountms () - KeyPressStartTime) >= 1500)) {
      BootLongFired = TRUE;
      VerifiedBootMenuRedrawMenu (MenuInfo);
    }

    LastKey = CurrentKey;
    StartKeyDetectTimer ();
    return;
  }

  /* Initialize the key press start time when the key is pressed or released */
  if (LastKey != CurrentKey)
    KeyPressStartTime = GetTimerCountms ();

  /* 主菜单：长按音量键 >= 3s → 旋转 90°（音量+ = 顺时针，音量- = 逆时针）并
   * 持久化。短按仍是上下选择；子菜单不触发。处理完 return，避免落到通用
   * 分发里再"选择"一次。 */
  if (MenuInfo->Info.MenuType == DISPLAY_MENU_MORE_OPTION) {
    STATIC BOOLEAN VolLongFired = FALSE;

    if ((CurrentKey == SCAN_UP) || (CurrentKey == SCAN_DOWN)) {
      if (!VolLongFired && ((GetTimerCountms () - KeyPressStartTime) >= 3000)) {
        VolLongFired = TRUE;
        /* 每次长按都步进 90°（音量+ 顺时针 / 音量- 逆时针），归一化到
         * 0/90/180/270，不会累加成 360/450。 */
        GopRotateStepDeg ((CurrentKey == SCAN_UP) ? 90 : -90);
        /* 旋转后必须重挂显示：GopRotateStepDeg 只改了逻辑宽高，物理 GOP/旋转
         * 包装仍按旧几何；GUI 的文字绘制会按新分辨率读回屏幕像素，不重挂就会
         * 黑屏。旧的 boot logo 备份也按旧分辨率分配的，一并作废重抓。 */
        DrawUIResetDisplay ();
        FreeBootLogoBltBuffer ();
        ArmdeckUiReset ();
        VerifiedBootMenuRedrawMenu (MenuInfo);
      }
      LastKey = CurrentKey;
      StartKeyDetectTimer ();
      return;
    }

    if ((LastKey == SCAN_UP) || (LastKey == SCAN_DOWN)) {
      /* 音量键刚松开：短按(<3s)才做上下选择；长按已旋转则吞掉。 */
      if ((CurrentKey == SCAN_NULL) && !VolLongFired) {
        if ((LastKey == SCAN_UP) &&
            (MenuPagesAction[DISPLAY_MENU_MORE_OPTION].Up_Action_Func != NULL)) {
          MenuPagesAction[DISPLAY_MENU_MORE_OPTION].Up_Action_Func (MenuInfo);
        } else if ((LastKey == SCAN_DOWN) &&
                   (MenuPagesAction[DISPLAY_MENU_MORE_OPTION].Down_Action_Func != NULL)) {
          MenuPagesAction[DISPLAY_MENU_MORE_OPTION].Down_Action_Func (MenuInfo);
        }
      }
      VolLongFired = FALSE;
      LastKey = CurrentKey;
      StartKeyDetectTimer ();
      return;
    }

    VolLongFired = FALSE;
  }

  /* Check whether there is user key action that needed to do.
   * There is key pressed currently. SCAN_NULL means there is no keystroke
   * data available. Treat SCAN_NULL as a special key.
   * If there is any key pressed above KEY_HOLD_TIME_MS time. Do action
   * If the current key is SCAN_NULL, it means the key is released. if the last
   * key is not NULL then do action or do nothing.
   */
  TimerDiff = GetTimerCountms () - KeyPressStartTime;
  if (TimerDiff > KEY_HOLD_TIME_MS || CurrentKey == SCAN_NULL) {
    if (MenuInfo->Info.MenuType >= DISPLAY_MENU_MAX) {
      DEBUG ((EFI_D_ERROR, "MenuKeysHandler: bad MenuType %u\n",
              MenuInfo->Info.MenuType));
      KeyPressStartTime = GetTimerCountms ();
      return;
    }
    switch (LastKey) {
    case SCAN_UP:
      if (MenuPagesAction[MenuInfo->Info.MenuType].Up_Action_Func != NULL)
        MenuPagesAction[MenuInfo->Info.MenuType].Up_Action_Func (MenuInfo);
      break;
    case SCAN_DOWN:
      if (MenuPagesAction[MenuInfo->Info.MenuType].Down_Action_Func != NULL)
        MenuPagesAction[MenuInfo->Info.MenuType].Down_Action_Func (MenuInfo);
      break;
    case SCAN_SUSPEND:
      if (MenuPagesAction[MenuInfo->Info.MenuType].Enter_Action_Func != NULL)
        MenuPagesAction[MenuInfo->Info.MenuType].Enter_Action_Func (MenuInfo);
      break;
    default:
      break;
    }
    KeyPressStartTime = GetTimerCountms ();
  }

  LastKey = CurrentKey;
  StartKeyDetectTimer ();
  return;

Exit:
  ExitMenuKeysDetection ();
  return;
}

/**
  Create a event and timer to detect key's status
  @param[in] mMenuInfo    The option menu info.
  @retval EFI_SUCCESS     The entry point is executed successfully.
  @retval other           Some error occurs when executing this entry point.
 **/
EFI_STATUS EFIAPI
MenuKeysDetectionInit (IN VOID *mMenuInfo)
{
  EFI_STATUS Status = EFI_SUCCESS;
  OPTION_MENU_INFO *MenuInfo = mMenuInfo;

  if (IsEnableDisplayMenuFlagSupported ()) {
    StartTimer = GetTimerCountms ();
    KeyDetectExitRequested = FALSE;
#if ARMDECK_DESC_BISECT
    NeedDescRepaint = FALSE;
#endif

    /* Close the timer and event firstly */
    if (CallbackKeyDetection) {
      gBS->SetTimer (CallbackKeyDetection, TimerCancel, 0);
      gBS->CloseEvent (CallbackKeyDetection);
      /* 关了就置空：否则 CreateEvent 失败时 CallbackKeyDetection 会留下一个
       * 悬空句柄，WaitForExitKeysDetection() 会永远等它。 */
      CallbackKeyDetection = NULL;
    }

    /* Create event for handle key status */
    Status =
        gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                          MenuKeysHandler, MenuInfo, &CallbackKeyDetection);
    DEBUG ((EFI_D_VERBOSE, "Create keys detection event: %r\n", Status));

    if (!EFI_ERROR (Status) && CallbackKeyDetection)
      StartKeyDetectTimer ();
  }
  return Status;
}
