/** @file ArmdeckInfo.c
  最小移植的「系统信息」页：显示处理器 / 序列号 / 平台 / 设备状态 / 安全启动 /
  校验启动 / 启动方式 / 内存 / 显示 / ABL 版本 / 内部存储 / SD 卡 / 上一步骤 /
  上一步日志。（SD 卡容量走 ArmdeckSdBringUp() + mSdXblBytes；不含 RPMh 供电。）
**/
#include "AutoGen.h"
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Board.h>
#include <Library/DebugLib.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/ArmdeckCjkFontSmall.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckFatFs.h>
#include <Library/ArmdeckUninstall.h>
#include <Library/ArmdeckSettings.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/VerifiedBoot.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/EFIDisplayUtils.h>
#include <libfdt.h>
#include <Uefi.h>

/* 构建 tag：__DATE__/__TIME__ 在增量构建中会被复用，单靠它们不可信，
 * 因此用固定 tag 标识构建来源；每次发版递增。 */
#define ARMDECK_BUILD_TAG "v1.0.1"
#define INFO_LINE_COUNT   55

/* b485: 系统信息页可能装不下（小屏 / 17 行全显示），改用滚动窗口。行数组和它
 * 指向的字符串缓冲区必须是静态的：滚动时只重画，不重算（重算会再触发一次
 * SD bring-up，很慢）。 */
STATIC ARMDECK_UI_INFO_ROW mInfoRows[INFO_LINE_COUNT];
STATIC UINT32              mInfoRowCount;
STATIC UINT32              mInfoTop;
STATIC UINT32              mInfoVisible;
STATIC CHAR8               mInfoTitle[64];
/* 临时诊断版（不升版本号）：SD 卡每个分区一行。 */
STATIC CHAR8               mSdPartName[12][20];
STATIC CHAR8               mSdPartVal[12][40];
STATIC CHAR8               mIntName[24][40];
STATIC CHAR8               mIntVal[24][40];

/* 构建 tag 的唯一出口：主菜单的设备信息卡也用它，避免把 tag 复制到别处
 * （构建脚本只会改写本文件里的 ARMDECK_BUILD_TAG 这一行）。 */
CONST CHAR8 *
ArmdeckInfoBuildTag (VOID)
{
  return ARMDECK_BUILD_TAG;
}

STATIC CHAR8 *
InfoAvbName (VOID)
{
  switch (GetAVBVersion ()) {
  case AVB_1:
    return "AVB 1.0";
  case AVB_2:
    return "AVB 2.0";
  case AVB_LE:
    return "AVB LE";
  default:
    return "NO_AVB";
  }
}

STATIC VOID
InfoFormatCapacity (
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

/* 内部存储 = 所有非可移除、非逻辑分区的 BlockIo 容量之和。 */
/* 内置存储总容量。
 *
 * b484: 只统计"内置盘"——以前把所有非可移动、非分区的 BlockIo 都加起来，而
 * Odin3 的 SD 卡在 DevicePath 里认成 SD、RemovableMedia 却是 FALSE，于是卡
 * 的容量被算进"内部存储"。另外有些 XBL 只给分区句柄、没有整盘句柄，那时
 * 退回把内置盘的分区加起来（有整盘句柄时不用分区和，避免重复累加）。 */
STATIC UINT64
InfoInternalStorage (VOID)
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count = 0;
  UINTN       i;
  UINT64      Whole = 0;
  UINT64      Partitioned = 0;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                          &gEfiBlockIoProtocolGuid, NULL,
                                          &Count, &Handles)) ||
      (Handles == NULL)) {
    return 0;
  }

  for (i = 0; i < Count; i++) {
    EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;
    UINT32                  Kind;
    UINT64                  Bytes;

    if (EFI_ERROR (gBS->HandleProtocol (
            Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) ||
        (Bio == NULL) || (Bio->Media == NULL)) {
      continue;
    }

    Kind = ArmdeckSdDeviceKind (Handles[i]);
    if ((Kind == ARMDECK_BLK_USB) || (Kind == ARMDECK_BLK_SD) ||
        Bio->Media->RemovableMedia) {
      continue;
    }

    Bytes = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
    if (Bio->Media->LogicalPartition) {
      Partitioned += Bytes;
    } else {
      Whole += Bytes;
    }
  }

  FreePool (Handles);
  return (Whole != 0) ? Whole : Partitioned;
}

/* 面板/显示诊断：DisplayUtils 协议 + 显示 DT 的 panel 节点 rotation + 面板配置变量。
 * 用于判断"原生左右旋"能否自动适配（读 DT rotation 还是按面板名查表）。 */
STATIC VOID
InfoPanelDiag (
  OUT CHAR8  *LineDu,
  IN  UINTN   DuSz,
  OUT CHAR8  *LinePanel,
  IN  UINTN   PnSz,
  OUT CHAR8  *LineCfg,
  IN  UINTN   CfSz
  )
{
  EFI_STATUS                   Status;
  EfiQcomDisplayUtilsProtocol *Du = NULL;
  UINT64                       DtAddr = 0;
  UINT32                       Sz;
  INT32                        Off;
  VOID                        *Fdt;
  BOOLEAN                      Got = FALSE;

  AsciiStrCpyS (LineDu, DuSz, "n/a");
  AsciiStrCpyS (LinePanel, PnSz, "n/a");
  AsciiStrCpyS (LineCfg, CfSz, "-");

  Status = gBS->LocateProtocol (&gQcomDisplayUtilsProtocolGuid, NULL,
                                (VOID **)&Du);
  if (EFI_ERROR (Status) || (Du == NULL)) {
    AsciiStrCpyS (LineDu, DuSz, "no DisplayUtils");
    return;
  }

  Sz = sizeof (DtAddr);
  Status = Du->DisplayUtilsGetProperty (EFI_DISPLAY_UTILS_DEVICE_TREE_ADDR,
                                        (VOID *)&DtAddr, &Sz);
  AsciiSPrint (LineDu, DuSz, "rev=0x%x dt=0x%Lx", (UINT32)Du->Revision, DtAddr);

  Fdt = (VOID *)(UINTN)DtAddr;
  if (!EFI_ERROR (Status) && (DtAddr != 0) && (fdt_check_header (Fdt) == 0)) {
    for (Off = fdt_next_node (Fdt, -1, NULL); Off >= 0;
         Off = fdt_next_node (Fdt, Off, NULL)) {
      INT32         Len = 0;
      CONST UINT32 *Rot = fdt_getprop (Fdt, Off, "rotation", &Len);
      if ((Rot != NULL) && (Len >= 4)) {
        CONST CHAR8 *Comp = fdt_getprop (Fdt, Off, "compatible", &Len);
        AsciiSPrint (LinePanel, PnSz, "%a r=%u",
                     (Comp != NULL) ? Comp : "?",
                     (UINT32)fdt32_to_cpu (Rot[0]));
        Got = TRUE;
        break;
      }
    }
    if (!Got) {
      AsciiStrCpyS (LinePanel, PnSz, "no rotation node");
    }
  } else {
    AsciiStrCpyS (LinePanel, PnSz, "no/bad DT");
  }

  {
    UINTN Cs = CfSz;
    if (EFI_ERROR (gRT->GetVariable ((CHAR16 *)L"DisplayPanelConfiguration",
                                     &gQcomTokenSpaceGuid, NULL, &Cs, LineCfg)) ||
        (Cs == 0)) {
      AsciiStrCpyS (LineCfg, CfSz, "-");
    }
    LineCfg[CfSz - 1] = '\0';
  }
}

/* 临时诊断版：按分区引导扇区猜文件系统（只看 magic，不做挂载）。
 * FAT12/16/32 看 0x36/0x52，exFAT 看 0x03，ext4 看 0x438 的 0xEF53，
 * f2fs 看 0x400，btrfs 看 0x10000+0x40 的 "_BHRfS_M"。 */
STATIC VOID
SdFsName (
  IN  EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN  UINT32                  Lba512,
  OUT CHAR8                  *Out,
  IN  UINTN                   Size
  )
{
  UINT8   Buf[4096];
  UINT32  Bs;
  UINT32  Shift;
  UINT16  M16 = 0;
  UINT32  M32 = 0;

  AsciiStrCpyS (Out, Size, "?");
  if ((Bio == NULL) || (Bio->Media == NULL)) {
    return;
  }
  Bs = Bio->Media->BlockSize;
  if ((Bs < 512) || (Bs > sizeof (Buf))) {
    return;
  }
  Shift = Bs / 512;

  if (EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId, Lba512 / Shift, Bs,
                                  Buf))) {
    AsciiStrCpyS (Out, Size, "read?");
    return;
  }

  if (CompareMem (Buf + 0x03, "EXFAT   ", 8) == 0) {
    AsciiStrCpyS (Out, Size, "exFAT");
    return;
  }
  if ((CompareMem (Buf + 0x36, "FAT", 3) == 0) ||
      (CompareMem (Buf + 0x52, "FAT", 3) == 0)) {
    if (CompareMem (Buf + 0x52, "FAT32", 5) == 0) {
      AsciiStrCpyS (Out, Size, "FAT32");
    } else if (CompareMem (Buf + 0x36, "FAT16", 5) == 0) {
      AsciiStrCpyS (Out, Size, "FAT16");
    } else if (CompareMem (Buf + 0x36, "FAT12", 5) == 0) {
      AsciiStrCpyS (Out, Size, "FAT12");
    } else {
      AsciiStrCpyS (Out, Size, "FAT?");
    }
    return;
  }

  CopyMem (&M16, Buf + 0x438, 2);
  if (M16 == 0xEF53) {
    AsciiStrCpyS (Out, Size, "ext4");
    return;
  }
  CopyMem (&M32, Buf + 0x400, 4);
  if (M32 == 0xF2F52010) {
    AsciiStrCpyS (Out, Size, "f2fs");
    return;
  }

  if (!EFI_ERROR (Bio->ReadBlocks (
          Bio, Bio->Media->MediaId, (UINT64)(Lba512 / Shift) + (0x10000 / Bs),
          Bs, Buf)) &&
      (CompareMem (Buf + 0x40, "_BHRfS_M", 8) == 0)) {
    AsciiStrCpyS (Out, Size, "btrfs");
    return;
  }
}

/* b485: 重画系统信息页。滚动时只重画，不重算内容（重算会再跑一次 SD
 * bring-up，最坏 1.5 s）。 */
STATIC VOID
ArmdeckInfoPaint (VOID)
{
  BOOLEAN      En = ArmdeckMenuLangIsEnglish ();
  CONST CHAR8 *Footer;
  UINT32       Vis;

  Footer = En ? "VOL scroll  POWER back" : "音量:滚动  电源:返回";
  Vis = ArmdeckUiInfoShowWindow (mInfoTitle, mInfoRows, mInfoRowCount,
                                 mInfoTop, Footer);
  mInfoVisible = Vis;
  if (Vis == 0) {
    mInfoTop = 0;
  } else if (mInfoTop > (mInfoRowCount - Vis)) {
    mInfoTop = mInfoRowCount - Vis;
  }
}

/* b485: 音量键滚动。首尾环绕，和菜单列表一致。 */
VOID
ArmdeckInfoScroll (INTN Delta)
{
  UINT32 MaxTop;

  if ((mInfoVisible == 0) || (mInfoRowCount <= mInfoVisible)) {
    return;
  }
  MaxTop = mInfoRowCount - mInfoVisible;
  if (Delta < 0) {
    mInfoTop = (mInfoTop == 0) ? MaxTop : (mInfoTop - 1);
  } else {
    mInfoTop = (mInfoTop >= MaxTop) ? 0 : (mInfoTop + 1);
  }
  ArmdeckInfoPaint ();
}

VOID
ArmdeckInfoShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  BOOLEAN             En = ArmdeckMenuLangIsEnglish ();
  STATIC CHAR8        Serial[32];
  STATIC CHAR8        Platform[32];
  CHAR8               DeviceType[16] = { 0 };
  CHAR8               SocName[48]    = { 0 };
  CHAR8               ChipId[24]     = { 0 };
  STATIC CHAR8        SocText[80];
  STATIC CHAR8        RamStr[32];
  STATIC CHAR8        Disp[40];
  STATIC CHAR8        AblVer[64];
  STATIC CHAR8        Storage[32];
  STATIC CHAR8        SdBuf[32];
  STATIC CHAR8        SdReadTxt[32];
  STATIC CHAR8        SdPartTxt[40];
  STATIC CHAR8        Step[96];
  STATIC CHAR8        LastLog[192];
  STATIC CHAR8        DuL[64];
  STATIC CHAR8        PnL[96];
  STATIC CHAR8        CfL[96];
  STATIC CHAR8        SlotText[8];
  Slot                CurSlot;
  UINT32              Width  = 0;
  UINT32              Height = 0;
  UINT32              ExtraRow;

  Serial[0]   = '\0';
  SlotText[0] = '_';
  SlotText[1] = 'a';
  SlotText[2] = '\0';

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_INFO;

  if (EFI_ERROR (BoardSerialNum (Serial, sizeof (Serial)))) {
    AsciiStrCpyS (Serial, sizeof (Serial), "unknown");
  }
  BoardHwPlatformName (Platform, sizeof (Platform));
  if (Platform[0] == '\0') {
    AsciiStrCpyS (Platform, sizeof (Platform), "unknown");
  }
  GetRootDeviceType (DeviceType, sizeof (DeviceType));
  if (DeviceType[0] == '\0') {
    AsciiStrCpyS (DeviceType, sizeof (DeviceType), "unknown");
  }
  BoardSocMarketingName (SocName, sizeof (SocName));
  if (SocName[0] == '\0') {
    AsciiStrCpyS (SocName, sizeof (SocName), "unknown");
  }
  BoardChipIdString (ChipId, sizeof (ChipId));
  if ((ChipId[0] != '\0') && (AsciiStrCmp (ChipId, SocName) != 0)) {
    AsciiSPrint (SocText, sizeof (SocText), "%a (%a)", SocName, ChipId);
  } else {
    AsciiStrCpyS (SocText, sizeof (SocText), SocName);
  }

  {
    UINT64 Ram = 0;

    if (EFI_ERROR (GetDdrSize (&Ram)) || (Ram == 0)) {
      AsciiStrCpyS (RamStr, sizeof (RamStr), "unknown");
    } else if (Ram >= (1ULL << 30)) {
      AsciiSPrint (RamStr, sizeof (RamStr), "%u GB",
                   (UINT32)((Ram + (1ULL << 29)) >> 30));
    } else {
      AsciiSPrint (RamStr, sizeof (RamStr), "%u MB", (UINT32)(Ram >> 20));
    }

    ArmdeckGetDisplayResolution (&Width, &Height);
    if ((Width != 0) && (Height != 0)) {
      AsciiSPrint (Disp, sizeof (Disp), "%u x %u", Width, Height);
    } else {
      AsciiStrCpyS (Disp, sizeof (Disp), "unknown");
    }
  }

  AsciiSPrint (AblVer, sizeof (AblVer), "%a %a %a", ARMDECK_BUILD_TAG,
               __DATE__, __TIME__);

  {
    UINT64 Internal = InfoInternalStorage ();

    if (Internal > 0) {
      InfoFormatCapacity (Internal, Storage, sizeof (Storage));
    } else {
      AsciiStrCpyS (Storage, sizeof (Storage), "unknown");
    }
  }

  {
    UINT64      SdBytes;
    CHAR8       SdCap[24];
    CONST CHAR8 *FixVar;
    UINT32      SavedTries;

    /* SD 卡容量 = 整卡字节数。先唤醒固件 SD 驱动；没插卡或驱动没绑定时
     * mSdXblBytes 为 0，显示 unknown。
     * b484: 这里原来只给 5 轮（250ms）。慢一点的卡在开机那次 bring-up 里没
     * 完成初始化时，就要等到进过「浏览分区文件」(30 轮) 才有容量 —— 现在
     * 没确认到卡就给满 30 轮；已经确认过则 ArmdeckSdBringUp() 立即返回。
     * b483: 尾随 fix<patched>/<sites><A|B> —— 一眼看出 ACMD41 补丁有没有打上
     * （sites=0 = 两套特征码都没匹配）。 */
    SavedTries      = mSdBringUpTries;
    mSdBringUpTries = mSdConfirmed ? 5 : 30;
    (VOID)ArmdeckSdBringUp ();
    mSdBringUpTries = SavedTries;
    SdBytes = mSdXblBytes;
    FixVar  = (mSdFixVarB != 0) ? "B" : ((mSdFixVarA != 0) ? "A" : "");
    if (SdBytes > 0) {
      InfoFormatCapacity (SdBytes, SdCap, sizeof (SdCap));
    } else {
      AsciiStrCpyS (SdCap, sizeof (SdCap), "unknown");
    }
    AsciiSPrint (SdBuf, sizeof (SdBuf), "%a f%u/%u%a", SdCap, mSdFixPatched,
                 mSdFixSites, FixVar);
  }

  /* b492: SD 卡的两项硬诊断 —— 每次进系统信息页都能看到，不用进子菜单。
   *   读块：块设备到底能不能读（sig=aa55 说明 LBA0 是引导扇区/MBR）；
   *   分区：分区表解析出几个、FatFs 能挂上几个（superfloppy 记 none）。 */
  {
    UINT8   Sec[512];
    UINT32  Sig;

    if ((mSdXblBlockIo == NULL) || !mSdConfirmed) {
      AsciiStrCpyS (SdReadTxt, sizeof (SdReadTxt), "no card");
    } else if (!EFI_ERROR (ArmdeckSdReadBlocks (0, 0, 1, Sec))) {
      Sig = (UINT32)Sec[510] | ((UINT32)Sec[511] << 8);
      AsciiSPrint (SdReadTxt, sizeof (SdReadTxt), "ok sig=%04x %02x%02x%02x",
                   Sig, Sec[0], Sec[1], Sec[2]);
    } else {
      AsciiSPrint (SdReadTxt, sizeof (SdReadTxt), "read fail %u", mSdBlkFail);
    }
  }

  {
    ARMDECK_PART_INFO Parts[24];
    UINT32            N;
    UINT32            i;
    UINT32            Ok = 0;

    if ((mSdXblBlockIo == NULL) || !mSdConfirmed) {
      AsciiStrCpyS (SdPartTxt, sizeof (SdPartTxt), "-");
    } else {
      N = ArmdeckCollectPartitions (mSdXblBlockIo, Parts, ARRAY_SIZE (Parts));
      if (N == 0) {
        /* 没有分区表：superfloppy，直接按整盘 LBA 0 挂一次。 */
        if (!EFI_ERROR (ArmdeckFatFsMountAt (ARMDECK_FATFS_ESP_DRIVE,
                                             mSdXblBlockIo, 0))) {
          Ok = 1;
        }
        AsciiSPrint (SdPartTxt, sizeof (SdPartTxt), "none sf=%u", Ok);
      } else {
        for (i = 0; i < N; i++) {
          if (!EFI_ERROR (ArmdeckFatFsMountAt (ARMDECK_FATFS_ESP_DRIVE,
                                               mSdXblBlockIo,
                                               Parts[i].StartLba))) {
            Ok++;
          }
        }
        AsciiSPrint (SdPartTxt, sizeof (SdPartTxt), "pt%u ok%u d%u x%u", N, Ok,
                     mSdDiskTotal, mSdDiskSd);
      }
    }
  }

  {
    UINT32 LastStep  = 0;
    UINT64 LastValue = 0;
    CHAR8  LastMsg[MAX_MSG_SIZE] = { 0 };

    (VOID)LastValue;
    ArmdeckLogGetStatus (&LastStep, &LastValue, LastMsg, sizeof (LastMsg));
    AsciiSPrint (Step, sizeof (Step), "%a (%u)", ArmdeckStepName (LastStep),
                 LastStep);
    AsciiStrCpyS (LastLog, sizeof (LastLog),
                  (LastMsg[0] != '\0') ? LastMsg : "-");
  }

  InfoPanelDiag (DuL, sizeof (DuL), PnL, sizeof (PnL), CfL, sizeof (CfL));

  CurSlot = GetCurrentSlotSuffix ();
  if ((CurSlot.Suffix[0] == L'b') ||
      ((CurSlot.Suffix[0] == L'_') && (CurSlot.Suffix[1] == L'b')))
    SlotText[1] = 'b';

  mInfoRows[0].Label  = En ? "CPU" : "处理器";
  mInfoRows[0].Value  = SocText;
  mInfoRows[1].Label  = En ? "Serial" : "序列号";
  mInfoRows[1].Value  = Serial;
  mInfoRows[2].Label  = En ? "Platform" : "平台";
  mInfoRows[2].Value  = Platform;
  mInfoRows[3].Label  = En ? "Device state" : "设备状态";
  mInfoRows[3].Value  = IsUnlocked () ? (En ? "Unlocked" : "已解锁")
                                 : (En ? "Locked" : "已锁定");
  mInfoRows[4].Label  = En ? "Secure boot" : "安全启动";
  mInfoRows[4].Value  = IsSecureBootEnabled () ? (En ? "Enabled" : "已启用")
                                          : (En ? "Disabled" : "已禁用");
  mInfoRows[5].Label  = En ? "Verified boot" : "校验启动";
  mInfoRows[5].Value  = InfoAvbName ();
  mInfoRows[6].Label  = En ? "Active slot" : "启动槽位";
  mInfoRows[6].Value  = SlotText;
  mInfoRows[7].Label  = En ? "Memory" : "内存";
  mInfoRows[7].Value  = RamStr;
  mInfoRows[8].Label  = En ? "Display" : "显示";
  mInfoRows[8].Value  = Disp;
  mInfoRows[9].Label  = En ? "ABL" : "ABL 版本";
  mInfoRows[9].Value  = AblVer;
  mInfoRows[10].Label = En ? "Internal storage" : "内部存储";
  mInfoRows[10].Value = Storage;
  mInfoRows[11].Label = En ? "SD card" : "SD 卡";
  mInfoRows[11].Value = SdBuf;
  mInfoRows[12].Label = En ? "Last step" : "上一步骤";
  mInfoRows[12].Value = Step;
  mInfoRows[13].Label = En ? "Last log" : "上一步日志";
  mInfoRows[13].Value = LastLog;
  mInfoRows[14].Label = En ? "Display DU" : "显示DU";
  mInfoRows[14].Value = DuL;
  mInfoRows[15].Label = En ? "Panel" : "面板";
  mInfoRows[15].Value = PnL;
  mInfoRows[16].Label = En ? "Panel var" : "面板变量";
  mInfoRows[16].Value = CfL;
  mInfoRows[17].Label = En ? "SD read" : "SD 块读";
  mInfoRows[17].Value = SdReadTxt;
  mInfoRows[18].Label = En ? "SD part" : "SD 分区";
  mInfoRows[18].Value = SdPartTxt;

  /* 临时诊断版：SD 卡上所有分区（不论文件系统），一行一个。 */
  ExtraRow = 19;
  {
    ARMDECK_PART_INFO Parts[24];
    UINT32            N  = 0;
    UINT32            i;
    UINT32            Row = ExtraRow;

    ZeroMem (mSdPartName, sizeof (mSdPartName));
    ZeroMem (mSdPartVal, sizeof (mSdPartVal));

    if ((mSdXblBlockIo != NULL) && mSdConfirmed) {
      N = ArmdeckCollectPartitions (mSdXblBlockIo, Parts, ARRAY_SIZE (Parts));
      if (N == 0) {
        SdFsName (mSdXblBlockIo, 0, mSdPartVal[0], sizeof (mSdPartVal[0]));
        AsciiStrCpyS (mSdPartName[0], sizeof (mSdPartName[0]), "SD whole");
        mInfoRows[Row].Label = mSdPartName[0];
        mInfoRows[Row].Value = mSdPartVal[0];
        Row++;
      } else {
        for (i = 0; (i < N) && (i < 12) && (Row < INFO_LINE_COUNT);
             i++, Row++) {
          CHAR8 Cap[16];
          CHAR8 Fs[12];

          SdFsName (mSdXblBlockIo, Parts[i].StartLba, Fs, sizeof (Fs));
          InfoFormatCapacity ((UINT64)Parts[i].Sectors * 512U, Cap,
                              sizeof (Cap));
          AsciiSPrint (mSdPartName[i], sizeof (mSdPartName[i]), "P%u @%uM",
                       i + 1,
                       (UINT32)(((UINT64)Parts[i].StartLba * 512) >> 20));
          AsciiSPrint (mSdPartVal[i], sizeof (mSdPartVal[i]), "%a %a", Cap, Fs);
          mInfoRows[Row].Label = mSdPartName[i];
          mInfoRows[Row].Value = mSdPartVal[i];
        }
      }
      ExtraRow = Row;
    }
  }

  /* 临时诊断版：内置存储（非 SD/USB）分区一览。 */
  {
    EFI_HANDLE            *H = NULL;
    UINTN                  C = 0;
    UINTN                  i;
    UINT32                 D  = 0;
    UINT32                 Lp = 0;
    UINT32                 Row = ExtraRow;
    UINT32                 Slot = 0;

    ZeroMem (mIntName, sizeof (mIntName));
    ZeroMem (mIntVal, sizeof (mIntVal));

    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                             &gEfiBlockIoProtocolGuid, NULL,
                                             &C, &H)) &&
        (H != NULL)) {
      for (i = 0; i < C; i++) {
        EFI_BLOCK_IO_PROTOCOL *Bio = NULL;
        UINT32                 Kind;

        if (EFI_ERROR (gBS->HandleProtocol (H[i], &gEfiBlockIoProtocolGuid,
                                            (VOID **)&Bio)) ||
            (Bio == NULL) || (Bio->Media == NULL) ||
            !Bio->Media->MediaPresent) {
          continue;
        }
        Kind = ArmdeckSdDeviceKind (H[i]);
        if ((Kind == ARMDECK_BLK_USB) || (Kind == ARMDECK_BLK_SD) ||
            Bio->Media->RemovableMedia) {
          continue;
        }
        if (Bio->Media->LogicalPartition) {
          Lp++;
        } else {
          D++;
        }
      }

      AsciiStrCpyS (mIntName[0], sizeof (mIntName[0]), "INT disk");
      AsciiSPrint (mIntVal[0], sizeof (mIntVal[0]), "d%u lp%u", D, Lp);
      mInfoRows[Row].Label = mIntName[0];
      mInfoRows[Row].Value = mIntVal[0];
      Row++;
      Slot = 1;

      /* 用卸载页那套 GPT 枚举：能读出名字的就是我们那套 CFW 盘的分区。 */
      {
        ARMDECK_INTERNAL_PART Parts[ARMDECK_PART_MAX];
        UINT32                N;
        UINT32                j;

        N = ArmdeckListInternalParts (Parts, ARRAY_SIZE (Parts));
        AsciiStrCpyS (mIntName[Slot], sizeof (mIntName[Slot]), "INT gpt");
        AsciiSPrint (mIntVal[Slot], sizeof (mIntVal[Slot]), "n%u", N);
        mInfoRows[Row].Label = mIntName[Slot];
        mInfoRows[Row].Value = mIntVal[Slot];
        Row++;
        Slot++;

        for (j = 0; (j < N) && (Slot < 24) && (Row < INFO_LINE_COUNT); j++,
             Slot++, Row++) {
          CHAR8 Cap[16];

          InfoFormatCapacity (Parts[j].Bytes, Cap, sizeof (Cap));
          AsciiSPrint (mIntName[Slot], sizeof (mIntName[Slot]), "G%u %a", j + 1,
                       Parts[j].Name);
          AsciiSPrint (mIntVal[Slot], sizeof (mIntVal[Slot]), "%a", Cap);
          mInfoRows[Row].Label = mIntName[Slot];
          mInfoRows[Row].Value = mIntVal[Slot];
        }
      }
      FreePool (H);
    }
  }

  AsciiStrCpyS (mInfoTitle, sizeof (mInfoTitle), En ? "System Info" : "系统信息");
  mInfoRowCount = ARRAY_SIZE (mInfoRows);
  mInfoTop      = 0;
  ArmdeckInfoPaint ();

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_INFO;
  OptionMenuInfo->Info.TimeoutTime = 0;
  OptionMenuInfo->Info.OptionNum   = 0;
}
