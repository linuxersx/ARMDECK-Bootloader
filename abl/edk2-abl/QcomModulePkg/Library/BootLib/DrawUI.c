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

#include <Library/ArmdeckCjkFontSmall.h>
#include <Library/ArmdeckCjkFontList.h>
#include <Library/ArmdeckCjkFontTitle.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/DrawUI.h>
#include <Library/Fonts.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UpdateDeviceTree.h>
#include <Protocol/GraphicsOutput.h>
#include <Uefi.h>
#include <Protocol/HiiDatabase.h>
#include <Protocol/HiiFont.h>

EFI_STATUS GopRotateEnable (EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop);

/* 最长的字体族名（"armdecklistx" 13 字符 = 26 字节）。EFI_FONT_DISPLAY_INFO
 * 里的 FontName 是变长尾巴，缓冲区必须按最长的那一档分配。 */
#define ARMDECK_FONT_NAME_MAX_BYTES  ARMDECK_FONT_TITLE_NAME_BYTES

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL *GraphicsOutputProtocol;

/*
 * v321: 切 USB host 之后 GOP 的 Mode/Blt 状态会变，DrawUI 缓存的
 * GraphicsOutputProtocol + GopRotate 的 Blt/宽高会失效，导致菜单黑屏。
 * 这个函数把显示链路重新挂一遍：先恢复原始 Blt/宽高，再重新取 GOP、
 * 重新挂旋转 hook。b413: 不再在这里清屏 —— 所有调用方紧接着都会整页重绘
 * （ArmdeckUi 的 UiPageBeginEx 会填满整屏底色），多一次全屏 ClearScreen
 * 只会在进/出页面时多闪一帧。
 */
VOID
DrawUIResetDisplay (VOID)
{
  GopRotateDisable ();

  GraphicsOutputProtocol = NULL;
  if ((gST != NULL) && (gST->ConsoleOutHandle != NULL)) {
    gBS->HandleProtocol (gST->ConsoleOutHandle,
                         &gEfiGraphicsOutputProtocolGuid,
                         (VOID **)&GraphicsOutputProtocol);
  }

  if (GraphicsOutputProtocol != NULL) {
    (VOID)GopRotateEnable (GraphicsOutputProtocol);
  }
}

/* v245: 菜单里临时关掉旋转以便日志横排；失败返回菜单前用它恢复。 */
VOID
GopRotateRestore (VOID)
{
  if (GraphicsOutputProtocol != NULL) {
    (VOID)GopRotateEnable (GraphicsOutputProtocol);
  }
}
STATIC EFI_GRAPHICS_OUTPUT_BLT_PIXEL *LogoBlt;
STATIC EFI_HII_FONT_PROTOCOL  *gHiiFont = NULL;

/* Declared here so DrawMenu() can take the CJK path before the package
 * registration helpers are defined further down. */
STATIC EFI_HII_HANDLE mArmdeckCjkFontHandle = NULL;
STATIC BOOLEAN        mArmdeckCjkFontTried = FALSE;
EFI_STATUS ArmdeckCjkFontInit (VOID);

STATIC CHAR16 *mFactorName[] = {
        [1] = (CHAR16 *)L"",        [2] = (CHAR16 *)SYSFONT_2x,
        [3] = (CHAR16 *)SYSFONT_3x, [4] = (CHAR16 *)SYSFONT_4x,
        [5] = (CHAR16 *)SYSFONT_5x, [6] = (CHAR16 *)SYSFONT_6x,
        [7] = (CHAR16 *)SYSFONT_7x, [8] = (CHAR16 *)SYSFONT_8x,
};

STATIC EFI_GRAPHICS_OUTPUT_BLT_PIXEL mColors[] = {
        [BGR_WHITE] = {0xff, 0xff, 0xff, 0x00},
        [BGR_BLACK] = {0x00, 0x00, 0x00, 0x00},
        [BGR_ORANGE] = {0x00, 0xa5, 0xff, 0x00},
        [BGR_YELLOW] = {0x00, 0xff, 0xff, 0x00},
        [BGR_RED] = {0x00, 0x00, 0x98, 0x00},
        [BGR_GREEN] = {0x00, 0xff, 0x00, 0x00},
        /* BGR_BLUE doubles as the selected-row fill (see the highlight paths),
         * so keep it dark enough that the bright label colours stay legible.
         * v303: switched the highlight to dark green per user request. */
        [BGR_BLUE] = {0x00, 0x60, 0x00, 0x00},
        [BGR_CYAN] = {0xff, 0xff, 0x00, 0x00},
        [BGR_SILVER] = {0xc0, 0xc0, 0xc0, 0x00},
};

STATIC UINT32 GetResolutionWidth (VOID)
{
  UINT32 Width;
  EFI_HANDLE ConsoleHandle = (EFI_HANDLE)NULL;

  if (GraphicsOutputProtocol == NULL) {
    ConsoleHandle = gST->ConsoleOutHandle;
    if (ConsoleHandle == NULL) {
      DEBUG (
          (EFI_D_ERROR,
           "Failed to get the handle for the active console input device.\n"));
      return 0;
    }

    gBS->HandleProtocol (ConsoleHandle, &gEfiGraphicsOutputProtocolGuid,
                         (VOID **)&GraphicsOutputProtocol);
    if (GraphicsOutputProtocol == NULL) {
      DEBUG ((EFI_D_ERROR, "Failed to get the graphics output protocol.\n"));
      return 0;
    }
    GopRotateEnable (GraphicsOutputProtocol);
  }
  Width = GraphicsOutputProtocol->Mode->Info->HorizontalResolution;
  if (!Width)
    DEBUG ((EFI_D_ERROR, "Failed to get the width of the screen.\n"));

  return Width;
}

STATIC UINT32 GetResolutionHeight (VOID)
{
  UINT32 Height;
  EFI_HANDLE ConsoleHandle = (EFI_HANDLE)NULL;

  if (GraphicsOutputProtocol == NULL) {
    ConsoleHandle = gST->ConsoleOutHandle;
    if (ConsoleHandle == NULL) {
      DEBUG (
          (EFI_D_ERROR,
           "Failed to get the handle for the active console input device.\n"));
      return 0;
    }

    gBS->HandleProtocol (ConsoleHandle, &gEfiGraphicsOutputProtocolGuid,
                         (VOID **)&GraphicsOutputProtocol);
    if (GraphicsOutputProtocol == NULL) {
      DEBUG ((EFI_D_ERROR, "Failed to get the graphics output protocol.\n"));
      return 0;
    }
    GopRotateEnable (GraphicsOutputProtocol);
  }
  Height = GraphicsOutputProtocol->Mode->Info->VerticalResolution;
  if (!Height)
    DEBUG ((EFI_D_ERROR, "Failed to get the height of the screen.\n"));

  return Height;
}

/* Public view of the panel resolution, so the System Info page can report it
 * without poking GOP itself. Rotation is already folded in by the static
 * helpers above, so the numbers match the user visible geometry.
 */
VOID
ArmdeckGetDisplayResolution (UINT32 *Width, UINT32 *Height)
{
  if (Width != NULL)
    *Width = GetResolutionWidth ();

  if (Height != NULL)
    *Height = GetResolutionHeight ();
}

EFI_STATUS BackUpBootLogoBltBuffer (VOID)
{
  EFI_STATUS Status;
  UINT32 Width;
  UINT32 Height;
  UINT64 BufferSize;

  /* Return directly if it's already backed up the boot logo blt buffer */
  if (LogoBlt)
    return EFI_SUCCESS;

  Width = GetResolutionWidth ();
  Height = GetResolutionHeight ();
  if (!Width || !Height) {
    DEBUG ((EFI_D_ERROR, "Failed to get width or height\n"));
    return EFI_UNSUPPORTED;
  }

  /* Ensure the Height * Width doesn't overflow */
  if (Height > DivU64x64Remainder ((UINTN)~0, Width, NULL)) {
    DEBUG ((EFI_D_ERROR, "Height * Width overflow\n"));
    return EFI_UNSUPPORTED;
  }
  BufferSize = MultU64x64 (Width, Height);

  /* Ensure the BufferSize * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL) doesn't
   * overflow */
  if (BufferSize >
      DivU64x32 ((UINTN)~0, sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL))) {
    DEBUG ((EFI_D_ERROR,
            "BufferSize * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL) overflow\n"));
    return EFI_UNSUPPORTED;
  }

  LogoBlt = AllocateZeroPool ((UINTN)BufferSize *
                              sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (LogoBlt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = GraphicsOutputProtocol->Blt (
      GraphicsOutputProtocol, LogoBlt, EfiBltVideoToBltBuffer, 0, 0, 0, 0,
      Width, Height, Width * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));

  if (Status != EFI_SUCCESS) {
    FreePool (LogoBlt);
    LogoBlt = NULL;
  }

  return Status;
}

// This function would restore the boot logo if the display on the screen is
// changed.
VOID RestoreBootLogoBitBuffer (VOID)
{
  EFI_STATUS Status;
  UINT32 Width;
  UINT32 Height;

  /* Return directly if the boot logo bit buffer is null */
  if (!LogoBlt) {
    return;
  }

  Width = GetResolutionWidth ();
  Height = GetResolutionHeight ();
  if (!Width || !Height) {
    DEBUG ((EFI_D_ERROR, "Failed to get width or height\n"));
    return;
  }

  /* Ensure the Height * Width doesn't overflow */
  if (Height > DivU64x64Remainder ((UINTN)~0, Width, NULL)) {
    DEBUG ((EFI_D_ERROR, "Height * Width overflow\n"));
    return;
  }

  Status = GraphicsOutputProtocol->Blt (
      GraphicsOutputProtocol, LogoBlt, EfiBltBufferToVideo, 0, 0, 0, 0, Width,
      Height, Width * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));

  if (Status != EFI_SUCCESS) {
    FreePool (LogoBlt);
    LogoBlt = NULL;
  }
}

VOID FreeBootLogoBltBuffer (VOID)
{
  if (LogoBlt) {
    FreePool (LogoBlt);
    LogoBlt = NULL;
  }
}

STATIC UINT32 GetDisplayMode  (VOID)
{
  if (GetResolutionWidth () < GetResolutionHeight ()) {
    return PORTRAIT_MODE;
  }

  return HORIZONTAL_MODE;
}

/* Get max row */
STATIC UINT32 GetMaxRow (VOID)
{
  EFI_STATUS Status;
  UINT32 FontBaseHeight = EFI_GLYPH_HEIGHT;
  UINT32 MaxRow = 0;
  EFI_IMAGE_OUTPUT *Blt = NULL;

  Status = gBS->LocateProtocol (&gEfiHiiFontProtocolGuid, NULL,
                               (VOID **) &gHiiFont);
  if (EFI_ERROR (Status)) {
    return MaxRow;
  }

  Status = gHiiFont->GetGlyph (gHiiFont, 'a', NULL, &Blt, NULL);
  if (!EFI_ERROR (Status)) {
    if (Blt) {
      FontBaseHeight = Blt->Height;
    }
  }
  MaxRow = GetResolutionHeight() / FontBaseHeight;
  return MaxRow;
}

/* Get Max font count per row */
UINT32 GetMaxFontCount (VOID)
{
  EFI_STATUS Status;
  UINT32 FontBaseWidth = EFI_GLYPH_WIDTH;
  UINT32 max_count = 0;
  EFI_IMAGE_OUTPUT *Blt = NULL;

  Status = gBS->LocateProtocol (&gEfiHiiFontProtocolGuid, NULL,
                               (VOID **) &gHiiFont);
  if (EFI_ERROR (Status)) {
    return max_count;
  }

  Status = gHiiFont->GetGlyph (gHiiFont, 'a', NULL, &Blt, NULL);
  if (!EFI_ERROR (Status)) {
    if (Blt)
      FontBaseWidth = Blt->Width;
  }
  max_count = GetResolutionWidth () / FontBaseWidth;
  return max_count;
}

/**
  Get Font's scale factor
  @param[in] ScaleFactorType The type of the scale factor.
  @retval    ScaleFactor     Get the suitable scale factor base on the
                             scale factor's type.
 **/
UINT32
GetFontScaleFactor (UINT32 ScaleFactorType)
{
  UINT32 NumPerRow = 0;
  UINT32 ScaleFactor = 0;
  UINT32 ScaleFactor1 = 0;
  UINT32 ScaleFactor2 = 0;
  UINT32 MaxRow = 0;

  NumPerRow = CHAR_NUM_PERROW_POR;
  MaxRow = MAX_ROW_FOR_POR;
  if (GetDisplayMode () ==  HORIZONTAL_MODE) {
    NumPerRow = CHAR_NUM_PERROW_HOR;
    MaxRow = MAX_ROW_FOR_HOR;
  }
  ScaleFactor1 = GetMaxFontCount () / NumPerRow;
  ScaleFactor2 = GetMaxRow () / MaxRow;

  ScaleFactor = ScaleFactor1 > ScaleFactor2 ? ScaleFactor2 : ScaleFactor1;
  if (ScaleFactor < 2) {
    ScaleFactor = 1;
  } else if (ScaleFactor > ((ARRAY_SIZE (mFactorName) - 1) / MAX_FACTORTYPE)) {
    ScaleFactor = (ARRAY_SIZE (mFactorName) - 1) / MAX_FACTORTYPE;
  }

  return ScaleFactor * ScaleFactorType;
}

/* Get factor name base on the scale factor type */
STATIC CHAR16 *
GetFontFactorName (UINT32 ScaleFactorType)
{
  UINT32 ScaleFactor = GetFontScaleFactor (ScaleFactorType);

  if (ScaleFactor <= (ARRAY_SIZE (mFactorName) - 1)) {
    return mFactorName[ScaleFactor];
  } else {
    return (CHAR16 *)SYSFONT_3x;
  }
}

STATIC VOID
SetBltBuffer (EFI_IMAGE_OUTPUT *BltBuffer)
{
  BltBuffer->Width = (UINT16)GetResolutionWidth ();
  BltBuffer->Height = (UINT16)GetResolutionHeight ();
  BltBuffer->Image.Screen = GraphicsOutputProtocol;
}

/* TRUE when the message holds a byte that is not plain ASCII. Menu labels are
 * stored as UTF-8 CHAR8, so this is the test that picks the CJK render path;
 * the prebuilt latin-only labels keep the original sysfont path untouched. */
STATIC BOOLEAN
ArmdeckMsgHasNonAscii (CONST CHAR8 *Msg)
{
  CONST UINT8 *Ptr = (CONST UINT8 *)Msg;

  while (*Ptr != 0) {
    if (*Ptr >= 0x80) {
      return TRUE;
    }
    Ptr++;
  }
  return FALSE;
}

/* Decode a NUL terminated UTF-8 string into a UTF-16 buffer. Labels stay CHAR8
 * so the MENU_MSG_INFO layout and every AsciiStr* helper keep working; only
 * rendering needs UTF-16. A malformed sequence becomes U+FFFD so one bad byte
 * cannot desynchronise the rest of the line. */
STATIC VOID
ArmdeckUtf8ToUnicode (CONST CHAR8 *Src, CHAR16 *Dst, UINTN DstChars)
{
  CONST UINT8 *Ptr = (CONST UINT8 *)Src;
  UINTN        Out = 0;
  UINT32       Code;

  if (DstChars == 0) {
    return;
  }

  while (*Ptr != 0 && Out + 1 < DstChars) {
    if (Ptr[0] < 0x80) {
      Code = Ptr[0];
      Ptr += 1;
    } else if ((Ptr[0] & 0xE0) == 0xC0 && (Ptr[1] & 0xC0) == 0x80) {
      Code = ((UINT32)(Ptr[0] & 0x1F) << 6) | (UINT32)(Ptr[1] & 0x3F);
      Ptr += 2;
    } else if ((Ptr[0] & 0xF0) == 0xE0 && (Ptr[1] & 0xC0) == 0x80 &&
               (Ptr[2] & 0xC0) == 0x80) {
      Code = ((UINT32)(Ptr[0] & 0x0F) << 12) | ((UINT32)(Ptr[1] & 0x3F) << 6) |
             (UINT32)(Ptr[2] & 0x3F);
      Ptr += 3;
    } else if ((Ptr[0] & 0xF8) == 0xF0 && (Ptr[1] & 0xC0) == 0x80 &&
               (Ptr[2] & 0xC0) == 0x80 && (Ptr[3] & 0xC0) == 0x80) {
      Code = ((UINT32)(Ptr[0] & 0x07) << 18) | ((UINT32)(Ptr[1] & 0x3F) << 12) |
             ((UINT32)(Ptr[2] & 0x3F) << 6) | (UINT32)(Ptr[3] & 0x3F);
      Ptr += 4;
    } else {
      Code = 0xFFFD;
      Ptr += 1;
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

/* Paint a full-width horizontal band. CJK option rows are not space padded
 * (see DrawMenu), so this restores the whole-line highlight the latin font
 * gets from the padding in ManipulateMenuMsg(). */
STATIC VOID
ArmdeckFillRowBackground (UINT32 Y, UINT32 Height, UINT32 ColorIndex)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Pixel = mColors[ColorIndex];
  UINT32 Width = GetResolutionWidth ();

  if (Width == 0 || Height == 0 || GraphicsOutputProtocol == NULL) {
    return;
  }

  GraphicsOutputProtocol->Blt (GraphicsOutputProtocol, &Pixel, EfiBltVideoFill,
                               0, 0, 0, Y, Width, Height, 0);
}

/* b75: 进系统前把整屏填黑，减少 OLED 静态菜单残影。 */
VOID
ArmdeckClearScreenBlack (VOID)
{
  ArmdeckFillRowBackground (0, GetResolutionHeight (), BGR_BLACK);
}

/* (Removed) The selected-row outline made the highlight legible on photo-like
 * backgrounds, but it also crossed the label glyphs and, under
 * EFI_HII_DIRECT_TO_SCREEN, flashed on every highlight change. The highlight is
 * now a plain solid band (see DrawMenu). */

/* 填一行菜单数据（只写结构体，不画屏）。所有页面的静态行数据仍用它。 */
VOID
SetMenuMsgInfo (MENU_MSG_INFO *MenuMsgInfo,
                CHAR8 *Msg,
                UINT32 ScaleFactorType,
                UINT32 FgColor,
                UINT32 BgColor,
                UINT32 Attribute,
                UINT32 Location,
                UINT32 Action)
{
  /* v238: 原来的 CopyMem(AsciiStrSize(Msg)) 没有边界，Msg 超过 MAX_MSG_SIZE
   * 就会越界写坏结构体（实测直接把屏幕搞黑）。改成安全拷贝。 */
  AsciiStrnCpyS (MenuMsgInfo->Msg, MAX_MSG_SIZE, Msg, MAX_MSG_SIZE - 1);
  MenuMsgInfo->ScaleFactorType = ScaleFactorType;
  MenuMsgInfo->FgColor = FgColor;
  MenuMsgInfo->BgColor = BgColor;
  MenuMsgInfo->Attribute = Attribute;
  MenuMsgInfo->Location = Location;
  MenuMsgInfo->Action = Action;
}

VOID
DrawMenuInit (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;

  /* Backup the boot logo blt buffer before the screen gets changed */
  Status = BackUpBootLogoBltBuffer ();
  if (Status != EFI_SUCCESS)
    DEBUG ((EFI_D_VERBOSE, "Backup the boot logo blt buffer failed: %r\n",
            Status));

  /* b413: 不再在这里 ClearScreen。每个调用方随后都会画一张 ArmdeckUi 页面，
   * UiPageBeginEx() 会用 ARMDECK_UI_BG 填满整屏；多一次全屏清屏只会在
   * 进/出菜单时多闪一帧。boot logo 的备份仍然保留（上面）。 */
}

/*
 * CJK glyph support for the menus.
 *
 * The prebuilt sysfontNx packages carry ASCII only, so the ideographs the
 * menus want come from font packages registered here. GetGlyphBuffer() reads a
 * character from an HII font package first and only falls back to the Simple
 * Font packages for the rest, so the hand-tuned latin bitmaps used everywhere
 * else stay in use.
 *
 * Two faces are registered: a large one for headings, and a smaller one for
 * body rows that also carries its own, heavier latin face so the values mixed
 * into those rows match the weight of the Chinese labels.
 */

/* Arbitrary but stable; only one CJK package list is ever registered. */
STATIC EFI_GUID mArmdeckCjkFontGuid = {
    0x6b8d1f42, 0x3c07, 0x4a5e, { 0x9d, 0x11, 0x7f, 0x2a, 0x84, 0xc6, 0x30, 0x5b }
};

STATIC EFI_HII_DATABASE_PROTOCOL  *mArmdeckHiiDb = NULL;

/*
 * Register the bundled CJK glyphs with the HII database. Idempotent, and the
 * result is remembered so the information page can report what happened.
 */
EFI_STATUS
ArmdeckCjkFontInit (VOID)
{
  EFI_STATUS                   Status;
  EFI_HII_PACKAGE_LIST_HEADER *PackageList;
  EFI_HII_PACKAGE_HEADER       EndPackage;
  UINT8                       *Cursor;
  UINTN                        PackageListSize;

  if (mArmdeckCjkFontTried) {
    return (mArmdeckCjkFontHandle != NULL) ? EFI_SUCCESS : EFI_NOT_FOUND;
  }
  mArmdeckCjkFontTried = TRUE;

  Status = gBS->LocateProtocol (&gEfiHiiDatabaseProtocolGuid, NULL,
                                (VOID **)&mArmdeckHiiDb);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ARMDECK: no HII database protocol: %r\n", Status));
    return Status;
  }

  EndPackage.Length = sizeof (EFI_HII_PACKAGE_HEADER);
  EndPackage.Type   = EFI_HII_PACKAGE_END;

  PackageListSize = sizeof (EFI_HII_PACKAGE_LIST_HEADER) +
                    ARMDECK_FONT_SMALL_PACKAGE_SIZE +
                    ARMDECK_FONT_LIST_PACKAGE_SIZE +
                    ARMDECK_FONT_TITLE_PACKAGE_SIZE + sizeof (EndPackage);

  PackageList = AllocateZeroPool (PackageListSize);
  if (PackageList == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyGuid (&PackageList->PackageListGuid, &mArmdeckCjkFontGuid);
  PackageList->PackageLength = (UINT32)PackageListSize;

  /* Both families go in one list so a single handle covers every size; the
   * lookup is by font name, so having two packages here is not ambiguous. */
  Cursor = (UINT8 *)(PackageList + 1);
  CopyMem (Cursor, mArmdeckFontPkgSmall, ARMDECK_FONT_SMALL_PACKAGE_SIZE);
  Cursor += ARMDECK_FONT_SMALL_PACKAGE_SIZE;
  CopyMem (Cursor, mArmdeckFontPkgList, ARMDECK_FONT_LIST_PACKAGE_SIZE);
  Cursor += ARMDECK_FONT_LIST_PACKAGE_SIZE;
  CopyMem (Cursor, mArmdeckFontPkgTitle, ARMDECK_FONT_TITLE_PACKAGE_SIZE);
  Cursor += ARMDECK_FONT_TITLE_PACKAGE_SIZE;
  CopyMem (Cursor, &EndPackage, sizeof (EndPackage));

  Status = mArmdeckHiiDb->NewPackageList (mArmdeckHiiDb, PackageList, NULL,
                                          &mArmdeckCjkFontHandle);
  FreePool (PackageList);

  if (EFI_ERROR (Status)) {
    mArmdeckCjkFontHandle = NULL;
  }
  DEBUG ((EFI_D_ERROR, "ARMDECK: CJK font package registration: %r\n", Status));
  return Status;
}

/*
 * Draw a UTF-16 string with the armdeck HII font package registered above.
 *
 * EFI_FONT_INFO_ANY_STYLE is the IsFontInfoExisted() branch that compares
 * FontName and FontSize, and it is the only mask that reliably lands on this
 * package: EFI_FONT_INFO_ANY_FONT compares FontStyle and FontSize only, so an
 * earlier-registered package of the same size (sysfontNx) wins the lookup even
 * though its name is different. Since the name is not "sysdefault",
 * IsSystemFontInfo() returns FALSE and the SimpleFont fallback is not taken.
 *
 * HiiGetFontInfo() overwrites FontInfo.FontSize/FontStyle from the package, so
 * the values here only need to be well formed. EFI_HII_IGNORE_IF_NO_GLYPH lets
 * a stray character be skipped rather than failing the whole line.
 */
/* 图形化菜单用的 GOP 访问器：GopRotate 已经挂在它的 Blt 上，所以这里拿到
 * 的坐标就是旋转后的逻辑坐标。 */
EFI_GRAPHICS_OUTPUT_PROTOCOL *
ArmdeckGetGop (VOID)
{
  (VOID)GetResolutionWidth ();
  return GraphicsOutputProtocol;
}

/**
  Draw one UTF-16 line with the armdeck CJK face at an arbitrary position and
  colour, keeping whatever is already on screen as the background.

  StringToImage() in bitmap mode would fill the text row's rectangle with the
  FontDisplayInfo background colour, which shows up as a solid patch on top of
  the header gradient and the selection gradient. So the destination rectangle
  is first read back from the video, used as the bitmap (with
  EFI_HII_OUT_FLAG_TRANSPARENT so only glyph pixels are touched), and then
  written back.

  @param[in] Text        NUL terminated UTF-16 line.
  @param[in] X           Left edge in rotated logical coordinates.
  @param[in] YTop        Top of the font cell.
  @param[in] MaxWidth    Available width; glyphs past it are clipped by HII.
  @param[in] FgArgb      0xAARRGGBB foreground colour.
  @param[in] FontName    Which registered family; NULL picks by FontHeight.
  @param[in] FontHeight  Cell height: 30 (armdeck2x), 36 (armdecklistx),
                         42 (armdecktitle).
**/
STATIC EFI_STATUS
ArmdeckUiDrawTextFont (CONST CHAR16 *Text, UINT32 X, UINT32 YTop,
                       UINT32 MaxWidth, UINT32 FgArgb,
                       CONST CHAR16 *FontName, UINT32 FontHeight)
{
  EFI_STATUS                    Status;
  EFI_FONT_DISPLAY_INFO        *FontInfo;
  EFI_IMAGE_OUTPUT             *Blt;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Pixels = NULL;
  EFI_HII_ROW_INFO             *RowInfo = NULL;
  UINTN                         RowInfoSize = 0;
  UINT32                        W = MaxWidth;
  UINT32                        H;
  UINT32                        ScreenW;
  UINT32                        ScreenH;
  UINTN                         NameSize;

  if ((Text == NULL) || (Text[0] == 0)) {
    return EFI_SUCCESS;
  }

  if (mArmdeckCjkFontHandle == NULL) {
    Status = ArmdeckCjkFontInit ();
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  ScreenW = GetResolutionWidth ();
  ScreenH = GetResolutionHeight ();
  if ((ScreenW == 0) || (ScreenH == 0)) {
    return EFI_NOT_READY;
  }
  if ((X >= ScreenW) || (YTop >= ScreenH)) {
    return EFI_SUCCESS;
  }

  if (FontName == NULL) {
    if (FontHeight == ARMDECK_FONT_TITLE_HEIGHT) {
      FontName = ARMDECK_FONT_TITLE_NAME;
    } else if (FontHeight == ARMDECK_FONT_LIST_HEIGHT) {
      FontName = ARMDECK_FONT_LIST_NAME;
    } else {
      FontName   = ARMDECK_FONT_SMALL_NAME;
      FontHeight = ARMDECK_FONT_SMALL_HEIGHT;
    }
  }

  H = FontHeight;
  if (W == 0) {
    W = ScreenW - X;
  }
  if (W > ScreenW - X) {
    W = ScreenW - X;
  }
  if (H > ScreenH - YTop) {
    H = ScreenH - YTop;
  }
  if ((W == 0) || (H == 0)) {
    return EFI_SUCCESS;
  }

  if (MultU64x32 ((UINT64)W, H) >
      DivU64x32 ((UINT64)~0, sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL))) {
    return EFI_OUT_OF_RESOURCES;
  }
  Pixels = AllocatePool ((UINTN)W * H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Pixels == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = GraphicsOutputProtocol->Blt (
      GraphicsOutputProtocol, Pixels, EfiBltVideoToBltBuffer, X, YTop, 0, 0, W,
      H, W * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Blt = AllocateZeroPool (sizeof (EFI_IMAGE_OUTPUT));
  if (Blt == NULL) {
    FreePool (Pixels);
    return EFI_OUT_OF_RESOURCES;
  }
  Blt->Width        = (UINT16)W;
  Blt->Height       = (UINT16)H;
  Blt->Image.Bitmap = Pixels;

  FontInfo = AllocateZeroPool (sizeof (EFI_FONT_DISPLAY_INFO) +
                               ARMDECK_FONT_NAME_MAX_BYTES);
  if (FontInfo == NULL) {
    FreePool (Blt);
    FreePool (Pixels);
    return EFI_OUT_OF_RESOURCES;
  }

  NameSize = ARMDECK_FONT_NAME_MAX_BYTES;
  StrCpyS (FontInfo->FontInfo.FontName, NameSize / sizeof (CHAR16), FontName);
  FontInfo->FontInfoMask       = EFI_FONT_INFO_ANY_STYLE;
  FontInfo->FontInfo.FontSize  = FontHeight;
  FontInfo->FontInfo.FontStyle = 0;
  FontInfo->ForegroundColor.Blue  = (UINT8)(FgArgb & 0xFF);
  FontInfo->ForegroundColor.Green = (UINT8)((FgArgb >> 8) & 0xFF);
  FontInfo->ForegroundColor.Red   = (UINT8)((FgArgb >> 16) & 0xFF);
  FontInfo->ForegroundColor.Reserved = 0;
  FontInfo->BackgroundColor.Blue     = 0;
  FontInfo->BackgroundColor.Green    = 0;
  FontInfo->BackgroundColor.Red      = 0;
  FontInfo->BackgroundColor.Reserved = 0;

  Status = gBS->LocateProtocol (&gEfiHiiFontProtocolGuid, NULL,
                               (VOID **)&gHiiFont);
  if (!EFI_ERROR (Status)) {
    Status = gHiiFont->StringToImage (
        gHiiFont,
        EFI_HII_OUT_FLAG_TRANSPARENT | EFI_HII_IGNORE_IF_NO_GLYPH |
            EFI_HII_IGNORE_LINE_BREAK,
        (CHAR16 *)Text, FontInfo, &Blt, 0, 0, &RowInfo, &RowInfoSize, NULL);
  }

  if (!EFI_ERROR (Status)) {
    UINT32 SrcX = 0, SrcY = 0, DstX = X, DstY = YTop, DstW = W, DstH = H;
    INT32  Cx0, Cy0, Cx1, Cy1;
    if (ArmdeckUiGetClipRect (&Cx0, &Cy0, &Cx1, &Cy1)) {
      INT32 Lx = ((INT32)X > Cx0) ? (INT32)X : Cx0;
      INT32 Ty = ((INT32)YTop > Cy0) ? (INT32)YTop : Cy0;
      INT32 Rx = ((INT32)(X + W) < Cx1) ? (INT32)(X + W) : Cx1;
      INT32 By = ((INT32)(YTop + H) < Cy1) ? (INT32)(YTop + H) : Cy1;
      if ((Rx <= Lx) || (By <= Ty)) {
        DstW = 0;
        DstH = 0;
      } else {
        SrcX = (UINT32)(Lx - (INT32)X);
        SrcY = (UINT32)(Ty - (INT32)YTop);
        DstX = (UINT32)Lx;
        DstY = (UINT32)Ty;
        DstW = (UINT32)(Rx - Lx);
        DstH = (UINT32)(By - Ty);
      }
    }
    if ((DstW != 0) && (DstH != 0)) {
      Status = GraphicsOutputProtocol->Blt (
          GraphicsOutputProtocol, Pixels, EfiBltBufferToVideo, SrcX, SrcY,
          DstX, DstY, DstW, DstH, W * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
    }
  }

  if (RowInfo != NULL) {
    FreePool (RowInfo);
  }
  FreePool (FontInfo);
  FreePool (Blt);
  FreePool (Pixels);
  return Status;
}

/* 旋转由 GopRotate.c 提供（GopRotateDisable/GopRotateEnable）。 */

/* 按字格高度选字体：30 = armdeck2x，36 = armdecklistx，42 = armdecktitle。 */
EFI_STATUS
ArmdeckUiDrawTextSized (CONST CHAR16 *Text, UINT32 X, UINT32 YTop,
                        UINT32 MaxWidth, UINT32 FgArgb, UINT32 FontHeight)
{
  return ArmdeckUiDrawTextFont (Text, X, YTop, MaxWidth, FgArgb, NULL,
                                FontHeight);
}
