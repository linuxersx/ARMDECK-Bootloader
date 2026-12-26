/** @file ArmdeckUninstallMenu.c
  卸载内部储存上的 Linux（CFW）的 UI：分区列表页 + 二次确认页。

  主菜单「卸载内部储存Linux」→ 分区列表页（ArmdeckMenuShowUninstallListScreen）
  → 二次确认页（ArmdeckMenuShowUninstallScreen）→ ArmdeckUninstallCfw()。
  逻辑在 ArmdeckUninstall.c，这里只负责画页面。

  移植自 AYANEO Pocket Ace overlay 的 ArmdeckMenu.c（同名函数）。
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckUninstall.h>

/* 纯 ASCII 行前缀一个零宽空格（U+200B，UTF-8 E2 80 8B），强制这行走 CJK 字体
 * 渲染 —— 否则它会落到 sysfont 的大字档，行高/字号与菜单里的中文行不一致
 * （分区行尤其明显）。与设置页 ArmdeckSettings.c 用的是同一招。 */
#define ARMDECK_NON_ASCII_MARK "\xE2\x80\x8B"

/* 容量格式化（与系统信息页同款，十进制 TB/GB/MB/B）。 */
STATIC VOID
ArmdeckFormatCapacity (
  IN  UINT64 Bytes,
  OUT CHAR8  *Buffer,
  IN  UINTN  BufferSize
  )
{
  if (Bytes >= 1000000000000ULL) {
    AsciiSPrint (Buffer, BufferSize, "%u.%u TB",
                 (UINT32)(Bytes / 1000000000000ULL),
                 (UINT32)((Bytes % 1000000000000ULL) / 100000000000ULL));
  } else if (Bytes >= 1000000000ULL) {
    AsciiSPrint (Buffer, BufferSize, "%u GB",
                 (UINT32)((Bytes + 500000000ULL) / 1000000000ULL));
  } else if (Bytes >= 1000000ULL) {
    AsciiSPrint (Buffer, BufferSize, "%u MB",
                 (UINT32)((Bytes + 500000ULL) / 1000000ULL));
  } else {
    AsciiSPrint (Buffer, BufferSize, "%u B", (UINT32)Bytes);
  }
}

STATIC MENU_MSG_INFO mArmdeckUninstallMenuZh[] = {
    {{"卸载内部储存上的 Linux"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"\n将删除 userdata 之后的所有分区，并把 userdata 扩展到磁盘末尾。"},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"此操作不可逆，Linux 数据会全部丢失！"},
     COMMON_FACTOR,
     BGR_RED,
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
    {{"> 确认卸载"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_UNINSTALL_CONFIRM},
    {{"> 取消"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_BACK},
};

STATIC MENU_MSG_INFO mArmdeckUninstallMenuEn[] = {
    {{ARMDECK_NON_ASCII_MARK "Uninstall Linux on internal storage"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{ARMDECK_NON_ASCII_MARK "\nAll partitions after userdata will be deleted, and userdata will be expanded to the end of the disk."},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{ARMDECK_NON_ASCII_MARK "This is IRREVERSIBLE. All Linux data will be lost!"},
     COMMON_FACTOR,
     BGR_RED,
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
    {{ARMDECK_NON_ASCII_MARK "> Uninstall"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_UNINSTALL_CONFIRM},
    {{ARMDECK_NON_ASCII_MARK "> Cancel"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_BACK},
};

/* b409: 卸载确认页每项说明（卸载 / 取消）。 */
STATIC CONST CHAR8 *mArmdeckUninstallDescZh[] = {
    "删除 userdata 之后的分区，并把 userdata 扩到磁盘末尾。",
    "不删除任何分区，回主菜单。",
};

STATIC CONST CHAR8 *mArmdeckUninstallDescEn[] = {
    "Delete partitions after userdata and grow userdata to disk end.",
    "Delete nothing; back to the main menu.",
};

VOID
ArmdeckMenuShowUninstallScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  MENU_MSG_INFO  *Menu;
  BOOLEAN         English = ArmdeckMenuLangIsEnglish ();
  CHAR8           Title[128];
  ARMDECK_UI_MENU Cfg;

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_UNINSTALL;

  Menu = English ? mArmdeckUninstallMenuEn : mArmdeckUninstallMenuZh;
  ArmdeckUiTextClean (Menu[0].Msg, Title, sizeof (Title), FALSE, TRUE);

  ZeroMem (&Cfg, sizeof (Cfg));
  Cfg.Title       = Title;
  Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
  Cfg.Footer      = English ? "VOL  Select    POWER  Confirm"
                            : "音量键 选择    电源键 确认";
  Cfg.PageDesc    = English
                        ? "Deletes partitions after userdata and grows "
                          "userdata to disk end. Irreversible."
                        : "删除 userdata 之后的分区并把 userdata 扩到磁盘末尾，"
                          "不可逆。";
  Cfg.Descs       = English ? mArmdeckUninstallDescEn : mArmdeckUninstallDescZh;
  Cfg.DescCount   = ARRAY_SIZE (mArmdeckUninstallDescZh);
  Cfg.DescHeading = English ? "Info" : "说明";
  (VOID)ArmdeckUiMenuShow (OptionMenuInfo, Menu,
                           ARRAY_SIZE (mArmdeckUninstallMenuZh), &Cfg);

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_UNINSTALL;
  OptionMenuInfo->Info.TimeoutTime = 0;
}

/* b372: 卸载确认流程的第一步 —— 列出内部存储上的分区（名字 + 大小；userdata
 * 及其之后会删/扩的项标红），底部是「继续卸载 / 取消」。 */
STATIC MENU_MSG_INFO mArmdeckUninstallListMenu[ARMDECK_PART_MAX + 5];

VOID
ArmdeckMenuShowUninstallListScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  ARMDECK_INTERNAL_PART  Parts[ARMDECK_PART_MAX];
  BOOLEAN            English = ArmdeckMenuLangIsEnglish ();
  CHAR8              Cap[16];
  UINT32             Count;
  UINT32             i;
  UINT32             Row = 0;

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_UNINSTALL_LIST;

  SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++],
                  English ? ARMDECK_NON_ASCII_MARK "ARMDECK internal storage"
                          : "ARMDECK 内部存储",
                  BIG_FACTOR, BGR_CYAN, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++], "", COMMON_FACTOR,
                  BGR_WHITE, BGR_BLACK, LINEATION, 0, NOACTION);

  Count = ArmdeckListInternalParts (Parts, ARMDECK_PART_MAX);
  /* b415: 取证 —— 枚举结果同时写 SD 日志（每个分区的名字/容量/是否会被删）。 */
  ArmdeckLog ("[ABL] uninstall: %u partition(s)\n", Count);
  if (Count == 0) {
    SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++],
                    English ? ARMDECK_NON_ASCII_MARK "(no readable partitions)"
                            : "（没有找到内部存储分区）",
                    COMMON_FACTOR, BGR_WHITE, BGR_BLACK, LIST_TEXT, 0,
                    NOACTION);
  } else {
    for (i = 0; i < Count; i++) {
      CHAR8  Line[96];

      ArmdeckFormatCapacity (Parts[i].Bytes, Cap, sizeof (Cap));
      ArmdeckLog ("[ABL] uninstall: part '%a' %a%s\n", Parts[i].Name, Cap,
                  Parts[i].WillDelete ? " (delete/expand)" : "");
      AsciiSPrint (Line, sizeof (Line), ARMDECK_NON_ASCII_MARK "%a  %a",
                   Parts[i].Name, Cap);
      /* b416: 分区行"只显示不可选"（LIST_TEXT）：渲染器把它画进列表，但不进
       * OptionItems、不参与高亮/按键；只有继续/取消可选。 */
      SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++], Line, COMMON_FACTOR,
                      Parts[i].WillDelete ? BGR_RED : BGR_WHITE, BGR_BLACK,
                      LIST_TEXT, 0, NOACTION);
    }
  }

  SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++], "", COMMON_FACTOR,
                  BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);
  /* b415: 一个分区都没枚举到时只留「取消/返回」，避免空操作也去改 GPT。 */
  if (Count > 0) {
    SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++],
                    English ? ARMDECK_NON_ASCII_MARK "> Continue" : "> 继续卸载",
                    COMMON_FACTOR, BGR_YELLOW, BGR_BLACK, OPTION_ITEM, 0,
                    ARMDECK_UNINSTALL_GO);
  }
  SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++],
                  English ? ARMDECK_NON_ASCII_MARK "> Cancel" : "> 取消",
                  COMMON_FACTOR, BGR_GREEN, BGR_BLACK, OPTION_ITEM, 0,
                  ARMDECK_BACK);

  {
    ARMDECK_UI_MENU Cfg;
    CHAR8           Title[128];
    CHAR8           Desc[192];

    ArmdeckUiTextClean (mArmdeckUninstallListMenu[0].Msg, Title, sizeof (Title),
                        FALSE, TRUE);
    ZeroMem (&Cfg, sizeof (Cfg));
    Cfg.Title       = Title;
    Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
    Cfg.Footer      = English ? "VOL  Select    POWER  Confirm"
                              : "音量键 选择    电源键 确认";
    if (Count == 0) {
      AsciiSPrint (Desc, sizeof (Desc),
                   English ? "No internal-storage partitions found (GPT "
                             "unreadable or the disk is not ready)."
                           : "没有找到内部存储分区（GPT 读取失败或块设备未就绪）。");
    } else {
      AsciiSPrint (Desc, sizeof (Desc),
                   English ? "%u partition(s). Red rows are deleted/expanded; "
                             "this cannot be undone."
                           : "共 %u 个分区；标红的分区会被删除/扩展，操作不可逆。",
                   Count);
    }
    Cfg.PageDesc    = Desc;
    Cfg.DescHeading = English ? "Info" : "说明";
    (VOID)ArmdeckUiMenuShow (OptionMenuInfo, mArmdeckUninstallListMenu, Row,
                             &Cfg);
  }

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_UNINSTALL_LIST;
  OptionMenuInfo->Info.TimeoutTime = 0;
}
