/* Copyright (c) 2016-2019, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *   * Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *   * Redistributions in binary form must reproduce the above
 *     copyright notice, this list of conditions and the following
 *     disclaimer in the documentation and/or other materials provided
 *     with the distribution.
 *   * Neither the name of The Linux Foundation, Inc. nor the names of its
 *     contributors may be used to endorse or promote products derived
 *     from this software without specific prior written permission.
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

/**
  The Pocket Ace panel is physically portrait (1080x1920) but the bootloader
  menu is laid out for landscape.  The stock ABL solves this with a separate
  "GopRotate" DXE driver that patches the GOP Blt entry point; this file does
  the same from inside BootLib so that no extra FV module (and therefore no
  FD size change) is needed.

  Two things have to change together:
    1. GOP->Blt is replaced by a wrapper that maps landscape coordinates onto
       the physical portrait frame buffer.
    2. Mode->Info->HorizontalResolution / VerticalResolution are swapped so
       that DrawUI.c takes the HORIZONTAL_MODE code path.
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/ArmdeckLog.h>
#include <Protocol/GraphicsOutput.h>

/* 1 = rotate clockwise, 0 = rotate counter-clockwise. */
#define GOPROT_CLOCKWISE  0

/* Rotation hook: 1 enables it (menu comes up in landscape, which is how the
 * menu is laid out). It was set to 0 during panel bring-up; the landscape
 * layout was verified on hardware afterwards, so it stays on. Set to 0 only
 * to debug in the panel's native portrait orientation. */
#define GOPROT_BUILD_ENABLE  1

#define ARMDECK_GOPROT_VAR  L"ArmdeckGopRotCw"

/* 运行期旋转角度：0/90/180/270（对物理竖屏的整体旋转；90 = 顺时针）。
 * 默认 90/270 把原生竖屏转成横屏给菜单用。 */
STATIC UINT32   mGopRotDeg = GOPROT_CLOCKWISE ? 90 : 270;
STATIC BOOLEAN  mPanelRotApplied = FALSE;

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT  mOrigBlt;
STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL     *mGop;
STATIC UINT32                            mPhysWidth;
STATIC UINT32                            mPhysHeight;
STATIC BOOLEAN                           mEnabled;

/* 把当前角度写进 NV（下次开机沿用）。 */
STATIC VOID
GopRotatePersist (
  VOID
  )
{
  UINT32 V = mGopRotDeg;

  (VOID)gRT->SetVariable (ARMDECK_GOPROT_VAR, &gQcomTokenSpaceGuid,
                          EFI_VARIABLE_NON_VOLATILE |
                              EFI_VARIABLE_BOOTSERVICE_ACCESS |
                              EFI_VARIABLE_RUNTIME_ACCESS,
                          sizeof (V), &V);
}

VOID
GopRotateSetClockwise (
  IN BOOLEAN Clockwise
  )
{
  mGopRotDeg = Clockwise ? 90 : 270;
}

BOOLEAN
GopRotateGetClockwise (
  VOID
  )
{
  return (mGopRotDeg == 90);
}

/* 在当前角度上步进 Delta（通常 ±90），归一化到 0/90/180/270 后持久化。
 * 归一化（mod 360）保证不会累积出 360/450 这种值。 */
VOID
GopRotateStepDeg (
  IN INT32 Delta
  )
{
  INT32 D = (INT32)mGopRotDeg + Delta;

  while (D < 0) {
    D += 360;
  }
  D %= 360;
  mGopRotDeg = (UINT32)D;
  GopRotatePersist ();

  /* 同步对外报告的（logical）分辨率：90/270 交换宽高；0/180 不交换。 */
  if (mEnabled && (mGop != NULL) && (mGop->Mode != NULL) &&
      (mGop->Mode->Info != NULL)) {
    if ((mGopRotDeg == 90) || (mGopRotDeg == 270)) {
      mGop->Mode->Info->HorizontalResolution = mPhysHeight;
      mGop->Mode->Info->VerticalResolution   = mPhysWidth;
    } else {
      mGop->Mode->Info->HorizontalResolution = mPhysWidth;
      mGop->Mode->Info->VerticalResolution   = mPhysHeight;
    }
  }
  ArmdeckLog ("[ABL] goprotate: step %d -> %u\n", Delta, mGopRotDeg);
}

VOID
GopRotateToggle (
  VOID
  )
{
  GopRotateStepDeg (90);
}

/* 从 DisplayPanelConfiguration 变量里的面板名自动判定朝向。命中用其值；命中不到
 * → 顺时针；变量读不到 → 保持默认（逆时针）。查一次即可。
 *
 * b489: 表里的角度规律 = 360 - 内核 DTS 里该面板的 rotation。
 * b490: 按 ROCKNIX 仓库里所有 DTS（projects/ROCKNIX/devices/<SoC>/linux/dts）
 *   扫出来的面板/rotation 对照，补齐缺的 token：
 *     pw     anbernic,rg28xx-panel        DT 270 ->  90
 *     pw     elida,kd50t048a              DT 270 ->  90
 *     pw     sharp,ls054b3sx01            DT 270 ->  90
 *     pw     retroidpocket,duolite-hx83112a DT 270 ->  90
 *     pw     ch13726a,thor                DT  90 -> 270
 *     pw     focaltech,ft7131m            DT  90 -> 270
 *     pw     retroid,pocket-classic-panel DT  90 -> 270
 *   有两类故意不补：
 *     - rocknix,generic-dsi：同一个占位名被 RK3326/RK3576 用在 90 和 270 两个
 *       方向上，无法判定（表里没有这个 token，落到"未知 -> 顺时针"）；
 *     - ayaneo,ar16-4inch-panel：DT 180（Pocket S Mini），本表只有 90/270 两档。
 *   注意 ayaneo,ar14-144hz / pocket-ace 的 DT 是 90 但表里给 90（不符合本条
 *   规律）—— 那两台是实测可用的旧条目，保持原值不动。 */
STATIC VOID
ArmdeckPanelRotationApply (
  VOID
  )
{
  STATIC CONST struct {
    CONST CHAR8 *Tok;
    BOOLEAN      Cw;
  } Tbl[] = {
    /* 实测左旋机 → 顺时针 90° */
    { "icna3512", TRUE }, { "rp5", TRUE }, { "rpflip", TRUE }, { "rp6", TRUE },
    { "pocket-max", TRUE }, { "pocket-dmg", TRUE }, { "pocket-ds", TRUE },
    { "ar14", TRUE }, { "pocket-fit", TRUE }, { "fit", TRUE },
    { "pocket-ace", TRUE }, { "ace", TRUE },
    /* b489: Odin 3 Portal（vtdr6130,o3p；面板相对 Odin 3 倒装 180°） */
    { "vtdr6130", TRUE },
    /* b490: 按 ROCKNIX DTS 补齐（DT 270 -> 90） */
    { "rg28xx", TRUE }, { "kd50t048a", TRUE }, { "ls054b3sx01", TRUE },
    { "hx83112a", TRUE },
    /* 实测右旋机 → 逆时针 90° */
    { "icna3520", FALSE }, { "td4328", FALSE }, { "xm91080g", FALSE },
    { "rpmini", FALSE },
    { "wt0630", FALSE }, { "wt0600", FALSE },
    { "rpnova", FALSE }, { "nova", FALSE },
    /* b490: 按 ROCKNIX DTS 补齐（DT 90 -> 270） */
    { "ch13726a", FALSE }, { "ft7131m", FALSE }, { "pocket-classic", FALSE },
  };
  CHAR8  Buf[256];
  UINTN  Sz;
  UINT32 i;

  ZeroMem (Buf, sizeof (Buf));
  Sz = sizeof (Buf) - 1;
  if (EFI_ERROR (gRT->GetVariable (L"DisplayPanelConfiguration",
                                   &gQcomTokenSpaceGuid, NULL, &Sz, Buf)) ||
      (Buf[0] == '\0')) {
    ArmdeckLog ("[ABL] goprotate: no panel var, keep default\n");
    return;
  }
  Buf[sizeof (Buf) - 1] = '\0';

  for (i = 0; i < ARRAY_SIZE (Tbl); i++) {
    if (AsciiStrStr (Buf, Tbl[i].Tok) != NULL) {
      mGopRotDeg = Tbl[i].Cw ? 90 : 270;
      ArmdeckLog ("[ABL] goprotate: panel '%a' -> %a\n", Tbl[i].Tok,
                  Tbl[i].Cw ? "CW" : "CCW");
      return;
    }
  }
  mGopRotDeg = 90;
  ArmdeckLog ("[ABL] goprotate: unknown -> CW\n");
}

STATIC EFI_STATUS EFIAPI GopRotateBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL      *BltBuffer,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION   BltOperation,
  IN UINTN                               SourceX,
  IN UINTN                               SourceY,
  IN UINTN                               DestinationX,
  IN UINTN                               DestinationY,
  IN UINTN                               Width,
  IN UINTN                               Height,
  IN UINTN                               Delta
  );

/**
  Map a rectangle expressed in rotated (landscape) coordinates to the bounding
  rectangle in the physical (portrait) frame buffer.
**/
STATIC
VOID
GopRotateRect (
  IN  UINTN  X,
  IN  UINTN  Y,
  IN  UINTN  Width,
  IN  UINTN  Height,
  OUT UINTN *PhysX,
  OUT UINTN *PhysY,
  OUT UINTN *PhysWidth,
  OUT UINTN *PhysHeight
  )
{
  switch (mGopRotDeg) {
  case 90:
    *PhysX = mPhysWidth - Y - Height;
    *PhysY = X;
    *PhysWidth = Height; *PhysHeight = Width;
    break;
  case 180:
    *PhysX = mPhysWidth - X - Width;
    *PhysY = mPhysHeight - Y - Height;
    *PhysWidth = Width; *PhysHeight = Height;
    break;
  case 270:
    *PhysX = Y;
    *PhysY = mPhysHeight - X - Width;
    *PhysWidth = Height; *PhysHeight = Width;
    break;
  default:
    *PhysX = X;
    *PhysY = Y;
    *PhysWidth = Width; *PhysHeight = Height;
    break;
  }
}

/**
  Offset, inside the physical rectangle, of the pixel matching logical
  offset (I, J).
**/
STATIC
VOID
GopRotateOffset (
  IN  UINTN  I,
  IN  UINTN  J,
  IN  UINTN  Width,
  IN  UINTN  Height,
  OUT UINTN *Ox,
  OUT UINTN *Oy
  )
{
  switch (mGopRotDeg) {
  case 90:  *Ox = Height - 1 - J; *Oy = I;           break;
  case 180: *Ox = Width - 1 - I;  *Oy = Height - 1 - J; break;
  case 270: *Ox = J;              *Oy = Width - 1 - I;  break;
  default:  *Ox = I;              *Oy = J;           break;
  }
}

STATIC
EFI_STATUS
EFIAPI
GopRotateBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL      *BltBuffer,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION   BltOperation,
  IN UINTN                               SourceX,
  IN UINTN                               SourceY,
  IN UINTN                               DestinationX,
  IN UINTN                               DestinationY,
  IN UINTN                               Width,
  IN UINTN                               Height,
  IN UINTN                               Delta
  )
{
  CONST UINTN  PixelSize = sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
  UINTN        PhysX, PhysY, PhysWidth, PhysHeight;
  UINTN        StrDelta, TmpDelta;
  UINT32      *Tmp;
  UINTN        I, J, Ox, Oy;
  EFI_STATUS   Status;

  if (!mEnabled || (Width == 0) || (Height == 0)) {
    return mOrigBlt (This, BltBuffer, BltOperation, SourceX, SourceY,
                     DestinationX, DestinationY, Width, Height, Delta);
  }

  switch (BltOperation) {
  case EfiBltVideoFill:
    GopRotateRect (DestinationX, DestinationY, Width, Height,
                   &PhysX, &PhysY, &PhysWidth, &PhysHeight);
    return mOrigBlt (This, BltBuffer, EfiBltVideoFill, SourceX, SourceY,
                     PhysX, PhysY, PhysWidth, PhysHeight, Delta);

  case EfiBltVideoToVideo:
    /*
     * DrawUI only copies the whole screen onto itself here, which is a no-op.
     * Pass it through so that a vendor Blt treating BltBuffer as the source
     * keeps its original behaviour.
     */
    return mOrigBlt (This, BltBuffer, BltOperation, SourceX, SourceY,
                     DestinationX, DestinationY, Width, Height, Delta);

  case EfiBltBufferToVideo:
    GopRotateRect (DestinationX, DestinationY, Width, Height,
                   &PhysX, &PhysY, &PhysWidth, &PhysHeight);
    Tmp = AllocatePool (PhysWidth * PhysHeight * PixelSize);
    if (Tmp == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    StrDelta = Delta ? Delta : (Width * PixelSize);
    TmpDelta = PhysWidth * PixelSize;
    for (J = 0; J < Height; J++) {
      for (I = 0; I < Width; I++) {
        GopRotateOffset (I, J, Width, Height, &Ox, &Oy);
        Tmp[Oy * PhysWidth + Ox] =
            *(UINT32 *)((UINT8 *)BltBuffer + (SourceY + J) * StrDelta +
                        (SourceX + I) * PixelSize);
      }
    }
    Status = mOrigBlt (This, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Tmp,
                       EfiBltBufferToVideo, 0, 0, PhysX, PhysY, PhysWidth,
                       PhysHeight, TmpDelta);
    FreePool (Tmp);
    return Status;

  case EfiBltVideoToBltBuffer:
    GopRotateRect (SourceX, SourceY, Width, Height,
                   &PhysX, &PhysY, &PhysWidth, &PhysHeight);
    Tmp = AllocatePool (PhysWidth * PhysHeight * PixelSize);
    if (Tmp == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    TmpDelta = PhysWidth * PixelSize;
    Status = mOrigBlt (This, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Tmp,
                       EfiBltVideoToBltBuffer, PhysX, PhysY, 0, 0, PhysWidth,
                       PhysHeight, TmpDelta);
    if (EFI_ERROR (Status)) {
      FreePool (Tmp);
      return Status;
    }
    StrDelta = Delta ? Delta : (Width * PixelSize);
    for (J = 0; J < Height; J++) {
      for (I = 0; I < Width; I++) {
        GopRotateOffset (I, J, Width, Height, &Ox, &Oy);
        *(UINT32 *)((UINT8 *)BltBuffer + (DestinationY + J) * StrDelta +
                    (DestinationX + I) * PixelSize) = Tmp[Oy * PhysWidth + Ox];
      }
    }
    FreePool (Tmp);
    return EFI_SUCCESS;

  default:
    return mOrigBlt (This, BltBuffer, BltOperation, SourceX, SourceY,
                     DestinationX, DestinationY, Width, Height, Delta);
  }
}

/**
  Install the rotating Blt wrapper on Gop and swap the reported resolution.
  Idempotent: only the first call has an effect.

  @param[in] Gop  Graphics output protocol whose console handle owns the panel.

  @retval EFI_SUCCESS      Rotation installed (or already installed).
  @retval EFI_UNSUPPORTED  Gop does not expose a usable mode.
**/
EFI_STATUS
GopRotateEnable (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop
  )
{
#if !GOPROT_BUILD_ENABLE
  return EFI_UNSUPPORTED;
#else
  UINT32 Width;
  UINT32 Height;

  if (!mPanelRotApplied) {
    /* b397: 不再读 NV（ArmdeckGopRotCw）——用户要求开机永远按面板自动识别。
     * 长按旋转仍然会改内存里的角度并写 NV，但下次开机以自动识别为准。 */
    mPanelRotApplied = TRUE;
    ArmdeckPanelRotationApply ();
  }

  if (mEnabled) {
    return EFI_SUCCESS;
  }

  if ((Gop == NULL) || (Gop->Mode == NULL) || (Gop->Mode->Info == NULL) ||
      (Gop->Blt == NULL)) {
    return EFI_UNSUPPORTED;
  }

  Width  = Gop->Mode->Info->HorizontalResolution;
  Height = Gop->Mode->Info->VerticalResolution;
  if ((Width == 0) || (Height == 0)) {
    DEBUG ((EFI_D_ERROR, "GopRotate: invalid resolution %ux%u\n",
            Width, Height));
    return EFI_UNSUPPORTED;
  }

  /* Only rotate natively-portrait panels.
   *
   * The menu is laid out for landscape, so on a natively-portrait panel
   * (Height > Width, e.g. 1080x1920) the logical resolution has to be turned
   * into landscape by swapping width/height and mapping the coordinates in
   * Blt. On a natively-landscape panel (Width >= Height, e.g. 1920x1080) the
   * panel is already the orientation the menu wants; rotating it would present
   * the menu in portrait instead. Detect it here from the resolution and skip
   * the whole hook for such panels. */
  if (Width >= Height) {
    DEBUG ((EFI_D_ERROR,
            "GopRotate: native landscape %ux%u, rotation skipped\n",
            Width, Height));
    return EFI_UNSUPPORTED;
  }

  mOrigBlt    = Gop->Blt;
  mGop        = Gop;
  mPhysWidth  = Width;
  mPhysHeight = Height;

  Gop->Blt = GopRotateBlt;

  /* Report the rotated resolution so DrawUI.c picks HORIZONTAL_MODE. */
  if ((mGopRotDeg == 90) || (mGopRotDeg == 270)) {
    Gop->Mode->Info->HorizontalResolution = mPhysHeight;
    Gop->Mode->Info->VerticalResolution   = mPhysWidth;
  }

  mEnabled = TRUE;

  DEBUG ((EFI_D_ERROR, "GopRotate: physical %ux%u -> logical %ux%u\n",
          mPhysWidth, mPhysHeight, mPhysHeight, mPhysWidth));

  return EFI_SUCCESS;
#endif
}

/**
  Undo GopRotateEnable: restore the original Blt entry point and the physical
  resolution.

  The menu needs the rotated view, but everything that runs after the menu
  (image loading, kernel hand-off) must see the real frame buffer geometry.
  Any consumer that derives the panel size from Mode->Info would otherwise be
  handed a 1920x1080 frame buffer backed by a 1080x1920 allocation.

  Idempotent and safe to call when rotation was never enabled.
**/
VOID
GopRotateDisable (
  VOID
  )
{
  if (!mEnabled) {
    return;
  }

  if (mGop != NULL) {
    mGop->Blt = mOrigBlt;
    mGop->Mode->Info->HorizontalResolution = mPhysWidth;
    mGop->Mode->Info->VerticalResolution   = mPhysHeight;
  }

  mEnabled = FALSE;

  DEBUG ((EFI_D_ERROR, "GopRotate: disabled, physical %ux%u restored\n",
          mPhysWidth, mPhysHeight));
}
