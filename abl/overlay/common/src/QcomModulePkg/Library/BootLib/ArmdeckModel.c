/**
  机型选择页（ROCKNIX 兼容）：扫描各卷的 \KERNEL（Android boot image）内嵌
  FDT，以及 \boot\grub\*.dtb，读出其中的 model 字符串，列出供用户选择。
  选中的机型存 NV（ArmdeckModel）；引导 Linux 时按它匹配 DTB 装进
  gFdtTableGuid（见 ArmdeckEspBrowse.c 的 ArmdeckEspInstallFdt）。

  照 Armdeck 的做法：Uboot/Android boot image 的 kernel 区间里常常内嵌多个
  DTB，按 model 选出与当前机型匹配的那一份。

  Copyright (c) 2026. All rights reserved.
**/

#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Guid/Fdt.h>
#include <Guid/GlobalVariable.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckModel.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckSettings.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BootImage.h>
#include <Library/DebugLib.h>
#include <Library/DrawUI.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/VerifiedBootMenu.h>
#include <libfdt.h>

#define ARMDECK_MODEL_MAX    32
#define ARMDECK_MODEL_NAME   64
#define ARMDECK_MODEL_ROWS   12

STATIC CHAR8         mModelNames[ARMDECK_MODEL_MAX][ARMDECK_MODEL_NAME];
STATIC UINT32        mModelCount = 0;
STATIC UINT32        mModelPick  = 0;
STATIC UINT32        mModelTop   = 0;
STATIC MENU_MSG_INFO mModelMenu[ARMDECK_MODEL_MAX + 4];
STATIC EFI_GUID      mModelGuid = { 0x882f8c2b, 0x9646, 0x435f,
                                    { 0x8d, 0xe5, 0xf2, 0x08, 0xff, 0x80, 0xc1, 0xbd } };

STATIC VOID ArmdeckModelAdd (CONST CHAR8 *Model);

STATIC CONST UINT8   mModelFdtMagic[4] = { 0xD0, 0x0D, 0xFE, 0xED };
STATIC CONST CHAR16 *mModelImgPaths[] = { L"\\KERNEL", L"\\boot\\Image",
                                          L"\\kernel.img", L"\\boot.img" };

/* 在（Android boot image 的）kernel 区间里逐字节扫 FDT magic，把所有能解析出
 * model 的 DTB 收进列表。 */
STATIC VOID
ArmdeckModelScanImage (CONST UINT8 *Buf, UINTN Size)
{
  UINTN Off;
  UINTN Start = 0, Win = Size;

  if ((Buf == NULL) || (Size < 0x28)) {
    return;
  }
  ArmdeckLog ("[ABL] model: img head %02x %02x %02x %02x size=%u\n",
              Buf[0], Buf[1], Buf[2], Buf[3], (UINT32)Size);
  if ((Size >= sizeof (boot_img_hdr)) &&
      (CompareMem (Buf, "ANDROID!", 8) == 0)) {
    CONST boot_img_hdr *H = (CONST boot_img_hdr *)Buf;
    UINT32 P = H->page_size ? H->page_size : 0x800;
    UINT32 K = H->kernel_size;
    if ((K != 0) && (((UINT64)P + K) <= Size)) {
      Start = P;
      Win   = K;
    }
  }

  for (Off = Start; (Off + 0x28) <= (Start + Win); Off++) {
    CONST CHAR8 *M;
    INT32        ML;
    UINT32       Total;

    if (CompareMem (Buf + Off, mModelFdtMagic, 4) != 0) {
      continue;
    }
    if (fdt_check_header ((VOID *)(Buf + Off)) != 0) {
      continue;
    }
    Total = (UINT32)fdt_totalsize ((VOID *)(Buf + Off));
    if ((Total < 0x28) || ((UINT64)Off + Total > (Start + Win))) {
      continue;
    }
    M = fdt_getprop ((VOID *)(Buf + Off), 0, "model", &ML);
    if ((M != NULL) && (ML > 0) && (M[0] != '\0')) {
      ArmdeckModelAdd (M);
    }
  }
}

/* 依次尝试 mModelImgPaths 里的内核镜像路径，读进内存后扫内嵌 DTB。 */
STATIC VOID
ArmdeckModelScanKernel (EFI_FILE_PROTOCOL *Root)
{
  UINT32 i;

  for (i = 0; i < (sizeof (mModelImgPaths) / sizeof (mModelImgPaths[0])); i++) {
    EFI_FILE_PROTOCOL *F = NULL;
    EFI_STATUS         Os;
    VOID              *Buf;
    UINTN              RS, CAP = 64 * 1024 * 1024;

    Os = Root->Open (Root, &F, (CHAR16 *)mModelImgPaths[i],
                     EFI_FILE_MODE_READ, 0);
    ArmdeckLog ("[ABL] model: open kernelpath[%u] -> %r\n", i, Os);
    if (EFI_ERROR (Os) || (F == NULL)) {
      continue;
    }

    Buf = AllocatePool (CAP);
    if (Buf != NULL) {
      EFI_STATUS Rs;
      RS = CAP;
      Rs = F->Read (F, &RS, Buf);
      ArmdeckLog ("[ABL] model: read -> %r n=%u\n", Rs, (UINT32)RS);
      if (!EFI_ERROR (Rs) && (RS >= 4)) {
        UINT8 *H = (UINT8 *)Buf;
        ArmdeckLog ("[ABL] model: head %02x %02x %02x %02x\n", H[0], H[1],
                    H[2], H[3]);
        ArmdeckModelScanImage (Buf, RS);
      }
      FreePool (Buf);
    }
    F->Close (F);
    if (mModelCount >= ARMDECK_MODEL_MAX) {
      break;
    }
  }
}

STATIC BOOLEAN
ArmdeckModelEndsDtb (CONST CHAR16 *Name)
{
  UINTN L = StrLen (Name);
  if (L < 4) {
    return FALSE;
  }
  return (Name[L - 4] == L'.') && ((Name[L - 3] | 0x20) == L'd') &&
         ((Name[L - 2] | 0x20) == L't') && ((Name[L - 1] | 0x20) == L'b');
}

STATIC VOID
ArmdeckModelAdd (CONST CHAR8 *Model)
{
  UINT32 i;
  for (i = 0; i < mModelCount; i++) {
    if (AsciiStrCmp (mModelNames[i], Model) == 0) {
      return;
    }
  }
  if (mModelCount >= ARMDECK_MODEL_MAX) {
    return;
  }
  AsciiStrCpyS (mModelNames[mModelCount], ARMDECK_MODEL_NAME, Model);
  mModelCount++;
}

STATIC VOID
ArmdeckModelAddFromDtb (VOID *Buf, UINTN Size)
{
  CONST CHAR8 *M;
  INT32        ML;
  if ((Buf == NULL) || (Size < 8) || (fdt_check_header (Buf) != 0)) {
    return;
  }
  M = fdt_getprop (Buf, 0, "model", &ML);
  if ((M == NULL) || (ML <= 0) || (M[0] == '\0')) {
    return;
  }
  ArmdeckModelAdd (M);
}

VOID
ArmdeckModelGetSelected (CHAR8 *Out, UINTN Size)
{
  CHAR8 Buf[ARMDECK_MODEL_NAME];
  UINTN Sz = sizeof (Buf);

  if ((Out == NULL) || (Size == 0)) {
    return;
  }
  Out[0] = '\0';
  Buf[0] = '\0';
  if (!EFI_ERROR (gRT->GetVariable (L"ArmdeckModel", &mModelGuid, NULL, &Sz,
                                    Buf))) {
    AsciiStrCpyS (Out, Size, Buf);
  }
}

STATIC VOID
ArmdeckModelSave (CONST CHAR8 *Model)
{
  (VOID)gRT->SetVariable (
      L"ArmdeckModel", &mModelGuid,
      EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
          EFI_VARIABLE_RUNTIME_ACCESS,
      AsciiStrLen (Model) + 1, (VOID *)Model);
}

VOID
ArmdeckModelClearSelected (VOID)
{
  /* 用写入时同一个 mModelGuid 删除（DataSize = 0 即删除），避免与调用方使用
   * 的 GUID 漂移；再清内存选中态（列表本身进页时重扫，无需在此清）。 */
  (VOID)gRT->SetVariable (L"ArmdeckModel", &mModelGuid, 0, 0, NULL);

  /* boot 链消费的是"当前有效机型"，不是只看 ArmdeckModel：
   * ArmdeckGetModelSelection()（ArmdeckVars.c）先读 ArmdeckModel，为空再回退
   * OpenABL 原生的 ModelSelection（两个 GUID）。只删 ArmdeckModel 时，还原后
   * 启动仍会命中残留的 ModelSelection，继续按旧机型挑 DTB —— 表现就是"主菜单
   * 名字清了、开机却还用那个机型"。所以把两个 GUID 下的 ModelSelection 一并删。
   * boot 侧没有内存缓存，删完 NV 后本次开机立即生效。 */
  (VOID)gRT->SetVariable (L"ModelSelection", &gEfiGlobalVariableGuid, 0, 0, NULL);
  (VOID)gRT->SetVariable (L"ModelSelection", &gArmdeckVariableGuid, 0, 0, NULL);

  mModelPick = 0;
  mModelTop  = 0;
}

/* 枚举所有 SimpleFileSystem 卷：每个卷先扫 \KERNEL 等内核镜像，再扫
 * \boot\grub 下的 *.dtb，汇总所有 model。 */
STATIC VOID
ArmdeckModelScan (VOID)
{
  EFI_HANDLE   *H = NULL;
  UINTN         C = 0, i;
  EFI_FILE_INFO *Fi = AllocateZeroPool (0x250);

  if (Fi == NULL) {
    return;
  }
  mModelCount = 0;

  (VOID)ArmdeckSdBringUp ();
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                          &gEfiSimpleFileSystemProtocolGuid,
                                          NULL, &C, &H)) ||
      (H == NULL)) {
    FreePool (Fi);
    return;
  }

  ArmdeckLog ("[ABL] model: %u fs handles\n", (UINT32)C);
  for (i = 0; i < C; i++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
    EFI_FILE_PROTOCOL               *Root = NULL, *Dir = NULL;

    if (EFI_ERROR (gBS->HandleProtocol (H[i], &gEfiSimpleFileSystemProtocolGuid,
                                        (VOID **)&Fs)) ||
        (Fs == NULL)) {
      continue;
    }
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root)) || (Root == NULL)) {
      continue;
    }

    ArmdeckModelScanKernel (Root);
    if (!EFI_ERROR (Root->Open (Root, &Dir, L"\\boot\\grub",
                                EFI_FILE_MODE_READ, 0)) &&
        (Dir != NULL)) {
      for (;;) {
        UINTN              Sz = 0x250;
        EFI_FILE_PROTOCOL *F = NULL;
        VOID              *Buf;
        UINTN              BS;

        ZeroMem (Fi, 0x250);
        if (EFI_ERROR (Dir->Read (Dir, &Sz, Fi)) || (Sz == 0)) {
          break;
        }
        if ((Fi->Attribute & EFI_FILE_DIRECTORY) != 0) {
          continue;
        }
        if (!ArmdeckModelEndsDtb (Fi->FileName)) {
          continue;
        }
        if (EFI_ERROR (Dir->Open (Dir, &F, Fi->FileName, EFI_FILE_MODE_READ,
                                  0)) ||
            (F == NULL)) {
          continue;
        }
        BS = (UINTN)Fi->FileSize;
        if (BS != 0) {
          Buf = AllocatePool (BS);
          if (Buf != NULL) {
            UINTN RS = BS;
            if (!EFI_ERROR (F->Read (F, &RS, Buf)) && (RS != 0)) {
              ArmdeckModelAddFromDtb (Buf, RS);
            }
            FreePool (Buf);
          }
        }
        F->Close (F);
      }
      Dir->Close (Dir);
    }
    Root->Close (Root);
  }

  FreePool (Fi);
  FreePool (H);
  ArmdeckLog ("[ABL] model: found %u models\n", mModelCount);
}

STATIC VOID
ArmdeckModelPaint (OPTION_MENU_INFO *OptionMenuInfo)
{
  UINT32  i, Rows = 0, Vis;
  BOOLEAN En = ArmdeckMenuLangIsEnglish ();

  if ((mModelCount != 0) && (mModelTop >= mModelCount)) {
    mModelTop = 0;
  }
  Vis = (mModelCount > mModelTop) ? (mModelCount - mModelTop) : 0;
  if (Vis > ARMDECK_MODEL_ROWS) {
    Vis = ARMDECK_MODEL_ROWS;
  }

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_MODEL;

  SetMenuMsgInfo (&mModelMenu[Rows++],
                  En ? "\xE2\x80\x8B" "Select Model" : "选择机型",
                  BIG_FACTOR, BGR_CYAN, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&mModelMenu[Rows++], "____________________", COMMON_FACTOR,
                  BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);

  if (mModelCount == 0) {
    SetMenuMsgInfo (&mModelMenu[Rows++],
                    En ? "\xE2\x80\x8B" "  (no model found)"
                       : "未找到机型文件",
                    COMMON_FACTOR, BGR_YELLOW, BGR_BLACK, COMMON, 0, NOACTION);
  } else {
    for (i = 0; i < Vis; i++) {
      UINT32 Mi = mModelTop + i;
      SetMenuMsgInfo (&mModelMenu[Rows++], mModelNames[Mi], COMMON_FACTOR,
                      (Mi == mModelPick) ? BGR_GREEN : BGR_WHITE, BGR_BLACK,
                      OPTION_ITEM, 0, ARMDECK_MODEL_PICK);
    }
    {
      CHAR8 Pg[32];
      AsciiSPrint (Pg, sizeof (Pg), "  [%u-%u/%u]", mModelTop + 1,
                   mModelTop + Vis, mModelCount);
      SetMenuMsgInfo (&mModelMenu[Rows++], Pg, COMMON_FACTOR, BGR_SILVER,
                      BGR_BLACK, COMMON, 0, NOACTION);
    }
  }

  SetMenuMsgInfo (&mModelMenu[Rows++], En ? "\xE2\x80\x8B" "> Back" : "> 返回",
                  COMMON_FACTOR, BGR_WHITE, BGR_BLACK, OPTION_ITEM, 0,
                  ARMDECK_BACK);

  /* 参照 ArmdeckEspBrowse.c：超长行截断，纯 ASCII 行补全角空格让高亮整行。 */
  {
    UINT32 MaxChars = GetMaxFontCount () / GetFontScaleFactor (COMMON_FACTOR);

    for (i = 0; i < Rows; i++) {
      BOOLEAN NonAscii = FALSE;
      UINT8  *Ptr = (UINT8 *)mModelMenu[i].Msg;
      UINTN   Len;

      while (*Ptr != 0) {
        if (*Ptr >= 0x80) {
          NonAscii = TRUE;
          break;
        }
        Ptr++;
      }
      Len = AsciiStrLen (mModelMenu[i].Msg);
      if ((mModelMenu[i].Attribute == OPTION_ITEM) && (MaxChars >= 4) &&
          (Len > MaxChars)) {
        mModelMenu[i].Msg[MaxChars - 2] = '.';
        mModelMenu[i].Msg[MaxChars - 1] = '.';
        mModelMenu[i].Msg[MaxChars] = 0;
        Len = MaxChars;
      }
      if (!NonAscii && ((Len + 4) < MAX_MSG_SIZE)) {
        AsciiStrnCatS (mModelMenu[i].Msg, MAX_MSG_SIZE, "\xe3\x80\x80", 4);
      }
    }
  }

  ArmdeckMenuDraw (OptionMenuInfo, mModelMenu, Rows, NULL);
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_MODEL;
  OptionMenuInfo->Info.TimeoutTime = 0;
  OptionMenuInfo->Info.OptionIndex =
      (mModelPick >= mModelTop) ? (mModelPick - mModelTop) : 0;
  (VOID)ArmdeckMenuHighlightSelection (OptionMenuInfo);
}

VOID
ArmdeckModelShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  CHAR8  Sel[ARMDECK_MODEL_NAME];
  UINT32 i;

  ArmdeckModelScan ();
  ArmdeckModelGetSelected (Sel, sizeof (Sel));
  mModelPick = 0;
  for (i = 0; i < mModelCount; i++) {
    if (AsciiStrCmp (mModelNames[i], Sel) == 0) {
      mModelPick = i;
    }
  }
  mModelTop = 0;
  if (mModelPick >= ARMDECK_MODEL_ROWS) {
    mModelTop = mModelPick - ARMDECK_MODEL_ROWS + 1;
  }
  ArmdeckModelPaint (OptionMenuInfo);
}

VOID
ArmdeckModelScroll (OPTION_MENU_INFO *OptionMenuInfo, INTN Delta)
{
  if (mModelCount == 0) {
    return;
  }
  if (Delta < 0) {
    mModelPick = (mModelPick == 0) ? (mModelCount - 1) : (mModelPick - 1);
  } else {
    mModelPick = (mModelPick + 1) % mModelCount;
  }
  if (mModelPick < mModelTop) {
    mModelTop = mModelPick;
  }
  if (mModelPick >= (mModelTop + ARMDECK_MODEL_ROWS)) {
    mModelTop = mModelPick - ARMDECK_MODEL_ROWS + 1;
  }
  ArmdeckModelPaint (OptionMenuInfo);
}

VOID
ArmdeckModelPickAction (OPTION_MENU_INFO *OptionMenuInfo)
{
  UINT32 Index = OptionMenuInfo->Info.OptionIndex;
  UINT32 Vis;

  Vis = (mModelCount > mModelTop) ? (mModelCount - mModelTop) : 0;
  if (Vis > ARMDECK_MODEL_ROWS) {
    Vis = ARMDECK_MODEL_ROWS;
  }

  if (Index >= Vis) {
    return;
  }
  mModelPick = mModelTop + Index;
  ArmdeckModelSave (mModelNames[mModelPick]);
  ArmdeckLog ("[ABL] model: selected '%a'\n", mModelNames[mModelPick]);
  VerifiedBootMenuRedrawMenu (OptionMenuInfo);
}
