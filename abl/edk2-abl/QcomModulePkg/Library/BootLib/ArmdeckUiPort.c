/** @file ArmdeckUiPort.c

  ui_port.h 的 ABL/GOP 实现：6 个函数全部是薄转发，不改变任何渲染行为。

  坐标约定与核心一致：已旋转后的逻辑像素；颜色 0xAARRGGBB（Alpha 忽略）。
  所有裁剪仍由被调用的 ArmdeckUi* 负责（它们本来就自己夹到屏幕内）。

  注意：UiPortDrawText 的字号 30/36/42 不需要在这里查表 ——
  ArmdeckUiText() -> ArmdeckUiDrawTextSized() 已经按字格高度选
  armdeck2x / armdecklistx / armdecktitle，与 ArmdeckUiRender.c 的 UiAdvance()
  使用同一套步进，端口只做透传。
**/

#include <Uefi.h>

#include <Library/ArmdeckUiPort.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/DrawUI.h>

/**
  取当前逻辑分辨率（GopRotate 之后的宽高）。失败时写 0,0。
**/
VOID
UiPortGetScreen (
  INT32  *W,
  INT32  *H
  )
{
  UINT32 Width  = 0;
  UINT32 Height = 0;

  if ((W == NULL) || (H == NULL)) {
    return;
  }

  ArmdeckGetDisplayResolution (&Width, &Height);
  *W = (INT32)Width;
  *H = (INT32)Height;
}

/**
  填充矩形；ArmdeckUiFillRect 自己负责 w/h <= 0 与屏幕裁剪。
**/
VOID
UiPortFillRect (
  INT32   X,
  INT32   Y,
  INT32   Width,
  INT32   Height,
  UINT32  Argb
  )
{
  ArmdeckUiFillRect (X, Y, Width, Height, Argb);
}

/**
  UTF-8 文本宽度；与 UiPortDrawText 共用同一套字库步进。
**/
UINT32
UiPortTextWidth (
  CONST CHAR8  *Str,
  INT32         Px
  )
{
  return ArmdeckUiTextWidth ((UINT32)Px, Str);
}

/**
  在 (X, YTop) 画一行 UTF-8；YTop 是字格上边，不是基线。
**/
VOID
UiPortDrawText (
  INT32         X,
  INT32         YTop,
  INT32         Px,
  UINT32        Argb,
  CONST CHAR8  *Str
  )
{
  ArmdeckUiText (X, YTop, (UINT32)Px, Argb, Str);
}

/**
  整帧提交。GOP Blt 是即时写显存，这里空实现。
**/
VOID
UiPortFlush (
  VOID
  )
{
}

/**
  可选接口：核心当前不调用。保留空符号，避免以后接入离屏缓冲时链接失败。
**/
VOID
UiPortBlit (
  INT32          X,
  INT32          Y,
  INT32          Width,
  INT32          Height,
  CONST UINT32  *Pixels,
  INT32          Stride
  )
{
  (VOID)X;
  (VOID)Y;
  (VOID)Width;
  (VOID)Height;
  (VOID)Pixels;
  (VOID)Stride;
}
