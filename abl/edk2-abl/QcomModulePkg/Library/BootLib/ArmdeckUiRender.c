/** @file ArmdeckUiRender.c

  GBA 靛蓝风格的图形化菜单渲染层。视觉照
  armdeck-mtk/lk/lk-mt6785/boards/mt6785/boot_menu_ui.c，但版面完全按运行时
  实际分辨率现算（横竖屏都支持），并使用仓库里的 armdeck2x(30px 正文)/
  armdecklistx(42px 列表标签) HII 字体（不引入 LK 的位图字体）。

  只画外观：列表内容、按键、动作、超时都由调用方（主菜单）决定。
**/

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckCjkFontSmall.h>
#include <Library/ArmdeckCjkFontList.h>
#include <Library/ArmdeckCjkFontTitle.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/ArmdeckSettings.h>
/* b418: 共享菜单核心（纯逻辑）：布局/行收集/滚动窗口/滚动条/显示行映射。
 * 视觉真源 ui_spec.h 已经由 ArmdeckUiRender.h 引入。 */
#include "ui_core.h"
/* 菜单里的 fastboot USB 栈状态（FastbootLib/FastbootMain.c）。直接声明，
 * 避免为了两个布尔函数把 USB device 协议头拖进渲染层。 */
BOOLEAN FastbootUsbIsStarted (VOID);
BOOLEAN FastbootUsbIsHostConnected (VOID);
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Uefi.h>

/* b418: 版面比例/调色板/字号全部来自共享核心的 ui_spec.h（唯一真源）。
 * 这里只剩 ABL 独有的"单选弹框"行距：核心的 UI_PAGE 模型不覆盖弹框，
 * 保持 b417 的 648/10000 短边公式。 */
#define UI_PCT_PICK_PITCH   648  /* 单选弹框行距            */
#define UI_PICK_PITCH_MAX   UI_ROW_PITCH_MAX

/* 字号固定：卡片/标题/页脚 30px（armdeck2x），列表标签 36px（armdecklistx），
 * 标题 42px（armdecktitle）。三个值都必须等于生成头里的字格高度，否则 HII
 * 按名字+字号找不到字体。 */
#define UI_FONT_H           ARMDECK_FONT_SMALL_HEIGHT
#define UI_FONT_LIST        ARMDECK_FONT_LIST_HEIGHT
#define UI_FONT_TITLE       ARMDECK_FONT_TITLE_HEIGHT
STATIC_ASSERT (UI_PX_BODY == UI_FONT_H,
               "UiRender body size must match armdeck2x cell height");
STATIC_ASSERT (UI_PX_LIST == UI_FONT_LIST,
               "UiRender list size must match armdecklistx cell height");
STATIC_ASSERT (UI_PX_TITLE == UI_FONT_TITLE,
               "UiRender title size must match armdecktitle cell height");
/* 调色板别名与核心必须一致（ArmdeckUiRender.h 已经用 UI_* 定义）。 */
STATIC_ASSERT (ARMDECK_UI_BG == UI_BG, "palette BG mismatch");
STATIC_ASSERT (ARMDECK_UI_PANEL == UI_PANEL, "palette PANEL mismatch");
STATIC_ASSERT (ARMDECK_UI_CYAN == UI_CYAN, "palette CYAN mismatch");
STATIC_ASSERT (ARMDECK_UI_SEL_TOP == UI_SEL_TOP, "palette SEL mismatch");

/* 列表行内元素（色块/单选圈/文字起点）也按字体推，不写死像素。 */
#define UI_ROW_MARK_X   (UI_PX_BODY + 2)                       /* 32 */
#define UI_ROW_MARK_W   ((UI_PX_BODY * 3 + 3) / 4)             /* 22 */
#define UI_ROW_TEXT_X   (UI_ROW_MARK_X + UI_ROW_MARK_W + UI_PX_BODY * 3 / 4)
#define UI_ROW_DOT_W    (UI_PX_BODY / 2 + 1)                   /* 16 */
#define UI_ROW_PAD_X    ((UI_PX_BODY + 2) / 4)                  /*  8 */

/* 列表缓存：主菜单 10 项；卸载列表最多 24 个分区 + 继续/取消 = 26 项，
 * b415 起放宽到 32（ESP 机型窗口上限也用它）。上限在 ui_spec.h (UI_MAX_ROWS)。 */
#define UI_LABEL_LEN    160
#define UI_TEXT_LEN     192
#define UI_DESC_LEN     320

/* 整页几何，全部由 UiComputeLayout(W, H, ...) 按运行时分辨率算出。
 * b418: 几何字段与 UI_LAYOUT 一一对应，由共享核心计算后复制进来；
 * Title/Subtitle/Active/Radio 等"页面状态"仍留在渲染层。 */
typedef struct {
  BOOLEAN  Valid;
  BOOLEAN  Active;
  UINT32   W;
  UINT32   H;

  /* 页面骨架 */
  UINT32   Margin;
  UINT32   Pad;
  UINT32   HdrH;
  UINT32   FtrH;
  UINT32   ContentGap;
  UINT32   BottomGap;
  UINT32   TitleArgb;              /* header 标题颜色（0 = 默认白） */
  UINT32   TitlePx;                /* 标题字号（0/30 或 42） */
  UINT32   StatusY;                /* USB 状态文字 Y */
  CHAR8    Title[UI_TEXT_LEN];     /* header 缓存（USB 状态刷新时整条重画） */
  CHAR8    Subtitle[UI_TEXT_LEN];
  CHAR8    Subtitle2[UI_TEXT_LEN];
  UINT32   TitleY;
  UINT32   SubY;
  UINT32   Sub2Y;
  UINT32   CardGapY;    /* 卡片上下间距 */
  UINT32   RowGap;      /* 列表行条间隙 */
  UINT32   TextPad;     /* 卡片内缩进 */
  UINT32   ListPad;     /* 列表卡上下内留白 */
  UINT32   LinePitch;   /* 说明卡正文行距 */
  UINT32   InfoPitch;   /* 信息卡行距 */
  UINT32   DescFootH;   /* 说明卡底栏高度 */
  UINT32   Radius;      /* 卡片圆角 */
  UINT32   RowRadius;   /* 行条圆角 */
  UINT32   HeadY;       /* 卡片标题文字 Y 偏移 */
  UINT32   SepY;        /* 卡片标题分隔线 Y 偏移 */
  UINT32   BodyTop;     /* 卡片正文起始 Y 偏移 */

  /* 左侧（竖屏为上方）列表 */
  UINT32   ListX;
  UINT32   ListY;
  UINT32   ListW;
  UINT32   ListH;
  UINT32   RowTop;      /* 第一行槽位 Y */
  UINT32   Pitch;       /* 行距（槽高） */
  UINT32   RowH;        /* 行条高度 */
  UINT32   RowPitch;    /* 行距（= 行条 + 固定空隙；b410 不再按可用高度均分） */
  UINT32   Top;         /* 可见窗口第一项下标（滚动） */
  UINT32   Visible;     /* 可见行数 */
  BOOLEAN  Radio;

  /* 右侧（竖屏为下方）两张卡 */
  UINT32   DescX;
  UINT32   DescY;
  UINT32   DescW;
  UINT32   DescH;
  UINT32   InfoX;
  UINT32   InfoY;
  UINT32   InfoW;
  UINT32   InfoH;

  UINT32   FooterY;     /* b418: 页脚文字 Y（核心 UI_LAYOUT.footer_y） */
} ARMDECK_UI_STATE;

STATIC ARMDECK_UI_STATE mPage;

/* 行绘制裁剪矩形（用于滚动容器底部只露出半截的选项框）。 */
STATIC BOOLEAN mUiClipValid;
STATIC INT32   mUiClipX0;
STATIC INT32   mUiClipY0;
STATIC INT32   mUiClipX1;
STATIC INT32   mUiClipY1;

STATIC VOID
UiSetClip (INT32 X, INT32 Y, INT32 W, INT32 H)
{
  if ((W <= 0) || (H <= 0)) {
    mUiClipValid = FALSE;
    return;
  }
  mUiClipValid = TRUE;
  mUiClipX0 = X;
  mUiClipY0 = Y;
  mUiClipX1 = X + W;
  mUiClipY1 = Y + H;
}

STATIC VOID
UiClearClip (VOID)
{
  mUiClipValid = FALSE;
}

BOOLEAN
ArmdeckUiGetClipRect (INT32 *X0, INT32 *Y0, INT32 *X1, INT32 *Y1)
{
  if (!mUiClipValid) {
    return FALSE;
  }
  if (X0 != NULL) *X0 = mUiClipX0;
  if (Y0 != NULL) *Y0 = mUiClipY0;
  if (X1 != NULL) *X1 = mUiClipX1;
  if (Y1 != NULL) *Y1 = mUiClipY1;
  return TRUE;
}

/* 行内下拉控件状态（主菜单「启动选项」）。 */
STATIC BOOLEAN mDdEnabled;
STATIC INT32   mDdRow = -1;
STATIC CHAR8   mDdValue[96];
STATIC INT32   mDdCtrlX;
STATIC INT32   mDdCtrlY;
STATIC INT32   mDdCtrlW;
STATIC INT32   mDdCtrlH;
STATIC INT32   mDdListX;
STATIC INT32   mDdListY;
STATIC INT32   mDdListW;
STATIC INT32   mDdListH;

typedef struct {
  BOOLEAN       Valid;
  INT32         X;
  INT32         Y;
  INT32         W;
  INT32         H;
  INT32         Pad;
  INT32         ItemH;
  INT32         Pitch;
  UINT32        Sel;
  UINT32        First;
  UINT32        Count;
  UINT32        Visible;
  CONST CHAR8  *Labels[UI_MAX_ROWS];
} ARMDECK_UI_INLINE_POPUP;

STATIC ARMDECK_UI_INLINE_POPUP mPop;

/* b418: 共享核心的布局结果（mPage 的几何来源）与当前页行映射。 */
STATIC UI_LAYOUT mLayout;
STATIC UI_PAGE   mUiPage;
STATIC UI_ROWS   mUiRows;
STATIC UI_ROW    mUiRowData[UI_MAX_ROWS];
/* 显示行（mUiRowData 下标）→ MENU_MSG_INFO 原始下标。核心的 row_menu[]
 * 是 UI_ROW[] 下标，渲染层画标签/取动作仍要用原始下标。 */
STATIC UINT32    mUiRowToMenu[UI_MAX_ROWS];

STATIC UINT32  mRowCount;
STATIC UINT32  mSelected;
STATIC CHAR8   mRowLabel[UI_MAX_ROWS][UI_LABEL_LEN];
STATIC UINT32  mRowAccent[UI_MAX_ROWS];
STATIC BOOLEAN mRowOn[UI_MAX_ROWS];
/* b416: 显示行（OPTION_ITEM + LIST_TEXT）到菜单下标/可选项序号的映射。
 * mRowOption[行] = 可选项序号，0xFFFFFFFF = 只显示不可选。 */
STATIC UINT32  mRowMenu[UI_MAX_ROWS];
STATIC UINT32  mRowOption[UI_MAX_ROWS];

#if ARMDECK_DESC_BISECT
/* b405 bisect：动态说明卡缓存（换项后在应用上下文按步骤重画）。 */
STATIC CHAR8   mRowDesc[UI_MAX_ROWS][UI_DESC_LEN];
STATIC UINT32  mRowSel;
STATIC BOOLEAN mDescValid;
STATIC CHAR8   mDescHeading[UI_TEXT_LEN];
STATIC CHAR8   mDescFooter[UI_TEXT_LEN];
#endif

STATIC CHAR8   mStatusDrawn[64];

/* ---- helpers ------------------------------------------------------------ */

STATIC EFI_GRAPHICS_OUTPUT_BLT_PIXEL
UiPixel (UINT32 Argb)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Pixel;

  Pixel.Blue     = (UINT8)(Argb & 0xFF);
  Pixel.Green    = (UINT8)((Argb >> 8) & 0xFF);
  Pixel.Red      = (UINT8)((Argb >> 16) & 0xFF);
  Pixel.Reserved = 0;
  return Pixel;
}

STATIC VOID
UiGetScreen (UINT32 *Width, UINT32 *Height)
{
  *Width  = 0;
  *Height = 0;
  ArmdeckGetDisplayResolution (Width, Height);
}

/* Integer square root, only used for the small corner radii. */
STATIC INT32
UiSqrt (INT32 N)
{
  INT32 R = 0;

  if (N <= 0) {
    return 0;
  }
  while ((R + 1) * (R + 1) <= N) {
    R++;
  }
  return R;
}

STATIC UINT32
UiLerp (UINT32 A, UINT32 B, INT32 T, INT32 N)
{
  UINT32 Out = 0xFF000000u;
  INT32  Shift;
  INT32  Ca;
  INT32  Cb;

  if (N <= 0) {
    N = 1;
  }
  for (Shift = 0; Shift < 24; Shift += 8) {
    Ca = (INT32)((A >> Shift) & 0xFF);
    Cb = (INT32)((B >> Shift) & 0xFF);
    Out |= (UINT32)(Ca + (Cb - Ca) * T / N) << Shift;
  }
  return Out;
}

/* 解码一个 UTF-8 字符，返回消耗的字节数（至少 1，坏序列变 U+FFFD）。 */
STATIC UINT32
UiUtf8Next (CONST CHAR8 **Cursor, UINT32 *Code)
{
  CONST UINT8 *P = (CONST UINT8 *)*Cursor;
  UINT32       C = P[0];
  UINT32       V;
  UINT32       I;
  UINT32       N;

  if (C < 0x80) {
    *Code   = C;
    *Cursor += 1;
    return 1;
  } else if ((C & 0xE0) == 0xC0) {
    N = 1;
    V = C & 0x1F;
  } else if ((C & 0xF0) == 0xE0) {
    N = 2;
    V = C & 0x0F;
  } else if ((C & 0xF8) == 0xF0) {
    N = 3;
    V = C & 0x07;
  } else {
    *Code   = 0xFFFD;
    *Cursor += 1;
    return 1;
  }

  for (I = 1; I <= N; I++) {
    if ((P[I] & 0xC0) != 0x80) {
      *Code   = 0xFFFD;
      *Cursor += 1;
      return 1;
    }
    V = (V << 6) | (P[I] & 0x3F);
  }

  *Code    = V;
  *Cursor += N + 1;
  return N + 1;
}

/* 一个字符在给定字号的步进。直接取生成头里的字格宽度，避免字体改了排版
 * 步进没跟上：30px -> ASCII 16 / CJK 30，84px -> ASCII 44 / CJK 64
 * （见 Tools/build_armdeck_fonts.py 与 Tools/gen_hiifont.py emit_header）。 */
STATIC UINT32
UiAdvance (UINT32 Px, UINT32 Code)
{
  if (Code == 0x200B) {
    return 0; /* 零宽空格：只用来让 DrawMenu 走 CJK 路径 */
  }
  if (Px >= ARMDECK_UI_PX_TITLE) {
    return (Code < 0x80) ? ARMDECK_FONT_TITLE_ASCII_W
                         : ARMDECK_FONT_TITLE_CJK_W;
  }
  if (Px >= ARMDECK_UI_PX_LIST) {
    return (Code < 0x80) ? ARMDECK_FONT_LIST_ASCII_W
                         : ARMDECK_FONT_LIST_CJK_W;
  }
  return (Code < 0x80) ? ARMDECK_FONT_SMALL_ASCII_W
                       : ARMDECK_FONT_SMALL_CJK_W;
}

/* UTF-8 -> UTF-16，顺手丢掉零宽空格。 */
STATIC VOID
UiToUnicode (CONST CHAR8 *Src, CHAR16 *Dst, UINTN DstChars)
{
  CONST CHAR8 *P   = Src;
  UINTN        Out = 0;
  UINT32       Code;

  if ((Dst == NULL) || (DstChars == 0)) {
    return;
  }
  while ((*P != '\0') && (Out + 1 < DstChars)) {
    (VOID)UiUtf8Next (&P, &Code);
    if (Code == 0x200B) {
      continue;
    }
    if (Code > 0xFFFF) {
      Code -= 0x10000;
      Dst[Out++] = (CHAR16)(0xD800 + (Code >> 10));
      if (Out + 1 >= DstChars) {
        break;
      }
      Dst[Out++] = (CHAR16)(0xDC00 + (Code & 0x3FF));
    } else {
      Dst[Out++] = (CHAR16)Code;
    }
  }
  Dst[Out] = 0;
}

/* ---- primitives --------------------------------------------------------- */

VOID
ArmdeckUiFillRect (INT32 X, INT32 Y, INT32 Width, INT32 Height, UINT32 Argb)
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Pixel;
  UINT32                        ScreenW;
  UINT32                        ScreenH;
  INT32                         X0;
  INT32                         Y0;
  INT32                         X1;
  INT32                         Y1;

  if ((Width <= 0) || (Height <= 0)) {
    return;
  }

  UiGetScreen (&ScreenW, &ScreenH);
  if ((ScreenW == 0) || (ScreenH == 0)) {
    return;
  }

  X0 = X < 0 ? 0 : X;
  Y0 = Y < 0 ? 0 : Y;
  X1 = X + Width;
  Y1 = Y + Height;
  if (X1 > (INT32)ScreenW) {
    X1 = (INT32)ScreenW;
  }
  if (Y1 > (INT32)ScreenH) {
    Y1 = (INT32)ScreenH;
  }
  if ((X1 <= X0) || (Y1 <= Y0)) {
    return;
  }
  if (mUiClipValid) {
    if (X0 < mUiClipX0) X0 = mUiClipX0;
    if (Y0 < mUiClipY0) Y0 = mUiClipY0;
    if (X1 > mUiClipX1) X1 = mUiClipX1;
    if (Y1 > mUiClipY1) Y1 = mUiClipY1;
    if ((X1 <= X0) || (Y1 <= Y0)) {
      return;
    }
  }

  Gop = ArmdeckGetGop ();
  if (Gop == NULL) {
    return;
  }
  Pixel = UiPixel (Argb);
  Gop->Blt (Gop, &Pixel, EfiBltVideoFill, 0, 0, (UINTN)X0, (UINTN)Y0,
            (UINTN)(X1 - X0), (UINTN)(Y1 - Y0), 0);
}

VOID
ArmdeckUiRoundRect (INT32 X, INT32 Y, INT32 Width, INT32 Height, INT32 Radius,
                    UINT32 Argb)
{
  INT32 I;
  INT32 Dy;
  INT32 Inset;

  if ((Width <= 0) || (Height <= 0)) {
    return;
  }
  if (Radius > Width / 2) {
    Radius = Width / 2;
  }
  if (Radius > Height / 2) {
    Radius = Height / 2;
  }
  if (Radius <= 0) {
    ArmdeckUiFillRect (X, Y, Width, Height, Argb);
    return;
  }

  ArmdeckUiFillRect (X, Y + Radius, Width, Height - 2 * Radius, Argb);
  for (I = 0; I < Radius; I++) {
    Dy    = Radius - I;
    Inset = Radius - UiSqrt (Radius * Radius - Dy * Dy);
    ArmdeckUiFillRect (X + Inset, Y + I, Width - 2 * Inset, 1, Argb);
    ArmdeckUiFillRect (X + Inset, Y + Height - 1 - I, Width - 2 * Inset, 1,
                       Argb);
  }
}

VOID
ArmdeckUiVGradient (INT32 X, INT32 Y, INT32 Width, INT32 Height, UINT32 TopArgb,
                    UINT32 BottomArgb, UINT32 Bands)
{
  UINT32 I;
  INT32  BandH;
  INT32  Drawn;
  INT32  Bh;

  if ((Width <= 0) || (Height <= 0)) {
    return;
  }
  if (Bands < 1) {
    Bands = 1;
  }
  BandH = Height / (INT32)Bands;
  if (BandH < 1) {
    BandH = 1;
  }

  Drawn = 0;
  for (I = 0; I < Bands; I++) {
    Bh = (I == Bands - 1) ? (Height - Drawn) : BandH;
    if (Bh <= 0) {
      break;
    }
    ArmdeckUiFillRect (X, Y + Drawn, Width, Bh,
                       UiLerp (TopArgb, BottomArgb, (INT32)I,
                               (INT32)(Bands > 1 ? Bands - 1 : 1)));
    Drawn += Bh;
    if (Drawn >= Height) {
      break;
    }
  }
}

VOID
ArmdeckUiRoundRectGrad (INT32 X, INT32 Y, INT32 Width, INT32 Height,
                        INT32 Radius, UINT32 TopArgb, UINT32 BottomArgb)
{
  INT32  I;
  INT32  Inset;
  INT32  Dy;
  UINT32 Color;

  if ((Width <= 0) || (Height <= 0)) {
    return;
  }
  if (Radius > Width / 2) {
    Radius = Width / 2;
  }
  if (Radius > Height / 2) {
    Radius = Height / 2;
  }
  if (Radius < 0) {
    Radius = 0;
  }

  for (I = 0; I < Height; I++) {
    Inset = 0;
    Color = UiLerp (TopArgb, BottomArgb, I, Height > 1 ? Height - 1 : 1);
    if (Radius > 0) {
      Dy = 0;
      if (I < Radius) {
        Dy = Radius - I;
      } else if (I >= Height - Radius) {
        Dy = I - (Height - 1 - Radius);
      }
      if (Dy != 0) {
        Inset = Radius - UiSqrt (Radius * Radius - Dy * Dy);
      }
    }
    ArmdeckUiFillRect (X + Inset, Y + I, Width - 2 * Inset, 1, Color);
  }
}

VOID
ArmdeckUiCard (INT32 X, INT32 Y, INT32 Width, INT32 Height)
{
  INT32 Radius = (INT32)(mPage.Valid ? mPage.Radius : ARMDECK_UI_RADIUS);

  if ((Width <= 0) || (Height <= 0)) {
    return;
  }
  if (Radius > Height / 3) {
    Radius = Height / 3;
  }
  ArmdeckUiRoundRect (X, Y, Width, Height, Radius, ARMDECK_UI_EDGE);
  ArmdeckUiRoundRect (X + 1, Y + 1, Width - 2, Height - 2,
                      (Radius > 1) ? (Radius - 1) : 0, ARMDECK_UI_PANEL);
}

VOID
ArmdeckUiDot (INT32 X, INT32 Y, UINT32 Argb)
{
  ArmdeckUiRoundRect (X, Y, 16, 16, 4, Argb);
}

/* 单选圈：外圈 RingArgb，内孔用 FillArgb（即所在行的底色，看起来是空心的），
 * On 时中间再点一个 RingArgb 的实心圆。 */
VOID
ArmdeckUiRadio (INT32 X, INT32 Y, UINT32 Px, UINT32 RingArgb, UINT32 FillArgb,
                BOOLEAN On)
{
  INT32 Size = (INT32)Px;
  INT32 Hole = Size - 6;
  INT32 Dot  = Size - 14;

  if (Size < 8) {
    return;
  }
  ArmdeckUiRoundRect (X, Y, Size, Size, Size / 2, RingArgb);
  ArmdeckUiRoundRect (X + 3, Y + 3, Hole, Hole, Hole / 2, FillArgb);
  if (On && (Dot > 0)) {
    ArmdeckUiRoundRect (X + 7, Y + 7, Dot, Dot, Dot / 2, RingArgb);
  }
}

/* ---- text --------------------------------------------------------------- */

UINT32
ArmdeckUiTextWidth (UINT32 Px, CONST CHAR8 *Utf8)
{
  CONST CHAR8 *P = Utf8;
  UINT32       Code;
  UINT32       Width = 0;

  if (Utf8 == NULL) {
    return 0;
  }
  while (*P != '\0') {
    UiUtf8Next (&P, &Code);
    Width += UiAdvance (Px, Code);
  }
  return Width;
}

VOID
ArmdeckUiClip (CONST CHAR8 *In, UINT32 Px, UINT32 MaxWidth, CHAR8 *Out,
               UINTN OutLen)
{
  CONST CHAR8 *P;
  CONST CHAR8 *Start;
  UINT32       Code;
  UINT32       Width = 0;
  UINT32       Advance;
  UINTN        Used = 0;
  UINT32       Bytes;

  if ((Out == NULL) || (OutLen == 0)) {
    return;
  }
  Out[0] = '\0';
  if (In == NULL) {
    return;
  }

  P = In;
  while (*P != '\0') {
    Start   = P;
    Bytes   = UiUtf8Next (&P, &Code);
    Advance = UiAdvance (Px, Code);
    if ((Width + Advance > MaxWidth) || (Used + Bytes + 3 >= OutLen)) {
      break;
    }
    CopyMem (Out + Used, Start, Bytes);
    Used  += Bytes;
    Width += Advance;
  }
  if (*P != '\0') {
    CopyMem (Out + Used, "...", 3);
    Used += 3;
  }
  Out[Used] = '\0';
}

/* 从左边裁剪：保证右端文字完整，前面补 "..."（页脚右侧的免责声明用）。
 * 宽度不够时最多退化成 "..."，绝不会把文字画到区域外。 */
STATIC VOID
UiClipLeft (CONST CHAR8 *In, UINT32 Px, UINT32 MaxWidth, CHAR8 *Out,
            UINTN OutLen)
{
  CONST CHAR8 *P;
  UINT32       Code;
  UINT32       Bytes;
  UINT32       Total;
  UINT32       Drop = 0;
  UINT32       DotW;
  UINTN        Used;

  if ((Out == NULL) || (OutLen == 0)) {
    return;
  }
  Out[0] = '\0';
  if (In == NULL) {
    return;
  }

  Total = ArmdeckUiTextWidth (Px, In);
  if (Total <= MaxWidth) {
    AsciiStrnCpyS (Out, OutLen, In, OutLen - 1);
    return;
  }

  DotW = 3 * UiAdvance (Px, '.');
  if ((MaxWidth <= DotW) || (OutLen < 8)) {
    AsciiStrCpyS (Out, OutLen, "...");
    return;
  }

  P = In;
  while (*P != '\0') {
    Bytes = UiUtf8Next (&P, &Code);
    Drop += UiAdvance (Px, Code);
    if ((Total - Drop + DotW) <= MaxWidth) {
      break;
    }
  }

  CopyMem (Out, "...", 3);
  Used = 3;
  AsciiStrnCpyS (Out + Used, OutLen - Used, P, OutLen - Used - 1);
}

VOID
ArmdeckUiText (INT32 X, INT32 YTop, UINT32 Px, UINT32 Argb, CONST CHAR8 *Utf8)
{
  CHAR16  Text[UI_TEXT_LEN * 2];
  UINT32  ScreenW;
  UINT32  ScreenH;
  UINT32  Width;

  if ((Utf8 == NULL) || (Utf8[0] == '\0')) {
    return;
  }

  UiGetScreen (&ScreenW, &ScreenH);
  if ((ScreenW == 0) || (ScreenH == 0)) {
    return;
  }
  if ((X >= (INT32)ScreenW) || (YTop >= (INT32)ScreenH)) {
    return;
  }

  UiToUnicode (Utf8, Text, ARRAY_SIZE (Text));
  if (Text[0] == 0) {
    return;
  }

  Width = ArmdeckUiTextWidth (Px, Utf8) + 8;
  if (Width == 0) {
    return;
  }
  if (X + (INT32)Width > (INT32)ScreenW) {
    Width = ScreenW - (UINT32)X;
  }

  (VOID)ArmdeckUiDrawTextSized (Text, (UINT32)X, (UINT32)YTop, Width, Argb,
                                Px);
}

VOID
ArmdeckUiTextRight (INT32 XRight, INT32 YTop, UINT32 Px, UINT32 Argb,
                    CONST CHAR8 *Utf8)
{
  UINT32 Width;

  if (Utf8 == NULL) {
    return;
  }
  Width = ArmdeckUiTextWidth (Px, Utf8);
  ArmdeckUiText (XRight - (INT32)Width, YTop, Px, Argb, Utf8);
}

UINT32
ArmdeckUiAccent (UINT32 BgrColor)
{
  switch (BgrColor) {
  case BGR_GREEN:
    return ARMDECK_UI_GREEN;
  case BGR_CYAN:
    return ARMDECK_UI_CYAN;
  case BGR_RED:
    return ARMDECK_UI_RED;
  case BGR_YELLOW:
    return ARMDECK_UI_YELLOW;
  case BGR_ORANGE:
    return ARMDECK_UI_ORANGE;
  case BGR_WHITE:
    return ARMDECK_UI_TEXT;
  case BGR_BLUE:
    return ARMDECK_UI_ACCENT;
  case BGR_SILVER:
  default:
    return ARMDECK_UI_MUTED;
  }
}

/* ---- layout ------------------------------------------------------------- */

STATIC UINT32
UiMax (UINT32 A, UINT32 B)
{
  return (A > B) ? A : B;
}

STATIC UINT32
UiMin (UINT32 A, UINT32 B)
{
  return (A < B) ? A : B;
}

STATIC UINT32
UiClamp (UINT32 Value, UINT32 Low, UINT32 High)
{
  if (High < Low) {
    return High;
  }
  if (Value < Low) {
    return Low;
  }
  if (Value > High) {
    return High;
  }
  return Value;
}

/* 短边的万分比 → 像素。Base 用短边，保证竖屏/横屏观感一致。 */
STATIC UINT32
UiRatio (UINT32 Base, UINT32 Permyriad)
{
  return (UINT32)(((UINT64)Base * Permyriad + 5000) / 10000);
}

/**
  按运行时分辨率算整页几何。

  b418: 几何全部由共享核心 UiLayoutCompute() 计算（UI_LAYOUT 是唯一来源），
  这里只做两件事：
    1) 把核心字段复制进渲染层的 ARMDECK_UI_STATE；
    2) 保留 ABL 独有的"单选弹框"（CompactRows != 0）行距/列表卡高度调整
       —— 核心的 UI_PAGE 模型不覆盖弹框，公式与 b417 相同。

  W/H 是已经折叠过旋转的逻辑宽高（GopRotate 之后）；Rows 是本页显示行数
  （含 LIST_TEXT），HasInfo → 右列拆成说明卡 + 信息卡，TitlePx 0 = 30px。
**/
STATIC VOID
UiComputeLayout (UINT32 W, UINT32 H, UINT32 CompactRows, UINT32 Rows,
                 BOOLEAN HasInfo, UINT32 TitlePx, UINT32 SubLines,
                 ARMDECK_UI_STATE *P)
{
  UI_LAYOUT L;
  UINT32    Short;
  UINT32    RowGap;
  UINT32    ListPad;
  UINT32    MinPitch;
  UINT32    PickPitch;
  UINT32    Avail;
  UINT32    Rest;
  UINT32    DescH;

  P->W = W;
  P->H = H;

  UiLayoutCompute ((int)W, (int)H, (int)((TitlePx != 0) ? TitlePx : UI_PX_BODY),
                   (int)SubLines, (int)Rows, HasInfo ? 1 : 0, &L);
  if (!L.valid) {
    P->Valid = FALSE;
    ZeroMem (&mLayout, sizeof (mLayout));
    return;
  }

  if (CompactRows != 0) {
    /* 弹框：行距取 648/10000 短边，夹在列表最小行距与 3 倍列表字高之间；
     * 列表卡只包住 CompactRows 行，右列/下方卡片按 b417 的规则重排。 */
    Short    = (UINT32)L.short_edge;
    RowGap   = (UINT32)L.row_gap;
    ListPad  = (UINT32)L.list_pad;
    MinPitch = UI_PX_LIST + 2 * UiMax (UI_ROW_PAD_MIN, RowGap / 2);
    PickPitch = UiClamp (UiRatio (Short, UI_PCT_PICK_PITCH), MinPitch,
                         UI_PICK_PITCH_MAX);

    L.pitch = (int)PickPitch;
    L.row_h = (PickPitch > RowGap) ? (int)(PickPitch - RowGap) : (int)PickPitch;
    if ((UINT32)L.row_h > UI_PX_LIST * 3 / 2) {
      L.row_h = (int)(UI_PX_LIST * 3 / 2);
    }
    if ((UINT32)L.row_h < UI_PX_LIST + 2) {
      L.row_h = (int)UiMin (PickPitch, UI_PX_LIST + 2);
    }

    if (W >= H) {
      Avail = (H > (UINT32)L.list_y + (UINT32)L.ftr_h + (UINT32)L.bottom_gap)
                  ? (H - (UINT32)L.list_y - (UINT32)L.ftr_h -
                     (UINT32)L.bottom_gap)
                  : 4 * UI_PX_LIST;
      L.list_h = (int)UiMin (Avail, 2 * ListPad + PickPitch * CompactRows);

      if (HasInfo) {
        DescH = UiRatio ((UINT32)L.list_h, UI_PCT_DESC_H);
        DescH = UiClamp (DescH, 3 * UI_PX_BODY + (UINT32)L.desc_foot_h,
                         Avail - (UINT32)L.card_gap_y);
        L.desc_h    = (int)DescH;
        L.info_y    = L.desc_y + L.desc_h + L.card_gap_y;
        L.info_h    = (Avail > DescH + (UINT32)L.card_gap_y)
                          ? (int)(Avail - DescH - (UINT32)L.card_gap_y)
                          : (int)(2 * UI_PX_BODY);
      } else {
        DescH       = UiClamp ((UINT32)L.list_h,
                               3 * UI_PX_BODY + (UINT32)L.desc_foot_h, Avail);
        L.desc_h    = (int)DescH;
        L.info_y    = 0;
        L.info_h    = 0;
      }
    } else {
      Avail = (H > (UINT32)L.list_y + (UINT32)L.ftr_h + (UINT32)L.bottom_gap)
                  ? (H - (UINT32)L.list_y - (UINT32)L.ftr_h -
                     (UINT32)L.bottom_gap)
                  : 4 * UI_PX_LIST;
      L.list_h = (int)UiClamp (UiMin (Avail,
                                      2 * ListPad + PickPitch * CompactRows),
                               4 * UI_PX_LIST, Avail);
      L.desc_y = L.list_y + L.list_h + L.card_gap_y;

      Rest = (H > (UINT32)L.desc_y + (UINT32)L.ftr_h + (UINT32)L.bottom_gap)
                 ? (H - (UINT32)L.desc_y - (UINT32)L.ftr_h -
                    (UINT32)L.bottom_gap)
                 : 0;
      if (HasInfo) {
        L.desc_h = (Rest > (UINT32)L.card_gap_y)
                       ? (int)((Rest - (UINT32)L.card_gap_y) / 2)
                       : (int)(3 * UI_PX_BODY);
        L.info_y = L.desc_y + L.desc_h + L.card_gap_y;
        L.info_h = (Rest > (UINT32)L.desc_h + (UINT32)L.card_gap_y)
                       ? (int)(Rest - (UINT32)L.desc_h -
                               (UINT32)L.card_gap_y)
                       : (int)(2 * UI_PX_BODY);
      } else {
        L.desc_h = (int)Rest;
        L.info_y = 0;
        L.info_h = 0;
      }
      L.desc_h = (int)UiClamp ((UINT32)L.desc_h,
                               3 * UI_PX_BODY + (UINT32)L.desc_foot_h,
                               (Rest != 0) ? Rest : (3 * UI_PX_BODY));
    }
  }

  P->Margin     = (UINT32)L.margin;
  P->Pad        = (UINT32)L.pad;
  P->HdrH       = (UINT32)L.hdr_h;
  P->FtrH       = (UINT32)L.ftr_h;
  P->ContentGap = (UINT32)L.content_gap;
  P->BottomGap  = (UINT32)L.bottom_gap;
  P->CardGapY   = (UINT32)L.card_gap_y;
  P->RowGap     = (UINT32)L.row_gap;
  P->TextPad    = (UINT32)L.text_pad;
  P->ListPad    = (UINT32)L.list_pad;
  P->LinePitch  = (UINT32)L.line_pitch;
  P->InfoPitch  = (UINT32)L.info_pitch;
  P->DescFootH  = (UINT32)L.desc_foot_h;
  P->Radius     = (UINT32)L.radius;
  P->RowRadius  = (UINT32)L.row_radius;
  P->HeadY      = (UINT32)L.head_y;
  P->SepY       = (UINT32)L.sep_y;
  P->BodyTop    = (UINT32)L.body_top;

  P->TitlePx = (UINT32)L.title_px;
  P->TitleY  = (UINT32)L.title_y;
  P->SubY    = (UINT32)L.sub_y;
  P->Sub2Y   = (UINT32)L.sub2_y;
  P->StatusY = (UINT32)L.status_y;
  P->FooterY = (UINT32)L.footer_y;

  P->ListX = (UINT32)L.list_x;
  P->ListY = (UINT32)L.list_y;
  P->ListW = (UINT32)L.list_w;
  P->ListH = (UINT32)L.list_h;
  P->RowTop = (UINT32)L.row_top;
  P->RowH   = (UINT32)L.row_h;
  P->RowPitch = (UINT32)L.pitch;
  P->Pitch  = 0;   /* UiListBegin 再按 Count/容量填 */
  P->Top    = 0;
  P->Visible = 0;

  P->DescX = (UINT32)L.desc_x;
  P->DescY = (UINT32)L.desc_y;
  P->DescW = (UINT32)L.desc_w;
  P->DescH = (UINT32)L.desc_h;
  P->InfoX = (UINT32)L.info_x;
  P->InfoY = (UINT32)L.info_y;
  P->InfoW = (UINT32)L.info_w;
  P->InfoH = (UINT32)L.info_h;

  /* 滚动条/容量的几何来源（含弹框修正后的 pitch/row_h/list_h）。 */
  mLayout = L;
}

/* ---- forward declarations ------------------------------------------------- */

STATIC VOID UiListBegin (UINT32 Count, UINT32 Selection, BOOLEAN Radio);
STATIC VOID UiDrawListRow (UINT32 Index, BOOLEAN Selected);
STATIC VOID UiArmdeckListRow (UINT32 Index, CONST CHAR8 *Label, UINT32 AccentArgb,
                             BOOLEAN Selected);
STATIC VOID UiDrawDescCard (CONST CHAR8 *Heading, CONST CHAR8 *Body,
                            CONST CHAR8 *Footer);
STATIC VOID UiDrawInfoCard (CONST CHAR8 *Heading,
                            CONST ARMDECK_UI_INFO_ROW *Rows, UINT32 Count);
STATIC VOID UiDrawInfoCardAt (UINT32 X, UINT32 Y, UINT32 Width, UINT32 Height,
                              CONST CHAR8 *Heading,
                              CONST ARMDECK_UI_INFO_ROW *Rows, UINT32 Count);
STATIC VOID UiParagraph (INT32 X, INT32 Top, UINT32 Px, UINT32 Argb,
                         UINT32 MaxW, INT32 Bottom, CONST CHAR8 *Text);

/* ---- USB FASTBOOT status (header right) --------------------------------- */

/**
  主菜单右上角的状态，仿 LK 的 "USB FASTBOOT 已连接/等待连线"。

  信号来源（不是推测）：
    - FastbootUsbIsStarted(): 菜单里 FastbootUsbDeviceStart() 是否成功；
    - FastbootUsbIsHostConnected(): USB 设备协议在 HandleUsbEvents() 里报的
      UsbDeviceEventDeviceStateChange / UsbDeviceStateConnected（见
      FastbootMain.c 的 mFastbootHostConnected）。没启动时恒为 FALSE。
**/
STATIC VOID
UiUsbStatusText (CHAR8 *Out, UINTN Size)
{
  BOOLEAN En = ArmdeckMenuLangIsEnglish ();

  if (!FastbootUsbIsStarted ()) {
    AsciiStrCpyS (Out, Size, En ? "USB FASTBOOT off" : "USB FASTBOOT 未启用");
  } else if (FastbootUsbIsHostConnected ()) {
    AsciiStrCpyS (Out, Size,
                  En ? "USB FASTBOOT connected" : "USB FASTBOOT 已连接");
  } else {
    AsciiStrCpyS (Out, Size,
                  En ? "USB FASTBOOT waiting" : "USB FASTBOOT 等待连线");
  }
}

/* b413: header 的竖直渐变分 13 带（与 ArmdeckUiVGradient 完全一致）。
 * 只重填一个矩形时按带取色，避免把整条 header 重画（闪）。 */
#define UI_HDR_BANDS 13

STATIC VOID
UiFillHeaderBands (INT32 X, INT32 Y, INT32 Width, INT32 Height)
{
  UINT32 I;
  INT32  BandH;
  INT32  F0;
  INT32  F1;

  if (!mPage.Valid || (Width <= 0) || (Height <= 0)) {
    return;
  }
  BandH = (INT32)(mPage.HdrH / UI_HDR_BANDS);
  if (BandH < 1) {
    BandH = 1;
  }
  for (I = 0; I < UI_HDR_BANDS; I++) {
    INT32 B0 = (INT32)(I * (UINT32)BandH);
    INT32 B1 = (I == UI_HDR_BANDS - 1) ? (INT32)mPage.HdrH
                                       : (INT32)((I + 1) * (UINT32)BandH);

    F0 = UiMax (Y, B0);
    F1 = UiMin (Y + Height, B1);
    if (F1 > F0) {
      ArmdeckUiFillRect (X, F0, Width, F1 - F0,
                         UiLerp (ARMDECK_UI_HDR_TOP, ARMDECK_UI_HDR_BOT,
                                 (INT32)I, UI_HDR_BANDS - 1));
    }
  }
}

/* 状态文字的最宽值（三种状态 × 中英，取最大），用于：
 *  - 标题裁剪时预留固定宽度（状态在三种文案间切换时不会压到标题）；
 *  - 局部刷新时清出的固定矩形能覆盖最长的一条，短文案切换后不留残影。 */
STATIC UINT32
UiUsbStatusWidthMax (VOID)
{
  STATIC CONST CHAR8 *En[] = {
      "USB FASTBOOT off",
      "USB FASTBOOT waiting",
      "USB FASTBOOT connected",
  };
  STATIC CONST CHAR8 *Zh[] = {
      "USB FASTBOOT 未启用",
      "USB FASTBOOT 等待连线",
      "USB FASTBOOT 已连接",
  };
  CONST CHAR8 **Variants = ArmdeckMenuLangIsEnglish () ? En : Zh;
  UINT32        Count    = ArmdeckMenuLangIsEnglish () ? ARRAY_SIZE (En)
                                                       : ARRAY_SIZE (Zh);
  UINT32        I;
  UINT32        Width;
  UINT32        Best = 0;

  for (I = 0; I < Count; I++) {
    Width = ArmdeckUiTextWidth (ARMDECK_UI_PX_BODY, Variants[I]);
    if (Width > Best) {
      Best = Width;
    }
  }
  return Best;
}

/* b413: 状态块宽度 = 最宽文本 + 与排版一致的余量。 */
STATIC UINT32
UiUsbStatusBlockW (VOID)
{
  return UiUsbStatusWidthMax () + 2 * mPage.TextPad / 3 + 16;
}

/* b413: 只重画右上角状态块（渐变底色带 + 30px CYAN 右对齐文本）。
 * 不碰标题/副标题/青色分隔条/整条 header。 */
STATIC VOID
UiDrawUsbStatusArea (CONST CHAR8 *Txt)
{
  UINT32 BlockW;
  INT32  X;

  if (!mPage.Valid) {
    return;
  }
  BlockW = UiUsbStatusBlockW ();
  X = (INT32)mPage.W - (INT32)mPage.Margin - (INT32)BlockW;
  if (X < 0) {
    X = 0;
  }
  UiFillHeaderBands (X, (INT32)mPage.StatusY, (INT32)BlockW,
                     (INT32)UI_FONT_H);
  ArmdeckUiTextRight ((INT32)mPage.W - (INT32)mPage.Margin,
                      (INT32)mPage.StatusY, ARMDECK_UI_PX_BODY,
                      ARMDECK_UI_CYAN, Txt);
}

/* 只重画 header（渐变 + 标题 + 副标题 + 状态），不动列表/卡片。 */
STATIC VOID
UiDrawHeader (VOID)
{
  CHAR8 Txt[64];

  if (!mPage.Valid) {
    return;
  }
  /* 深色头部渐变（与页面底色衔接），不再使用整条青色分隔线。 */
  ArmdeckUiVGradient (0, 0, (INT32)mPage.W, (INT32)mPage.HdrH,
                      ARMDECK_UI_HDR_TOP, ARMDECK_UI_HDR_BOT, UI_HDR_BANDS);

  /* Picker / Recovery 风格：居中标题 + 短强调下划线 + 居中副标题。 */
  {
    INT32  TextBottom = (INT32)mPage.TitleY + (INT32)mPage.TitlePx;
    UINT32 UnderW;
    UINT32 UnderH;
    INT32  UnderY;
    INT32  X;
    UINT32 Tw;

    if (mPage.Title[0] != '\0') {
      Tw = ArmdeckUiTextWidth (mPage.TitlePx, mPage.Title);
      X  = ((INT32)mPage.W - (INT32)Tw) / 2;
      if (X < (INT32)mPage.Margin) {
        X = (INT32)mPage.Margin;
      }
      ArmdeckUiText (X, (INT32)mPage.TitleY, mPage.TitlePx,
                     (mPage.TitleArgb != 0) ? mPage.TitleArgb
                                            : ARMDECK_UI_TEXT,
                     mPage.Title);
    }

    if (mPage.Subtitle[0] != '\0') {
      Tw = ArmdeckUiTextWidth (ARMDECK_UI_PX_BODY, mPage.Subtitle);
      X  = ((INT32)mPage.W - (INT32)Tw) / 2;
      if (X < (INT32)mPage.Margin) {
        X = (INT32)mPage.Margin;
      }
      ArmdeckUiText (X, (INT32)mPage.SubY, ARMDECK_UI_PX_BODY,
                     ARMDECK_UI_MUTED, mPage.Subtitle);
      TextBottom = (INT32)mPage.SubY + (INT32)UI_FONT_H;
    }
    if (mPage.Subtitle2[0] != '\0') {
      Tw = ArmdeckUiTextWidth (ARMDECK_UI_PX_BODY, mPage.Subtitle2);
      X  = ((INT32)mPage.W - (INT32)Tw) / 2;
      if (X < (INT32)mPage.Margin) {
        X = (INT32)mPage.Margin;
      }
      ArmdeckUiText (X, (INT32)mPage.Sub2Y, ARMDECK_UI_PX_BODY,
                     ARMDECK_UI_MUTED, mPage.Subtitle2);
      TextBottom = (INT32)mPage.Sub2Y + (INT32)UI_FONT_H;
    }

    UnderW = UiMax (48, mPage.TitlePx * 2);
    if (UnderW > mPage.W - 2 * mPage.Margin) {
      UnderW = mPage.W - 2 * mPage.Margin;
    }
    UnderH = UiMax (4, mPage.TitlePx / 8);
    UnderY = TextBottom + 3;
    if (UnderY > (INT32)mPage.HdrH - (INT32)UnderH - 1) {
      UnderY = (INT32)mPage.HdrH - (INT32)UnderH - 1;
    }
    if (UnderY < 0) {
      UnderY = 0;
    }
    ArmdeckUiRoundRect (((INT32)mPage.W - (INT32)UnderW) / 2, UnderY,
                        (INT32)UnderW, (INT32)UnderH,
                        (INT32)UnderH / 2, ARMDECK_UI_ACCENT);
  }

  /* 状态画在右上角（与居中标题错开）。 */
  UiUsbStatusText (Txt, sizeof (Txt));
  ArmdeckUiTextRight ((INT32)mPage.W - (INT32)mPage.Margin,
                      (INT32)mPage.StatusY, ARMDECK_UI_PX_BODY,
                      ARMDECK_UI_CYAN, Txt);
  AsciiStrCpyS (mStatusDrawn, sizeof (mStatusDrawn), Txt);
}

/* 状态变了才重画右上角那一小块；由应用上下文轮询调用（b412:
 * WaitForExitKeysDetection 每个 10ms tick、fastboot idle hook），不放在按键
 * 通知里。b413: 不再整条 header 重画（渐变+标题+副标），只重填状态矩形。 */
VOID
ArmdeckUiRefreshUsbStatus (VOID)
{
  CHAR8 Txt[64];

  if (!mPage.Valid || !mPage.Active) {
    return;
  }
  UiUsbStatusText (Txt, sizeof (Txt));
  if (AsciiStrCmp (Txt, mStatusDrawn) != 0) {
    UiDrawUsbStatusArea (Txt);
    AsciiStrCpyS (mStatusDrawn, sizeof (mStatusDrawn), Txt);
  }
}

/* ---- page --------------------------------------------------------------- */

/**
  画页面骨架。CompactRows 非 0 → 列表卡只占这么多行（弹框）；
  HasInfo 为 TRUE → 右列分成"说明卡 + 设备信息卡"，否则说明卡占满右列。
**/
STATIC VOID
UiPageBeginEx (CONST CHAR8 *Title, UINT32 TitlePx, CONST CHAR8 *Subtitle,
               CONST CHAR8 *Subtitle2, CONST CHAR8 *Footer,
               CONST CHAR8 *FooterRight, UINT32 CompactRows, UINT32 ListRows,
               BOOLEAN HasInfo, UINT32 TitleArgb)
{
  UINT32 W = 0;
  UINT32 H = 0;
  UINT32 Lines;
  UINT32 MaxW;
  UINT32 StatusW = 0;
  CHAR8  Clipped[UI_TEXT_LEN];

  UiGetScreen (&W, &H);
  mPage.Valid   = FALSE;
  mPage.Active  = FALSE;
  mPage.Radio   = FALSE;
  mRowCount     = 0;
  mSelected     = 0xFFFFFFFFu;
#if ARMDECK_DESC_BISECT
  mRowSel       = 0;
  mDescValid    = FALSE;
  mDescHeading[0] = '\0';
  mDescFooter[0]  = '\0';
#endif
  mPage.TitleArgb    = TitleArgb;
  mPage.TitlePx      = (TitlePx != 0) ? TitlePx : UI_FONT_H;
  mPage.Title[0]     = '\0';
  mPage.Subtitle[0]  = '\0';
  mPage.Subtitle2[0] = '\0';
  mStatusDrawn[0]    = '\0';

  if ((W == 0) || (H == 0)) {
    return;
  }

  /* 副标题行数：非空才算；标题字号由调用方给（主菜单 42px）。 */
  Lines = 0;
  if ((Subtitle != NULL) && (Subtitle[0] != '\0')) {
    Lines++;
  }
  if ((Subtitle2 != NULL) && (Subtitle2[0] != '\0')) {
    Lines++;
  }

  UiComputeLayout (W, H, CompactRows, ListRows, HasInfo,
                   (TitlePx != 0) ? TitlePx : UI_FONT_H, Lines, &mPage);

  /* b418: TitleY / SubY / Sub2Y / StatusY / FooterY 由核心按同一公式给出
   * （头栏文本块垂直居中、状态文字在标题行内居中），不再在这里重算。 */

  MaxW = (W > 2 * mPage.Margin) ? (W - 2 * mPage.Margin) : 4 * UI_FONT_H;

  /* USB 状态在标题行右侧：标题可用宽度按**最宽**状态块预留（b413），这样
   * 状态在“未启用/等待连线/已连接”之间切换时不会压到/擦到标题。 */
  StatusW = UiUsbStatusBlockW ();
  {
    /* 居中标题 + 右上角状态：左右各预留状态宽度，避免长标题压到状态。 */
    UINT32 Reserve  = 2 * StatusW;
    UINT32 TitleMax = (MaxW > Reserve + 4 * UI_FONT_H) ? (MaxW - Reserve)
                                                        : MaxW;

    if (TitleMax < 4 * UI_FONT_H) {
      TitleMax = 4 * UI_FONT_H;
    }
    if (Title != NULL) {
      ArmdeckUiClip (Title, mPage.TitlePx, TitleMax, Clipped,
                     sizeof (Clipped));
      AsciiStrCpyS (mPage.Title, sizeof (mPage.Title), Clipped);
    }
  }
  if ((Subtitle != NULL) && (Subtitle[0] != '\0')) {
    ArmdeckUiClip (Subtitle, ARMDECK_UI_PX_BODY, MaxW, Clipped,
                   sizeof (Clipped));
    AsciiStrCpyS (mPage.Subtitle, sizeof (mPage.Subtitle), Clipped);
  }
  if ((Subtitle2 != NULL) && (Subtitle2[0] != '\0')) {
    ArmdeckUiClip (Subtitle2, ARMDECK_UI_PX_BODY, MaxW, Clipped,
                   sizeof (Clipped));
    AsciiStrCpyS (mPage.Subtitle2, sizeof (mPage.Subtitle2), Clipped);
  }

  /* 内容区底色 + 底部操作条，然后画 header（标题/副标题/USB 状态）。
   * b413: 不再全屏填 BG —— header 会被渐变整条覆盖、footer 会被下面这层
   * 底色覆盖，只填中间内容区即可（少一次覆盖约 15% 像素的全屏填充）。 */
  if (H > mPage.HdrH + mPage.FtrH) {
    ArmdeckUiFillRect (0, (INT32)mPage.HdrH, (INT32)W,
                       (INT32)(H - mPage.HdrH - mPage.FtrH), ARMDECK_UI_BG);
  }
  ArmdeckUiFillRect (0, (INT32)H - (INT32)mPage.FtrH, (INT32)W,
                     (INT32)mPage.FtrH, ARMDECK_UI_FTR);
  ArmdeckUiFillRect (0, (INT32)H - (INT32)mPage.FtrH, (INT32)W, 1,
                     ARMDECK_UI_EDGE);

  mPage.Valid = TRUE;
  UiDrawHeader ();

  /* 页脚：左侧按键提示保持原位；右侧右对齐画说明（免责声明），从左边裁剪。 */
  {
    UINT32 FooterY = mPage.FooterY;
    UINT32 LeftW   = 0;

    if (Footer != NULL) {
      ArmdeckUiClip (Footer, ARMDECK_UI_PX_BODY, MaxW, Clipped,
                     sizeof (Clipped));
      LeftW = ArmdeckUiTextWidth (ARMDECK_UI_PX_BODY, Clipped);
      ArmdeckUiText ((INT32)mPage.Margin, (INT32)FooterY, ARMDECK_UI_PX_BODY,
                     ARMDECK_UI_MUTED, Clipped);
    }
    if ((FooterRight != NULL) && (FooterRight[0] != '\0')) {
      UINT32 GapR    = UiMax (16, 2 * mPage.TextPad / 3);
      UINT32 RightMax = (MaxW > LeftW + GapR) ? (MaxW - LeftW - GapR) : 0;

      if (RightMax >= 8 * UI_FONT_H) {
        UiClipLeft (FooterRight, ARMDECK_UI_PX_BODY, RightMax, Clipped,
                    sizeof (Clipped));
        if (Clipped[0] != '\0') {
          ArmdeckUiTextRight ((INT32)W - (INT32)mPage.Margin, (INT32)FooterY,
                              ARMDECK_UI_PX_BODY, ARMDECK_UI_MUTED, Clipped);
        }
      }
    }
  }
}

/* ---- text helpers ------------------------------------------------------- */

/* 去掉零宽空格/行首空白、可选的 "> " 前缀、行尾空白和冒号：列表/卡片只显示
 * 纯文本。所有页面共用，页面数据仍然是原来的 MENU_MSG_INFO 行。 */
VOID
ArmdeckUiTextClean (CONST CHAR8 *Src, CHAR8 *Dst, UINTN DstSize,
                    BOOLEAN StripArrow, BOOLEAN StripColon)
{
  CONST CHAR8 *P;
  UINTN        Out = 0;

  if ((Dst == NULL) || (DstSize == 0)) {
    return;
  }
  Dst[0] = '\0';
  if (Src == NULL) {
    return;
  }

  P = Src;
  while (*P != '\0') {
    if (((UINT8)P[0] == 0xE2) && ((UINT8)P[1] == 0x80) &&
        ((UINT8)P[2] == 0x8B)) {
      P += 3;
      continue;
    }
    if ((*P == ' ') || (*P == '\n') || (*P == '\r') || (*P == '\t')) {
      P++;
      continue;
    }
    break;
  }
  if (StripArrow && (P[0] == '>') && (P[1] == ' ')) {
    P += 2;
  }
  while ((*P != '\0') && (Out + 1 < DstSize)) {
    Dst[Out++] = *P++;
  }
  Dst[Out] = '\0';
  while ((Out > 0) &&
         ((Dst[Out - 1] == ' ') || (Dst[Out - 1] == '\n') ||
          (Dst[Out - 1] == '\r') || (Dst[Out - 1] == '\t'))) {
    Dst[--Out] = '\0';
  }
  if (StripColon) {
    if ((Out >= 3) && ((UINT8)Dst[Out - 3] == 0xEF) &&
        ((UINT8)Dst[Out - 2] == 0xBC) && ((UINT8)Dst[Out - 1] == 0x9A)) {
      Out -= 3;
    } else if ((Out >= 1) && (Dst[Out - 1] == ':')) {
      Out -= 1;
    }
    Dst[Out] = '\0';
    while ((Out > 0) && (Dst[Out - 1] == ' ')) {
      Dst[--Out] = '\0';
    }
  }
}

/* ---- menu page ---------------------------------------------------------- */

/**
  通用列表页：从 MENU_MSG_INFO 数组里取 OPTION_ITEM 行做列表（42px）。右侧
  说明卡在有 Cfg->Descs 时缓存每项描述并支持换项重画（应用上下文），否则用
  页面级 Cfg->PageDesc 静态显示；InfoRows 非空时右下再画设备信息卡。
  只负责画，MenuType/Timeout 仍由调用方设置。
**/
UINT32
ArmdeckUiMenuShow (OPTION_MENU_INFO *OptionMenuInfo, MENU_MSG_INFO *Menu,
                   UINT32 Count, CONST ARMDECK_UI_MENU *Cfg)
{
  MENU_OPTION_ITEM_INFO *Info;
  CHAR8                  Label[UI_LABEL_LEN];
  UINT32                 K;
  UINT32                 Index;
  UINT32                 N = 0;
  UINT32                 Hi;
#if ARMDECK_DESC_BISECT
  BOOLEAN                DrawCard = FALSE;
#endif

  if ((OptionMenuInfo == NULL) || (Menu == NULL) || (Cfg == NULL)) {
    return 0;
  }
  Info = &OptionMenuInfo->Info;
  Info->MsgInfo = Menu;

  /* b416: 列表显示 OPTION_ITEM + LIST_TEXT 两类行；只有 OPTION_ITEM 进入
   * OptionItems（按键/高亮/动作的边界）。
   * b418: 这里先把 MENU_MSG_INFO[] 转成共享核心的 UI_ROW[]（上限 32），
   * 行收集/可选项映射全部交给 UiRowsCollect()；各页面调用方不改。 */
  {
    UINT32 Display = 0;
    UINT32 Opt = 0;
    UINT32 SelRow;
    UINT32 i;

    ZeroMem (mUiRowData, sizeof (mUiRowData));
    ZeroMem (mUiRowToMenu, sizeof (mUiRowToMenu));
    ZeroMem (&mUiPage, sizeof (mUiPage));

    for (Index = 0; (Index < Count) && (Display < UI_MAX_ROWS); Index++) {
      UI_ROW_KIND Kind;

      if (Menu[Index].Attribute == OPTION_ITEM) {
        Kind = UI_ROW_OPTION;
      } else if (Menu[Index].Attribute == LIST_TEXT) {
        Kind = UI_ROW_TEXT;
      } else {
        continue;
      }

      mUiRowToMenu[Display] = Index;
      mUiRowData[Display].label = Menu[Index].Msg;
      mUiRowData[Display].color = ArmdeckUiAccent (Menu[Index].FgColor);
      mUiRowData[Display].kind  = Kind;
      mUiRowData[Display].desc  = NULL;
      if (Kind == UI_ROW_OPTION) {
        if ((Cfg->Descs != NULL) && (Opt < Cfg->DescCount) &&
            (Cfg->Descs[Opt] != NULL)) {
          mUiRowData[Display].desc = Cfg->Descs[Opt];
        } else {
          mUiRowData[Display].desc = Cfg->PageDesc;
        }
        Opt++;
      }
      Display++;
    }

    mUiPage.title         = Cfg->Title;
    mUiPage.subtitle      = Cfg->Subtitle;
    mUiPage.subtitle2     = Cfg->Subtitle2;
    mUiPage.footer        = Cfg->Footer;
    mUiPage.footer_right  = Cfg->FooterRight;
    mUiPage.desc_heading  = Cfg->DescHeading;
    mUiPage.desc_body     = Cfg->PageDesc;
    mUiPage.rows          = mUiRowData;
    mUiPage.row_count     = (int)Display;
    mUiPage.info          = NULL;
    mUiPage.info_count    = 0;
    mUiPage.sel           = 0;
    mUiPage.title_px      = (int)((Cfg->TitlePx != 0) ? Cfg->TitlePx
                                                      : UI_PX_BODY);

    UiRowsCollect (&mUiPage, &mUiRows);
    Display = (UINT32)mUiRows.display_count;
    mDdEnabled = FALSE;
    mDdRow     = -1;
    mDdCtrlW   = 0;
    mPop.Valid = FALSE;

    N = (UINT32)mUiRows.option_count;
    if (N > OPTION_ACTION_MAX) {
      N = OPTION_ACTION_MAX;
    }
    Info->OptionNum = N;

    for (i = 0; i < Display; i++) {
      INT32 RowOpt = mUiRows.row_option[i];
      INT32 RowIdx = mUiRows.row_menu[i];

      if ((RowIdx < 0) || (RowIdx >= (INT32)UI_MAX_ROWS)) {
        RowIdx = 0;
      }
      mRowMenu[i] = mUiRowToMenu[RowIdx];
      if (RowOpt >= 0) {
        mRowOption[i] = (UINT32)RowOpt;
        if ((UINT32)RowOpt < N) {
          Info->OptionItems[RowOpt] = mUiRowToMenu[RowIdx];
        }
      } else {
        mRowOption[i] = 0xFFFFFFFFu;
      }
    }

    Hi = (Cfg->Selection < N) ? Cfg->Selection : 0;
    Info->OptionIndex = Hi;
    mUiPage.sel = (int)Hi;

    if (Cfg->InlineDropdown) {
      mDdEnabled = TRUE;
      for (i = 0; i < Display; i++) {
        if (mRowOption[i] == Cfg->DropdownOption) {
          mDdRow = (INT32)i;
          break;
        }
      }
      AsciiStrnCpyS (mDdValue, sizeof (mDdValue),
                     (Cfg->DropdownValue != NULL) ? Cfg->DropdownValue : "",
                     sizeof (mDdValue) - 1);
    }

    UiPageBeginEx (Cfg->Title, Cfg->TitlePx, Cfg->Subtitle, Cfg->Subtitle2,
                   Cfg->Footer, Cfg->FooterRight, Cfg->ListRows, Display,
                   (Cfg->InfoCount != 0), 0);
    mDdListX = (INT32)mPage.ListX;
    mDdListY = (INT32)mPage.ListY;
    mDdListW = (INT32)mPage.ListW;
    mDdListH = (INT32)mPage.ListH;
    if (!mPage.Valid) {
      ArmdeckUiMessageShow ((Cfg->Title != NULL) ? Cfg->Title : "ARMDECK",
                            ARMDECK_UI_RED,
                            ArmdeckMenuLangIsEnglish ()
                                ? "Menu page init failed: display geometry "
                                  "unavailable."
                                : "页面初始化失败：拿不到显示分辨率。",
                            Cfg->Footer);
      return N;
    }
    if (Display == 0) {
      ArmdeckUiMessageShow ((Cfg->Title != NULL) ? Cfg->Title : "ARMDECK",
                            ARMDECK_UI_YELLOW,
                            ArmdeckMenuLangIsEnglish ()
                                ? "This page has no selectable item (data not ready)."
                                : "此页面没有可选项（数据未就绪）。",
                            Cfg->Footer);
      return 0;
    }

    /* 初始高亮行 = 可选项 Hi 对应的显示行（LIST_TEXT 行不可选）。 */
    SelRow = (UINT32)UiOptionToDisplayRow (&mUiPage, (int)Hi);
    if (SelRow >= Display) {
      SelRow = 0;
    }
    UiListBegin (Display, SelRow, Cfg->Radio);
    for (i = 0; i < Display; i++) {
      Index = mRowMenu[i];
      ArmdeckUiTextClean (Menu[Index].Msg, Label, sizeof (Label), TRUE,
                          FALSE);
      UiArmdeckListRow (i, Label, ArmdeckUiAccent (Menu[Index].FgColor),
                        i == SelRow);
    }

    /* 选中行也用于说明卡首屏正文。 */
    Hi = SelRow;
  }

#if ARMDECK_DESC_BISECT
  /* b405 bisect：缓存每项说明，首屏先画完整卡；换项后的重画由
   * ArmdeckUiRedrawDesc() 在应用上下文按 ARMDECK_DESC_BISECT 的步骤执行。 */
  mDescHeading[0] = '\0';
  mDescFooter[0]  = '\0';
  mDescValid      = FALSE;
  if (Cfg->DescHeading != NULL) {
    AsciiStrnCpyS (mDescHeading, sizeof (mDescHeading), Cfg->DescHeading,
                   sizeof (mDescHeading) - 1);
  }
  if (Cfg->DescFooter != NULL) {
    AsciiStrnCpyS (mDescFooter, sizeof (mDescFooter), Cfg->DescFooter,
                   sizeof (mDescFooter) - 1);
  }
  for (K = 0; (K < mRowCount) && (K < UI_MAX_ROWS); K++) {
    UINT32       Opt  = mRowOption[K];
    CONST CHAR8 *Desc = ((Opt != 0xFFFFFFFFu) && (Cfg->Descs != NULL) &&
                         (Opt < Cfg->DescCount) && (Cfg->Descs[Opt] != NULL))
                            ? Cfg->Descs[Opt]
                            : Cfg->PageDesc;

    mRowDesc[K][0] = '\0';
    if (Desc != NULL) {
      AsciiStrnCpyS (mRowDesc[K], UI_DESC_LEN, Desc, UI_DESC_LEN - 1);
      DrawCard = TRUE;
    }
  }
  /* b409: 只有提供每项描述 (Descs) 的页面才允许换项重画；只有 PageDesc 的
   * 页面仍画静态卡，但 mDescValid=FALSE，重画请求会被直接忽略。 */
  mDescValid = (Cfg->Descs != NULL) && (Cfg->DescCount != 0);
  if (DrawCard) {
    UINT32 DescIdx = (Hi < mRowCount) ? Hi : 0;

    UiDrawDescCard (Cfg->DescHeading, mRowDesc[DescIdx], Cfg->DescFooter);
  }
#else
  /* b404: 静态说明卡 —— 整页绘制时画一次，换项完全不碰它。 */
  if (Cfg->PageDesc != NULL) {
    UiDrawDescCard (Cfg->DescHeading, Cfg->PageDesc, Cfg->DescFooter);
  }
#endif
  if ((Cfg->InfoCount != 0) && (Cfg->InfoRows != NULL)) {
    UiDrawInfoCard (Cfg->InfoHeading, Cfg->InfoRows, Cfg->InfoCount);
  }

  ArmdeckUiActivate ();
  return N;
}

/* ---- message page ------------------------------------------------------- */

/**
  消息页（警告页/单行提示）：header 标题 + 一张全宽大卡（正文 30px，折行 +
  越界裁剪）+ 页脚提示。没有列表，音量键在调用方的页面表里是 NULL。
**/
VOID
ArmdeckUiMessageShow (CONST CHAR8 *Title, UINT32 TitleArgb,
                      CONST CHAR8 *Body, CONST CHAR8 *Footer)
{
  UINT32 W = 0;
  UINT32 H = 0;
  INT32  X;
  INT32  Y;
  INT32  CardW;
  INT32  CardH;
  INT32  MaxW;

  UiGetScreen (&W, &H);
  if ((W == 0) || (H == 0)) {
    return;
  }
  UiPageBeginEx (Title, 0, NULL, NULL, Footer, NULL, 0, 0, TRUE, TitleArgb);
  if (!mPage.Valid) {
    return;
  }

  X     = (INT32)mPage.Margin;
  Y     = (INT32)(mPage.HdrH + mPage.ContentGap);
  CardW = (INT32)mPage.W - 2 * (INT32)mPage.Margin;
  CardH = (INT32)mPage.H - (INT32)mPage.FtrH - (INT32)mPage.BottomGap - Y;
  if ((CardW <= 0) || (CardH <= 0)) {
    return;
  }

  ArmdeckUiCard (X, Y, CardW, CardH);
  MaxW = CardW - 2 * (INT32)mPage.TextPad;
  UiParagraph (X + (INT32)mPage.TextPad, Y + (INT32)mPage.HeadY,
               ARMDECK_UI_PX_BODY, ARMDECK_UI_TEXT, (UINT32)MaxW,
               Y + CardH - (INT32)mPage.TextPad, Body);
}

/* ---- info page ---------------------------------------------------------- */

/**
  系统信息页：label/value 两列。行数超过一张卡能放下的数量时自动拆成两张
  （横屏并排，竖屏上下），不会压到页脚。
**/
/* b484: 给定卡片高度能放多少信息行。信息卡的绘制以前硬编码只画 8 行
 * （UiDrawInfoCardAt 里的 `I < 8`），系统信息页 17 行里有 9 行永远看不到 ——
 * 「内部存储」「SD 卡」正好在被砍掉的那一段。现在按高度算。 */
STATIC UINT32
UiInfoRowCapacity (INT32 Height)
{
  INT32 Pitch = (INT32)mPage.InfoPitch;
  INT32 Avail;

  if (Pitch <= 0) {
    return 1;
  }
  Avail = Height - (INT32)mPage.BodyTop - (INT32)UiMax (8, mPage.TextPad / 2);
  if (Avail < (INT32)UI_FONT_H) {
    return 1;
  }
  return (UINT32)(Avail / Pitch);
}

/**
  b485: 信息卡按窗口绘制（Top = 第一行）。返回本页实际能显示的行数；
  全部行都放得下时返回 0（不滚动，也不画滚动条）。
**/
UINT32
ArmdeckUiInfoShowWindow (CONST CHAR8 *Title, CONST ARMDECK_UI_INFO_ROW *Rows,
                         UINT32 Count, UINT32 Top,
                         CONST CHAR8 *Footer)
{
  INT32  CardX;
  INT32  CardY;
  INT32  CardW;
  INT32  CardH;
  INT32  BarX;
  INT32  BarY;
  INT32  BarH;
  INT32  ThumbH;
  INT32  ThumbY;
  UINT32 Cap;
  UINT32 N;

  if ((Rows == NULL) || (Count == 0)) {
    return 0;
  }
  UiPageBeginEx (Title, ARMDECK_UI_PX_TITLE, NULL, NULL, Footer, NULL, 0, 0,
                 FALSE, 0);
  if (!mPage.Valid) {
    return 0;
  }

  CardX = (INT32)mPage.Margin;
  CardY = (INT32)(mPage.HdrH + mPage.ContentGap);
  CardW = (INT32)mPage.W - 2 * (INT32)mPage.Margin;
  CardH = (INT32)mPage.H - (INT32)mPage.FtrH - (INT32)mPage.BottomGap - CardY;
  if ((CardW <= 0) || (CardH <= 0)) {
    return 0;
  }

  Cap = UiInfoRowCapacity (CardH);
  if (Cap >= Count) {
    UiDrawInfoCardAt ((UINT32)CardX, (UINT32)CardY, (UINT32)CardW,
                      (UINT32)CardH, Title, Rows, Count);
    ArmdeckUiActivate ();
    return 0;
  }

  if (Top > (Count - Cap)) {
    Top = Count - Cap;
  }
  N = Cap;

  UiDrawInfoCardAt ((UINT32)CardX, (UINT32)CardY, (UINT32)CardW, (UINT32)CardH,
                    Title, &Rows[Top], N);

  /* 卡片右内边距里的细滚动条：轨道整段，滑块按 Top/(Count-Cap) 的位置。 */
  BarX = CardX + CardW - (INT32)UiMax (10, mPage.TextPad / 2);
  BarY = CardY + (INT32)mPage.BodyTop;
  BarH = CardH - (INT32)mPage.BodyTop - (INT32)UiMax (8, mPage.TextPad / 2);
  if ((BarH > 0) && (BarX > CardX)) {
    ThumbH = (INT32)((UINT64)BarH * Cap / Count);
    if (ThumbH < BarH / 6) {
      ThumbH = BarH / 6;
    }
    if (ThumbH < 24) {
      ThumbH = 24;
    }
    if (ThumbH > BarH) {
      ThumbH = BarH;
    }
    ThumbY = BarY + (INT32)((UINT64)(BarH - ThumbH) * Top / (Count - Cap));

    ArmdeckUiRoundRect (BarX, BarY, 6, BarH, 3, ARMDECK_UI_EDGE);
    ArmdeckUiRoundRect (BarX, ThumbY, 6, ThumbH, 3, ARMDECK_UI_CYAN);
  }

  ArmdeckUiActivate ();
  return Cap;
}

VOID
ArmdeckUiInfoShow (CONST CHAR8 *Title, CONST ARMDECK_UI_INFO_ROW *Rows,
                   UINT32 Count, CONST CHAR8 *Footer)
{
  (VOID)ArmdeckUiInfoShowWindow (Title, Rows, Count, 0, Footer);
}

/* b415: 给定页面标题字号/副标题行数时，标准列表（无信息卡）最多能放多少行。
 * ESP/机型页的预切片窗口用它决定窗口大小，保证窗口一定完整可见、滚动条
 * 与实际行数一致（不再写死 12 行 / 被渲染器内部再滚一次）。
 * b418: 容量算式来自共享核心 UiListCapacity()。 */
UINT32
ArmdeckUiListCapacity (UINT32 TitlePx, UINT32 SubLines)
{
  UI_LAYOUT L;
  UINT32    W = 0;
  UINT32    H = 0;
  int       Cap;

  UiGetScreen (&W, &H);
  if ((W == 0) || (H == 0)) {
    return 1;
  }
  UiLayoutCompute ((int)W, (int)H,
                   (int)((TitlePx != 0) ? TitlePx : UI_PX_BODY),
                   (int)SubLines, UI_MAX_ROWS, 0, &L);
  Cap = UiListCapacity (&L);
  return (Cap > 0) ? (UINT32)Cap : 1;
}

/* ---- list --------------------------------------------------------------- */

STATIC VOID
UiDrawListRow (UINT32 Index, BOOLEAN Selected);

STATIC VOID
UiRedrawVisible (UINT32 Selection);

/* 列表滚动条：轨道靠卡片右缘，滑块高度按可见比例。
 * FirstRow 允许"只覆盖列表里的一段行"（ESP/机型页的预切片窗口）。
 * b418: 几何全部来自共享核心 UiScrollBarGeomAt()，这里只负责画。 */
STATIC VOID
UiDrawScrollBarRange (UINT32 FirstRow, UINT32 Shown, UINT32 Total,
                      UINT32 Top)
{
  UI_SCROLLBAR Bar;

  if (!mPage.Valid) {
    return;
  }
  if (!UiScrollBarGeomAt (&mLayout, (int)FirstRow, (int)Shown, (int)Total,
                          (int)Top, &Bar)) {
    return;
  }

  ArmdeckUiRoundRect (Bar.x, Bar.y, Bar.w, Bar.h, Bar.w / 2, ARMDECK_UI_EDGE);
  ArmdeckUiRoundRect (Bar.x, Bar.thumb_y, Bar.w, Bar.thumb_h, Bar.w / 2,
                      ARMDECK_UI_CYAN);
}

STATIC VOID
UiDrawScrollBar (VOID)
{
  UiDrawScrollBarRange (0, mPage.Visible, mRowCount, mPage.Top);
}

/* b415: 外部预切片列表（ESP/机型）用：窗口占 FirstRow..FirstRow+Shown-1 行，
 * 总条目 Total，窗口起点 Top。 */
VOID
ArmdeckUiScrollBarFor (UINT32 FirstRow, UINT32 Shown, UINT32 Total, UINT32 Top)
{
  UiDrawScrollBarRange (FirstRow, Shown, Total, Top);
}

/* 列表绘制范围：满行之外再画一行，让底部空间不足时也能露出半截选项框。 */
STATIC UINT32
UiListDrawEnd (VOID)
{
  UINT32 End = mPage.Top + mPage.Visible;

  if ((mPage.Visible != 0) && (End < mRowCount)) {
    End++;
  }
  if (End > mRowCount) {
    End = mRowCount;
  }
  return End;
}

/* 列表卡内部可见区域（不含圆角边框与上下内边距）。 */
STATIC VOID
UiListSetClip (VOID)
{
  INT32 X0 = (INT32)mPage.ListX + 2;
  INT32 Y0 = (INT32)mPage.ListY + (INT32)mPage.ListPad;
  INT32 X1 = (INT32)mPage.ListX + (INT32)mPage.ListW - 2;
  INT32 Y1 = (INT32)mPage.ListY + (INT32)mPage.ListH - (INT32)mPage.ListPad;

  UiSetClip (X0, Y0, X1 - X0, Y1 - Y0);
}

/* b415: 只更新一行缓存（不画），供 ESP/机型窗口重排后整窗重画。 */
VOID
ArmdeckUiSetRow (UINT32 Index, CONST CHAR8 *Label, UINT32 AccentArgb)
{
  if (!mPage.Valid || (Index >= mRowCount) || (Index >= UI_MAX_ROWS)) {
    return;
  }
  if (Label != NULL) {
    AsciiStrnCpyS (mRowLabel[Index], UI_LABEL_LEN, Label, UI_LABEL_LEN - 1);
  } else {
    mRowLabel[Index][0] = '\0';
  }
  mRowAccent[Index] = AccentArgb;
}

/* b415: 重画整个可见列表窗口（行 + 内置滚动条），不碰 header/卡片/说明卡。
 * Selection 是窗口内的高亮行。 */
VOID
ArmdeckUiRedrawListWindow (UINT32 Selection)
{
  if (!mPage.Valid || !mPage.Active || (mPage.Visible == 0)) {
    return;
  }
  if (Selection >= mRowCount) {
    Selection = 0;
  }
  UiRedrawVisible (Selection);
#if ARMDECK_DESC_BISECT
  mRowSel = Selection;
#endif
}

/* 重画整个可见窗口（滚动后 / 窗口内换行时用）。 */
STATIC VOID
UiRedrawVisible (UINT32 Selection)
{
  UINT32 Index;
  UINT32 End;

  if (!mPage.Valid || (mPage.Visible == 0)) {
    return;
  }

  UiListSetClip ();
  ArmdeckUiFillRect ((INT32)mPage.ListX + UI_ROW_PAD_X,
                     (INT32)mPage.RowTop - 3,
                     (INT32)mPage.ListW - 2 * UI_ROW_PAD_X,
                     (INT32)mPage.ListH,
                     ARMDECK_UI_PANEL);
  UiClearClip ();

  End = UiListDrawEnd ();
  for (Index = mPage.Top; Index < End; Index++) {
    UiDrawListRow (Index, Index == Selection);
  }
  UiDrawScrollBar ();
}

/**
  列表容器。Selection 是初始高亮项：窗口会先滚到能看见它的位置。
  b410: 行距由 UiComputeLayout() 按"行高 + 固定空隙"算好（不再按可用高度
  均分）；列表卡也按内容包高。
  b418: 容量/可见行数/滚动窗口改由共享核心 UiListCapacity() + UiWindowClamp()
  计算，渲染层只保存结果。
**/
STATIC VOID
UiListBegin (UINT32 Count, UINT32 Selection, BOOLEAN Radio)
{
  UINT32 Cap;

  if (!mPage.Valid) {
    return;
  }
  if (Count > UI_MAX_ROWS) {
    Count = UI_MAX_ROWS;
  }
  mRowCount   = Count;
  mSelected   = 0xFFFFFFFFu;
#if ARMDECK_DESC_BISECT
  mRowSel     = (Selection < Count) ? Selection : 0;
#endif
  mPage.Radio = Radio;
  ZeroMem (mRowLabel, sizeof (mRowLabel));
  ZeroMem (mRowAccent, sizeof (mRowAccent));
  ZeroMem (mRowOn, sizeof (mRowOn));

  ArmdeckUiCard ((INT32)mPage.ListX, (INT32)mPage.ListY, (INT32)mPage.ListW,
                 (INT32)mPage.ListH);

  if (Count == 0) {
    mPage.Pitch   = 0;
    mPage.RowH    = 0;
    mPage.Visible = 0;
    mPage.Top     = 0;
    mPage.RowTop  = mPage.ListY + mPage.ListPad;
    return;
  }

  /* 核心：容量 = 列表卡内能放下的行数（至少 1、最多 32），
   * 可见行 = min(总行数, 容量)；选中行不在窗口内时窗口跟着滚。 */
  Cap = (UINT32)UiListCapacity (&mLayout);
  if (Cap == 0) {
    Cap = 1;
  }
  mPage.Visible = UiMin (Count, Cap);
  mPage.Top     = (UINT32)UiWindowClamp (0, (int)mPage.Visible, (int)Count,
                                         (int)Selection);

  /* b417: 一律从列表卡顶部（内边距）开始排；剩余空间留在卡片底部，
   * 不再垂直居中。 */
  mPage.RowTop = (UINT32)mLayout.row_top;
  mPage.Pitch  = (UINT32)mLayout.pitch;
  mPage.RowH   = (UINT32)mLayout.row_h;
}

/* b418: 可选项序号步进（音量键/主菜单共用）。b417 的 +1/-1 环绕语义
 * 由共享核心 UiSelStep(wrap=1) 统一实现，渲染层只提供轻量封装。 */
UINT32
ArmdeckUiOptionStep (UINT32 OptionNum, UINT32 Current, INT32 Delta)
{
  STATIC UI_ROW StepRows[UI_MAX_ROWS];
  UI_PAGE       Page;
  UINT32        Count;
  UINT32        i;

  if (OptionNum == 0) {
    return 0;
  }
  Count = (OptionNum > UI_MAX_ROWS) ? UI_MAX_ROWS : OptionNum;
  if (Current >= Count) {
    return (Delta < 0) ? (Count - 1) : 0;
  }

  ZeroMem (&Page, sizeof (Page));
  ZeroMem (StepRows, sizeof (StepRows));
  for (i = 0; i < Count; i++) {
    StepRows[i].kind = UI_ROW_OPTION;
  }
  Page.rows      = StepRows;
  Page.row_count = (int)Count;
  Page.sel       = (int)Current;

  (VOID)UiSelStep (&Page, (int)Delta, 1);
  return (Page.sel >= 0) ? (UINT32)Page.sel : 0;
}

STATIC INT32
UiRoundInset (INT32 Radius, INT32 Row, INT32 Height)
{
  INT32 Dy;

  if (Radius <= 0) {
    return 0;
  }
  if (Row < Radius) {
    Dy = Radius - Row;
    return Radius - UiSqrt (Radius * Radius - Dy * Dy);
  }
  if (Row >= Height - Radius) {
    Dy = Row - (Height - 1 - Radius);
    return Radius - UiSqrt (Radius * Radius - Dy * Dy);
  }
  return 0;
}

/* 只画圆角矩形边框环（不把整行填成边框色）；行局部重绘时避免高亮色整行闪一下。 */
STATIC VOID
UiRoundRectOutline (INT32 X, INT32 Y, INT32 W, INT32 H, INT32 R, INT32 T,
                    UINT32 Argb)
{
  INT32 I;
  INT32 InnerH;
  INT32 InnerR;
  INT32 OuterInset;
  INT32 Left;
  INT32 Right;

  if ((W <= 0) || (H <= 0)) {
    return;
  }
  if (R > W / 2) {
    R = W / 2;
  }
  if (R > H / 2) {
    R = H / 2;
  }
  if ((T <= 0) || (W <= 2 * T) || (H <= 2 * T)) {
    ArmdeckUiRoundRect (X, Y, W, H, R, Argb);
    return;
  }
  InnerH = H - 2 * T;
  InnerR = (R > T) ? (R - T) : 0;

  for (I = 0; I < H; I++) {
    OuterInset = UiRoundInset (R, I, H);
    Left       = X + OuterInset;
    Right      = X + W - OuterInset;
    if (Left >= Right) {
      continue;
    }
    if ((I >= T) && (I < H - T) && (InnerH > 0)) {
      INT32 InnerInset = T + UiRoundInset (InnerR, I - T, InnerH);
      INT32 InnerL     = X + InnerInset;
      INT32 InnerRgt   = X + W - InnerInset;

      if (InnerL > Left) {
        ArmdeckUiFillRect (Left, Y + I, InnerL - Left, 1, Argb);
      }
      if (InnerRgt < Right) {
        ArmdeckUiFillRect (InnerRgt, Y + I, Right - InnerRgt, 1, Argb);
      }
    } else {
      ArmdeckUiFillRect (Left, Y + I, Right - Left, 1, Argb);
    }
  }
}

STATIC VOID
UiDrawChevronDown (INT32 X, INT32 Y, INT32 W, INT32 H, UINT32 Argb)
{
  INT32 I;

  if ((W <= 0) || (H <= 0)) {
    return;
  }
  for (I = 0; I < H; I++) {
    INT32 Span = W - (W * 3 / 4) * I / (H > 1 ? H - 1 : 1);
    if (Span < 1) {
      Span = 1;
    }
    ArmdeckUiFillRect (X + (W - Span) / 2, Y + I, Span, 1, Argb);
  }
}

/* Picker / Recovery 风格行卡片：未选中深色卡片 + 1px 边框；选中抬升层 + 焦点描边。
 * 顺序必须是先铺底色再描边环，否则边框色会短暂铺满整行造成切换花屏。 */
STATIC VOID
UiDrawRowCard (INT32 X, INT32 Y, INT32 W, INT32 H, INT32 R, BOOLEAN Selected)
{
  if (Selected) {
    ArmdeckUiRoundRect (X, Y, W, H, R, ARMDECK_UI_ELEV);
    UiRoundRectOutline (X, Y, W, H, R, 2, ARMDECK_UI_FOCUS);
  } else {
    ArmdeckUiRoundRect (X, Y, W, H, R, ARMDECK_UI_CARD);
    UiRoundRectOutline (X, Y, W, H, R, 1, ARMDECK_UI_EDGE);
  }
}

/* 列表右侧为滚动条预留的内边距（1080 约 24px，720 约 18px）。 */
STATIC INT32
UiRowRightPad (
  VOID
  )
{
  INT32 Pad = (INT32)(mPage.TextPad * 3 / 4);

  return (Pad > 18) ? Pad : 18;
}

STATIC VOID
UiDrawListRow (UINT32 Index, BOOLEAN Selected)
{
  INT32        SlotTop;
  INT32        Top;
  INT32        TextTop;
  INT32        SwatchY;
  INT32        TextX;
  INT32        MaxTextW;
  INT32        RowX;
  INT32        RowW;
  BOOLEAN      IsInlineDd;
  INT32        CtrlX = 0;
  INT32        CtrlY = 0;
  INT32        CtrlW = 0;
  INT32        CtrlH = 0;
  CHAR8        Clipped[UI_LABEL_LEN];
  CONST CHAR8 *Label;

  if ((Index >= mRowCount) || (Index >= UI_MAX_ROWS)) {
    return;
  }
  if ((mPage.Visible == 0) || (Index < mPage.Top) ||
      (Index >= UiListDrawEnd ())) {
    return;
  }
  Label = mRowLabel[Index];
  UiListSetClip ();

  SlotTop = (INT32)(mPage.RowTop + (Index - mPage.Top) * mPage.Pitch);
  Top     = SlotTop + ((INT32)mPage.Pitch - (INT32)mPage.RowH) / 2;

  /* 右侧预留滚动条空间：行卡片止于滚动条左侧，两者不重叠。 */
  RowX = (INT32)mPage.ListX + UI_ROW_PAD_X;
  RowW = (INT32)mPage.ListX + (INT32)mPage.ListW - UiRowRightPad () - RowX;
  IsInlineDd = mDdEnabled && (mDdRow == (INT32)Index);
  if (IsInlineDd) {
    CtrlW = (RowW * 34) / 100;
    if (CtrlW < 200) {
      CtrlW = 200;
    }
    if (CtrlW > RowW - 160) {
      CtrlW = RowW - 160;
    }
    if (CtrlW < 120) {
      CtrlW = 120;
    }
    CtrlH = ((INT32)mPage.RowH * 72) / 100;
    if (CtrlH < 50) {
      CtrlH = 50;
    }
    if (CtrlH > 72) {
      CtrlH = 72;
    }
    CtrlX = RowX + RowW - (INT32)(mPage.TextPad / 2) - CtrlW;
    CtrlY = Top + ((INT32)mPage.RowH - CtrlH) / 2;
    mDdCtrlX = CtrlX;
    mDdCtrlY = CtrlY;
    mDdCtrlW = CtrlW;
    mDdCtrlH = CtrlH;
  }

  /* 先清掉整条行带（局部重绘时防止旧边框/文字残留）。 */
  ArmdeckUiFillRect ((INT32)mPage.ListX + 4, Top,
                     (INT32)mPage.ListW - 8, (INT32)mPage.RowH,
                     ARMDECK_UI_PANEL);

  UiDrawRowCard (RowX, Top, RowW, (INT32)mPage.RowH,
                 (INT32)mPage.RowRadius, Selected);

  if (mPage.Radio) {
    INT32 RadioY = Top + ((INT32)mPage.RowH - (INT32)UI_ROW_MARK_W) / 2;

    ArmdeckUiRadio (
        (INT32)mPage.ListX + UI_ROW_MARK_X, RadioY, UI_ROW_MARK_W,
        Selected ? ARMDECK_UI_TEXT
                 : (mRowOn[Index] ? ARMDECK_UI_CYAN : ARMDECK_UI_MUTED),
        Selected ? ARMDECK_UI_ELEV : ARMDECK_UI_CARD, mRowOn[Index]);
  } else {
    SwatchY = Top + ((INT32)mPage.RowH - (INT32)UI_ROW_DOT_W) / 2;
    ArmdeckUiDot ((INT32)mPage.ListX + UI_ROW_MARK_X + 2, SwatchY,
                  mRowAccent[Index]);
  }

  if (IsInlineDd) {
    CHAR8  ValueClip[96];
    INT32  ChevW = 12;
    INT32  ChevH = 7;
    INT32  ValX = CtrlX + 10;
    INT32  ValMax = CtrlW - 20 - ChevW - 6;

    ArmdeckUiRoundRect (CtrlX, CtrlY, CtrlW, CtrlH, 8, ARMDECK_UI_PANEL);
    UiRoundRectOutline (CtrlX, CtrlY, CtrlW, CtrlH, 8, 1, ARMDECK_UI_EDGE);
    if (ValMax < 32) {
      ValMax = 32;
    }
    ArmdeckUiClip (mDdValue, ARMDECK_UI_PX_LIST, (UINT32)ValMax, ValueClip,
                   sizeof (ValueClip));
    if (ValueClip[0] != '\0') {
      ArmdeckUiText (ValX, CtrlY + (CtrlH - (INT32)ARMDECK_UI_PX_LIST) / 2,
                     ARMDECK_UI_PX_LIST, ARMDECK_UI_TEXT, ValueClip);
    }
    UiDrawChevronDown (CtrlX + CtrlW - 10 - ChevW,
                       CtrlY + (CtrlH - ChevH) / 2, ChevW, ChevH,
                       ARMDECK_UI_MUTED);
  }

  TextX    = (INT32)mPage.ListX + UI_ROW_TEXT_X;
  TextTop  = Top + ((INT32)mPage.RowH - (INT32)ARMDECK_UI_PX_LIST) / 2;
  MaxTextW = IsInlineDd
                 ? (CtrlX - TextX - 16)
                 : (RowX + RowW - TextX - (INT32)UiMax (8, mPage.TextPad / 2));
  if (MaxTextW < 48) {
    MaxTextW = 48;
  }
  ArmdeckUiClip (Label, ARMDECK_UI_PX_LIST, (UINT32)MaxTextW, Clipped,
                 sizeof (Clipped));
  ArmdeckUiText (TextX, TextTop, ARMDECK_UI_PX_LIST,
                 ARMDECK_UI_TEXT, Clipped);

  if (Selected) {
    mSelected = Index;
  }
  UiClearClip ();
}

STATIC VOID
UiArmdeckListRow (UINT32 Index, CONST CHAR8 *Label, UINT32 AccentArgb,
                  BOOLEAN Selected)
{
  if ((Index >= mRowCount) || (Index >= UI_MAX_ROWS)) {
    return;
  }

  if (Label != NULL) {
    AsciiStrnCpyS (mRowLabel[Index], UI_LABEL_LEN, Label, UI_LABEL_LEN - 1);
  } else {
    mRowLabel[Index][0] = '\0';
  }
  mRowAccent[Index] = AccentArgb;
  mRowOn[Index]     = FALSE;

  UiDrawListRow (Index, Selected);
}

/* ---- cards -------------------------------------------------------------- */

/* 在卡片里按像素宽度折行；'\n' 强制换行；超出 Bottom 的行直接丢弃。 */
STATIC VOID
UiParagraph (INT32 X, INT32 Top, UINT32 Px, UINT32 Argb, UINT32 MaxW,
             INT32 Bottom, CONST CHAR8 *Text)
{
  CONST CHAR8 *P;
  CONST CHAR8 *Start;
  UINT32       Code;
  UINT32       Advance;
  UINT32       LineW;
  UINTN        Used;
  INT32        Y;
  CHAR8        Line[UI_TEXT_LEN];
  CHAR8        Clipped[UI_TEXT_LEN];

  if (Text == NULL) {
    return;
  }

  P       = Text;
  Y       = Top;
  Used    = 0;
  LineW   = 0;
  Line[0] = '\0';

  while (TRUE) {
    BOOLEAN Flush = FALSE;

    if (*P == '\0') {
      Flush = TRUE;
    } else if (*P == '\n') {
      P++;
      Flush = TRUE;
    } else {
      UINT32 Bytes;

      Start   = P;
      Bytes   = UiUtf8Next (&P, &Code);
      Advance = UiAdvance (Px, Code);
      if (Code == 0x200B) {
        continue;
      }
      if ((Used != 0) && (LineW + Advance > MaxW)) {
        P = Start;
        Flush = TRUE;
      } else if (Used + Bytes + 1 >= sizeof (Line)) {
        P = Start;
        Flush = TRUE;
      } else {
        CopyMem (Line + Used, Start, Bytes);
        Used += Bytes;
        LineW += Advance;
        Line[Used] = '\0';
        continue;
      }
    }

    if (!Flush) {
      continue;
    }

    if (Y + (INT32)ARMDECK_UI_PX_BODY > Bottom) {
      return;
    }
    if (Line[0] != '\0') {
      ArmdeckUiClip (Line, Px, MaxW, Clipped, sizeof (Clipped));
      ArmdeckUiText (X, Y, Px, Argb, Clipped);
    }
    Y += (INT32)mPage.LinePitch;
    Used  = 0;
    LineW = 0;
    Line[0] = '\0';

    if (*P == '\0') {
      return;
    }
  }
}

/* 说明卡正文自己折行（不复用 UiParagraph，也不交给 HII 的画宽/折行）。
 *
 * 防死循环 / 防越界的硬保护：
 *  - 只用 UiUtf8Next() 解码；它对任何坏字节序列都至少前进 1 字节（返回
 *    U+FFFD），所以指针永远不会卡住；
 *  - 只有在"本字符留给下一行"时才 P = Start 回退，而下一轮该行是空的，
 *    必然走"直接收下并前进"的分支（单字超宽时独占一行画掉）；
 *  - 零宽空格（U+200B）只跳过、不占宽，也不回退；
 *  - 行缓冲（UI_TEXT_LEN 字节）满时强制换行；
 *  - 行数硬上限 UI_WRAP_MAX_LINES，且每行落笔前检查 Bottom，绝不画出正文区。
 */
#define UI_WRAP_MAX_LINES  64

STATIC VOID
UiDrawWrappedText (INT32 X, INT32 Top, UINT32 Px, UINT32 Argb, UINT32 MaxW,
                   INT32 Bottom, CONST CHAR8 *Text)
{
  CONST CHAR8 *P;
  CONST CHAR8 *Start;
  UINT32       Code;
  UINT32       Advance;
  UINT32       LineW;
  UINTN        Used;
  UINTN        Bytes;
  INT32        Y;
  UINT32       Lines;
  CHAR8        Line[UI_TEXT_LEN];

  if ((Text == NULL) || (MaxW == 0)) {
    return;
  }

  P       = Text;
  Y       = Top;
  Used    = 0;
  LineW   = 0;
  Lines   = 0;
  Line[0] = '\0';

  while (*P != '\0') {
    BOOLEAN Flush = FALSE;

    if (Lines >= UI_WRAP_MAX_LINES) {
      return;
    }

    if (*P == '\n') {
      P++;
      Flush = TRUE;
    } else {
      Start   = P;
      Bytes   = UiUtf8Next (&P, &Code);
      Advance = (Code == 0x200B) ? 0 : UiAdvance (Px, Code);

      if ((Used != 0) && (LineW + Advance > MaxW)) {
        /* 本行放不下：先输出本行，本字符留给下一行。 */
        P     = Start;
        Flush = TRUE;
      } else if (Used + Bytes + 1 >= sizeof (Line)) {
        /* 行缓冲满：强制换行（此时 Used != 0，不会死循环）。 */
        P     = Start;
        Flush = TRUE;
      } else {
        if (Code != 0x200B) {
          CopyMem (Line + Used, Start, Bytes);
          Used += Bytes;
          LineW += Advance;
          Line[Used] = '\0';
        }
        if (Advance > MaxW) {
          /* 单字比整行还宽：让它独占一行，保证指针已经前进。 */
          Flush = TRUE;
        } else {
          continue;
        }
      }
    }

    if (!Flush) {
      continue;
    }
    if (Y + (INT32)UI_FONT_H > Bottom) {
      return;
    }
    if (Used != 0) {
      ArmdeckUiText (X, Y, Px, Argb, Line);
    }
    Y += (INT32)mPage.LinePitch;
    Used    = 0;
    LineW   = 0;
    Line[0] = '\0';
    Lines++;
  }

  /* 最后一行（文本不以 '\n' 结尾时）。 */
  if ((Used != 0) && (Lines < UI_WRAP_MAX_LINES) &&
      (Y + (INT32)UI_FONT_H <= Bottom)) {
    ArmdeckUiText (X, Y, Px, Argb, Line);
  }
}

/* 说明卡整卡绘制（首屏/整页重绘用）：Steps 1=卡片底色 2=+标题/分隔线
 * 3=+正文 4=+底栏。整页绘制固定传 4。换项时的局部重画见
 * ArmdeckUiRedrawDesc()（b411 起只重画正文区，不碰外框/标题）。 */
STATIC VOID
UiDrawDescCardParts (CONST CHAR8 *Heading, CONST CHAR8 *Body,
                     CONST CHAR8 *Footer, UINT32 Steps)
{
  INT32  MaxW;
  INT32  Bottom;
  BOOLEAN HasFooter;
  CHAR8  Clipped[UI_TEXT_LEN];

  if (!mPage.Valid) {
    return;
  }
  HasFooter = (Footer != NULL) && (Footer[0] != '\0');

  if (Steps >= 1) {
    ArmdeckUiCard ((INT32)mPage.DescX, (INT32)mPage.DescY, (INT32)mPage.DescW,
                   (INT32)mPage.DescH);
  }
  MaxW = (INT32)mPage.DescW - 2 * (INT32)mPage.TextPad;
  if (MaxW < 48) {
    MaxW = 48;
  }
  if ((Steps >= 2) && (Heading != NULL) && (Heading[0] != '\0')) {
    ArmdeckUiClip (Heading, ARMDECK_UI_PX_BODY, (UINT32)MaxW, Clipped,
                   sizeof (Clipped));
    ArmdeckUiText ((INT32)mPage.DescX + (INT32)mPage.TextPad,
                   (INT32)mPage.DescY + (INT32)mPage.HeadY,
                   ARMDECK_UI_PX_BODY, ARMDECK_UI_CYAN, Clipped);
    ArmdeckUiFillRect ((INT32)mPage.DescX + (INT32)mPage.TextPad,
                       (INT32)mPage.DescY + (INT32)mPage.SepY,
                       (INT32)mPage.DescW - 2 * (INT32)mPage.TextPad, 2,
                       ARMDECK_UI_EDGE);
  }

  /* 有底栏时正文止于底栏上方；没有底栏时一直用到卡片底部留白。 */
  if (Steps >= 3) {
    Bottom = (INT32)(mPage.DescY + mPage.DescH -
                     (HasFooter ? mPage.DescFootH : (INT32)mPage.TextPad)) - 12;
    UiDrawWrappedText ((INT32)mPage.DescX + (INT32)mPage.TextPad,
                       (INT32)mPage.DescY + (INT32)mPage.BodyTop,
                       ARMDECK_UI_PX_BODY, ARMDECK_UI_TEXT, (UINT32)MaxW,
                       Bottom, Body);
  }

  if ((Steps >= 4) && HasFooter) {
    INT32 FootTop  = (INT32)(mPage.DescY + mPage.DescH - mPage.DescFootH);
    INT32 FootMaxW = (INT32)mPage.DescW - 2 * (INT32)mPage.TextPad;

    if (FootMaxW < 48) {
      FootMaxW = 48;
    }
    ArmdeckUiFillRect ((INT32)mPage.DescX + (INT32)(mPage.TextPad * 3 / 4),
                       FootTop,
                       (INT32)mPage.DescW - (INT32)(mPage.TextPad * 3 / 2),
                       (INT32)mPage.DescFootH - 2, ARMDECK_UI_PANEL);
    ArmdeckUiFillRect ((INT32)mPage.DescX + (INT32)mPage.TextPad, FootTop,
                       (INT32)mPage.DescW - 2 * (INT32)mPage.TextPad, 2,
                       ARMDECK_UI_EDGE);
    ArmdeckUiClip (Footer, ARMDECK_UI_PX_BODY, (UINT32)FootMaxW, Clipped,
                   sizeof (Clipped));
    ArmdeckUiText ((INT32)mPage.DescX + (INT32)mPage.TextPad,
                   FootTop + ((INT32)mPage.DescFootH - (INT32)UI_FONT_H) / 2,
                   ARMDECK_UI_PX_BODY, ARMDECK_UI_MUTED, Clipped);
  }
}

/* 整页绘制时的完整说明卡（4 步全画）。 */
STATIC VOID
UiDrawDescCard (CONST CHAR8 *Heading, CONST CHAR8 *Body, CONST CHAR8 *Footer)
{
  UiDrawDescCardParts (Heading, Body, Footer, 4);
}

#if ARMDECK_DESC_BISECT
/* b411: 换项只重画说明卡正文区（对齐 LK 的 ui_desc_text）：
 *   1) 用 ARMDECK_UI_PANEL 清出正文矩形 —— 与 UiDrawWrappedText 的 X/MaxW/Bottom
 *      完全一致，上边从分隔线下方 BodyTop 开始，下边到"卡片底 - 底部留白 - 12"，
 *      左右各留 TextPad，绝不压到圆角外框/标题/分隔线/底栏；
 *   2) 只画折行正文。
 * 卡片外框、圆角、「说明」标题、2px 分隔线、底栏都不重画 —— 首屏
 * UiDrawDescCard() 已经画好，换项时保持不动就不会闪。
 * 只在应用上下文调用（WaitForExitKeysDetection / fastboot idle hook）。
 */
VOID
ArmdeckUiRedrawDesc (VOID)
{
  BOOLEAN HasFooter;
  INT32   X;
  INT32   Top;
  INT32   MaxW;
  INT32   Bottom;

  if (!mPage.Valid || !mPage.Active || !mDescValid) {
    return;
  }
  if (mRowSel >= mRowCount) {
    mRowSel = 0;
  }

  HasFooter = (mDescFooter[0] != '\0');
  X    = (INT32)mPage.DescX + (INT32)mPage.TextPad;
  Top  = (INT32)mPage.DescY + (INT32)mPage.BodyTop;
  MaxW = (INT32)mPage.DescW - 2 * (INT32)mPage.TextPad;
  if (MaxW < 48) {
    MaxW = 48;
  }
  Bottom = (INT32)(mPage.DescY + mPage.DescH -
                   (HasFooter ? mPage.DescFootH : (INT32)mPage.TextPad)) - 12;

  /* 清正文区：矩形与下面 UiDrawWrappedText 的可用区域一致（宽 MaxW、
   * 高 Top..Bottom），旧文字不会残留，也不会擦到分隔线或卡片边框。 */
  if (Bottom > Top) {
    ArmdeckUiFillRect (X, Top, MaxW, Bottom - Top, ARMDECK_UI_PANEL);
  }
  UiDrawWrappedText (X, Top, ARMDECK_UI_PX_BODY, ARMDECK_UI_TEXT, (UINT32)MaxW,
                     Bottom, mRowDesc[mRowSel]);
}
#endif

/* 直接重画说明卡正文（不重画列表/头栏/边框）。用于「启动选项」这类每次换项
 * 都要更新右侧明细的页面。 */
VOID
ArmdeckUiShowDesc (
  IN CONST CHAR8  *Desc
  )
{
  INT32  X;
  INT32  Top;
  INT32  MaxW;
  INT32  Bottom;

  if (!mPage.Valid || !mPage.Active) {
    return;
  }

  X    = (INT32)mPage.DescX + (INT32)mPage.TextPad;
  Top  = (INT32)mPage.DescY + (INT32)mPage.BodyTop;
  MaxW = (INT32)mPage.DescW - 2 * (INT32)mPage.TextPad;
  if (MaxW < 48) {
    MaxW = 48;
  }
  Bottom = (INT32)(mPage.DescY + mPage.DescH -
                   (INT32)mPage.TextPad) - 12;

  if (Bottom > Top) {
    ArmdeckUiFillRect (X, Top, MaxW, Bottom - Top, ARMDECK_UI_PANEL);
  }
  UiDrawWrappedText (X, Top, ARMDECK_UI_PX_BODY, ARMDECK_UI_TEXT,
                     (UINT32)MaxW, Bottom,
                     (Desc != NULL) ? Desc : "");
}

STATIC VOID
UiDrawInfoCardAt (UINT32 X, UINT32 Y, UINT32 Width, UINT32 Height,
                  CONST CHAR8 *Heading, CONST ARMDECK_UI_INFO_ROW *Rows,
                  UINT32 Count)
{
  UINT32 I;
  INT32  RowY;
  INT32  MaxW;
  INT32  LabelW;
  INT32  ValueX;
  INT32  ValueW;
  INT32  Bottom;
  CHAR8  Clipped[UI_TEXT_LEN];

  if ((Width == 0) || (Height == 0)) {
    return;
  }

  ArmdeckUiCard ((INT32)X, (INT32)Y, (INT32)Width, (INT32)Height);
  MaxW = (INT32)Width - 2 * (INT32)mPage.TextPad;
  if (MaxW < 48) {
    MaxW = 48;
  }
  if (Heading != NULL) {
    ArmdeckUiClip (Heading, ARMDECK_UI_PX_BODY, (UINT32)MaxW, Clipped,
                   sizeof (Clipped));
    ArmdeckUiText ((INT32)X + (INT32)mPage.TextPad,
                   (INT32)Y + (INT32)mPage.HeadY, ARMDECK_UI_PX_BODY,
                   ARMDECK_UI_CYAN, Clipped);
  }
  ArmdeckUiFillRect ((INT32)X + (INT32)mPage.TextPad,
                     (INT32)Y + (INT32)mPage.SepY,
                     (INT32)Width - 2 * (INT32)mPage.TextPad, 2,
                     ARMDECK_UI_EDGE);

  LabelW = (INT32)UiClamp (UiRatio ((UINT32)MaxW, 2800), 3 * UI_FONT_H,
                           (UINT32)MaxW / 2);
  ValueX = (INT32)X + (INT32)mPage.TextPad + LabelW;
  ValueW = (INT32)Width - 2 * (INT32)mPage.TextPad - LabelW;
  if (ValueW < 64) {
    ValueW = 64;
  }

  RowY   = (INT32)Y + (INT32)mPage.BodyTop;
  Bottom = (INT32)Y + (INT32)Height - (INT32)UiMax (8, mPage.TextPad / 2);

  for (I = 0; (I < Count); I++) {
    if ((RowY + (INT32)UI_FONT_H) > Bottom) {
      break;
    }
    if (Rows[I].Label != NULL) {
      ArmdeckUiClip (Rows[I].Label, ARMDECK_UI_PX_BODY,
                     (UINT32)(LabelW - 12), Clipped, sizeof (Clipped));
      ArmdeckUiText ((INT32)X + (INT32)mPage.TextPad, RowY,
                     ARMDECK_UI_PX_BODY, ARMDECK_UI_MUTED, Clipped);
    }
    ArmdeckUiClip ((Rows[I].Value != NULL && Rows[I].Value[0] != '\0')
                       ? Rows[I].Value
                       : "-",
                   ARMDECK_UI_PX_BODY, (UINT32)ValueW, Clipped,
                   sizeof (Clipped));
    ArmdeckUiText (ValueX, RowY, ARMDECK_UI_PX_BODY, ARMDECK_UI_TEXT, Clipped);
    RowY += (INT32)mPage.InfoPitch;
  }
}

STATIC VOID
UiDrawInfoCard (CONST CHAR8 *Heading, CONST ARMDECK_UI_INFO_ROW *Rows,
                UINT32 Count)
{
  UiDrawInfoCardAt (mPage.InfoX, mPage.InfoY, mPage.InfoW, mPage.InfoH,
                    Heading, Rows, Count);
}

/* ---- highlight ---------------------------------------------------------- */

VOID
ArmdeckUiHighlightRows (UINT32 OldIndex, UINT32 NewIndex)
{
  UINT32 OldTop;
  INT32  OldRow;
  INT32  NewRow;

  if (!mPage.Valid || !mPage.Active || (mRowCount == 0)) {
    return;
  }
  /* b416: 入参是"可选项序号"；映射到显示行（LIST_TEXT 行不参与选择）。
   * b418: 映射改由共享核心 UiRowsOptionToDisplayRow() 完成。 */
  OldRow = UiRowsOptionToDisplayRow (&mUiRows, (int)OldIndex);
  NewRow = UiRowsOptionToDisplayRow (&mUiRows, (int)NewIndex);
  if (OldRow < 0) {
    OldRow = 0;
  }
  if (NewRow < 0) {
    NewRow = 0;
  }

  /* b418: 滚动窗口夹取来自核心 UiWindowClamp()（与 b417 的手写 Top 计算
   * 完全一致：先夹 first，再保证 sel 可见）。 */
  OldTop = mPage.Top;
  mPage.Top = (UINT32)UiWindowClamp ((int)mPage.Top, (int)mPage.Visible,
                                     (int)mRowCount, (int)NewRow);

  if (mPage.Top != OldTop) {
    UiRedrawVisible ((UINT32)NewRow);
  } else {
    /* 顺序：旧行 → 新行（+滚动条）。说明卡默认是静态页面内容，换项不碰它；
     * bisect 模式下的说明卡重画由应用上下文另行完成。 */
    UiDrawListRow ((UINT32)OldRow, FALSE);
    UiDrawListRow ((UINT32)NewRow, TRUE);
    UiDrawScrollBar ();
  }
#if ARMDECK_DESC_BISECT
  mRowSel = (UINT32)NewRow;
#endif
}

/* ---- 下拉选择页 ---------------------------------------------------------- */

typedef struct {
  BOOLEAN Valid;
  BOOLEAN Expanded;
  UINT32  ColX;
  UINT32  ColW;
  UINT32  SelY;
  UINT32  SelH;
  UINT32  ListY;
  UINT32  ListH;
  UINT32  ListPad;
  UINT32  RowH;
  UINT32  Pitch;
  UINT32  Radius;
  UINT32  RowRadius;
  UINT32  ValX;
  UINT32  ValW;
  UINT32  ValY;
  UINT32  Shown;
  UINT32  Total;
  UINT32  Top;
  UINT32  Sel;
} ARMDECK_UI_DROPDOWN_STATE;

STATIC ARMDECK_UI_DROPDOWN_STATE mDd;

/* 下拉选择框高度：比列表行紧凑一些，像输入框/选择器，而不是整页大卡片。 */
STATIC UINT32
UiDdSelectorHeight (
  IN UINT32  RowH
  )
{
  UINT32 H = (RowH * 3) / 4;

  if (H < 56) {
    H = 56;
  }
  if (H > 80) {
    H = 80;
  }
  return H;
}

STATIC VOID
UiDdComputeCol (
  IN  UINT32  W,
  IN  UINT32  Margin,
  OUT UINT32  *ColX,
  OUT UINT32  *ColW
  )
{
  UINT32 MaxW = (W > 2 * Margin) ? (W - 2 * Margin) : W;
  UINT32 CW   = (W * 60) / 100;

  if (CW > MaxW) {
    CW = MaxW;
  }
  if (CW < 12 * UI_PX_BODY) {
    CW = MaxW;
  }
  if (CW < 8 * UI_PX_BODY) {
    CW = W;
  }
  *ColW = CW;
  *ColX = (W > CW) ? ((W - CW) / 2) : 0;
}

UINT32
ArmdeckUiDropdownCapacity (
  IN UINT32  SubLines
  )
{
  UI_LAYOUT L;
  UINT32    W = 0;
  UINT32    H = 0;
  UINT32    ColX, ColW;
  UINT32    Gap;
  UINT32    SelY, ListY, Bottom, ListH;
  int       Cap;

  UiGetScreen (&W, &H);
  if ((W == 0) || (H == 0)) {
    return 1;
  }
  UiLayoutCompute ((int)W, (int)H, (int)UI_PX_TITLE, (int)SubLines, 0, 0, &L);
  if (!L.valid) {
    return 1;
  }
  UiDdComputeCol (W, (UINT32)L.margin, &ColX, &ColW);
  Gap    = (UINT32)L.row_gap;
  if (Gap < 8) {
    Gap = 8;
  }
  SelY   = (UINT32)(L.hdr_h + L.content_gap);
  ListY  = SelY + UiDdSelectorHeight ((UINT32)L.row_h) + Gap;
  Bottom = (H > (UINT32)L.ftr_h + (UINT32)L.bottom_gap)
               ? (H - (UINT32)L.ftr_h - (UINT32)L.bottom_gap)
               : ListY;
  ListH  = (Bottom > ListY) ? (Bottom - ListY) : 0;
  if ((ListH <= 2 * (UINT32)L.list_pad) || (L.pitch <= 0)) {
    Cap = 1;
  } else {
    /* n 行紧凑面板高度 = 2*pad + row_h + (n-1)*pitch */
    Cap = (int)((ListH - 2 * (UINT32)L.list_pad + (UINT32)L.row_gap) /
                (UINT32)L.pitch);
  }
  if (Cap < 1) {
    Cap = 1;
  }
  /* 下拉菜单最多同时展开 4 行，避免看起来像整页列表 */
  if (Cap > 4) {
    Cap = 4;
  }
  if (Cap > UI_MAX_ROWS) {
    Cap = UI_MAX_ROWS;
  }
  return (UINT32)Cap;
}

STATIC VOID
UiDdDrawChevron (
  IN INT32   X,
  IN INT32   Y,
  IN UINT32  Color
  )
{
  INT32  W = 14;
  INT32  H = 8;
  INT32  I;

  for (I = 0; I < H; I++) {
    INT32 Span = W - (W - 3) * I / (H - 1);
    if (Span < 1) {
      Span = 1;
    }
    ArmdeckUiFillRect (X + (W - Span) / 2, Y + I, Span, 1, Color);
  }
}

STATIC VOID
UiDdDrawSelectorValue (
  IN CONST CHAR8  *SelectedText
  )
{
  UINT32 Fill = mDd.Expanded ? ARMDECK_UI_ELEV : ARMDECK_UI_CARD;
  UINT32 Thick = mDd.Expanded ? 2 : 1;
  CHAR8  Clipped[UI_TEXT_LEN];

  if ((mDd.ValW == 0) || (mDd.SelH <= 2 * Thick)) {
    return;
  }
  ArmdeckUiFillRect ((INT32)mDd.ValX, (INT32)(mDd.SelY + Thick),
                     (INT32)mDd.ValW, (INT32)(mDd.SelH - 2 * Thick), Fill);
  if ((SelectedText == NULL) || (SelectedText[0] == '\0')) {
    return;
  }
  ArmdeckUiClip (SelectedText, ARMDECK_UI_PX_LIST, mDd.ValW, Clipped,
                 sizeof (Clipped));
  if (Clipped[0] != '\0') {
    ArmdeckUiText ((INT32)mDd.ValX, (INT32)mDd.ValY, ARMDECK_UI_PX_LIST,
                   ARMDECK_UI_TEXT, Clipped);
  }
}

STATIC VOID
UiDdDrawSelector (
  IN CONST CHAR8  *Label,
  IN CONST CHAR8  *SelectedText
  )
{
  CONST CHAR8 *Lbl = ((Label != NULL) && (Label[0] != '\0')) ? Label
                                                              : "启动选项";
  UINT32       LblW;
  UINT32       ArrowW = 14;
  UINT32       ArrowH = 8;
  UINT32       TextX;
  UINT32       TextY;
  UINT32       ArrowX;
  UINT32       ArrowY;
  UINT32       LabelY;

  UiDrawRowCard ((INT32)mDd.ColX, (INT32)mDd.SelY, (INT32)mDd.ColW,
                 (INT32)mDd.SelH, (INT32)mDd.Radius, mDd.Expanded);

  LblW    = ArmdeckUiTextWidth (ARMDECK_UI_PX_BODY, Lbl);
  TextX   = mDd.ColX + mDd.ListPad + mDd.ListPad;
  LabelY  = mDd.SelY + (mDd.SelH > ARMDECK_UI_PX_BODY
                            ? (mDd.SelH - ARMDECK_UI_PX_BODY) / 2
                            : 0);
  ArmdeckUiText ((INT32)TextX, (INT32)LabelY, ARMDECK_UI_PX_BODY,
                 ARMDECK_UI_MUTED, Lbl);

  ArrowX = TextX + LblW + 12;
  ArrowY = mDd.SelY + (mDd.SelH > ArrowH ? (mDd.SelH - ArrowH) / 2 : 0);
  UiDdDrawChevron ((INT32)ArrowX, (INT32)ArrowY,
                   mDd.Expanded ? ARMDECK_UI_FOCUS : ARMDECK_UI_MUTED);

  mDd.ValX = ArrowX + ArrowW + 12;
  if (mDd.ValX >= mDd.ColX + mDd.ColW - mDd.ListPad) {
    mDd.ValW = 0;
  } else {
    mDd.ValW = mDd.ColX + mDd.ColW - mDd.ListPad - mDd.ValX;
  }
  mDd.ValY = mDd.SelY + (mDd.SelH > ARMDECK_UI_PX_LIST
                              ? (mDd.SelH - ARMDECK_UI_PX_LIST) / 2
                              : 0);
  UiDdDrawSelectorValue (SelectedText);
  (void)TextY;
}

STATIC VOID
UiDdSetPageList (
  IN CONST ARMDECK_UI_DROPDOWN  *Cfg
  )
{
  UINT32 i;

  mPage.ListX  = mDd.ColX;
  mPage.ListY  = mDd.ListY;
  mPage.ListW  = mDd.ColW;
  mPage.ListH  = mDd.ListH;
  mPage.RowTop = mDd.ListY + mDd.ListPad;
  mPage.Pitch  = mDd.Pitch;
  mPage.RowH   = mDd.RowH;
  mPage.Top    = 0;
  mPage.Visible = Cfg->Visible;
  mRowCount    = Cfg->Visible;
  mRowSel      = (Cfg->Selection < Cfg->Visible) ? Cfg->Selection : 0;

  mLayout.list_x  = (int)mDd.ColX;
  mLayout.list_y  = (int)mDd.ListY;
  mLayout.list_w  = (int)mDd.ColW;
  mLayout.list_h  = (int)mDd.ListH;
  mLayout.row_top = (int)(mDd.ListY + mDd.ListPad);
  mLayout.pitch   = (int)mDd.Pitch;
  mLayout.row_h   = (int)mDd.RowH;

  ZeroMem (mRowLabel, sizeof (mRowLabel));
  ZeroMem (mRowAccent, sizeof (mRowAccent));
  ZeroMem (mRowOn, sizeof (mRowOn));
  for (i = 0; i < Cfg->Visible && i < UI_MAX_ROWS; i++) {
    ArmdeckUiSetRow (i,
                     ((Cfg->Labels != NULL) && (Cfg->Labels[i] != NULL))
                         ? Cfg->Labels[i]
                         : "",
                     (Cfg->Accents != NULL) ? Cfg->Accents[i]
                                            : ARMDECK_UI_CYAN);
    mRowOn[i] = FALSE;
  }
}

STATIC VOID
UiDdDrawList (
  IN CONST ARMDECK_UI_DROPDOWN  *Cfg,
  IN BOOLEAN                     DrawCard
  )
{
  UINT32 i;

  if ((mDd.ListH == 0) || (Cfg->Visible == 0)) {
    return;
  }
  if (DrawCard) {
    ArmdeckUiCard ((INT32)mDd.ColX, (INT32)mDd.ListY, (INT32)mDd.ColW,
                   (INT32)mDd.ListH);
  }
  UiDdSetPageList (Cfg);
  for (i = 0; i < Cfg->Visible; i++) {
    UiDrawListRow (i, i == Cfg->Selection);
  }
  ArmdeckUiScrollBarFor (0, Cfg->Visible, Cfg->Total, Cfg->WindowTop);
}

STATIC VOID
UiDdDrawDesc (
  IN CONST ARMDECK_UI_DROPDOWN  *Cfg
  )
{
  INT32 X;
  INT32 Y;
  INT32 W;
  INT32 H;
  INT32 Pad;

  if ((mDd.ListH == 0) || (Cfg->SelectedDesc == NULL) ||
      (Cfg->SelectedDesc[0] == '\0')) {
    return;
  }
  ArmdeckUiCard ((INT32)mDd.ColX, (INT32)mDd.ListY, (INT32)mDd.ColW,
                 (INT32)mDd.ListH);
  Pad = (INT32)mDd.ListPad;
  X   = (INT32)mDd.ColX + Pad;
  Y   = (INT32)mDd.ListY + Pad;
  W   = (INT32)mDd.ColW - 2 * Pad;
  H   = mDd.ListH > (UINT32)(2 * Pad + UI_FONT_H) ? (INT32)mDd.ListH - 2 * Pad : 0;
  if ((W < 48) || (H <= 0)) {
    return;
  }
  ArmdeckUiText (X, Y, ARMDECK_UI_PX_BODY, ARMDECK_UI_CYAN,
                 ArmdeckMenuLangIsEnglish () ? "Info" : "说明");
  ArmdeckUiFillRect (X, Y + (INT32)UI_FONT_H + 4, W, 1, ARMDECK_UI_EDGE);
  UiDrawWrappedText (X, Y + (INT32)UI_FONT_H + (INT32)mPage.LinePitch + 4,
                     ARMDECK_UI_PX_BODY, ARMDECK_UI_TEXT, (UINT32)W,
                     (INT32)mDd.ListY + (INT32)mDd.ListH - Pad,
                     Cfg->SelectedDesc);
}

VOID
ArmdeckUiDropdownShow (
  IN OPTION_MENU_INFO         *OptionMenuInfo,
  IN CONST ARMDECK_UI_DROPDOWN *Cfg
  )
{
  UINT32 W = 0;
  UINT32 H = 0;
  UINT32 Bottom;
  UINT32 Gap;

  (VOID)OptionMenuInfo;
  if ((Cfg == NULL) || (Cfg->Title == NULL)) {
    return;
  }
  UiGetScreen (&W, &H);
  if ((W == 0) || (H == 0)) {
    return;
  }

  UiPageBeginEx (Cfg->Title, ARMDECK_UI_PX_TITLE, Cfg->Subtitle, NULL,
                 Cfg->Footer, Cfg->FooterRight, 0, 0, FALSE, 0);
  if (!mPage.Valid) {
    return;
  }

  ZeroMem (&mDd, sizeof (mDd));
  UiDdComputeCol (W, mPage.Margin, &mDd.ColX, &mDd.ColW);
  mDd.SelY     = mPage.HdrH + mPage.ContentGap;
  mDd.SelH     = UiDdSelectorHeight ((UINT32)mLayout.row_h);
  mDd.ListPad  = (UINT32)mLayout.list_pad;
  mDd.RowH     = (UINT32)mLayout.row_h;
  mDd.Pitch    = (UINT32)mLayout.pitch;
  mDd.Radius   = (UINT32)mLayout.radius;
  mDd.RowRadius = (UINT32)mLayout.row_radius;
  Gap          = (UINT32)mLayout.row_gap;
  if (Gap < 8) {
    Gap = 8;
  }
  mDd.ListY    = mDd.SelY + mDd.SelH + Gap;
  Bottom       = (H > mPage.FtrH + mPage.BottomGap)
                     ? (H - mPage.FtrH - mPage.BottomGap)
                     : mDd.ListY;
  if (Cfg->Expanded) {
    /* 列表只包住当前可见行，不占满剩余屏幕高度。 */
    UINT32 TightH = mDd.ListPad * 2 + mDd.RowH;
    if (Cfg->Visible > 1) {
      TightH += (Cfg->Visible - 1) * mDd.Pitch;
    }
    mDd.ListH = (Bottom > mDd.ListY) ? (Bottom - mDd.ListY) : 0;
    if (mDd.ListH > TightH) {
      mDd.ListH = TightH;
    }
  } else {
    UINT32 DescH = mDd.ListPad * 2 + UI_FONT_H + 8 +
                   3 * (UINT32)mPage.LinePitch;
    UINT32 Avail = (Bottom > mDd.ListY) ? (Bottom - mDd.ListY) : 0;
    mDd.ListH = (Avail > DescH) ? DescH : Avail;
  }
  mDd.Expanded = Cfg->Expanded;
  mDd.Shown    = Cfg->Visible;
  mDd.Total    = Cfg->Total;
  mDd.Top      = Cfg->WindowTop;
  mDd.Sel      = Cfg->Selection;
  mDd.Valid    = TRUE;

  UiDdDrawSelector (Cfg->SelectorLabel, Cfg->SelectedText);
  if (mDd.Expanded) {
    UiDdDrawList (Cfg, TRUE);
  } else {
    UiDdDrawDesc (Cfg);
  }
  mPage.Active = TRUE;
  mSelected    = Cfg->Selection;
}

VOID
ArmdeckUiDropdownHighlight (
  IN UINT32       OldSel,
  IN UINT32       NewSel,
  IN CONST CHAR8  *SelectedText
  )
{
  if (!mDd.Valid || !mDd.Expanded) {
    return;
  }
  UiDdDrawSelectorValue (SelectedText);
  if ((OldSel < mDd.Shown) && (OldSel < UI_MAX_ROWS)) {
    UiDrawListRow (OldSel, FALSE);
  }
  if ((NewSel < mDd.Shown) && (NewSel < UI_MAX_ROWS)) {
    UiDrawListRow (NewSel, TRUE);
  }
  ArmdeckUiScrollBarFor (0, mDd.Shown, mDd.Total, mDd.Top);
  mDd.Sel   = NewSel;
  mSelected = NewSel;
}

VOID
ArmdeckUiDropdownRedrawList (
  IN CONST ARMDECK_UI_DROPDOWN  *Cfg
  )
{
  if ((Cfg == NULL) || !mDd.Valid || !mDd.Expanded) {
    return;
  }
  mDd.Top   = Cfg->WindowTop;
  mDd.Sel   = Cfg->Selection;
  mDd.Shown = Cfg->Visible;
  mDd.Total = Cfg->Total;
  UiDdDrawSelectorValue (Cfg->SelectedText);
  UiDdDrawList (Cfg, TRUE);
  mSelected = Cfg->Selection;
}

/* ---- 主菜单行内下拉浮层 ------------------------------------------------- */

STATIC VOID
UiPopDrawRow (
  IN UINT32  Slot,
  IN BOOLEAN Selected
  )
{
  UINT32       Idx;
  CHAR8        Clipped[UI_TEXT_LEN];
  INT32        X;
  INT32        Y;
  INT32        W;
  INT32        Row;

  if (!mPop.Valid) {
    return;
  }
  Idx = mPop.First + Slot;
  if (Idx >= mPop.Count) {
    return;
  }
  X   = mPop.X + mPop.Pad;
  Y   = mPop.Y + mPop.Pad + (INT32)Slot * mPop.Pitch;
  W   = mPop.W - 2 * mPop.Pad;
  Row = mPop.ItemH;

  ArmdeckUiFillRect (mPop.X + 2, Y, mPop.W - 4, Row, ARMDECK_UI_PANEL);
  if (Selected) {
    ArmdeckUiRoundRect (X, Y, W, Row, 8, ARMDECK_UI_ELEV);
    UiRoundRectOutline (X, Y, W, Row, 8, 1, ARMDECK_UI_FOCUS);
  }
  ArmdeckUiClip ((mPop.Labels[Idx] != NULL) ? mPop.Labels[Idx] : "",
                 ARMDECK_UI_PX_LIST, (UINT32)(W - 24), Clipped,
                 sizeof (Clipped));
  ArmdeckUiText (X + 12, Y + (Row - (INT32)ARMDECK_UI_PX_LIST) / 2,
                 ARMDECK_UI_PX_LIST, ARMDECK_UI_TEXT, Clipped);
}

STATIC VOID
UiPopDrawPanel (
  VOID
  )
{
  UINT32 I;

  if (!mPop.Valid) {
    return;
  }
  ArmdeckUiRoundRect (mPop.X - 1, mPop.Y - 1, mPop.W + 2, mPop.H + 2, 11,
                      ARMDECK_UI_EDGE);
  ArmdeckUiRoundRect (mPop.X, mPop.Y, mPop.W, mPop.H, 10, ARMDECK_UI_PANEL);
  for (I = 0; I < mPop.Visible; I++) {
    UiPopDrawRow (I, (mPop.First + I) == mPop.Sel);
  }
}

STATIC VOID
UiPopComputeAndDraw (
  IN CONST CHAR8 *const *Labels,
  IN UINT32             Count,
  IN UINT32             Sel
  )
{
  INT32 ItemH;
  INT32 Pad;
  INT32 Pitch;
  INT32 W;
  INT32 H;
  INT32 X;
  INT32 Y;
  UINT32 i;

  ItemH = mDdCtrlH;
  if (ItemH < 56) {
    ItemH = 56;
  }
  if (ItemH > 76) {
    ItemH = 76;
  }
  Pad   = 6;
  Pitch = ItemH + 2;
  W     = mDdCtrlW;
  if (W < 220) {
    W = 220;
  }
  if (W > mDdListW - 16) {
    W = mDdListW - 16;
  }
  if (W < 80) {
    W = 80;
  }
  X = mDdCtrlX;
  if (X + W > mDdListX + mDdListW - 4) {
    X = mDdListX + mDdListW - 4 - W;
  }
  if (X < mDdListX + 4) {
    X = mDdListX + 4;
  }

  mPop.Pad   = Pad;
  mPop.ItemH = ItemH;
  mPop.Pitch = Pitch;
  mPop.X     = X;
  mPop.Y     = mDdListY + 4;
  mPop.W     = W;
  mPop.Count = Count;
  mPop.Sel   = Sel;
  mPop.Visible = (Count < 4) ? Count : 4;
  mPop.H = Pad * 2 + (INT32)(mPop.Visible - 1) * Pitch + ItemH;

  Y = mDdCtrlY + mDdCtrlH + 4;
  if (Y + mPop.H > mDdListY + mDdListH - 4) {
    Y = mDdCtrlY - 4 - mPop.H;
  }
  if (Y < mDdListY + 4) {
    Y = mDdListY + 4;
  }
  mPop.Y = Y;
  for (i = 0; i < Count; i++) {
    mPop.Labels[i] = Labels[i];
  }
  mPop.First = (UINT32)UiWindowClamp (0, (int)mPop.Visible, (int)Count,
                                      (int)Sel);
  mPop.Valid = TRUE;
  UiPopDrawPanel ();
}

VOID
ArmdeckUiMenuInlinePopupShow (
  IN CONST CHAR8 *const *Labels,
  IN UINT32             Count,
  IN UINT32             Sel,
  IN BOOLEAN            RedrawAll
  )
{
  UINT32 OldSel;
  UINT32 NewFirst;

  if ((Labels == NULL) || (Count == 0) || (mDdCtrlW <= 0) ||
      (mDdListW <= 0)) {
    return;
  }
  if (Count > UI_MAX_ROWS) {
    Count = UI_MAX_ROWS;
  }
  if (Sel >= Count) {
    Sel = 0;
  }

  /* 首次打开、扫描占位 -> 结果列表、控件/数量变化：重新计算整个浮层几何。 */
  if (RedrawAll || !mPop.Valid || (mPop.Count != Count)) {
    UiPopComputeAndDraw (Labels, Count, Sel);
    return;
  }

  OldSel   = mPop.Sel;
  NewFirst = (UINT32)UiWindowClamp (0, (int)mPop.Visible, (int)Count,
                                    (int)Sel);
  if (NewFirst != mPop.First) {
    UINT32 i;

    mPop.Sel   = Sel;
    mPop.First = NewFirst;
    mPop.Count = Count;
    for (i = 0; i < Count; i++) {
      mPop.Labels[i] = Labels[i];
    }
    UiPopDrawPanel ();
    return;
  }
  if (Sel == OldSel) {
    return;
  }
  mPop.Sel = Sel;
  if ((OldSel >= mPop.First) && (OldSel < mPop.First + mPop.Visible)) {
    UiPopDrawRow (OldSel - mPop.First, FALSE);
  }
  if ((Sel >= mPop.First) && (Sel < mPop.First + mPop.Visible)) {
    UiPopDrawRow (Sel - mPop.First, TRUE);
  }
}

VOID
ArmdeckUiMenuInlinePopupClose (
  IN CONST CHAR8  *NewValue
  )
{
  if (!mPop.Valid) {
    return;
  }
  mPop.Valid = FALSE;
  if (NewValue != NULL) {
    AsciiStrnCpyS (mDdValue, sizeof (mDdValue), NewValue,
                   sizeof (mDdValue) - 1);
  }
  /* 浮层只覆盖列表卡片内部：重画整张列表卡（底色 + 行 + 滚动条）即可，
   * 不整页重绘，避免闪烁，也不会留下黑块。 */
  if (mPage.Valid && mPage.Active && (mPage.Visible != 0)) {
    UINT32 Sel = (mSelected != 0xFFFFFFFFu) ? mSelected : 0;
    UINT32 End = UiListDrawEnd ();
    UINT32 Index;

    ArmdeckUiFillRect ((INT32)mPage.ListX + 2, (INT32)mPage.ListY + 2,
                       (INT32)mPage.ListW - 4, (INT32)mPage.ListH - 4,
                       ARMDECK_UI_PANEL);
    if (End > mRowCount) {
      End = mRowCount;
    }
    for (Index = mPage.Top; Index < End; Index++) {
      UiDrawListRow (Index, Index == Sel);
    }
    UiDrawScrollBar ();
  }
}

BOOLEAN
ArmdeckUiIsReady (VOID)
{
  return mPage.Valid;
}

BOOLEAN
ArmdeckUiIsActive (VOID)
{
  return mPage.Valid && mPage.Active;
}

VOID
ArmdeckUiActivate (VOID)
{
  if (mPage.Valid && (mRowCount != 0) && (mSelected != 0xFFFFFFFFu)) {
    mPage.Active = TRUE;
    UiDrawScrollBar ();
  }
}

VOID
ArmdeckUiReset (VOID)
{
  mPage.Valid   = FALSE;
  mPage.Active  = FALSE;
  mPage.Radio   = FALSE;
  mPage.Pitch   = 0;
  mPage.RowH    = 0;
  mPage.RowTop  = 0;
  mPage.Top     = 0;
  mPage.Visible = 0;
  mRowCount     = 0;
  mSelected     = 0xFFFFFFFFu;
  ZeroMem (&mLayout, sizeof (mLayout));
  ZeroMem (&mUiPage, sizeof (mUiPage));
  ZeroMem (&mUiRows, sizeof (mUiRows));
  ZeroMem (mUiRowData, sizeof (mUiRowData));
  ZeroMem (mUiRowToMenu, sizeof (mUiRowToMenu));
#if ARMDECK_DESC_BISECT
  mRowSel       = 0;
  mDescValid    = FALSE;
  mDescHeading[0] = '\0';
  mDescFooter[0]  = '\0';
#endif
}
