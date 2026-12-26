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
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/FastbootMenu.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UpdateDeviceTree.h>
#include <Library/BootLinux.h>
#include <FastbootLib/FastbootMain.h>
#include <Protocol/EFIVerifiedBoot.h>
#include <Uefi.h>

STATIC OPTION_MENU_INFO gMenuInfo;

STATIC MENU_MSG_INFO mFastbootOptionTitle[] = {
    {{"START"},
     BIG_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RESTART},
    {{"Restart bootloader"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     FASTBOOT},
    {{"Recovery mode"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RECOVER},
    {{"Power off"},
     BIG_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     POWEROFF},
    {{"Boot to Alternate Slot"},
      BIG_FACTOR,
      BGR_RED,
      BGR_BLACK,
      OPTION_ITEM,
      0,
      ALTERNATESLOT},
};

STATIC MENU_MSG_INFO mFastbootCommonWarnMsgInfo[] = {
    {{"Press volume key to select, "
      "and press power key to select."},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
};

STATIC MENU_MSG_INFO mFastbootAlternateWarnMsgInfo[] = {
     {{"Your device is unbootable. It may not work properly. "
     "If needed, please press power button to force boot "
     "from alternate slot."},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
};

STATIC MENU_MSG_INFO mFastbootCommonMsgInfo[] = {
    {{"FastBoot Mode"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"PRODUCT_NAME - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"VARIANT - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"BOOTLOADER VERSION - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"BASEBAND VERSION - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"SERIAL NUMBER - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"SECURE BOOT - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"DEVICE STATE - "},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
};

/* 信息行的原始前缀长度：重复进入本页时先截回前缀，避免 AsciiStrnCatS 越接越长。 */
STATIC UINT32  mFastbootInfoBaseLen[ARRAY_SIZE (mFastbootCommonMsgInfo)];
STATIC BOOLEAN mFastbootInfoBaseSet = FALSE;


/* b409: fastboot 页每项说明（顺序 = START / Restart bootloader / Recovery /
 * Power off / Alternate slot）。页面本身是英文，描述也用英文。 */
STATIC CONST CHAR8 *mFastbootOptionDesc[] = {
    "Restart the system with the default boot flow.",
    "Restart the bootloader (fastboot mode).",
    "Reboot into Recovery mode.",
    "Power off the device.",
    "Boot from the alternate slot (only when the device is unbootable).",
};

/**
  Draw the fastboot menu
  @param[out] OptionMenuInfo  Fastboot option info
  @retval     EFI_SUCCESS     The entry point is executed successfully.
  @retval     other           Some error occurs when executing this entry point.
 **/
STATIC EFI_STATUS
FastbootMenuShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  UINT32 i = 0;
  CHAR8  StrTemp[MAX_RSP_SIZE] = "";
  CHAR8  StrTemp1[MAX_RSP_SIZE] = "";
  CHAR8  VersionTemp[MAX_VERSION_LEN] = "";
  CHAR8  Desc[1024];
  CHAR8  Info[256];
  ARMDECK_UI_MENU Cfg;
  UINT32 OptionTotal = ARRAY_SIZE (mFastbootOptionTitle);

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));

  /* Only add alternate boot option when device is unbootable */
  if (FixedPcdGetBool (EnableForceBootAlternateSlot) && !IsSlotsUbootable ()) {
    OptionTotal = OptionTotal - 1;
  }

  /* 信息行按原顺序拼成说明卡正文（内容/顺序不变），下面再附警告行。 */
  Desc[0] = '\0';
  if (!mFastbootInfoBaseSet) {
    for (i = 0; i < ARRAY_SIZE (mFastbootCommonMsgInfo); i++) {
      mFastbootInfoBaseLen[i] = AsciiStrLen (mFastbootCommonMsgInfo[i].Msg);
    }
    mFastbootInfoBaseSet = TRUE;
  } else {
    for (i = 0; i < ARRAY_SIZE (mFastbootCommonMsgInfo); i++) {
      mFastbootCommonMsgInfo[i].Msg[mFastbootInfoBaseLen[i]] = '\0';
    }
  }
  for (i = 0; i < ARRAY_SIZE (mFastbootCommonMsgInfo); i++) {
    switch (i) {
    case 0:
      break;
    case 1:
      AsciiStrnCatS (mFastbootCommonMsgInfo[i].Msg,
                     sizeof (mFastbootCommonMsgInfo[i].Msg), PRODUCT_NAME,
                     AsciiStrLen (PRODUCT_NAME));
      break;
    case 2:
      BoardHwPlatformName (StrTemp, sizeof (StrTemp));
      GetRootDeviceType (StrTemp1, sizeof (StrTemp1));
      AsciiStrnCatS (mFastbootCommonMsgInfo[i].Msg,
                     sizeof (mFastbootCommonMsgInfo[i].Msg), StrTemp,
                     sizeof (StrTemp));
      AsciiStrnCatS (mFastbootCommonMsgInfo[i].Msg,
                     sizeof (mFastbootCommonMsgInfo[i].Msg), " ",
                     AsciiStrLen (" "));
      AsciiStrnCatS (mFastbootCommonMsgInfo[i].Msg,
                     sizeof (mFastbootCommonMsgInfo[i].Msg), StrTemp1,
                     sizeof (StrTemp1));
      break;
    case 3:
      GetBootloaderVersion (VersionTemp, sizeof (VersionTemp));
      AsciiStrnCatS (mFastbootCommonMsgInfo[i].Msg,
                     sizeof (mFastbootCommonMsgInfo[i].Msg), VersionTemp,
                     sizeof (VersionTemp));
      break;
    case 4:
      ZeroMem (VersionTemp, sizeof (VersionTemp));
      GetRadioVersion (VersionTemp, sizeof (VersionTemp));
      AsciiStrnCatS (mFastbootCommonMsgInfo[i].Msg,
                     sizeof (mFastbootCommonMsgInfo[i].Msg), VersionTemp,
                     sizeof (VersionTemp));
      break;
    case 5:
      ZeroMem (StrTemp, sizeof (StrTemp));
      BoardSerialNum (StrTemp, MAX_RSP_SIZE);
      AsciiStrnCatS (mFastbootCommonMsgInfo[i].Msg,
                     sizeof (mFastbootCommonMsgInfo[i].Msg), StrTemp,
                     sizeof (StrTemp));
      break;
    case 6:
      AsciiStrnCatS (
          mFastbootCommonMsgInfo[i].Msg, sizeof (mFastbootCommonMsgInfo[i].Msg),
          IsSecureBootEnabled () ? "yes" : "no",
          IsSecureBootEnabled () ? AsciiStrLen ("yes") : AsciiStrLen ("no"));
      break;
    case 7:
      AsciiStrnCatS (
          mFastbootCommonMsgInfo[i].Msg, sizeof (mFastbootCommonMsgInfo[i].Msg),
          IsUnlocked () ? "unlocked" : "locked",
          IsUnlocked () ? AsciiStrLen ("unlocked") : AsciiStrLen ("locked"));
      break;
    }

    ArmdeckUiTextClean (mFastbootCommonMsgInfo[i].Msg, Info, sizeof (Info),
                        FALSE, FALSE);
    if (Info[0] != '\0') {
      AsciiStrnCatS (Desc, sizeof (Desc), Info, AsciiStrLen (Info));
      AsciiStrnCatS (Desc, sizeof (Desc), "\n", 1);
    }
  }

  if (mFastbootOptionTitle[0].Action == ALTERNATESLOT) {
    ArmdeckUiTextClean (mFastbootAlternateWarnMsgInfo[0].Msg, Info,
                        sizeof (Info), FALSE, FALSE);
  } else {
    ArmdeckUiTextClean (mFastbootCommonWarnMsgInfo[0].Msg, Info, sizeof (Info),
                        FALSE, FALSE);
  }
  if (Info[0] != '\0') {
    AsciiStrnCatS (Desc, sizeof (Desc), "\n", 1);
    AsciiStrnCatS (Desc, sizeof (Desc), Info, AsciiStrLen (Info));
  }

  ZeroMem (&Cfg, sizeof (Cfg));
  Cfg.Title       = "FASTBOOT";
  Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
  Cfg.Footer      = "VOL  Select    POWER  Confirm";
  Cfg.PageDesc    = Desc;
  Cfg.Descs       = mFastbootOptionDesc;
  Cfg.DescCount   = ARRAY_SIZE (mFastbootOptionDesc);
  Cfg.DescHeading = "Info";
  Cfg.Selection   = OptionMenuInfo->Info.OptionIndex;

  i = ArmdeckUiMenuShow (OptionMenuInfo, mFastbootOptionTitle, OptionTotal,
                         &Cfg);
  if (i == 0) {
    /* 数据没准备好时给一个能用的兜底项：电源键 = 重启系统，绝不把用户
     * 困在一张没有任何反应的页面上。 */
    STATIC MENU_MSG_INFO Fallback;
    ARMDECK_UI_MENU     Fcfg = Cfg;

    SetMenuMsgInfo (&Fallback, "> Reboot", COMMON_FACTOR, BGR_WHITE,
                    BGR_BLACK, OPTION_ITEM, 0, RESTART);
    Fcfg.Descs     = NULL;
    Fcfg.DescCount = 0;
    Fcfg.PageDesc  = "No selectable item is ready. POWER reboots the system.";
    i = ArmdeckUiMenuShow (OptionMenuInfo, &Fallback, 1, &Fcfg);
  }

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_FASTBOOT;
  OptionMenuInfo->Info.OptionNum   = i;
  OptionMenuInfo->Info.OptionIndex = 0;
  OptionMenuInfo->Info.TimeoutTime = 0;
  return EFI_SUCCESS;
}

/* b409/b412: fastboot 事件循环（应用上下文）里的空闲回调：
 *  - 消费按键通知里置位的说明卡重画请求（只重画正文区）；
 *  - 刷新右上角 "USB FASTBOOT" 三态（函数内部文本没变就不重画 header）。
 * 绘制本身不碰 USB。 */
STATIC VOID
ArmdeckFastbootIdle (VOID)
{
  if (ArmdeckMenuConsumeDescRepaint ()) {
    ArmdeckUiRedrawDesc ();
  }
  ArmdeckUiRefreshUsbStatus ();
}

/* Draw the fastboot menu and start to detect the key's status */
VOID DisplayFastbootMenu (VOID)
{
  EFI_STATUS Status;
  OPTION_MENU_INFO *OptionMenuInfo;

  if (IsEnableDisplayMenuFlagSupported ()) {
    OptionMenuInfo = &gMenuInfo;
    DrawMenuInit ();
    OptionMenuInfo->LastMenuType = OptionMenuInfo->Info.MenuType;

    Status = FastbootMenuShowScreen (OptionMenuInfo);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Unable to show fastboot menu on screen: %r\n",
              Status));
      /* b389: 不能静默黑屏；USB fastboot 栈仍在跑，提示可以用命令重启。 */
      ArmdeckUiMessageShow ("FASTBOOT", ARMDECK_UI_RED,
                            "Fastboot menu init failed. USB fastboot is still "
                            "running; use `fastboot reboot` to leave.",
                            "POWER  Reboot");
      return;
    }

    MenuKeysDetectionInit (OptionMenuInfo);
    FastbootSetIdleHook (ArmdeckFastbootIdle);
    DEBUG ((EFI_D_VERBOSE, "Creating fastboot menu keys detect event\n"));
  } else {
    DEBUG ((EFI_D_INFO, "Display menu is not enabled!\n"));
  }
}
