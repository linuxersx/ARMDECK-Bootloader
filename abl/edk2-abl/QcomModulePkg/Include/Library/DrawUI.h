/* Copyright (c) 2016, 2017, 2019, The Linux Foundation. All rights reserved.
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
 * Copyright (c) 2023 Qualcomm Innovation Center, Inc. All rights reserved.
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

#ifndef _DRAWUI_H_
#define _DRAWUI_H_

#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>

/* 45 characters per line for portrait orientation
 * "720 (W) 1280(H)" : "sysfont2x" -- 720 /(8*2) = 45
 * "1080(W) 1920(H)" : "sysfont3x" -- 1080/(8*3) = 45
 * "1440(W) 2560(H)" : "sysfont4x" -- 1440/(8*4) = 45
 * "2160(W) 3840(H)" : "sysfont6x" -- 2160/(8*6) = 45
 */
#define CHAR_NUM_PERROW_POR 45

/* 80 characters per line for horizontal orientation
 * "480 (H) 640 (W)" : ""       -- 640 / (8 * 1) = 80
 * "720 (H) 1280(W)" : "sysfont2x" -- 1280/(8*2) = 80
 * "1080(H) 1920(W)" : "sysfont3x" -- 1920/(8*3) = 80
 * "1440(H) 2560(W)" : "sysfont4x" -- 2560/(8*4) = 80
 * "2160(H) 3840(W)" : "sysfont6x" -- 3840/(8*6) = 80
 */
#define CHAR_NUM_PERROW_HOR 80

/* Max row for portrait orientation
 * "720  (W) 1280(H)" : "sysfont2x" -- 1280/(19*2) = 33
 * "1080(W) 1920(H)" : "sysfont3x" -- 1920/(19*3) = 33
 * "1440(W) 2560(H)" : "sysfont4x" -- 2560/(19*4) = 33
 * "2160(W) 3840(H)" : "sysfont6x" -- 3840/(19*6) = 33
 */
#define MAX_ROW_FOR_POR 33

/* Max row for horizontal orientation
 * "480 (H) 640 (W)" : ""         -- 480/(19*1) = 25
 * "720  (H) 1280(W)" : ""        -- 720/(19*1) = 37
 * "1080(H) 1920(W)" : "sysfont2" -- 1080/(19*2) = 28
 * "1440(H) 2560(W)" : "sysfont3" -- 1440/(19*3) = 25
 * "2160(H) 3840(W)" : "sysfont4" -- 2160/(19*4) = 28
 */
#define MAX_ROW_FOR_HOR 25

#define MAX_MSG_SIZE 256
#define MAX_RSP_SIZE 64

typedef enum {
  PORTRAIT_MODE = 0,
  HORIZONTAL_MODE
} DISPLAY_MODE;

typedef enum {
  DISPLAY_MENU_YELLOW = 0,
  DISPLAY_MENU_ORANGE,
  DISPLAY_MENU_RED,
  DISPLAY_MENU_EIO,
  /* The single boot menu: it is both the warning page's option list and the
   * standalone menu entered with volume-down at power-on. */
  DISPLAY_MENU_MORE_OPTION,
  DISPLAY_MENU_UNLOCK,
  DISPLAY_MENU_FASTBOOT,
  DISPLAY_MENU_UNLOCK_CRITICAL,
  DISPLAY_MENU_LOCK,
  DISPLAY_MENU_LOCK_CRITICAL,
  DISPLAY_MENU_ARMDECK_SETTINGS,
  DISPLAY_MENU_ARMDECK_INFO,
  /* File browser: lists the .EFI files found on the SD card's FAT volume so
   * the user can pick one to start. */
  DISPLAY_MENU_ARMDECK_ESP_FILES,
  /* 「卸载内部储存Linux」：LIST = 分区列表页，UNINSTALL = 二次确认页。 */
  DISPLAY_MENU_ARMDECK_UNINSTALL_LIST,
  DISPLAY_MENU_ARMDECK_UNINSTALL,
  /* 「选择机型」页。 */
  DISPLAY_MENU_ARMDECK_MODEL,
  /* 「还原 ABL 为默认状态」的二次确认页。 */
  DISPLAY_MENU_ARMDECK_RESET,
  /* b383: 「重启…」单选弹框（重启 / Recovery / bootloader / EDL / 返回）。 */
  DISPLAY_MENU_ARMDECK_REBOOT,
  /* LK 风格「启动选项」：Android + Linux 条目 + EFI 条目 + 浏览 + 返回。 */
  DISPLAY_MENU_ARMDECK_BOOT_OPTIONS,
  /* v303: 页面类型计数，用于"每页记住上次的高亮位置"的数组大小。 */
  DISPLAY_MENU_MAX
} DISPLAY_MENU_TYPE;

typedef enum {
  BGR_WHITE,
  BGR_BLACK,
  BGR_ORANGE,
  BGR_YELLOW,
  BGR_RED,
  BGR_GREEN,
  BGR_BLUE,
  BGR_CYAN,
  BGR_SILVER,
} COLOR_TYPE;

typedef enum {
  COMMON_FACTOR = 1,
  BIG_FACTOR,
  MAX_FACTORTYPE = 2,
} SCALE_FACTOR_TYPE;

typedef enum {
  POWEROFF = 0,
  RESTART,
  RECOVER,
  FASTBOOT,
  BACK,
  CONTINUE,
  FFBM,
  QMMI,
  ALTERNATESLOT,
  NOACTION,
  ESP,
  BOOT_EDL,
  ARMDECK_SETTINGS,
  ARMDECK_INFO,
  ARMDECK_BACK,
  ARMDECK_TOGGLE_SOURCE,
  ARMDECK_TOGGLE_DEBUGLOG,
  ARMDECK_ENTER_MENU,
  /* SD 卡 EFI 浏览器：BROWSE 打开列表页，DIR 在卷列表里选中某个卷或在目录间
   * 下钻，UP 向上返回，FILE 启动选中的镜像。 */
  ARMDECK_ESP_BROWSE,
  ARMDECK_ESP_DIR,
  ARMDECK_ESP_UP,
  ARMDECK_ESP_FILE,
  /* 回卷到卷列表（任何深度都能用）。 */
  ARMDECK_ESP_VOLSEL,
  /* 启动已选定的 EFI 镜像（"启动 ESP"菜单项）；没有选定过时回退到默认
   * \EFI\BOOT\BOOTAA64.EFI 搜索。 */
  ARMDECK_ESP_BOOT,
  /* 「选择机型(ROCKNIX兼容)」：扫描 \boot\grub\*.dtb，列出 model 供选择。 */
  ARMDECK_MODEL_SELECT,
  /* 机型列表里选中某项。 */
  ARMDECK_MODEL_PICK,
  /* 「卸载内部储存Linux」：进确认页 → 确认后删除 userdata 之后的分区并
   * 把 userdata 扩到磁盘末尾（不可逆，照 Armdeck 的 uninstall）。 */
  ARMDECK_UNINSTALL,
  /* b372: 确认流程第一步的「继续卸载」（列表页 → 二次确认页）。 */
  ARMDECK_UNINSTALL_GO,
  ARMDECK_UNINSTALL_CONFIRM,
  /* 设置页：循环切换"自动启动来源"和"长按音量加来源"。 */
  ARMDECK_TOGGLE_AUTOBOOT,
  ARMDECK_TOGGLE_HOLDVOLUP,
  /* 设置页：切换菜单语言（中文 / English）。持久化优先写 NV，misc 兜底。 */
  ARMDECK_TOGGLE_LANG,
  /* 设置页：切换 Android 系统槽（active slot）并重启。 */
  ARMDECK_TOGGLE_SLOT,
  /* 设置页：切换"把调试日志写到 SD 卡"的开关。 */
  ARMDECK_TOGGLE_SDLOG,
  /* 设置页：清掉 misc 开头的 QMMI/FFBM 标记（工厂 MMI cookie）。 */
  ARMDECK_CLEAR_QMMI,
  /* 设置页：「还原 ABL 为默认状态」（先二次确认，确认后清 misc/NV 并复位内存态）。 */
  ARMDECK_RESET_DEFAULTS,
  ARMDECK_RESET_CONFIRM,
  /* b383: 主菜单「重启…」→ 打开单选弹框（真正的重启动作仍沿用
   * RESTART/RECOVER/FASTBOOT/BOOT_EDL）。 */
  ARMDECK_REBOOT_MENU,
  /* 主菜单「自动启动」：直接在菜单里循环 Android / ABL菜单 / 上次启动。 */
  ARMDECK_AUTOBOOT_MAIN,
  /* 主菜单「启动选项」→ LK 风格列表页。 */
  ARMDECK_BOOT_OPTIONS,
  /* 启动选项页：提交选中条目为「上次启动」并退出菜单。 */
  ARMDECK_BOOT_PICK,
  /* 启动选项页：Android 正常启动。 */
  ARMDECK_BOOT_ANDROID,
  /* 启动选项页：打开分区文件浏览器。 */
  ARMDECK_BOOT_BROWSE,
  OPTION_ACTION_MAX,
} OPTION_ITEM_ACTION;

typedef enum {
  COMMON = 0,
  ALIGN_RIGHT,
  ALIGN_LEFT,
  OPTION_ITEM,
  LINEATION,
  /* b416: 作为列表内容显示，但不可选：不进入 OptionItems，不参与高亮/按键
   * 边界；只给"列表里的一段文字"用（卸载页的分区表）。 */
  LIST_TEXT,
} MENU_STRING_TYPE;

typedef struct {
  CHAR8 Msg[MAX_MSG_SIZE];
  UINT32 ScaleFactorType;
  UINT32 FgColor;
  UINT32 BgColor;
  UINT32 Attribute;
  UINT32 Location;
  UINT32 Action;
} MENU_MSG_INFO;

typedef struct {
  MENU_MSG_INFO *MsgInfo;
  UINT32 OptionItems[OPTION_ACTION_MAX];
  UINT32 OptionNum;
  UINT32 OptionIndex;
  UINT32 MenuType;
  UINT32 TimeoutTime;
} MENU_OPTION_ITEM_INFO;

typedef struct {
  MENU_OPTION_ITEM_INFO Info;
  UINT32 LastMenuType;
} OPTION_MENU_INFO;

VOID
SetMenuMsgInfo (MENU_MSG_INFO *MenuMsgInfo,
                CHAR8 *Msg,
                UINT32 ScaleFactorType,
                UINT32 FgColor,
                UINT32 BgColor,
                UINT32 Attribute,
                UINT32 Location,
                UINT32 Action);
EFI_STATUS BackUpBootLogoBltBuffer (VOID);
VOID RestoreBootLogoBitBuffer (VOID);
VOID FreeBootLogoBltBuffer (VOID);
VOID GopRotateDisable (VOID);
/* 每行可容纳的字符数（按缩放因子换算），供调用方截断超长行避免 WRAP 折行。 */
UINT32 GetMaxFontCount (VOID);
UINT32 GetFontScaleFactor (UINT32 ScaleFactorType);
VOID GopRotateRestore (VOID);
VOID GopRotateSetClockwise (IN BOOLEAN Clockwise);
BOOLEAN GopRotateGetClockwise (VOID);
VOID GopRotateToggle (VOID);
VOID GopRotateStepDeg (IN INT32 Delta);

/* v321: 切 USB host 后重新挂一遍显示链路（恢复 Blt/宽高 + 重取 GOP + 重 hook）。 */
VOID DrawUIResetDisplay (VOID);
VOID ArmdeckClearScreenBlack (VOID);
VOID DrawMenuInit (VOID);
VOID
ArmdeckGetDisplayResolution (UINT32 *Width, UINT32 *Height);
EFI_STATUS
ArmdeckCjkFontInit (VOID);

/* 图形化菜单（ArmdeckUiRender.c）用的文字/屏幕访问接口：以 30/42px 的
 * armdeck 字体把一行 UTF-16 画在 (X, YTop)，前景色为 0xAARRGGBB，背景透明
 * （先取屏幕像素，画完再写回，所以渐变/选中条上不会出现色块）。 */

/* 同上，但按字格高度选字体：30 = armdeck2x，42 = armdecklistx（列表标签）。 */
EFI_STATUS
ArmdeckUiDrawTextSized (CONST CHAR16 *Text, UINT32 X, UINT32 YTop,
                        UINT32 MaxWidth, UINT32 FgArgb, UINT32 FontHeight);

/* 当前绘制裁剪矩形（半开区间 [X0,X1) × [Y0,Y1)）。未设置裁剪时返回 FALSE。 */
BOOLEAN
ArmdeckUiGetClipRect (INT32 *X0, INT32 *Y0, INT32 *X1, INT32 *Y1);

EFI_GRAPHICS_OUTPUT_PROTOCOL *
ArmdeckGetGop (VOID);

#endif
