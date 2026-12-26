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
#include <Library/ArmdeckCjkFont.h>
#include <Library/ArmdeckCjkFontSmall.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckSettings.h>
#include <Library/VerifiedBoot.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/EFIDisplayUtils.h>
#include <libfdt.h>
#include <Uefi.h>

/* 构建 tag：__DATE__/__TIME__ 在增量构建中会被复用，单靠它们不可信，
 * 因此用固定 tag 标识构建来源；每次发版递增。 */
#define ARMDECK_BUILD_TAG "b381"
#define INFO_LINE_COUNT   17

/* 英文行补这个零宽空格：让 DrawMenu 把纯 ASCII 行也交给 CJK 渲染路径，
 * 与中文行同字体、同高亮整行宽度。 */
#define ARMDECK_NON_ASCII_MARK "\xE2\x80\x8B"

STATIC MENU_MSG_INFO mInfoMenu[INFO_LINE_COUNT + 3];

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
STATIC UINT64
InfoInternalStorage (VOID)
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count = 0;
  UINTN       i;
  UINT64      Total = 0;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                          &gEfiBlockIoProtocolGuid, NULL,
                                          &Count, &Handles)) ||
      (Handles == NULL)) {
    return 0;
  }

  for (i = 0; i < Count; i++) {
    EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;

    if (EFI_ERROR (gBS->HandleProtocol (
            Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) ||
        (Bio == NULL) || (Bio->Media == NULL)) {
      continue;
    }
    if (Bio->Media->RemovableMedia || Bio->Media->LogicalPartition) {
      continue;
    }
    Total += (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
  }

  FreePool (Handles);
  return Total;
}

STATIC VOID
InfoInitMenu (VOID)
{
  BOOLEAN En = ArmdeckMenuLangIsEnglish ();
  UINT32  i;

  SetMenuMsgInfo (&mInfoMenu[0],
                  En ? ARMDECK_NON_ASCII_MARK "System Info" : "系统信息",
                  BIG_FACTOR, BGR_CYAN, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&mInfoMenu[1], "", COMMON_FACTOR, BGR_WHITE, BGR_BLACK,
                  LINEATION, 0, NOACTION);
  for (i = 0; i < INFO_LINE_COUNT; i++) {
    SetMenuMsgInfo (&mInfoMenu[2 + i], " ", COMMON_FACTOR, BGR_WHITE, BGR_BLACK,
                    COMMON, 0, NOACTION);
  }
  SetMenuMsgInfo (&mInfoMenu[2 + INFO_LINE_COUNT],
                  En ? ARMDECK_NON_ASCII_MARK "> Back" : "> 返回", COMMON_FACTOR,
                  BGR_WHITE, BGR_BLACK, OPTION_ITEM, 0, ARMDECK_BACK);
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

VOID
ArmdeckInfoShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  BOOLEAN    En = ArmdeckMenuLangIsEnglish ();
  CHAR8      Serial[32] = { 0 };
  CHAR8      Platform[32] = { 0 };
  CHAR8      DeviceType[16] = { 0 };
  CHAR8      SocName[48] = { 0 };
  CHAR8      ChipId[24] = { 0 };
  CHAR8      SocText[80] = { 0 };
  CHAR16     Lines[INFO_LINE_COUNT][MAX_MSG_SIZE];
  UINT32     i;
  UINT32     Pos = 0;
  UINT32     Height = 0;
  UINT32     OptionNum = 0;

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_INFO;
  InfoInitMenu ();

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

  UnicodeSPrint (Lines[0], sizeof (Lines[0]),
                 En ? L"CPU: %a" : L"处理器：%a", SocText);
  UnicodeSPrint (Lines[1], sizeof (Lines[1]),
                 En ? L"Serial: %a" : L"序列号：%a", Serial);
  UnicodeSPrint (Lines[2], sizeof (Lines[2]),
                 En ? L"Platform: %a / %a" : L"平台：%a / %a", Platform,
                 DeviceType);
  UnicodeSPrint (Lines[3], sizeof (Lines[3]),
                 En ? L"Device state: %s" : L"设备状态：%s",
                 IsUnlocked () ? (En ? L"Unlocked" : L"已解锁")
                               : (En ? L"Locked" : L"已锁定"));
  UnicodeSPrint (Lines[4], sizeof (Lines[4]),
                 En ? L"Secure boot: %s" : L"安全启动：%s",
                 IsSecureBootEnabled () ? (En ? L"Enabled" : L"已启用")
                                        : (En ? L"Disabled" : L"已禁用"));
  UnicodeSPrint (Lines[5], sizeof (Lines[5]),
                 En ? L"Verified boot: %a" : L"校验启动：%a", InfoAvbName ());
  UnicodeSPrint (Lines[6], sizeof (Lines[6]),
                 En ? L"Boot: EFI chainload" : L"启动：EFI chainload");

  {
    UINT64 Ram = 0;
    CHAR8  RamStr[32] = { 0 };
    UINT32 Width = 0;
    UINT32 Height2 = 0;

    if (EFI_ERROR (GetDdrSize (&Ram)) || (Ram == 0)) {
      AsciiStrCpyS (RamStr, sizeof (RamStr), "unknown");
    } else if (Ram >= (1ULL << 30)) {
      AsciiSPrint (RamStr, sizeof (RamStr), "%u GB",
                   (UINT32)((Ram + (1ULL << 29)) >> 30));
    } else {
      AsciiSPrint (RamStr, sizeof (RamStr), "%u MB", (UINT32)(Ram >> 20));
    }
    UnicodeSPrint (Lines[7], sizeof (Lines[7]),
                   En ? L"Memory: %a" : L"内存：%a", RamStr);

    ArmdeckGetDisplayResolution (&Width, &Height2);
    if ((Width != 0) && (Height2 != 0)) {
      UnicodeSPrint (Lines[8], sizeof (Lines[8]),
                     En ? L"Display: %u x %u" : L"显示：%u x %u", Width,
                     Height2);
    } else {
      UnicodeSPrint (Lines[8], sizeof (Lines[8]),
                     En ? L"Display: unknown" : L"显示：unknown");
    }
  }

  UnicodeSPrint (Lines[9], sizeof (Lines[9]),
                 En ? L"ABL version: %a %a %a" : L"ABL 版本：%a %a %a",
                 ARMDECK_BUILD_TAG, __DATE__, __TIME__);

  {
    UINT64 Internal = InfoInternalStorage ();
    CHAR8  Buf[32] = { 0 };

    if (Internal > 0) {
      InfoFormatCapacity (Internal, Buf, sizeof (Buf));
    } else {
      AsciiStrCpyS (Buf, sizeof (Buf), "unknown");
    }
    UnicodeSPrint (Lines[10], sizeof (Lines[10]),
                   En ? L"Internal storage: %a" : L"内部存储：%a", Buf);
  }

  {
    UINT64 SdBytes;
    CHAR8  SdBuf[32] = { 0 };

    /* SD 卡容量 = 整卡字节数。先（快速，5 轮）唤醒固件 SD 驱动；没插卡或
     * 驱动没绑定时 mSdXblBytes 为 0，显示 unknown。 */
    mSdBringUpTries = 5;
    (VOID)ArmdeckSdBringUp ();
    SdBytes = mSdXblBytes;
    if (SdBytes > 0) {
      InfoFormatCapacity (SdBytes, SdBuf, sizeof (SdBuf));
    } else {
      AsciiStrCpyS (SdBuf, sizeof (SdBuf), "unknown");
    }
    UnicodeSPrint (Lines[11], sizeof (Lines[11]),
                   En ? L"SD card: %a" : L"SD 卡：%a", SdBuf);
  }

  {
    UINT32 LastStep = 0;
    UINT64 LastValue = 0;
    CHAR8  LastMsg[MAX_MSG_SIZE] = { 0 };

    ArmdeckLogGetStatus (&LastStep, &LastValue, LastMsg, sizeof (LastMsg));
    UnicodeSPrint (Lines[12], sizeof (Lines[12]),
                   En ? L"Last step: %a (%u)" : L"上一步骤：%a (%u)",
                   ArmdeckStepName (LastStep), LastStep);
    UnicodeSPrint (Lines[13], sizeof (Lines[13]),
                   En ? L"Last log: %a" : L"上一步日志：%a",
                   (LastMsg[0] != '\0') ? LastMsg : "-");
  }

  {
    CHAR8 DuL[64] = { 0 };
    CHAR8 PnL[96] = { 0 };
    CHAR8 CfL[96] = { 0 };

    InfoPanelDiag (DuL, sizeof (DuL), PnL, sizeof (PnL), CfL, sizeof (CfL));
    UnicodeSPrint (Lines[14], sizeof (Lines[14]),
                   En ? L"Display DU: %a" : L"显示DU：%a", DuL);
    UnicodeSPrint (Lines[15], sizeof (Lines[15]),
                   En ? L"Panel: %a" : L"面板：%a", PnL);
    UnicodeSPrint (Lines[16], sizeof (Lines[16]),
                   En ? L"Panel var: %a" : L"面板变量：%a", CfL);
  }

  ArmdeckCjkFontInit ();

  OptionMenuInfo->Info.MsgInfo = mInfoMenu;

  /* 固定布局：行距写死，不依赖每行绘制返回的高度（那个是 HII 字体报告的行高，
   * 随字体/驱动变化 —— 会导致不同机器行距不一致、甚至溢出）。所有机器相同：
   *   标题(大字 84) → 分隔线 → N 行信息(步长 = 小字高 + 固定留白) → 返回 */
  {
    UINT32 Step = ARMDECK_FONT_SMALL_HEIGHT;
    UINT32 Y = 0;
    UINT32 H = 0;

    mInfoMenu[0].Location = Y;
    (VOID)DrawMenu (&mInfoMenu[0], &H);
    Y += ARMDECK_FONT_HEIGHT;

    mInfoMenu[1].Location = Y;
    (VOID)DrawMenu (&mInfoMenu[1], &H);
    Y += ARMDECK_FONT_SMALL_HEIGHT;

    for (i = 0; i < INFO_LINE_COUNT; i++) {
      mInfoMenu[2 + i].Location = Y + i * Step;
      (VOID)DrawMenu (&mInfoMenu[2 + i], &H);
    }

    mInfoMenu[2 + INFO_LINE_COUNT].Location = Y + INFO_LINE_COUNT * Step;
    (VOID)DrawMenu (&mInfoMenu[2 + INFO_LINE_COUNT], &H);

    OptionMenuInfo->Info.OptionItems[0] = 2 + INFO_LINE_COUNT;
    OptionNum = 1;
    OptionMenuInfo->Info.OptionNum = OptionNum;
    OptionMenuInfo->Info.OptionIndex = 0;
    OptionMenuInfo->Info.TimeoutTime = 0;

    for (i = 0; i < INFO_LINE_COUNT; i++) {
      ArmdeckDrawUtf16Line (Lines[i], 20, mInfoMenu[2 + i].Location, NULL, NULL,
                            NULL, TRUE);
    }

    if (OptionNum > 0) {
      (VOID)UpdateMsgBackground (
          &mInfoMenu[OptionMenuInfo->Info.OptionItems[0]], BGR_BLUE);
    }
  }
}
