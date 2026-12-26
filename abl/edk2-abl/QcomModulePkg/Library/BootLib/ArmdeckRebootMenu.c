/** @file ArmdeckRebootMenu.c

  b383: 主菜单「重启…」→ 单选弹框（重启 / 恢复模式 / EDL / 返回）。

  外观沿用同一个图形层（ArmdeckUiRender.c：页框 + 列表 + 单选圈 + 说明卡 +
  设备信息/操作卡 + 底部操作条），布局参考 LK 的 bm_ui_pick。b386 起不再有
  文字回退路径：所有页面都走 GUI。

  页面只负责"选"，按下电源键后动作照旧交给 UpdateDeviceStatus() 的
  RESTART/RECOVER/BOOT_EDL；「返回」用 ARMDECK_BACK 回主菜单。
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DrawUI.h>
#include <Library/PrintLib.h>
#include <Library/ArmdeckInfo.h>
#include <Library/ArmdeckRebootMenu.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckUiRender.h>

/* 纯 ASCII 行前缀一个零宽空格，强制文字走 CJK 字体（同其它页面）。 */
#define ARMDECK_NON_ASCII_MARK "\xE2\x80\x8B"

typedef struct {
  CONST CHAR8 *Label;
  UINT32       Action;
  UINT32       Accent;
} ARMDECK_REBOOT_ENTRY;

STATIC CONST ARMDECK_REBOOT_ENTRY mRebootMenuZh[ARMDECK_REBOOT_ITEM_COUNT] = {
    { "重启",
      RESTART,
      ARMDECK_UI_GREEN },
    { "恢复模式 (Recovery)",
      RECOVER,
      ARMDECK_UI_RED },
    { "EDL 模式",
      BOOT_EDL,
      ARMDECK_UI_RED },
    { "返回",
      ARMDECK_BACK,
      ARMDECK_UI_TEXT },
};

STATIC CONST ARMDECK_REBOOT_ENTRY mRebootMenuEn[ARMDECK_REBOOT_ITEM_COUNT] = {
    { ARMDECK_NON_ASCII_MARK "Restart",
      RESTART,
      ARMDECK_UI_GREEN },
    { ARMDECK_NON_ASCII_MARK "Recovery mode",
      RECOVER,
      ARMDECK_UI_RED },
    { ARMDECK_NON_ASCII_MARK "EDL mode",
      BOOT_EDL,
      ARMDECK_UI_RED },
    { ARMDECK_NON_ASCII_MARK "Back",
      ARMDECK_BACK,
      ARMDECK_UI_TEXT },
};

STATIC UINT32  mRebootIndex;

/* b409: 重启弹框每项一句说明（顺序 = 重启/Recovery/EDL/返回）。 */
STATIC CONST CHAR8 *mRebootDescZh[] = {
    "立即重启设备，正常进入系统。",
    "重启并进入 Recovery 恢复模式。",
    "重启到 EDL（9008 紧急下载）模式，仅供刷机使用。",
    "不执行任何重启，返回主菜单。",
};

STATIC CONST CHAR8 *mRebootDescEn[] = {
    "Reboot the device and boot the system normally.",
    "Reboot into Recovery mode.",
    "Reboot into EDL (9008 emergency download). Flashing only.",
    "Do not reboot; return to the main menu.",
};

/* 列表数据：标题/提示/分隔线 + 5 个可选项（Action 供 PowerKeyFunc 读取）。 */
STATIC MENU_MSG_INFO mRebootTextZh[ARMDECK_REBOOT_ITEM_COUNT + 4];
STATIC MENU_MSG_INFO mRebootTextEn[ARMDECK_REBOOT_ITEM_COUNT + 4];

STATIC CONST ARMDECK_REBOOT_ENTRY *
ArmdeckRebootEntries (BOOLEAN English)
{
  return English ? mRebootMenuEn : mRebootMenuZh;
}

/* 填好消息行，返回行数。 */
STATIC UINT32
ArmdeckRebootBuildMenu (MENU_MSG_INFO *Menu, BOOLEAN English)
{
  CONST ARMDECK_REBOOT_ENTRY *Entry = ArmdeckRebootEntries (English);
  UINT32                      Row = 0;
  UINT32                      Index;

  SetMenuMsgInfo (&Menu[Row++], English ? "Reboot" : "重启", COMMON_FACTOR,
                  BGR_CYAN, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&Menu[Row++],
                  English ? ARMDECK_NON_ASCII_MARK
                            "Choose how to reboot"
                          : "选择要执行的重启方式",
                  COMMON_FACTOR, BGR_SILVER, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&Menu[Row++], "____________________", COMMON_FACTOR,
                  BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);
  for (Index = 0; Index < ARMDECK_REBOOT_ITEM_COUNT; Index++) {
    CHAR8  Label[MAX_MSG_SIZE];

    AsciiSPrint (Label, sizeof (Label), English ? ARMDECK_NON_ASCII_MARK "> %a"
                                                : "> %a",
                 Entry[Index].Label);
    SetMenuMsgInfo (&Menu[Row++], Label, COMMON_FACTOR,
                    (Entry[Index].Action == RESTART)        ? BGR_GREEN
                    : (Entry[Index].Action == ARMDECK_BACK) ? BGR_WHITE
                                                            : BGR_RED,
                    BGR_BLACK, OPTION_ITEM, 0, Entry[Index].Action);
  }

  return Row;
}

/* ---- 对外接口 ----------------------------------------------------------- */

VOID
ArmdeckRebootMenuShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  CONST ARMDECK_REBOOT_ENTRY *Entry;
  ARMDECK_UI_INFO_ROW         Keys[4];
  ARMDECK_UI_MENU             Cfg;
  MENU_MSG_INFO              *Menu;
  BOOLEAN                     English = ArmdeckMenuLangIsEnglish ();
  UINT32                      Rows;
  UINT32                      Index;

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));

  mRebootIndex = 0;
  Entry        = ArmdeckRebootEntries (English);
  Menu         = English ? mRebootTextEn : mRebootTextZh;
  Rows         = ArmdeckRebootBuildMenu (Menu, English);

  Keys[0].Label = English ? "Vol +" : "音量 +";
  Keys[0].Value = English ? "Previous" : "上一项";
  Keys[1].Label = English ? "Vol -" : "音量 -";
  Keys[1].Value = English ? "Next" : "下一项";
  Keys[2].Label = English ? "Power" : "电源键";
  Keys[2].Value = English ? "Apply" : "执行";
  Keys[3].Label = English ? "Back item" : "「返回」项";
  Keys[3].Value = English ? "Cancel" : "取消";

  ZeroMem (&Cfg, sizeof (Cfg));
  Cfg.Title       = English ? "Reboot" : "重启";
  Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
  Cfg.Subtitle    = English ? "Choose how to reboot" : "选择要执行的重启方式";
  Cfg.Footer      = English ? "VOL  Select    POWER  Confirm"
                            : "音量键 选择    电源键 确认";
  Cfg.PageDesc    = English
                        ? "Reboot, Recovery or EDL; VOL selects, "
                          "POWER confirms."
                        : "重启、Recovery 或 EDL；音量键选择，电源键确认。";
  Cfg.Descs       = English ? mRebootDescEn : mRebootDescZh;
  Cfg.DescCount   = ARRAY_SIZE (mRebootDescZh);
  Cfg.DescHeading = English ? "Info" : "说明";
  Cfg.InfoRows    = Keys;
  Cfg.InfoCount   = ARRAY_SIZE (Keys);
  Cfg.InfoHeading = English ? "Keys" : "操作";
  Cfg.Selection   = mRebootIndex;
  Cfg.ListRows    = ARMDECK_REBOOT_ITEM_COUNT;
  Cfg.Radio       = TRUE;

  (VOID)ArmdeckUiMenuShow (OptionMenuInfo, Menu, Rows, &Cfg);

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_REBOOT;
  OptionMenuInfo->Info.OptionIndex = mRebootIndex;
  OptionMenuInfo->Info.TimeoutTime = 0;
}

VOID
ArmdeckRebootMenuReset (VOID)
{
  mRebootIndex = 0;
  ArmdeckUiReset ();
}
