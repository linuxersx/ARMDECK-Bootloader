/** @file ArmdeckUiRender.h

  GBA 靛蓝风格的图形化菜单渲染层（主菜单专用）。

  参考实现：armdeck-mtk/lk/lk-mt6785/boards/mt6785/boot_menu_ui.c
  （调色板 / 圆角矩形 / 渐变 / 页框 / 列表行 / 卡片）。这里只做外观，
  行数据、按键与动作仍由 VerifiedBootMenu.c / MenuKeysDetection.c 决定。

  坐标是「旋转后」的逻辑坐标（分辨率运行时读取），所有绘制都走
  GOP->Blt（旋转由 GopRotate 的封装负责），本层自己做边界裁剪。

  b386 起所有菜单/提示页都用这一层，旧的按行 DrawMenu 文字渲染已删除。
**/

#ifndef __ARMDECK_UI_RENDER_H__
#define __ARMDECK_UI_RENDER_H__

#include <Uefi.h>
#include <Library/DrawUI.h>

/* b418: 调色板/字号改由共享菜单核心的 ui_spec.h 提供（唯一视觉真源，
 * 与 LK 的 boot_menu_ui.c 同一份数值）。这里的 ARMDECK_UI_* 只是别名，
 * 保持现有调用点不变。 */
#include "ui_spec.h"

/* ---- GBA indigo palette (0xAARRGGBB, alpha ignored) --------------------- */
#define ARMDECK_UI_BG        UI_BG        /* 页面底色 */
#define ARMDECK_UI_PANEL     UI_PANEL     /* 卡片 / 列表填充 */
#define ARMDECK_UI_EDGE      UI_EDGE      /* 边框 / 分隔线 */
#define ARMDECK_UI_HDR_TOP   UI_HDR_TOP   /* 头栏渐变 */
#define ARMDECK_UI_HDR_BOT   UI_HDR_BOT
#define ARMDECK_UI_FTR       UI_FTR       /* 底部操作条 */
#define ARMDECK_UI_SEL_TOP   UI_SEL_TOP   /* 选中条渐变 */
#define ARMDECK_UI_SEL_BOT   UI_SEL_BOT
#define ARMDECK_UI_TEXT      UI_TEXT      /* 正文 */
#define ARMDECK_UI_MUTED     UI_MUTED     /* 次要文字 */
#define ARMDECK_UI_CYAN      UI_CYAN      /* GBA 青色强调 */
#define ARMDECK_UI_ON_SEL    UI_ON_SEL    /* 选中条上的文字 */
#define ARMDECK_UI_GREEN     UI_GREEN
#define ARMDECK_UI_RED       UI_RED
#define ARMDECK_UI_YELLOW    UI_YELLOW
#define ARMDECK_UI_ORANGE    UI_ORANGE

/* 字体档位（b416）：30px = armdeck2x（说明/信息卡/页脚），
 * 36px = armdecklistx（列表选项标签），42px = armdecktitle（页面标题）。
 * 字格宽度由生成的 ArmdeckCjkFont*.h 里的 *_ASCII_W / *_CJK_W 给出，
 * 排版步进必须和它们一致，见 ArmdeckUiRender.c 的 UiAdvance()。 */
#define ARMDECK_UI_PX_BODY   UI_PX_BODY   /* 说明/信息卡/页脚（armdeck2x） */
#define ARMDECK_UI_PX_LIST   UI_PX_LIST   /* 列表选项标签（armdecklistx） */
#define ARMDECK_UI_PX_TITLE  UI_PX_TITLE  /* 页面标题（armdecktitle） */
#define ARMDECK_UI_RADIUS    14

/* 卡片里的「标签: 值」一行。Value 允许为 NULL / 空串（显示 "-"）。 */
typedef struct {
  CONST CHAR8 *Label;
  CONST CHAR8 *Value;
} ARMDECK_UI_INFO_ROW;

/* ---- primitives --------------------------------------------------------- */

VOID
ArmdeckUiFillRect (INT32 X, INT32 Y, INT32 Width, INT32 Height, UINT32 Argb);

VOID
ArmdeckUiRoundRect (INT32 X, INT32 Y, INT32 Width, INT32 Height, INT32 Radius,
                    UINT32 Argb);

VOID
ArmdeckUiVGradient (INT32 X, INT32 Y, INT32 Width, INT32 Height, UINT32 TopArgb,
                    UINT32 BottomArgb, UINT32 Bands);

VOID
ArmdeckUiRoundRectGrad (INT32 X, INT32 Y, INT32 Width, INT32 Height,
                        INT32 Radius, UINT32 TopArgb, UINT32 BottomArgb);

/* 边框 + 填充的圆角卡片。 */
VOID
ArmdeckUiCard (INT32 X, INT32 Y, INT32 Width, INT32 Height);

/* 16px 色块（列表行前的动作色标）。 */
VOID
ArmdeckUiDot (INT32 X, INT32 Y, UINT32 Argb);

/* ---- text --------------------------------------------------------------- */

/* X 为左边界，YTop 为 30/42px 字格的上边界。文字以「取屏幕背景 -> 位图
 * 透明叠加 -> 写回」的方式绘制，因此放在渐变/选中条上也不会留下色块。 */
VOID
ArmdeckUiText (INT32 X, INT32 YTop, UINT32 Px, UINT32 Argb, CONST CHAR8 *Utf8);

VOID
ArmdeckUiTextRight (INT32 XRight, INT32 YTop, UINT32 Px, UINT32 Argb,
                    CONST CHAR8 *Utf8);

/* 按 30/42px 字体的实际步进（CJK 30/32，ASCII 16/22）估算宽度。 */
UINT32
ArmdeckUiTextWidth (UINT32 Px, CONST CHAR8 *Utf8);

/* 超宽时按字符截断并追加 "..."; Out 为 UTF-8。 */
VOID
ArmdeckUiClip (CONST CHAR8 *In, UINT32 Px, UINT32 MaxWidth, CHAR8 *Out,
               UINTN OutLen);

/* 单选圆点（空心圈 + 选中时的实心内圆），Px 是圈的外径。 */
VOID
ArmdeckUiRadio (INT32 X, INT32 Y, UINT32 Px, UINT32 RingArgb,
                UINT32 FillArgb, BOOLEAN On);

/* MENU_MSG_INFO.FgColor (BGR_*) -> 列表色标的 ARGB。 */
UINT32
ArmdeckUiAccent (UINT32 BgrColor);

/* ---- menu page ---------------------------------------------------------- */

/* b405/b411: 动态说明卡开关。
 *   0 = 静态说明卡（b404 行为）——换项只重画列表行，完全不碰说明卡；
 *  >0 = 动态说明卡：换项后按当前项描述重画说明卡。b411 起重画只覆盖正文区
 *       （LK ui_desc_text 做法），外框/圆角/标题/分隔线/底栏全部保留，
 *       不再整卡重画（闪烁源）。
 * 重画在应用上下文（WaitForExitKeysDetection 轮询消费标志 / fastboot idle hook），
 * 不在按键通知里。默认 3（启用）；改成 0 可退回纯静态说明卡。 */
#ifndef ARMDECK_DESC_BISECT
#define ARMDECK_DESC_BISECT 3
#endif

/* 一页菜单的配置。Menu 数组里的 OPTION_ITEM 行按顺序成为列表项（42px）。
 * 说明卡：提供 Descs 时按选项显示每项描述，换项后在应用上下文重画（无底栏）；
 * 不提供 Descs 时退化为页面级静态 PageDesc。 */
typedef struct {
  CONST CHAR8               *Title;
  CONST CHAR8               *Subtitle;      /* 头栏副标题（可 NULL） */
  CONST CHAR8               *Subtitle2;     /* 头栏第二副标题（可 NULL） */
  UINT32                     TitlePx;       /* 标题字号：0=30px，42=列表档 */
  CONST CHAR8               *Footer;        /* 页脚左侧：按键提示，可 NULL */
  CONST CHAR8               *FooterRight;   /* 页脚右侧：说明文字，可 NULL */
  CONST CHAR8               *PageDesc;      /* 页面级说明正文（静态/兜底） */
  CONST CHAR8              **Descs;         /* bisect>0：每项一句说明，可 NULL */
  UINT32                     DescCount;     /* Descs 条目数（防越界） */
  CONST CHAR8               *DescHeading;   /* 说明卡标题（"说明"/"Info"） */
  CONST CHAR8               *DescFooter;    /* 可选：说明卡底栏（NULL=不画） */
  CONST ARMDECK_UI_INFO_ROW *InfoRows;      /* 设备信息卡，可 NULL */
  UINT32                     InfoCount;
  CONST CHAR8               *InfoHeading;
  UINT32                     Selection;     /* 初始高亮的选项序号 */
  UINT32                     ListRows;      /* 0=占满右列；>0=弹框式紧凑列表 */
  BOOLEAN                    Radio;         /* TRUE=单选圈标记 */
} ARMDECK_UI_MENU;

/* 通用列表页：页框 + 左列表（42px）+ 右说明卡（30px）+ 可选设备信息卡 +
 * 页脚提示。只负责画；MenuType/Timeout 仍由调用方设置。返回选项数。 */
UINT32
ArmdeckUiMenuShow (OPTION_MENU_INFO *OptionMenuInfo, MENU_MSG_INFO *Menu,
                   UINT32 Count, CONST ARMDECK_UI_MENU *Cfg);

/* 消息页（警告页/单行提示）：header 标题 + 一张全宽大卡 + 页脚提示。
 * TitleArgb 非 0 时在大卡顶部再画一遍标题（用状态色）。 */
VOID
ArmdeckUiMessageShow (CONST CHAR8 *Title, UINT32 TitleArgb,
                      CONST CHAR8 *Body, CONST CHAR8 *Footer);

/* 系统信息页：label/value 两列；行多时自动拆成两张卡。 */
VOID
ArmdeckUiInfoShow (CONST CHAR8 *Title, CONST ARMDECK_UI_INFO_ROW *Rows,
                   UINT32 Count, CONST CHAR8 *Footer);

/**
  b485: 信息卡窗口版。Top 是从第几行开始显示（0 起）。放不下时只画 Top 开始的
  一屏，并在卡片右侧画滚动条，返回每屏行数；全部放得下时返回 0。
  调用方按返回值决定音量键是"滚动"还是无动作。
**/
UINT32
ArmdeckUiInfoShowWindow (CONST CHAR8 *Title, CONST ARMDECK_UI_INFO_ROW *Rows,
                         UINT32 Count, UINT32 Top, CONST CHAR8 *Footer);

/* 把 MENU_MSG_INFO 的原始文本清成列表/卡片用的纯文本（去 ZWSP、"> "、冒号）。 */
VOID
ArmdeckUiTextClean (CONST CHAR8 *Src, CHAR8 *Dst, UINTN DstSize,
                    BOOLEAN StripArrow, BOOLEAN StripColon);

/* b418: 可选项序号步进（只在 OPTION 之间，首尾环绕）。音量键/主菜单使用；
 * 语义由共享菜单核心 UiSelStep(wrap=1) 提供，返回值一定在 0..OptionNum-1。 */
UINT32
ArmdeckUiOptionStep (UINT32 OptionNum, UINT32 Current, INT32 Delta);

/* b403/b404: 高亮变化只重画旧/新两行（需要滚动时整窗）+ 滚动条。
 * 说明卡默认是页面级静态内容，换项不触碰它（bisect 模式见下）。
 * 可以在 500ms 按键事件通知（TPL_CALLBACK）里调。 */
VOID
ArmdeckUiHighlightRows (UINT32 OldIndex, UINT32 NewIndex);

#if ARMDECK_DESC_BISECT
/* b405 bisect：按 ARMDECK_DESC_BISECT 指定的步骤重画当前选中项的说明卡。
 * 只能在应用上下文调（WaitForExitKeysDetection 的轮询里），不在按键通知里。 */
VOID
ArmdeckUiRedrawDesc (VOID);
#endif

/* 直接重画说明卡正文区（不清列表/头栏/边框），用于换项时更新右侧明细。 */
VOID
ArmdeckUiShowDesc (
  IN CONST CHAR8  *Desc
  );

/* b415: 标准列表（无信息卡）在给定标题字号/副标题行数下能放下的最大行数。
 * 用于 ESP/机型的预切片窗口，避免窗口比屏幕还高（渲染器再内部滚一次）。 */
UINT32
ArmdeckUiListCapacity (UINT32 TitlePx, UINT32 SubLines);

/* b415: ESP/机型页的预切片窗口支持。
 *  - ArmdeckUiScrollBarFor(): 只按窗口行画滚动条（第 FirstRow 行起、Shown 行、
 *    总条目 Total、窗口起点 Top），不依赖整页列表。
 *  - ArmdeckUiSetRow(): 更新一行缓存（不绘制），用于跨窗口滚动后重排。
 *  - ArmdeckUiRedrawListWindow(): 只重画可见列表窗口 + 行，不碰 header/卡片。 */
VOID
ArmdeckUiScrollBarFor (UINT32 FirstRow, UINT32 Shown, UINT32 Total, UINT32 Top);

VOID
ArmdeckUiSetRow (UINT32 Index, CONST CHAR8 *Label, UINT32 AccentArgb);

VOID
ArmdeckUiRedrawListWindow (UINT32 Selection);

/* header 右上角的 USB FASTBOOT 状态变了才重画（应用上下文轮询调用）。
 * b413: 只重填状态矩形 + 状态文字，不重画整条 header。 */
VOID
ArmdeckUiRefreshUsbStatus (VOID);

/* 图形页是否已经完整画过一遍（Active）。 */
BOOLEAN
ArmdeckUiIsReady (VOID);

BOOLEAN
ArmdeckUiIsActive (VOID);

/* 整页画完之后调用：之后 ArmdeckUiHighlightRows() 才允许局部重绘。 */
VOID
ArmdeckUiActivate (VOID);

/* 丢掉本页的 STATIC 版面/行缓存（回主菜单、页面失败时调用）。 */
VOID
ArmdeckUiReset (VOID);

#endif /* __ARMDECK_UI_RENDER_H__ */
