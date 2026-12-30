/* Copyright (c) 2016-2021, The Linux Foundation. All rights reserved.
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
 * Copyright (c) 2022 Qualcomm Innovation Center, Inc. All rights reserved.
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

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckBootEntries.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UnlockMenu.h>
#include <Library/UpdateDeviceTree.h>
#include <Library/VerifiedBoot.h>
#include <Library/VerifiedBootMenu.h>
#include <Library/BootLinux.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckInfo.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/ArmdeckBootLog.h>
#include <Library/BootESP.h>
#include <Library/Board.h>
#include <Library/ArmdeckCjkFontSmall.h>
#include <Library/ArmdeckModel.h>
#include <Library/ArmdeckSd.h>
#include <Protocol/EFIVerifiedBoot.h>
#include <Uefi.h>

/* b410: BIG_FACTOR 的旧行高，只用来累加遗留的 Location 字段（84px 字库已删）。 */
#define ARMDECK_LEGACY_BIG_HEIGHT 84

#define FINGERPRINT_LINE_LEN 16
#define FINGERPRINT_FORMATED_LINE_LEN FINGERPRINT_LINE_LEN + 5
/* Selectable entries of the single boot menu (see mOptionMenuMsgInfo). The
 * array itself holds more rows because titles, hints and separators are not
 * selectable. */
#define VERIFIED_BOOT_OPTION_NUM 14
STATIC OPTION_MENU_INFO gMenuInfo;


typedef struct {
  MENU_MSG_INFO WarningTitle;
  MENU_MSG_INFO WarningMsg;
  MENU_MSG_INFO UrlMsg;
  MENU_MSG_INFO NoticeMsg;
  MENU_MSG_INFO Fingerprint;
} WARNING_MENU_MSG_INFO;

STATIC WARNING_MENU_MSG_INFO mMenuMsgInfo[] = {
        [DISPLAY_MENU_YELLOW] =
            {{{"<!>"},
              BIG_FACTOR,
              BGR_YELLOW,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"\n\nYour device has loaded a different operating system\n\n"
               "Visit this link on another device:\n"},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"g.co/ABH\n\n\n"},
              COMMON_FACTOR,
              BGR_YELLOW,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"PRESS POWER KEY TO PAUSE BOOT\n\n\n\n"},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              ALIGN_LEFT,
              0,
              NOACTION},
             {{""},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION}},
        [DISPLAY_MENU_ORANGE] =
            {{{"<!>"},
              BIG_FACTOR,
              BGR_ORANGE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"\n\nThe boot loader is unlocked and software integrity cannot "
               "be guaranteed. Any data stored on the device may be available "
               "to attackers. "
               "Do not store any sensitive data on the device.\n\n"
               "Visit this link on another device:\n"},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"g.co/ABH\n\n\n"},
              COMMON_FACTOR,
              BGR_ORANGE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"PRESS POWER KEY TO PAUSE BOOT\n\n\n\n"},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              ALIGN_LEFT,
              0,
              NOACTION},
             {{""},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION}},
        [DISPLAY_MENU_RED] =
            {{{"<!>"},
              BIG_FACTOR,
              BGR_RED,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"\n\nYour device is corrupt. It can't be trusted and will not "
               "boot\n\n"
               "Visit this link on another device:\n"},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"g.co/ABH\n\n\n"},
              COMMON_FACTOR,
              BGR_RED,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{""},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION}},
        [DISPLAY_MENU_EIO] =
            {{{"<!>"},
              BIG_FACTOR,
              BGR_RED,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"\n\nYour device is corrupt. It can't be trusted and may "
               "not work properly\n\n"
               "Visit this link on another device:\n"},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"g.co/ABH\n\n\n"},
              COMMON_FACTOR,
              BGR_RED,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION},
             {{"PRESS POWER KEY TO CONTINUE\n\n\n\n"},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              ALIGN_LEFT,
              0,
              NOACTION},
             {{""},
              COMMON_FACTOR,
              BGR_WHITE,
              BGR_BLACK,
              COMMON,
              0,
              NOACTION}},
};

/* The one and only boot menu. It replaces the separate ARMDECK menu, so it
 * carries both the entries the warning pages used to offer and the entries
 * that only the ARMDECK menu had (ESP, EDL, Settings, System Info).
 */
/* v328: 主菜单中英双份（布局完全一致，仅文本不同），按
 * ArmdeckMenuLangIsEnglish() 选一套。「从 USB 启动」在"浏览 ESP"之后。
 */
/* 主菜单上次高亮项：切换开关/旋转/从子页返回时保持，不回第一项。 */
UINT32 mArmdeckMainMenuSel;

STATIC MENU_MSG_INFO mOptionMenuMsgInfoZh[] = {
    {{"ARMDECK引导菜单(ABL)"},
     BIG_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"\n按音量键选择，按电源键确认（长按音量键旋转）\n"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"本ABL仅免费使用，如您花钱购买请找他麻烦\n"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"作者：QQ 大古队员 AKA:linuxersx AKA: bilibili丿书香丿\n"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"____________________"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{"> 启动系统"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     CONTINUE},
    {{"> 切换语言 (Language)"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_LANG},
    {{"> 自动启动：Android"},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_AUTOBOOT_MAIN},
    {{"> 启动选项"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_BOOT_OPTIONS},
    {{"> 选择机型(ROCKNIX兼容)"},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_MODEL_SELECT},
    {{"> 系统信息"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_INFO},
    {{"> 设置"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     OPTION_ITEM,
     0,
      ARMDECK_SETTINGS},
    {{"> 卸载内部储存Linux"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_UNINSTALL},
    {{"____________________"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{"> Recovery 模式"},
     COMMON_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RECOVER},
    {{"> 重启"},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RESTART},
    {{"> EDL 模式"},
     COMMON_FACTOR,
     BGR_ORANGE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     BOOT_EDL},
    {{"> 关机"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     POWEROFF},
};

STATIC MENU_MSG_INFO mOptionMenuMsgInfoEn[] = {
    {{"\xE2\x80\x8B" "ARMDECK Boot Menu (ABL)"},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"\xE2\x80\x8B" "\nVolume keys to select, Power to confirm (hold Vol to rotate)\n"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"\xE2\x80\x8B" "This ABL is free. If you paid for it, blame the seller.\n"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"\xE2\x80\x8B" "Author: QQ 大古队员 AKA:linuxersx AKA: bilibili丿书香丿\n"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"\xE2\x80\x8B" "____________________"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{"\xE2\x80\x8B" "> Boot System"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     CONTINUE},
    {{"\xE2\x80\x8B" "> Toggle Language"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_LANG},
    {{"\xE2\x80\x8B" "> Auto boot: Android"},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_AUTOBOOT_MAIN},
    {{"\xE2\x80\x8B" "> Boot Options"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_BOOT_OPTIONS},
    {{"\xE2\x80\x8B" "> Model Select (ROCKNIX)"},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_MODEL_SELECT},
    {{"\xE2\x80\x8B" "> System Info"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_INFO},
    {{"\xE2\x80\x8B" "> Settings"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     OPTION_ITEM,
     0,
      ARMDECK_SETTINGS},
    {{"\xE2\x80\x8B" "> Uninstall Internal Linux"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_UNINSTALL},
    {{"\xE2\x80\x8B" "____________________"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{"\xE2\x80\x8B" "> Recovery mode"},
     COMMON_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RECOVER},
    {{"\xE2\x80\x8B" "> Restart"},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RESTART},
    {{"\xE2\x80\x8B" "> EDL mode"},
     COMMON_FACTOR,
     BGR_ORANGE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     BOOT_EDL},
    {{"\xE2\x80\x8B" "> Power Off"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     POWEROFF},
};

/**
Convert UINT8 array to a CHAR8 hex array.
The caller of the function should allocate memory properly.
Size of target should be at least twice than the source size (len).

@param[out]     *target    Pointer to the output array
@param[in]      *source    Pointer to the source array
@param[in]      len        Size of the source array

**/
STATIC VOID
GetHexString (CHAR8 *Target, UINT8 *Source, UINTN Len)
{

  UINTN TargetIndex = 0;
  UINTN SourceIndex = 0;
  UINTN TargetLen = Len * 2;
  CHAR8 HexBuf[3];
  for (TargetIndex = 0; TargetIndex < TargetLen;
       TargetIndex = TargetIndex + 2) {
    AsciiSPrint (HexBuf, sizeof (HexBuf), "%02x", Source[SourceIndex]);
    gBS->CopyMem (Target + TargetIndex, HexBuf, 2);
    SourceIndex++;
  }
}

/**

Construct display output array.
The caller should allocate the buffer properly before invoking this function.
The assumption is display output and finger print have larger size than 22 and
16.

The target array starts with string "ID: " following with the fingerprint.
Each 16 charcaters of fingerprint are shown in one line.
If fingerprint size is too big, it only copies the number of characters
that matches the output size.

Eaxmple output:

ID: 3F957EBAD2EE02F2
    CD23ED905C51913D
    4E9AAA2C5A4A1AE8
    0F9D6BF727593F14

@param[out] *target    Pointer to the output array
@param[in]  target_len Size of output
@param[in]  *source    Pointer to the input array
@param[in]  source_len Size of input

**/
STATIC VOID
GetDisplayOutPut (CHAR8 *Target,
                  UINTN TargetLen,
                  CHAR8 *Source,
                  UINTN SourceLen)
{
  UINTN LastLineCharsCount = 0;
  UINTN TargetIndex = 0;
  UINTN SourceIndex = 0;
  UINTN LineNum = 0;
  UINTN FinalLen = 0;

  /* First line starts with 4 characters of "ID: ",
     other lines start with 4 spaces to make the length of each line 21
  */
  CONST CHAR8 Id[] = "ID: ";
  CONST CHAR8 StartlineSpace[] = "    ";

  /* Each line contains 21 characters (4 spaces in the beginning),
  16 characters from fingerprint, one character for endline */
  UINTN NumberOfLines = SourceLen / FINGERPRINT_LINE_LEN +
                        ((SourceLen % FINGERPRINT_LINE_LEN == 0 ? 0 : 1));

  /* each line contains 4 spaces at the beginning and one endline
     character at the end */
  FinalLen = (AsciiStrLen (Id) + 1) * (NumberOfLines) + SourceLen;

  /* if final size is bigger that display output size,
     reduce the numbe of lines,
     one character is needed for NULL character */
  while (FinalLen > TargetLen - 1) {
    NumberOfLines--;
    FinalLen = FinalLen - FINGERPRINT_FORMATED_LINE_LEN;
    SourceLen = SourceLen - FINGERPRINT_LINE_LEN;
  }

  for (LineNum = 0; LineNum < NumberOfLines; LineNum++) {
    if (LineNum == 0) {
      gBS->CopyMem (Target + TargetIndex, (VOID *)Id, AsciiStrLen (Id));
    } else {
      gBS->CopyMem (Target + TargetIndex, (VOID *)StartlineSpace,
                    AsciiStrLen (StartlineSpace));
    }
    TargetIndex = TargetIndex + AsciiStrLen (Id);
    if ((SourceLen - SourceIndex) >= FINGERPRINT_LINE_LEN) {
      gBS->CopyMem (Target + TargetIndex, Source + SourceIndex,
                    FINGERPRINT_LINE_LEN);
      TargetIndex = TargetIndex + FINGERPRINT_LINE_LEN;
      SourceIndex = SourceIndex + FINGERPRINT_LINE_LEN;
    } else {
      LastLineCharsCount = SourceLen % FINGERPRINT_LINE_LEN;
      gBS->CopyMem (Target + TargetIndex, Source + SourceIndex,
                    LastLineCharsCount);
      TargetIndex = TargetIndex + LastLineCharsCount;
      SourceIndex = SourceIndex + LastLineCharsCount;
    }
    Target[TargetIndex] = '\n';
    TargetIndex = TargetIndex + 1;
  }
  /* NULL terminat the target array */
  Target[TargetIndex] = '\0';
}

#if ARMDECK_DESC_BISECT
/* b405 bisect：主菜单 10 项每项一句说明（顺序 = OptionItems 里的选项顺序）。
 * 只有 ARMDECK_DESC_BISECT>0 时才参与编译/绘制，默认 0（静态卡）不出现。 */
STATIC CONST CHAR8 *mOptionMenuDescZh[] = {
    "按默认流程启动 boot_a / boot_b 里的 Android 系统。",
    "在中文和 English 之间切换菜单语言。",
    "自动启动、日志、语言、还原默认等设置。",
    "用「浏览 ESP」里选定的 EFI 文件或内核引导。",
    "浏览 SD 卡 / 内部存储里的可引导分区并选择文件。",
    "为 ROCKNIX 兼容的 DTB 选择机型。",
    "查看机型、处理器、内存、存储和引导状态。",
    "删除 Linux 分区并把 userdata 扩到磁盘末尾。",
    "立即关闭设备电源。",
    "重启、进入 Recovery / bootloader / EDL。",
};

STATIC CONST CHAR8 *mOptionMenuDescEn[] = {
    "Boot Android from boot_a / boot_b with the default flow.",
    "Switch the menu language between Chinese and English.",
    "Auto boot, logs, language and factory reset settings.",
    "Boot the EFI app or kernel selected in Browse ESP.",
    "Browse bootable SD / internal partitions and pick a file.",
    "Pick the DTB model for ROCKNIX compatibility.",
    "Show model, SoC, memory, storage and boot state.",
    "Delete the Linux partitions and grow userdata to the disk end.",
    "Power the device off immediately.",
    "Reboot, Recovery, bootloader or EDL.",
};
#endif

/* ---- 图形化主菜单 -------------------------------------------------------
 *
 * 行数据、动作、按键都没有变：这里只把 mOptionMenuMsgInfoZh/En 里的文本按
 * 新外观重新排版。可选项仍然按 OptionItems[] 的顺序取，色标沿用每行原来的
 * FgColor（绿=启动/浏览、青=ESP/机型、红=卸载…）。
 */

STATIC VOID
ArmdeckUiFormatSize (UINT64 Bytes, CHAR8 *Out, UINTN OutSize)
{
  if ((Out == NULL) || (OutSize == 0)) {
    return;
  }
  if (Bytes == 0) {
    AsciiStrCpyS (Out, OutSize, "-");
  } else if (Bytes >= 1000000000000ULL) {
    AsciiSPrint (Out, OutSize, "%u.%u TB",
                 (UINT32)(Bytes / 1000000000000ULL),
                 (UINT32)((Bytes % 1000000000000ULL) / 100000000000ULL));
  } else if (Bytes >= 1000000000ULL) {
    AsciiSPrint (Out, OutSize, "%u GB",
                 (UINT32)((Bytes + 500000000ULL) / 1000000000ULL));
  } else if (Bytes >= 1000000ULL) {
    AsciiSPrint (Out, OutSize, "%u MB",
                 (UINT32)((Bytes + 500000ULL) / 1000000ULL));
  } else {
    AsciiStrCpyS (Out, OutSize, "-");
  }
}

/* 完整重画一次图形化主菜单。 */
STATIC EFI_STATUS
ArmdeckUiMainMenuShow (OPTION_MENU_INFO *OptionMenuInfo)
{
  MENU_OPTION_ITEM_INFO *Info;
  MENU_MSG_INFO         *Msg;
  EFI_STATUS             Status;
  BOOLEAN                En;
  CHAR8                  Title[192];
  CHAR8                  Hint[192];
  CHAR8                  Sub1[192];
  CHAR8                  Sub2[192];
  CHAR8                  Part[256];
  CHAR8                  FirstModel[64];
  CHAR8                  Soc[64]   = { 0 };
  CHAR8                  Model[64] = { 0 };
  CHAR8                  Ram[32]   = { 0 };
  CHAR8                  Sd[32]    = { 0 };
  CHAR8                  Date[32]  = { 0 };
  ARMDECK_UI_INFO_ROW    Rows[6];
  ARMDECK_UI_MENU        Cfg;
  UINT32                 I;
  UINT32                 Hi;
  UINT64                 Ddr = 0;

  /* 注意：这里**不能**要求 OptionNum != 0 —— 刚 ZeroMem 完它就是 0，
   * 可选项由下面的 ArmdeckUiMenuShow() 从行数组里收集。要求它非 0 会让
   * 主菜单直接返回 EFI_NOT_READY、整页不画（b386 的"进不去主菜单"）。 */
  if ((OptionMenuInfo == NULL) || (OptionMenuInfo->Info.MsgInfo == NULL)) {
    return EFI_NOT_READY;
  }
  Info = &OptionMenuInfo->Info;
  Msg  = Info->MsgInfo;

  Status = ArmdeckCjkFontInit ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  En = ArmdeckMenuLangIsEnglish ();

  ArmdeckUiTextClean (Msg[0].Msg, Title, sizeof (Title), FALSE, TRUE);

  /* 非选项 COMMON 行按顺序取三行：第 1 行=按键提示（页脚左），第 2 行=
   * 免责声明（页脚右，右对齐），第 3 行=作者（头栏副标题）。 */
  FirstModel[0] = '\0';
  ArmdeckModelGetSelected (FirstModel, sizeof (FirstModel));
  if (FirstModel[0] == '\0') {
    ArmdeckModelShowScreen (OptionMenuInfo);
    return EFI_SUCCESS;
  }

  Hint[0] = '\0';
  Sub1[0] = '\0';
  Sub2[0] = '\0';
  for (I = 1; I < ARRAY_SIZE (mOptionMenuMsgInfoZh); I++) {
    if (Msg[I].Attribute != COMMON) {
      continue;
    }
    ArmdeckUiTextClean (Msg[I].Msg, Part, sizeof (Part), FALSE, FALSE);
    if (Part[0] == '\0') {
      continue;
    }
    if (Hint[0] == '\0') {
      AsciiStrCpyS (Hint, sizeof (Hint), Part);
    } else if (Sub1[0] == '\0') {
      AsciiStrCpyS (Sub1, sizeof (Sub1), Part);
    } else if (Sub2[0] == '\0') {
      AsciiStrCpyS (Sub2, sizeof (Sub2), Part);
    } else {
      break;
    }
  }
  if (Hint[0] == '\0') {
    AsciiStrCpyS (Hint, sizeof (Hint),
                  En ? "VOL  Select    POWER  Confirm"
                     : "音量键 选择    电源键 确认");
  }

  /* OptionNum 在 ArmdeckUiMenuShow() 里才由行数组收集出来；这里不能拿
   * 旧的/清零后的 OptionNum 夹取，否则每次刷新主菜单都会回第一项。 */
  Hi = Info->OptionIndex;

  Model[0] = '\0';
  ArmdeckModelGetSelected (Model, sizeof (Model));
  if (Model[0] == '\0') {
    BoardHwPlatformName (Model, sizeof (Model));
  }
  if (Model[0] == '\0') {
    AsciiStrCpyS (Model, sizeof (Model), "-");
  }

  BoardSocMarketingName (Soc, sizeof (Soc));
  if (Soc[0] == '\0') {
    AsciiStrCpyS (Soc, sizeof (Soc), "-");
  }

  if (!EFI_ERROR (GetDdrSize (&Ddr)) && (Ddr != 0)) {
    if (Ddr >= (1ULL << 30)) {
      AsciiSPrint (Ram, sizeof (Ram), "%u GB",
                   (UINT32)((Ddr + (1ULL << 29)) >> 30));
    } else {
      AsciiSPrint (Ram, sizeof (Ram), "%u MB", (UINT32)(Ddr >> 20));
    }
  } else {
    AsciiStrCpyS (Ram, sizeof (Ram), "-");
  }

  ArmdeckUiFormatSize (mSdXblBytes, Sd, sizeof (Sd));
  AsciiStrCpyS (Date, sizeof (Date), __DATE__);

  Rows[0].Label = En ? "Model" : "机型";
  Rows[0].Value = Model;
  Rows[1].Label = En ? "SoC" : "处理器";
  Rows[1].Value = Soc;
  Rows[2].Label = En ? "RAM" : "内存";
  Rows[2].Value = Ram;
  Rows[3].Label = En ? "SD" : "SD 卡";
  Rows[3].Value = Sd;
  Rows[4].Label = En ? "ABL" : "ABL 版本";
  Rows[4].Value = ArmdeckInfoBuildTag ();
  Rows[5].Label = En ? "Build date" : "构建日期";
  Rows[5].Value = Date;

  ZeroMem (&Cfg, sizeof (Cfg));
  Cfg.Title       = Title;
  /* b400: 标题用 42px（armdecklistx）；作者一行做 30px 副标题；免责声明
   * 放页脚右侧（右对齐），按键提示仍在页脚左侧。 */
  Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
  Cfg.Subtitle    = (Sub2[0] != '\0') ? Sub2 : NULL;
  Cfg.Subtitle2   = NULL;
  Cfg.Footer      = Hint;
  Cfg.FooterRight = (Sub1[0] != '\0') ? Sub1 : NULL;
  /* b404: 说明卡是页面级静态内容，只在整页绘制时画一次；换项不触碰它。
   * b405 bisect：ARMDECK_DESC_BISECT>0 时改为主菜单每项描述。 */
  Cfg.PageDesc    = En ? "VOL selects, POWER confirms; hold VOL to rotate the screen."
                       : "音量键选择，电源键确认；长按音量键可旋转屏幕。";
#if ARMDECK_DESC_BISECT
  Cfg.Descs       = En ? mOptionMenuDescEn : mOptionMenuDescZh;
  Cfg.DescCount   = ARRAY_SIZE (mOptionMenuDescZh);
#endif
  Cfg.DescHeading = En ? "Info" : "说明";
  Cfg.InfoRows    = Rows;
  Cfg.InfoCount   = ARRAY_SIZE (Rows);
  Cfg.InfoHeading = En ? "Device Info" : "设备信息";
  Cfg.Selection   = Hi;
  {
    UINT32 DropOpt = 0;
    UINT32 OptIdx  = 0;

    for (I = 0; I < ARRAY_SIZE (mOptionMenuMsgInfoZh); I++) {
      if (Msg[I].Attribute == OPTION_ITEM) {
        if (Msg[I].Action == ARMDECK_BOOT_OPTIONS) {
          DropOpt = OptIdx;
        }
        OptIdx++;
      }
    }
    Cfg.InlineDropdown = TRUE;
    Cfg.DropdownOption = DropOpt;
    Cfg.DropdownValue  = ArmdeckBootOptionsInlineLabel ();
  }

  (VOID)ArmdeckUiMenuShow (OptionMenuInfo, Msg,
                           ARRAY_SIZE (mOptionMenuMsgInfoZh), &Cfg);
  return EFI_SUCCESS;
}


/**
Draw the verified boot option menu
@param[out] OptionMenuInfo    The option info
@retval     EFI_SUCCESS       The entry point is executed successfully.
@retval     other             Some error occurs when executing this entry point.
 **/
EFI_STATUS
VerifiedBootOptionMenuShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  EFI_STATUS Status = EFI_SUCCESS;

  /* 菜单接管屏幕：停掉图形启动日志，别让后续 DEBUG 画到菜单上。 */
  ArmdeckBootLogDisable ();
  UINT32 Location = 0;
  UINT32 i = 0;

  if (!Is_VERIFIED_BOOT_2 ()) {
    return EFI_UNSUPPORTED;
  }

  /* b413: 不再单独 ClearScreen —— 下面的 ArmdeckUiMenuShow/UiPageBeginEx 会
   * 用页面底色填满整屏；这里再清一次只会让进主菜单时多闪一帧。 */
  /* 重画主菜单（切换自动启动/语言、旋转屏幕）时保留原高亮项；
   * 从子页返回或首次进入时仍从第一项开始。 */
  {
    UINT32 KeepSel = mArmdeckMainMenuSel;

    if (OptionMenuInfo->Info.MenuType == DISPLAY_MENU_MORE_OPTION) {
      KeepSel = OptionMenuInfo->Info.OptionIndex;
    }
    mArmdeckMainMenuSel = KeepSel;
    ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
    OptionMenuInfo->Info.OptionIndex = KeepSel;
  }

  /* v195: 立刻把 MenuType 设成主菜单。ZeroMem 会清成 0 == DISPLAY_MENU_YELLOW，
   * 而 YELLOW 的按键分派是 {NULL, NULL, PowerKeyFunc}（音量键无效、电源键打印
   * "PRESS POWER KEY TO CONTINUE"）。若绘制循环中途出任何岔子，MenuType 停在
   * YELLOW 就会让整个菜单"音量键失灵"。先设对，后面的绘制失败也不影响按键。 */
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_MORE_OPTION;
  /* 按菜单语言选中/英一套（数组布局一致，仅文本不同）。 */
  OptionMenuInfo->Info.MsgInfo = ArmdeckMenuLangIsEnglish ()
                                     ? mOptionMenuMsgInfoEn
                                     : mOptionMenuMsgInfoZh;

  /* 主菜单「自动启动」内联显示当前值。 */
  {
    MENU_MSG_INFO  *AutoMenu = OptionMenuInfo->Info.MsgInfo;
    CONST CHAR8    *Label = ArmdeckMenuAutoBootLabel ();
    UINT32          k;

    for (k = 0; k < ARRAY_SIZE (mOptionMenuMsgInfoZh); k++) {
      if (AutoMenu[k].Action == ARMDECK_AUTOBOOT_MAIN) {
        if (ArmdeckMenuLangIsEnglish ()) {
          AsciiSPrint (AutoMenu[k].Msg, sizeof (AutoMenu[k].Msg),
                       "\xE2\x80\x8B" "> Auto boot: %a", Label);
        } else {
          AsciiSPrint (AutoMenu[k].Msg, sizeof (AutoMenu[k].Msg),
                       "> 自动启动：%a", Label);
        }
      }
    }
  }

  /* 主菜单「启动选项」保持纯标签，当前值放到右侧行内下拉控件里显示。 */
  {
    MENU_MSG_INFO *BootOpt = OptionMenuInfo->Info.MsgInfo;
    UINT32         k;

    for (k = 0; k < ARRAY_SIZE (mOptionMenuMsgInfoZh); k++) {
      if (BootOpt[k].Action == ARMDECK_BOOT_OPTIONS) {
        AsciiStrCpyS (BootOpt[k].Msg, sizeof (BootOpt[k].Msg),
                      ArmdeckMenuLangIsEnglish ()
                          ? "\xE2\x80\x8B" "> Boot options"
                          : "> 启动选项");
      }
    }
  }

  /* 「选择机型」项后面补上当前选中的机型名，例如「> 选择机型(ROCKNIX兼容):Odin3」。
   * ArmdeckModelGetSelected() 只读 NV 变量，不扫描，绘制时调用安全。
   * b375: 必须无条件重写本行文字——Msg 是 mOptionMenuMsgInfoZh/En 的 static
   * 缓冲，一旦写入 ":名字" 就永久粘住。旧代码仅在 Model 非空时覆盖，导致
   * 「还原 ABL 为默认状态」删掉 NV 后，本行仍残留上次选中的机型名（NV 实际
   * 已删，重启才恢复正常）。空 Model 时显式复位成默认无名字文本。 */
  {
    MENU_MSG_INFO  *ModelMenu = OptionMenuInfo->Info.MsgInfo;
    CHAR8           Model[64];
    UINT32          k;

    ArmdeckModelGetSelected (Model, sizeof (Model));
    for (k = 0; k < ARRAY_SIZE (mOptionMenuMsgInfoZh); k++) {
      if (ModelMenu[k].Action == ARMDECK_MODEL_SELECT) {
        if (Model[0] != '\0') {
          if (ArmdeckMenuLangIsEnglish ()) {
            AsciiSPrint (ModelMenu[k].Msg, sizeof (ModelMenu[k].Msg),
                         "\xE2\x80\x8B" "> Model Select (ROCKNIX):%a", Model);
          } else {
            AsciiSPrint (ModelMenu[k].Msg, sizeof (ModelMenu[k].Msg),
                         "> 选择机型(ROCKNIX兼容):%a", Model);
          }
        } else {
          if (ArmdeckMenuLangIsEnglish ()) {
            AsciiSPrint (ModelMenu[k].Msg, sizeof (ModelMenu[k].Msg),
                         "\xE2\x80\x8B" "> Model Select (ROCKNIX)");
          } else {
            AsciiSPrint (ModelMenu[k].Msg, sizeof (ModelMenu[k].Msg),
                         "> 选择机型(ROCKNIX兼容)");
          }
        }
      }
    }
  }

  /* Location 字段仍按字体行高顺序累加（保持旧字段语义）；可选项由
   * ArmdeckUiMenuShow() 统一收集，屏幕排版也在那里完成。 */
  for (i = 0; i < ARRAY_SIZE (mOptionMenuMsgInfoZh); i++) {
    OptionMenuInfo->Info.MsgInfo[i].Location = Location;
    Location +=
        (OptionMenuInfo->Info.MsgInfo[i].ScaleFactorType == BIG_FACTOR)
            ? ARMDECK_LEGACY_BIG_HEIGHT
            : ARMDECK_FONT_SMALL_HEIGHT;
  }

  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_MORE_OPTION;

  /* In-place redraw keeps the previous main-menu highlight (set above). */

  /* 在主菜单绘制前枚举好卷，避免点击下拉时触发 ConnectController 清屏。 */
  ArmdeckBootOptionsPrepare ();

  Status = ArmdeckUiMainMenuShow (OptionMenuInfo);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ARMDECK: GUI menu failed (%r)\n", Status));
    /* b389: 不能静默留黑屏。MenuType 已经是 MORE_OPTION，长按音量键仍会
     * 重挂显示并重画；这里再尽力画一张消息页说明原因。 */
    ArmdeckUiMessageShow (
        "ARMDECK", ArmdeckUiAccent (BGR_RED),
        "主菜单绘制失败（字体或显示未就绪）。长按音量键可重挂显示并重画。",
        "长按音量键 重试");
    Status = EFI_SUCCESS;
  }

  if (Status != EFI_SUCCESS) {
    /* The dispatcher only needs MenuType/MsgInfo/OptionItems, so a failed
     * highlight must not turn the whole page into an error. */
    DEBUG ((EFI_D_ERROR, "Highlighting the first entry failed: %r\n", Status));
    Status = EFI_SUCCESS;
  }

  return Status;
}

/* b386: 消息页用的纯文本（去掉首尾空行/空格，正文里的换行保留）。 */
STATIC VOID
ArmdeckUiTrimCopy (CONST CHAR8 *Src, CHAR8 *Dst, UINTN Size)
{
  CONST CHAR8 *P;
  UINTN        End;

  if ((Dst == NULL) || (Size == 0)) {
    return;
  }
  Dst[0] = '\0';
  if (Src == NULL) {
    return;
  }
  P = Src;
  while ((*P != '\0') &&
         ((*P == ' ') || (*P == '\n') || (*P == '\r') || (*P == '\t'))) {
    P++;
  }
  End = AsciiStrLen (P);
  while ((End > 0) &&
         ((P[End - 1] == ' ') || (P[End - 1] == '\n') ||
          (P[End - 1] == '\r') || (P[End - 1] == '\t'))) {
    End--;
  }
  if (End >= Size) {
    End = Size - 1;
  }
  CopyMem (Dst, P, End);
  Dst[End] = '\0';
}

/* 警告页正文：警告文字 + 链接 + 提示 + 指纹（YELLOW）+（可选）继续提示。
 * 内容与旧文字页一致，只是排版交给消息页。 */
STATIC VOID
ArmdeckUiWarningBody (DISPLAY_MENU_TYPE Type, BOOLEAN Continue, CHAR8 *Out,
                      UINTN Size)
{
  CHAR8 Part[MAX_MSG_SIZE];

  if ((Out == NULL) || (Size == 0)) {
    return;
  }
  Out[0] = '\0';

  ArmdeckUiTrimCopy (mMenuMsgInfo[Type].WarningMsg.Msg, Part, sizeof (Part));
  AsciiStrnCatS (Out, Size, Part, AsciiStrLen (Part));

  ArmdeckUiTrimCopy (mMenuMsgInfo[Type].UrlMsg.Msg, Part, sizeof (Part));
  if (Part[0] != '\0') {
    AsciiStrnCatS (Out, Size, "\n\n", 2);
    AsciiStrnCatS (Out, Size, Part, AsciiStrLen (Part));
  }

  ArmdeckUiTrimCopy (mMenuMsgInfo[Type].NoticeMsg.Msg, Part, sizeof (Part));
  if (Part[0] != '\0') {
    AsciiStrnCatS (Out, Size, "\n\n", 2);
    AsciiStrnCatS (Out, Size, Part, AsciiStrLen (Part));
  }

  if ((Type == DISPLAY_MENU_YELLOW) &&
      (mMenuMsgInfo[Type].Fingerprint.Msg[0] != '\0')) {
    ArmdeckUiTrimCopy (mMenuMsgInfo[Type].Fingerprint.Msg, Part,
                       sizeof (Part));
    AsciiStrnCatS (Out, Size, "\n\n", 2);
    AsciiStrnCatS (Out, Size, Part, AsciiStrLen (Part));
  }

  if (Continue) {
    AsciiStrnCatS (Out, Size, "\n\nPRESS POWER KEY TO CONTINUE",
                   AsciiStrLen ("\n\nPRESS POWER KEY TO CONTINUE"));
  }
}

/* 画一张警告消息页（header + 大卡 + 页脚）。 */
STATIC VOID
ArmdeckUiWarningShow (OPTION_MENU_INFO *OptionMenuInfo, DISPLAY_MENU_TYPE Type,
                      BOOLEAN Continue)
{
  CHAR8 Title[64];
  CHAR8 Body[1024];

  ArmdeckUiTrimCopy (mMenuMsgInfo[Type].WarningTitle.Msg, Title,
                     sizeof (Title));
  ArmdeckUiWarningBody (Type, Continue, Body, sizeof (Body));

  ArmdeckUiMessageShow (Title,
                        ArmdeckUiAccent (mMenuMsgInfo[Type].WarningTitle.FgColor),
                        Body,
                        ArmdeckMenuLangIsEnglish ()
                            ? (Continue ? "POWER  Continue" : "POWER  Pause boot")
                            : (Continue ? "电源键 继续" : "电源键 暂停启动"));
}

/**
  Update the verified boot menu（警告页按下第一次电源键：追加"继续"提示）
  @param[out] OptionMenuInfo  The option info
  @retval     EFI_SUCCESS     The entry point is executed successfully.
 **/
EFI_STATUS
VerifiedBootMenuUpdateShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  if (!Is_VERIFIED_BOOT_2 ()) {
    return EFI_UNSUPPORTED;
  }

  ArmdeckUiWarningShow (OptionMenuInfo, OptionMenuInfo->Info.MenuType, TRUE);
  OptionMenuInfo->Info.TimeoutTime = 60;
  if (OptionMenuInfo->Info.MsgInfo != NULL) {
    OptionMenuInfo->Info.MsgInfo->Action = POWEROFF;
  }
  return EFI_SUCCESS;
}

/**
  Draw the verified boot menu（警告页）
  @param[in]  Type              The warning menu type
  @param[out] OptionMenuInfo    The option info
  @retval     EFI_SUCCESS       The entry point is executed successfully.
 **/
EFI_STATUS
VerifiedBootMenuShowScreen (OPTION_MENU_INFO *OptionMenuInfo,
                            DISPLAY_MENU_TYPE Type)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (!Is_VERIFIED_BOOT_2 ()) {
    return EFI_UNSUPPORTED;
  }
  if (Type >= DISPLAY_MENU_MAX) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));

  if (Type == DISPLAY_MENU_YELLOW) {
    UINT8 FingerPrint[MAX_MSG_SIZE];
    UINTN FingerPrintLen = 0;

    Status = GetCertFingerPrint (FingerPrint, ARRAY_SIZE (FingerPrint),
                                 &FingerPrintLen);
    if (Status == EFI_SUCCESS) {
      UINTN DisplayStrLen = FingerPrintLen * 2;
      CHAR8 *DisplayStr   = AllocateZeroPool (DisplayStrLen);

      if (DisplayStr != NULL) {
        GetHexString (DisplayStr, FingerPrint, FingerPrintLen);
        GetDisplayOutPut (mMenuMsgInfo[Type].Fingerprint.Msg, MAX_MSG_SIZE,
                          DisplayStr, DisplayStrLen);
        FreePool (DisplayStr);
      }
    } else {
      AsciiSPrint (mMenuMsgInfo[Type].Fingerprint.Msg, MAX_MSG_SIZE,
                   "ID: %a\n", "unsupported");
    }
  }

  ArmdeckUiWarningShow (OptionMenuInfo, Type, FALSE);

  OptionMenuInfo->Info.MenuType = Type;
  /* 超时行为不变：RED/EIO 30s，其余 10s。 */
  if ((Type == DISPLAY_MENU_RED) || (Type == DISPLAY_MENU_EIO)) {
    OptionMenuInfo->Info.TimeoutTime = 30;
  } else {
    OptionMenuInfo->Info.TimeoutTime = 10;
  }
  /* 超时关机判断读的是 MsgInfo->Action；保持指向 NoticeMsg。 */
  OptionMenuInfo->Info.MsgInfo = &mMenuMsgInfo[Type].NoticeMsg;

  return EFI_SUCCESS;
}

/**
  Draw the verified boot menu and start to detect the key's status
  @param[in] Type     The type of the warning menu:
                      [DISPLAY_MENU_YELLOW]  ----- Yellow warning menu
                      [DISPLAY_MENU_ORANGE]  ----- Orange warning menu
                      [DISPLAY_MENU_RED]     ----- Red warning menu
                      [DISPLAY_MENU_EIO]     ----- dm-verity EIO warning menu
 @retval EFI_SUCCESS  The entry point is executed successfully.
 @retval other        Some error occurs when executing this entry point.
**/
EFI_STATUS
DisplayVerifiedBootMenu (DISPLAY_MENU_TYPE Type)
{
  EFI_STATUS Status = EFI_SUCCESS;
  OPTION_MENU_INFO *OptionMenuInfo;

  if (!Is_VERIFIED_BOOT_2 ()) {
    return EFI_UNSUPPORTED;
  }

  if (IsEnableDisplayMenuFlagSupported ()) {
    OptionMenuInfo = &gMenuInfo;
    DrawMenuInit ();

    /* Initialize the last_msg_type */
    OptionMenuInfo->LastMenuType = OptionMenuInfo->Info.MenuType;

    Status = VerifiedBootMenuShowScreen (OptionMenuInfo, Type);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Unable to show verified menu on screen: %r\n",
              Status));
      return Status;
    }
    if (Type != DISPLAY_MENU_RED) {
      MenuKeysDetectionInit (OptionMenuInfo);
    }
  } else {
    DEBUG ((EFI_D_INFO, "Display menu is not enabled!\n"));
    Status = EFI_NOT_STARTED;
  }

  return Status;
}

/**
  Draw the single boot menu and start detecting the keys.

  This is the standalone entry point, reached by holding volume-down at
  power-on. It is the same page the warning menus used to offer as their option
  list; the entries that only the old ARMDECK menu had now live here too, so
  there is a single menu to maintain.
**/
VOID
DisplayVerifiedBootMainMenu (VOID)
{
  EFI_STATUS Status;
  OPTION_MENU_INFO *OptionMenuInfo;

  if (!IsEnableDisplayMenuFlagSupported ()) {
    DEBUG ((EFI_D_INFO, "Display menu is not enabled!\n"));
    return;
  }

  OptionMenuInfo = &gMenuInfo;
  DrawMenuInit ();

  Status = VerifiedBootOptionMenuShowScreen (OptionMenuInfo);
  if (Status != EFI_SUCCESS) {
    /* v195: 即使个别行没画出来（缺字形/越界等），也不要直接 return ——
     * 那会让按键检测根本不启动，表现为"音量键全失灵、只有电源键"。
     * MenuType 已在 ShowScreen 里设好，照常注册按键检测即可。 */
    DEBUG ((EFI_D_ERROR, "Unable to show the boot menu: %r\n", Status));
  }

  /* 主菜单不设倒计时："自动启动"由 LinuxLoader 在手势判定阶段处理（不按任何键
   * 时就直接走配置的来源并跳过菜单），菜单一旦显示就等用户按键。 */
  OptionMenuInfo->Info.TimeoutTime = 0;

  MenuKeysDetectionInit (OptionMenuInfo);
  DEBUG ((EFI_D_INFO, "Boot menu shown, waiting for a key\n"));
}

/**
  Repaint the single boot menu into OptionMenuInfo without touching the key
  detection event.

  MUST be used for every page switch that happens inside MenuKeysHandler:
  MenuKeysDetectionInit() cancels and closes CallbackKeyDetection, and doing
  that from the notify function of that very event is a use-after-free (the
  timer event is freed and then immediately reallocated by CreateEvent, so the
  DXE core walks over corrupted memory). The page switch therefore only
  repaints; the existing event keeps running, reads the new MenuType from its
  own Context and dispatches on it.

  Taking the OPTION_MENU_INFO as a parameter matters: the fastboot page owns a
  separate instance, and painting the boot menu into *that* one is how the
  fastboot page's "Boot Menu" entry switches page without recreating the event.
**/
EFI_STATUS
VerifiedBootMenuRedrawMenu (OPTION_MENU_INFO *OptionMenuInfo)
{
  EFI_STATUS Status;

  DrawMenuInit ();

  Status = VerifiedBootOptionMenuShowScreen (OptionMenuInfo);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to show the boot menu: %r\n", Status));
    return Status;
  }

  OptionMenuInfo->Info.TimeoutTime = 0;

  return EFI_SUCCESS;
}
