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

VOID
ArmdeckMenuShowUninstallScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  MENU_MSG_INFO  *Menu;

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_UNINSTALL;

  Menu = ArmdeckMenuLangIsEnglish () ? mArmdeckUninstallMenuEn
                                     : mArmdeckUninstallMenuZh;
  ArmdeckMenuDraw (OptionMenuInfo, Menu,
                   ARRAY_SIZE (mArmdeckUninstallMenuZh), NULL);

  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_UNINSTALL;
  OptionMenuInfo->Info.TimeoutTime = 0;
  (VOID)ArmdeckMenuHighlightSelection (OptionMenuInfo);
}

/* b372: 卸载确认流程的第一步 —— 列出内部存储上的分区（名字 + 大小；userdata
 * 及其之后会删/扩的项标红），底部是「继续卸载 / 取消」。 */
STATIC MENU_MSG_INFO mArmdeckUninstallListMenu[ARMDECK_PART_MAX + 5];

VOID
ArmdeckMenuShowUninstallListScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  ARMDECK_PART_INFO  Parts[ARMDECK_PART_MAX];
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
  if (Count == 0) {
    SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++],
                    English ? ARMDECK_NON_ASCII_MARK "(no readable partitions)"
                            : "（没找到可读分区）",
                    COMMON_FACTOR, BGR_WHITE, BGR_BLACK, COMMON, 0, NOACTION);
  } else {
    for (i = 0; i < Count; i++) {
      CHAR8  Line[96];

      ArmdeckFormatCapacity (Parts[i].Bytes, Cap, sizeof (Cap));
      AsciiSPrint (Line, sizeof (Line), ARMDECK_NON_ASCII_MARK "%a  %a",
                   Parts[i].Name, Cap);
      SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++], Line, COMMON_FACTOR,
                      Parts[i].WillDelete ? BGR_RED : BGR_WHITE, BGR_BLACK,
                      COMMON, 0, NOACTION);
    }
  }

  SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++], "", COMMON_FACTOR,
                  BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);
  SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++],
                  English ? ARMDECK_NON_ASCII_MARK "> Continue" : "> 继续卸载",
                  COMMON_FACTOR, BGR_YELLOW, BGR_BLACK, OPTION_ITEM, 0,
                  ARMDECK_UNINSTALL_GO);
  SetMenuMsgInfo (&mArmdeckUninstallListMenu[Row++],
                  English ? ARMDECK_NON_ASCII_MARK "> Cancel" : "> 取消",
                  COMMON_FACTOR, BGR_GREEN, BGR_BLACK, OPTION_ITEM, 0,
                  ARMDECK_BACK);

  ArmdeckMenuDraw (OptionMenuInfo, mArmdeckUninstallListMenu, Row, NULL);

  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_UNINSTALL_LIST;
  OptionMenuInfo->Info.TimeoutTime = 0;
  (VOID)ArmdeckMenuHighlightSelection (OptionMenuInfo);
}
