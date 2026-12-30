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
#include "AutoGen.h"
#include <Protocol/BlockIo.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/ArmdeckGamepad.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckSettings.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BootImage.h>
#include <Library/DebugLib.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckUiRender.h>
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
/* b415: 窗口滚动的局部重绘（应用上下文消费）。 */
STATIC BOOLEAN       mModelRepaintRequested;
STATIC UINT32        mModelLastTop;
STATIC UINT32        mModelLastSel;
/* b415: 模型窗口行数 = 列表能放下的行数 - 1（底部「返回」占一行）。 */
STATIC UINT32        mModelVisible = ARMDECK_MODEL_ROWS;
STATIC MENU_MSG_INFO mModelMenu[ARMDECK_MODEL_MAX + 4];
STATIC EFI_GUID      mModelGuid = { 0x882f8c2b, 0x9646, 0x435f,
                                    { 0x8d, 0xe5, 0xf2, 0x08, 0xff, 0x80, 0xc1, 0xbd } };

STATIC VOID ArmdeckModelAdd (CONST CHAR8 *Model);
STATIC VOID ArmdeckModelSave (CONST CHAR8 *Model);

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

STATIC EFI_BLOCK_IO_PROTOCOL *
ModelFindPart (
  IN CONST CHAR16 *Name
  )
{
  UINT32 Lun, j;
  for (Lun = 0; Lun < GetMaxLuns (); Lun++) {
    for (j = 0; (j < Ptable[Lun].MaxHandles) && (j < MAX_NUM_PARTITIONS); j++) {
      EFI_PARTITION_ENTRY *Pe = NULL;
      if (EFI_ERROR (gBS->HandleProtocol (Ptable[Lun].HandleInfoList[j].Handle,
                                          &gEfiPartitionRecordGuid, (VOID **)&Pe)) ||
          (Pe == NULL)) continue;
      if (StrCmp ((CHAR16 *)Name, Pe->PartitionName) == 0) {
        return Ptable[Lun].HandleInfoList[j].BlkIo;
      }
    }
  }
  return NULL;
}

STATIC BOOLEAN
ModelMapProject (CONST CHAR8 *Proj, CHAR8 *Out, UINTN Size)
{
  if (AsciiStrStr (Proj, "Odin3") != NULL) {
    AsciiStrCpyS (Out, Size, (AsciiStrStr (Proj, "Portal") != NULL) ?
                  "AYN Odin 3 Portal" : "AYN Odin 3");
    return TRUE;
  }
  return FALSE;
}

STATIC BOOLEAN
ModelDetectFromPart (
  IN  CONST CHAR16 *PartName,
  OUT CHAR8        *Out,
  IN  UINTN         Size
  )
{
  EFI_BLOCK_IO_PROTOCOL *Bio;
  UINT8 *Buf, *Probe;
  CONST UINTN Chunk = 1024 * 1024;
  UINT64 Total, Off = 0;
  UINTN Carried = 0;
  CHAR8 Proj[32];

  Bio = ModelFindPart (PartName);
  if ((Bio == NULL) || (Bio->Media == NULL) || (Bio->Media->BlockSize == 0)) {
    return FALSE;
  }
  Total = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
  Buf = AllocatePool (Chunk + 256);
  if (Buf == NULL) {
    return FALSE;
  }
  while (Off < Total && Out[0] == '\0') {
    UINTN ReadLen = (UINTN)((Total - Off > Chunk) ? Chunk : (Total - Off));
    UINTN ScanLen, i;
    if (EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId,
                                    Off / Bio->Media->BlockSize,
                                    ReadLen, Buf + Carried))) {
      break;
    }
    ScanLen = Carried + ReadLen;
    for (i = 0; i + 4 < ScanLen && Out[0] == '\0'; i++) {
      if (Buf[i] >= 0x20 && Buf[i] <= 0x7E &&
          (i == 0 || !(Buf[i-1] >= 0x20 && Buf[i-1] <= 0x7E))) {
        UINTN st = i, en = i;
        while (en < ScanLen && Buf[en] >= 0x20 && Buf[en] <= 0x7E) {
          en++;
        }
        if (en - st >= 8 && en - st < 200) {
          CHAR8 Tmp[200];
          UINTN n = en - st;
          CopyMem (Tmp, Buf + st, n);
          Tmp[n] = '\0';
          Probe = (UINT8 *)AsciiStrStr (Tmp, "eng.");
          if (Probe == NULL) {
            Probe = (UINT8 *)AsciiStrStr (Tmp, "odel=");
            if (Probe != NULL) Probe += 5;
          } else {
            Probe += 4;
          }
          if (Probe != NULL) {
            UINTN k = 0;
            while (Probe[k] && Probe[k] != '.' && Probe[k] != ':' &&
                   Probe[k] != '!' && Probe[k] != ' ' &&
                   k < sizeof (Proj) - 1) {
              Proj[k] = (CHAR8)Probe[k];
              k++;
            }
            Proj[k] = '\0';
            (VOID)ModelMapProject (Proj, Out, Size);
          }
        }
        i = en;
      }
    }
    if (ScanLen > 256) {
      CopyMem (Buf, Buf + ScanLen - 256, 256);
      Carried = 256;
    } else {
      Carried = ScanLen;
    }
    Off += ReadLen;
  }
  FreePool (Buf);
  return (Out[0] != '\0');
}

BOOLEAN
ArmdeckModelDetectInternal (OUT CHAR8 *Out, IN UINTN Size)
{
  static CONST CHAR16 *Names[] = {
    L"init_boot_a", L"vendor_boot_a", L"init_boot_b", L"vendor_boot_b"
  };
  UINTN i;

  if ((Out == NULL) || (Size == 0)) {
    return FALSE;
  }
  Out[0] = '\0';
  for (i = 0; i < ARRAY_SIZE (Names) && Out[0] == '\0'; i++) {
    (VOID)ModelDetectFromPart (Names[i], Out, Size);
  }
  return (Out[0] != '\0');
}

VOID
ArmdeckModelGetSelectedNv (CHAR8 *Out, UINTN Size)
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
    Buf[ARMDECK_MODEL_NAME - 1] = '\0';
    AsciiStrCpyS (Out, Size, Buf);
  }
}

VOID
ArmdeckModelGetSelected (CHAR8 *Out, UINTN Size)
{
  if ((Out == NULL) || (Size == 0)) {
    return;
  }
  ArmdeckModelGetSelectedNv (Out, Size);

  /* b483: NV 读不到（或为空）时用 misc 兜底副本。部分 XBL 的变量服务不落盘，
   * 只靠 NV 会让「每次开机都要重选机型」。 */
  if (Out[0] == '\0') {
    (VOID)ArmdeckSettingsLoadModel (Out, Size);
  }
  if (Out[0] == '\0') {
    if (ArmdeckModelDetectInternal (Out, Size)) {
      ArmdeckModelSave (Out);
      ArmdeckLog ("[ABL] model: auto detected '%a'\n", Out);
    }
  }
}

STATIC VOID
ArmdeckModelSave (CONST CHAR8 *Model)
{
  EFI_STATUS Status;

  Status = gRT->SetVariable (
      L"ArmdeckModel", &mModelGuid,
      EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
          EFI_VARIABLE_RUNTIME_ACCESS,
      AsciiStrLen (Model) + 1, (VOID *)Model);
  if (EFI_ERROR (Status)) {
    /* b483: 以前这里是 (VOID)，NV 写失败完全看不出来。 */
    ArmdeckLog ("[ABL] model: nv save '%a' -> 0x%x\n", Model,
                (UINT32)Status);
    DEBUG ((DEBUG_WARN, "ArmdeckModel: nv set '%a' -> %r\n", Model, Status));
  }

  /* b483: misc 兜底副本。NV 不落盘的机器靠它才能在重启后记住机型。 */
  if (ArmdeckSettingsSaveModel (Model)) {
    ArmdeckLog ("[ABL] model: misc saved '%a'\n", Model);
  } else {
    ArmdeckLog ("[ABL] model: misc save failed\n");
  }
}

VOID
ArmdeckModelSetSelected (IN CONST CHAR8 *Model)
{
  if ((Model != NULL) && (Model[0] != '\0')) {
    ArmdeckModelSave (Model);
  }
}

VOID
ArmdeckModelClearSelected (VOID)
{
  /* 用写入时同一个 mModelGuid 删除（DataSize = 0 即删除），避免与调用方使用
   * 的 GUID 漂移；再清内存选中态（列表本身进页时重扫，无需在此清）。 */
  (VOID)gRT->SetVariable (L"ArmdeckModel", &mModelGuid, 0, 0, NULL);

  /* b483: misc 兜底副本也要清，否则「还原默认」之后读取仍会命中旧机型。 */
  (VOID)ArmdeckSettingsSaveModel ("");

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
  ArmdeckGamepadReload ();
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

  /* 没有扫到 ROCKNIX 的 \KERNEL / \boot\grub\*.dtb 时，使用本 ABL 支持的
   * 全部机型全名兜底。名字必须和 DTS 的 model 完全一致，引导才能匹配 DTB。 */
  if (mModelCount == 0) {
    static CONST CHAR8 *AllModels[] = {
      "AYANEO Pocket Air Mini", "Konkr Pocket Advance (BW03)",
      "AYN Odin 3", "AYN Odin 3 Portal", "AYN Odin 2", "AYN Odin 2 Portal",
      "AYN Odin 2 Mini", "AYN Thor", "AYANEO Pocket ACE", "AYANEO Pocket DMG",
      "AYANEO Pocket DS", "AYANEO Pocket EVO", "AYANEO Pocket S 1K",
      "AYANEO Pocket S 2K", "AYANEO Pocket S Mini", "Retroid Pocket 6",
      "Retroid Pocket 6 TOP-DPAD", "Retroid Pocket Nova",
      "AYANEO Pocket S2 (Pro)", "KONKR Pocket FIT", "KONKR Pocket FIT Elite",
      "AYN Thor Lite", "MANGMI Air Y Pro", "MANGMI Pocket Max",
      "Retroid Pocket 5", "Retroid Pocket 5 Visionox", "Retroid Pocket Flip2",
      "Retroid Pocket Flip2 Visionox", "Retroid Pocket Mini",
      "Retroid Pocket Mini V2",
    };
    UINTN mi;
    for (mi = 0; mi < ARRAY_SIZE (AllModels); mi++) {
      ArmdeckModelAdd (AllModels[mi]);
    }
  }

  ArmdeckLog ("[ABL] model: found %u models\n", mModelCount);
}

/* b415: 按实际可用高度重算模型窗口行数（预留底部「返回」一行）。 */
STATIC VOID
ArmdeckModelUpdateVisible (VOID)
{
  UINT32 Cap = ArmdeckUiListCapacity (ARMDECK_UI_PX_TITLE, 0);

  if (Cap > 1) {
    Cap--;
  }
  if (Cap < 1) {
    Cap = 1;
  }
  mModelVisible = Cap;
}

STATIC VOID
ArmdeckModelPaint (OPTION_MENU_INFO *OptionMenuInfo)
{
  UINT32  i, Rows = 0, Vis;
  BOOLEAN En = ArmdeckMenuLangIsEnglish ();

  ArmdeckModelUpdateVisible ();
  if ((mModelCount != 0) && (mModelTop >= mModelCount)) {
    mModelTop = 0;
  }
  Vis = (mModelCount > mModelTop) ? (mModelCount - mModelTop) : 0;
  if (Vis > mModelVisible) {
    Vis = mModelVisible;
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
                      BGR_WHITE, BGR_BLACK, OPTION_ITEM, 0,
                      ARMDECK_MODEL_PICK);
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

  {
    ARMDECK_UI_MENU Cfg;
    CHAR8           Title[128];
    CHAR8           Desc[192];
    UINT32          Sel = (mModelPick >= mModelTop) ? (mModelPick - mModelTop)
                                                    : 0;

    ArmdeckUiTextClean (mModelMenu[0].Msg, Title, sizeof (Title), FALSE, TRUE);
    if (mModelCount == 0) {
      AsciiSPrint (Desc, sizeof (Desc),
                   En ? "No \\boot\\grub\\*.dtb found on the SD card."
                      : "SD 卡上没有找到 \\boot\\grub\\*.dtb。");
    } else {
      AsciiSPrint (Desc, sizeof (Desc),
                   En ? "%u model(s); Vol selects, Power confirms."
                      : "共 %u 个机型；音量键选择，电源键确认。",
                   mModelCount);
    }
    ZeroMem (&Cfg, sizeof (Cfg));
    Cfg.Title       = Title;
    Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
    Cfg.Footer      = En ? "VOL  Select    POWER  Confirm"
                         : "音量键 选择    电源键 确认";
    Cfg.PageDesc    = Desc;
    Cfg.DescHeading = En ? "Info" : "说明";
    Cfg.Selection   = Sel;
    (VOID)ArmdeckUiMenuShow (OptionMenuInfo, mModelMenu, Rows, &Cfg);
    mModelRepaintRequested = FALSE;
    mModelLastTop = mModelTop;
    mModelLastSel = Sel;
    /* b415: 机型列表也是预切片窗口，滚动条只覆盖 0..Vis-1 行。 */
    ArmdeckUiScrollBarFor (0, Vis, mModelCount, mModelTop);
  }

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_MODEL;
  OptionMenuInfo->Info.TimeoutTime = 0;
  OptionMenuInfo->Info.OptionIndex =
      (mModelPick >= mModelTop) ? (mModelPick - mModelTop) : 0;
}

VOID
ArmdeckModelShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  CHAR8  Sel[ARMDECK_MODEL_NAME];
  UINT32 i;

  ArmdeckModelScan ();
  ArmdeckModelUpdateVisible ();
  ArmdeckModelGetSelected (Sel, sizeof (Sel));
  mModelPick = 0;
  for (i = 0; i < mModelCount; i++) {
    if (AsciiStrCmp (mModelNames[i], Sel) == 0) {
      mModelPick = i;
    }
  }
  mModelTop = 0;
  if (mModelPick >= mModelVisible) {
    mModelTop = mModelPick - mModelVisible + 1;
  }
  ArmdeckModelPaint (OptionMenuInfo);
}

VOID
ArmdeckModelScroll (OPTION_MENU_INFO *OptionMenuInfo, INTN Delta)
{
  UINT32 Sel;

  if (mModelCount == 0) {
    return;
  }
  /* 可选项 = 机型列表 + 底部「返回」；mModelPick == mModelCount 表示返回。 */
  {
    UINT32 Total = mModelCount + 1;

    if (Delta < 0) {
      mModelPick = (mModelPick == 0) ? (Total - 1) : (mModelPick - 1);
    } else {
      mModelPick = (mModelPick + 1) % Total;
    }
  }
  if (mModelPick < mModelTop) {
    mModelTop = mModelPick;
  }
  if (mModelPick >= (mModelTop + mModelVisible)) {
    mModelTop = mModelPick - mModelVisible + 1;
  }

  /* b415: 通知里只改内存状态；绘制交给应用上下文。OptionIndex 同步，电源键
   * 的选择不会错位。 */
  Sel = (mModelPick >= mModelTop) ? (mModelPick - mModelTop) : 0;
  if (OptionMenuInfo != NULL) {
    OptionMenuInfo->Info.OptionIndex = Sel;
  }
  mModelRepaintRequested = TRUE;
  /* b416: 同 ESP —— 行/窗口在按键通知里同步重画（主菜单同款安全路径）。 */
  ArmdeckModelServiceRepaint ();
}

/* b415: 应用上下文消费机型滚动请求：同窗口只重画两行；跨窗口重建窗口标签后
 * 只重画可见列表窗口 + 滚动条。header/说明卡不动。 */
VOID
ArmdeckModelServiceRepaint (VOID)
{
  UINT32 Sel;
  UINT32 i;
  UINT32 Vis;

  if (!mModelRepaintRequested) {
    return;
  }
  mModelRepaintRequested = FALSE;
  if (mModelCount == 0) {
    return;
  }

  Vis = (mModelCount > mModelTop) ? (mModelCount - mModelTop) : 0;
  if (Vis > mModelVisible) {
    Vis = mModelVisible;
  }
  Sel = (mModelPick >= mModelTop) ? (mModelPick - mModelTop) : 0;

  if (mModelTop != mModelLastTop) {
    for (i = 0; i < Vis; i++) {
      ArmdeckUiSetRow (i, mModelNames[mModelTop + i],
                       ArmdeckUiAccent (BGR_WHITE));
    }
    ArmdeckUiRedrawListWindow (Sel);
    mModelLastTop = mModelTop;
  } else {
    ArmdeckUiHighlightRows (mModelLastSel, Sel);
  }
  ArmdeckUiScrollBarFor (0, Vis, mModelCount, mModelTop);
  mModelLastSel = Sel;
}

VOID
ArmdeckModelPickAction (OPTION_MENU_INFO *OptionMenuInfo)
{
  UINT32 Index = OptionMenuInfo->Info.OptionIndex;
  UINT32 Vis;

  Vis = (mModelCount > mModelTop) ? (mModelCount - mModelTop) : 0;
  if (Vis > mModelVisible) {
    Vis = mModelVisible;
  }

  if (Index >= Vis) {
    return;
  }
  mModelPick = mModelTop + Index;
  ArmdeckModelSave (mModelNames[mModelPick]);
  ArmdeckGamepadReload ();
  ArmdeckLog ("[ABL] model: selected '%a'\n", mModelNames[mModelPick]);
  VerifiedBootMenuRedrawMenu (OptionMenuInfo);
}
