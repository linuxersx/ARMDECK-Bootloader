/**
  ESP 浏览器：主菜单「浏览 ESP」进入。列出内置储存与 SD 卡上"可引导"的 FAT 分区（同一套判据），
  可下钻目录、选定 .EFI 文件启动；选中的卷与路径由 BootESP 持久化，
  「启动 ESP」菜单项下次直接用它。

  照抄 ARMDECK 移植版（AYANEO Pocket Ace / SM8550）ArmdeckMenu.c 的浏览器区：
  - 打开页面时唤醒固件 SD 驱动（ArmdeckSdBringUp），然后枚举 SimpleFileSystem
    卷 —— SD 卡分区会以 SFS 卷出现，和内置分区一起列出来；
  - 子目录枚举/读文件在固件 SFS 不靠谱时回退自研 FAT（ArmdeckFat 经
    ArmdeckSdReadBlocks 直读块）；
  - 启动失败时用自研 PE 加载器兜底（XBL 的 LoadImage 不支持 DIR64 重定位）。

  与移植版的差异（SM8750 裁剪）：
  - 进页只拉 SD（ArmdeckSdBringUp），USB 控制器不碰；USB 卷不进列表；
  - RPMh SD 供电（ArmdeckEspPowerSd）已删：SM8550 的 RSC 寄存器基址
    （0x17A20000）与命令数据库布局在 SM8750 上不可用，写错会黑屏；
  - 系统信息页的 ArmdeckScanBlockIo 诊断统计未移植，诊断行用
    mFatFail/mSdBlkFail/mSdXblFatLba/mEspFatStep 代替；
  - ArmdeckLogDumpToSd（日志落 SD）未移植：它依赖 RPMh 供电。

  Copyright (c) 2026. All rights reserved.
**/

#include <Uefi.h>
#include "ArmdeckInternal.h"
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <IndustryStandard/PeImage.h>
#include <PiDxe.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UsbIo.h>
#include <FastbootLib/FastbootCmds.h>
#include <FastbootLib/FastbootMain.h>
#include <Library/ArmLib.h>
#include <Library/ArmdeckDebugRing.h>
#include <Library/ArmdeckEspBrowse.h>
#include <Library/ArmdeckBootLog.h>
#include <Library/ArmdeckBootEntries.h>
#include <Library/ArmdeckFat.h>
#include <Library/ArmdeckFatFs.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckUsbHost.h>
#include <Library/ArmdeckLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BootESP.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/BootImage.h>
#include <Library/BootLinux.h>
#include <Library/VerifiedBoot.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/ArmdeckModel.h>
#include <Guid/Fdt.h>
#include <libfdt.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/VerifiedBootMenu.h>
#include <Library/UpdateDeviceTree.h>
#include <Protocol/EFIRamPartition.h>

#include "FatFs/ff.h"

/* 读取已打开卷根的 FAT 卷标。EFI_FILE_SYSTEM_INFO 里是 UTF-16：可打印 ASCII
 * 原样保留，其它字符（中文卷标等）写成 '?'——小字字体只预烤了 ASCII，画不出任意
 * 汉字，写 '?' 至少能看清位置。首尾空白去掉；读不到或没有卷标时 Out 为空串。 */
STATIC VOID
ArmdeckVolReadLabel (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT CHAR8              *Out,
  IN  UINTN              OutSize
  )
{
  EFI_STATUS            Status;
  UINTN                 Size = 0;
  EFI_FILE_SYSTEM_INFO  *Info = NULL;
  CHAR8                 Tmp[32];
  UINTN                 i = 0;
  UINTN                 Start = 0;
  UINTN                 End = 0;

  if ((Out == NULL) || (OutSize == 0)) {
    return;
  }
  Out[0] = '\0';

  if (Root == NULL) {
    return;
  }

  Status = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &Size, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return;
  }

  Info = AllocateZeroPool (Size);
  if (Info == NULL) {
    return;
  }

  Status = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &Size, Info);
  if (!EFI_ERROR (Status)) {
    UINTN Len = StrLen (Info->VolumeLabel);

    while ((i + 1 < sizeof (Tmp)) && (i < Len)) {
      CHAR16 Ch = Info->VolumeLabel[i];

      Tmp[i] = ((Ch >= 0x20) && (Ch <= 0x7E)) ? (CHAR8)Ch : '?';
      i++;
    }
    Tmp[i] = '\0';

    while ((Start < i) && (Tmp[Start] == ' ')) {
      Start++;
    }
    End = i;
    while ((End > Start) && (Tmp[End - 1] == ' ')) {
      End--;
    }

    if (End > Start) {
      UINTN Copy = End - Start;

      if (Copy >= OutSize) {
        Copy = OutSize - 1;
      }
      CopyMem (Out, Tmp + Start, Copy);
      Out[Copy] = '\0';
    }
  }

  FreePool (Info);
}

/* 从卷的 DevicePath 里取 MEDIA/HARDDRIVE 节点的 PartitionNumber（1 起；MBR 为
 * 1..4，GPT 为 1..N）。取不到返回 0。卷标为空时用它显示 "Part<N>"。 */
STATIC UINT32
ArmdeckVolPartNum (
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Dp;
  EFI_DEVICE_PATH_PROTOCOL  *Node;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid,
                                      (VOID **)&Dp)) ||
      (Dp == NULL)) {
    return 0;
  }

  for (Node = Dp;
       (Node->Type != END_DEVICE_PATH_TYPE) ||
       (Node->SubType != END_ENTIRE_DEVICE_PATH_SUBTYPE);
       Node = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)Node +
              ((UINT16)Node->Length[0] | ((UINT16)Node->Length[1] << 8)))) {
    UINT16 Len = (UINT16)Node->Length[0] | ((UINT16)Node->Length[1] << 8);

    if (Len < sizeof (EFI_DEVICE_PATH_PROTOCOL)) {
      break;
    }

    if ((Node->Type == MEDIA_DEVICE_PATH) &&
        (Node->SubType == MEDIA_HARDDRIVE_DP) &&
        (Len >= sizeof (HARDDRIVE_DEVICE_PATH))) {
      return ((HARDDRIVE_DEVICE_PATH *)Node)->PartitionNumber;
    }
  }

  return 0;
}


/* ------------------------------------------------------------------------ *
 * SD 卡 EFI 浏览器。
 *
 * "从 SD 卡启动"项会为卡上的 FAT 卷（即其 EFI 系统分区）打开目录浏览器。先列出
 * 目录，再列出当前目录中的 .EFI 文件，这样就能手动找到可启动的加载器，而不必
 * 猜一个固定路径。选中目录会进入其中，选中文件会用 FAT 读取器读入并交给
 * LoadImage()/StartImage()，".." 则返回上一层。
 * ------------------------------------------------------------------------ */

/* 面板无需滚动即可显示的行数（主菜单已占用 16）。 */
#define ARMDECK_ESP_ROWS       64
#define ARMDECK_ESP_MENU_MAX   34
#define ARMDECK_ESP_VISIBLE    12
#define ARMDECK_ESP_STACK_MAX  8
#define ARMDECK_ESP_NAME_MAX   64
#define ARMDECK_ESP_VOL_MAX    24
/* 完整路径缓冲区：8 层目录名 + 卷根 + 文件名。 */
#define ARMDECK_ESP_SEL_PATH_MAX  192

/* 浏览器直接运行在固件已安装的 SimpleFileSystem 协议之上——与 BOOTAA64 启动
 * 既有路径完全一致——因此既不接触 SDHCI 寄存器，也不需要
 * 预装 BlockIo/FAT 读取器。进入页面时先给卡槽上电、让固件 SD 驱动识别卡，再把
 * 所有"可引导"的 FAT 分区列出来供用户选择（SD 卡与内置储存同一套判据），
 * 不会因为"取第一个匹配"而选错卷。 */
STATIC EFI_FILE_PROTOCOL *mEspVolRoots[ARMDECK_ESP_VOL_MAX];
STATIC EFI_HANDLE         mEspVolHandles[ARMDECK_ESP_VOL_MAX];
STATIC UINT64             mEspVolBytes[ARMDECK_ESP_VOL_MAX];
STATIC BOOLEAN            mEspVolRemovable[ARMDECK_ESP_VOL_MAX];
STATIC BOOLEAN            mEspVolHasBoot[ARMDECK_ESP_VOL_MAX];
/* 该卷底层根设备的 DevicePath 分类（ARMDECK_BLK_*）：用来在面板上直接看出卷到底
 * 挂在 SD 控制器上，还是内置 UFS/eMMC 上。 */
STATIC UINT32             mEspVolKind[ARMDECK_ESP_VOL_MAX];
/* 卷名：有 FAT 卷标就用它，否则用 "Part<分区号>"。只保留 ASCII，非 ASCII 字符
 * 在采集时已替换为 '?'。 */
STATIC CHAR8              mEspVolLabel[ARMDECK_ESP_VOL_MAX][16];
STATIC UINT32             mEspVolPart[ARMDECK_ESP_VOL_MAX];
STATIC UINT32             mEspVolCount;    /* 可引导的卷数 */
STATIC UINT32             mEspVolPick;     /* 当前选中的卷序号 */
STATIC UINT32             mEspScanned;     /* 1 表示卷已扫描过 */
STATIC UINT32             mEspMounted;     /* 1 表示已选中某个卷 */
STATIC UINT32             mEspScanStatus;  /* 1 无任何卷，2 有卷但无一可引导 */
/* v206: 最近一次"选中文件并启动"的三个阶段结果，用于在页面上把失败点直接显示
 * 出来（以前失败只是静默重绘，看不出卡在哪一步）。 */
/* v207~v209: LoadImage 失败时用它定位原因。 */
STATIC UINT32             mEspBootAttempted;
STATIC UINT32             mEspBootReadStatus;   /* 读文件（固件 or 自研 FAT） */
STATIC UINT32             mEspBootLoadStatus;   /* LoadImage()  */
STATIC UINT32             mEspBootStartStatus;  /* StartImage() */
STATIC UINT32             mEspBootSize;         /* 实际读到的字节数 */
STATIC UINT32             mEspBootSubsys;       /* OptionalHeader.Subsystem */
STATIC UINT32             mEspBootDbgVa;        /* DataDirectory[DEBUG].VirtualAddress */
STATIC UINT32             mEspBootDbgSz;        /* DataDirectory[DEBUG].Size */
STATIC UINT32             mEspBootChars;        /* COFF Characteristics */
STATIC UINT32             mEspBootImageBase;    /* ImageBase 低 32 位 */
STATIC UINT64             mEspBootPeBase;       /* 自研加载器分配的实际基址 */
/* v215: FileDevicePath() 生成的设备路径长度（0 = 构造失败）。LoadImage 拿到
 * 非空 FilePath 才能经 CoreLocateDevicePath 定位 DeviceHandle。 */
STATIC UINT32             mEspBootDevPathLen;

STATIC EFI_FILE_PROTOCOL *mEspDirs[ARMDECK_ESP_STACK_MAX];
STATIC UINT32             mEspDepth;       /* 0 = 所选卷的根目录 */
STATIC UINT64             mEspCardBytes;   /* 所选卷的容量 */
/* mEsp*Names 存"显示名"（有长名用长名），mEsp*ShortNames 存 8.3 短名。
 * 列表显示用显示名，而 Lookup / 读文件一律用短名——自研 FAT 的目录项索引只认 8.3。 */
STATIC CHAR8              mEspDirNames[ARMDECK_ESP_ROWS][ARMDECK_ESP_NAME_MAX];
STATIC CHAR8              mEspDirShortNames[ARMDECK_ESP_ROWS][ARMDECK_ESP_NAME_MAX];
STATIC UINT32             mEspDirCount;
STATIC UINT32             mEspRawCount;    /* 目录里读到的原始条目数 */
STATIC UINT32             mEspSkipCount;   /* 其中被跳过的条目数 */
STATIC CHAR8              mEspFileNames[ARMDECK_ESP_ROWS][ARMDECK_ESP_NAME_MAX];
STATIC CHAR8              mEspFileShortNames[ARMDECK_ESP_ROWS][ARMDECK_ESP_NAME_MAX];
STATIC UINT32             mEspFileCount;
STATIC MENU_MSG_INFO      mArmdeckEspMenu[ARMDECK_ESP_MENU_MAX];
/* 滚动：mEspTop = 条目窗口起点，mEspPick = 光标（条目序号），
 * mEspItemTotal = 条目总数；mEspMenuArg[Row] = 该行对应的卷/目录/文件序号。 */
STATIC UINT32             mEspTop;
STATIC UINT32             mEspPick;
STATIC UINT32             mEspItemTotal;
STATIC UINT32             mEspMenuArg[ARMDECK_ESP_MENU_MAX];
/* b415: 窗口大小按实际可用高度算（不再固定 12 行，避免被渲染器内部再滚一次）。 */
STATIC UINT32             mEspVisible = ARMDECK_ESP_VISIBLE;
/* b415: 预切片窗口的局部重绘（应用上下文消费），不再整页重画。 */
STATIC BOOLEAN            mEspRepaintRequested;
STATIC UINT32             mEspFirstItemRow;   /* 条目块在菜单数组里的起始下标 */
STATIC UINT32             mEspShown;          /* 当前窗口渲染的条目行数 */
STATIC UINT32             mEspLastTop;        /* 上次绘制时的窗口起点 */
STATIC UINT32             mEspLastSel;        /* 上次绘制时的窗口内高亮行 */

/* 当前进入路径上每一层的目录名（下标 1..mEspDepth，下标 0 是卷根，无名字）。
 * 用来把选中的 .efi 拼成完整路径交给 BootEspSetSelection()。 */
STATIC CHAR8              mEspPathNames[ARMDECK_ESP_STACK_MAX][ARMDECK_ESP_NAME_MAX];

/* 列出来的内核镜像 / 描述名（大写；子串匹配）。 */
STATIC CONST CHAR8 *mEspBootNameKeys[] = {
  "KERNEL",      /* KERNEL / kernel.img / KERNEL.MD5 */
  "ZIMAGE",      /* zImage */
  "VMLINUX",     /* vmlinux */
  "VMLINUZ",     /* vmlinuz */
  "INITRD",      /* initrd / initrd.img */
  "INITRAMFS",   /* initramfs */
  "UIMAGE",      /* uImage */
  "FIT.ITB",     /* FIT 镜像 */
  "BOOT.IMG",
};

/* 名字是"可引导"的：.EFI 后缀，或者内核镜像名（KERNEL / zImage / Image /
 * vmlinuz / initrd …）。目录一律另算，不受这里影响。 */
BOOLEAN
ArmdeckEspNameIsKernel (
  IN CONST CHAR8  *Name
  )
{
  UINTN Len = AsciiStrLen (Name);
  CHAR8 Up[ARMDECK_ESP_NAME_MAX];
  UINTN i;

  if (Len == 0) {
    return FALSE;
  }

  AsciiStrCpyS (Up, sizeof (Up), Name);
  for (i = 0; i < Len; i++) {
    if ((Up[i] >= 'a') && (Up[i] <= 'z')) {
      Up[i] = (CHAR8)(Up[i] - 32);
    }
  }

  for (i = 0; i < ARRAY_SIZE (mEspBootNameKeys); i++) {
    if (AsciiStrStr (Up, mEspBootNameKeys[i]) != NULL) {
      return TRUE;
    }
  }

  /* 恰好叫 IMAGE / IMAGE.GZ（子串匹太宽，单独精确判）。 */
  if ((AsciiStrCmp (Up, "IMAGE") == 0) || (AsciiStrCmp (Up, "IMAGE.GZ") == 0)) {
    return TRUE;
  }

  return FALSE;
}

BOOLEAN
ArmdeckEspNameIsEfi (
  IN CONST CHAR8  *Name
  )
{
  UINTN Len = AsciiStrLen (Name);

  /* .EFI 后缀 */
  if ((Len >= 5) && (Name[Len - 4] == '.') &&
      (AsciiStriCmp (Name + Len - 3, "EFI") == 0)) {
    return TRUE;
  }

  /* 内核镜像（KERNEL / zImage / Image / vmlinuz / initrd …）也列出来。 */
  return ArmdeckEspNameIsKernel (Name);
}

/* 把 EFI_FILE_INFO 里的 UTF-16 名字转成 ASCII。名字为空、过长或含非 ASCII
 * 字符（本浏览器只处理 ASCII 名字）时返回 FALSE。 */
STATIC BOOLEAN
ArmdeckEspCopyName (
  IN  CONST CHAR16  *Uni,
  OUT CHAR8         *Name,
  IN  UINTN         Size
  )
{
  UINTN Index;
  UINTN Len = StrLen (Uni);

  if ((Len == 0) || (Len >= Size)) {
    return FALSE;
  }

  for (Index = 0; Index < Len; Index++) {
    if (Uni[Index] > 0x7F) {
      return FALSE;
    }
  }

  return !EFI_ERROR (UnicodeStrToAsciiStrS (Uni, Name, Size));
}

/* 按名字排序，让目录列表的显示顺序稳定（EFI 的读目录顺序不保证）。 */
STATIC VOID
ArmdeckEspSortNames (
  IN OUT CHAR8   Names[][ARMDECK_ESP_NAME_MAX],
  IN OUT CHAR8   ShortNames[][ARMDECK_ESP_NAME_MAX],
  IN     UINT32  Count
  )
{
  UINT32 Index;
  UINT32 Pass;
  CHAR8  Tmp[ARMDECK_ESP_NAME_MAX];

  for (Pass = 0; (Pass + 1) < Count; Pass++) {
    for (Index = 0; (Index + 1) < (Count - Pass); Index++) {
      if (AsciiStriCmp (Names[Index], Names[Index + 1]) > 0) {
        AsciiStrCpyS (Tmp, sizeof (Tmp), Names[Index]);
        AsciiStrCpyS (Names[Index], ARMDECK_ESP_NAME_MAX, Names[Index + 1]);
        AsciiStrCpyS (Names[Index + 1], ARMDECK_ESP_NAME_MAX, Tmp);

        /* 短名数组必须跟着显示名一起换，否则索引错位、下钻/读文件对不上。 */
        AsciiStrCpyS (Tmp, sizeof (Tmp), ShortNames[Index]);
        AsciiStrCpyS (ShortNames[Index], ARMDECK_ESP_NAME_MAX,
                      ShortNames[Index + 1]);
        AsciiStrCpyS (ShortNames[Index + 1], ARMDECK_ESP_NAME_MAX, Tmp);
      }
    }
  }
}

/* 拼出"设备类型:卷标"，再按当前栈深度接上各层目录名，得到一行条目的绝对路径
 * 前缀。例如卷标为 ESP、当前在 \EFI\BOOT 下时得到 "SD:ESP\EFI\BOOT"。
 * 目录模式下 mEspDepth 才是有效深度，卷列表模式下它就是 0（只有前缀）。 */
STATIC VOID
ArmdeckEspPathPrefix (
  OUT CHAR8   *Out,
  IN  UINTN   OutSize,
  IN  UINT32  VolIndex
  )
{
  UINT32 Depth;

  if ((Out == NULL) || (OutSize < 2)) {
    return;
  }
  Out[0] = '\0';

  if (VolIndex >= ARMDECK_ESP_VOL_MAX) {
    return;
  }

  AsciiSPrint (Out, OutSize, "%a:%a", ArmdeckSdKindName (mEspVolKind[VolIndex]),
               mEspVolLabel[VolIndex]);

  for (Depth = 1; Depth <= mEspDepth; Depth++) {
    AsciiStrCatS (Out, OutSize, "\\");
    AsciiStrCatS (Out, OutSize, mEspPathNames[Depth]);
  }
}

/* ------------------------------------------------------------------------ *
 * 自研 FAT 回退：XBL 派发的固件 FAT 驱动只能枚举**卷根目录**，进了子目录后
 * Dir->Read() 一项都不返回（诊断行 t0）。BootESP 用的自研 FAT（ArmdeckFat，
 * 经 ArmdeckSdReadBlocks 直读块）能完整遍历目录树，所以固件枚举为空时改用它。
 * ------------------------------------------------------------------------ */
STATIC ARMDECK_FAT_VOLUME mEspFatVol;
STATIC BOOLEAN            mEspFatMounted = FALSE;
/* 选文件失败时给「启动日志」页常显的一行原因（绕开 ArmdeckLog 的开关 gating）。 */
STATIC CHAR8              mEspFailReason[160] = "";
/* v198: 自研 FAT 回退走到哪一步：0 未试 1 io/lba 不可用 2 Mount 失败
 * 3 路径 Lookup 失败 4 EnumDir 失败 5 成功。 */
STATIC UINT32             mEspFatStep = 0;
/* b365: 当前已挂载自研 FAT 的卷序号（0xFFFFFFFF = 未挂载）。切卷要重挂。 */
STATIC UINT32             mEspFatVolIndex = 0xFFFFFFFF;

/* b470: 不依赖固件 SimpleFileSystem 的自研卷（分区表 + 我们的 FatFs）。
 * 这类卷没有 EFI_FILE_PROTOCOL，浏览/读文件走 FatFs（支持 FAT12/16/32 + exFAT）。 */
STATIC EFI_BLOCK_IO_PROTOCOL *mEspVolBio[ARMDECK_ESP_VOL_MAX];
STATIC UINT32                 mEspVolLba[ARMDECK_ESP_VOL_MAX];   /* 512 字节单位 */
STATIC BOOLEAN                mEspVolRaw[ARMDECK_ESP_VOL_MAX];
STATIC CHAR8                  mEspVolFs[ARMDECK_ESP_VOL_MAX][8];
STATIC UINT32                 mEspVolSerial[ARMDECK_ESP_VOL_MAX];
STATIC UINT32                 mEspFatFsVolIndex = 0xFFFFFFFF;
STATIC UINT32                 mEspSfsCount;
/* b483: A3 探测过的逻辑分区数（诊断行 p<N>）。 */
STATIC UINT32                 mEspLogicalProbes;
STATIC BOOLEAN                mEspFatFsMounted;

/* b365/b382: 按当前选中卷（mEspVolPick）挂载自研 FAT。
 * 一律用**当前卷句柄自己的分区 BlockIo**（LogicalPartition，分区内 LBA 从 0
 * 起）——SD/内置/U 盘都一样。整盘 BlockIo（LogicalPartition=FALSE，LBA 0 是
 * MBR）或句柄根本没有块设备（固件卷 FV）时一律失败：**绝不用 mSdXblBlockIo /
 * mSdXblFatLba 回退去挂别的盘或整盘**，否则会显示别的分区的文件。
 * 固件 FAT 驱动读不了子目录，所以「浏览 ESP」一直是靠这个自研 FAT 列目录 /
 * 读文件的。 */
STATIC BOOLEAN
ArmdeckEspFatMountHandle (
  IN EFI_HANDLE  FsHandle,
  IN UINT32      Key
  )
{
  EFI_BLOCK_IO_PROTOCOL *Bio = NULL;
  UINT32                 Lba;
  EFI_STATUS             Status;

  if (mEspFatMounted && (mEspFatVolIndex == Key)) {
    return TRUE;
  }
  mEspFatMounted = FALSE;

  if (FsHandle == NULL) {
    mEspFatStep = 1;
    return FALSE;
  }

  if (EFI_ERROR (gBS->HandleProtocol (FsHandle,
                                      &gEfiBlockIoProtocolGuid,
                                      (VOID **)&Bio)) ||
      (Bio == NULL) || (Bio->Media == NULL) ||
      (Bio->Media->BlockSize != 512) ||
      !Bio->Media->LogicalPartition) {
    /* 不是"句柄自身的分区级 BlockIo"就失败——绝不回退到整盘 mSdXblBlockIo。 */
    ArmdeckLog ("[ABL] fat: mount: no partition BlockIo (key=%u)\n", Key);
    mEspFatStep = 1;
    return FALSE;
  }

  /* 分区级 BlockIo：LBA 0 = 分区起始（自研 FAT 的簇 LBA 相对分区算）。 */
  Lba = 0;

  ArmdeckSdSetBlockIo (Bio);
  Status = ArmdeckFatMount (0, Lba, &mEspFatVol);
  if (EFI_ERROR (Status)) {
    mEspFatStep = 2;
    return FALSE;
  }
  mEspFatMounted  = TRUE;
  mEspFatVolIndex = Key;
  ArmdeckLog ("[ABL] fat: mounted (key=%u) kind=%u lba=%u\n", Key,
              (UINT32)mEspVolKind[mEspVolPick], Lba);
  return TRUE;
}

STATIC BOOLEAN
ArmdeckEspFatMount (VOID)
{
  if (mEspVolPick >= mEspVolCount) {
    mEspFatStep = 1;
    return FALSE;
  }
  return ArmdeckEspFatMountHandle (mEspVolHandles[mEspVolPick], mEspVolPick);
}

/* 就地转大写（EDK2 BaseLib 不提供 AsciiStrupr）—— ArmdeckFatLookup 只认 8.3
 * 大写名。 */
STATIC VOID
ArmdeckEspUpper (
  IN OUT CHAR8  *Str
  )
{
  for (; *Str != '\0'; Str++) {
    if ((*Str >= 'a') && (*Str <= 'z')) {
      *Str = (CHAR8)(*Str - 'a' + 'A');
    }
  }
}

/* ArmdeckFatEnumDir 回调：把名字按目录/.EFI 分别收进两个列表。显示名优先用
 * LFN 长名，另存一份 8.3 短名供后续 Lookup / 读文件。 */
STATIC BOOLEAN
ArmdeckEspFatEnumCb (
  IN CONST ARMDECK_FAT_ENTRY  *Entry,
  IN VOID                     *Context
  )
{
  CONST CHAR8  *Disp;

  (VOID)Context;

  if (Entry == NULL) {
    return FALSE;
  }

  mEspRawCount++;

  if ((Entry->Name[0] == '.') &&
      ((Entry->Name[1] == '\0') ||
       ((Entry->Name[1] == '.') && (Entry->Name[2] == '\0')))) {
    mEspSkipCount++;
    return FALSE;
  }

  Disp = (Entry->LongName[0] != '\0') ? Entry->LongName : Entry->Name;

  if (Entry->IsDirectory) {
    if (mEspDirCount < ARMDECK_ESP_ROWS) {
      AsciiStrCpyS (mEspDirNames[mEspDirCount], ARMDECK_ESP_NAME_MAX, Disp);
      AsciiStrCpyS (mEspDirShortNames[mEspDirCount], ARMDECK_ESP_NAME_MAX,
                    Entry->Name);
      mEspDirCount++;
    }
  } else if (ArmdeckEspNameIsEfi (Disp)) {
    if (mEspFileCount < ARMDECK_ESP_ROWS) {
      AsciiStrCpyS (mEspFileNames[mEspFileCount], ARMDECK_ESP_NAME_MAX, Disp);
      AsciiStrCpyS (mEspFileShortNames[mEspFileCount], ARMDECK_ESP_NAME_MAX,
                    Entry->Name);
      mEspFileCount++;
    }
  } else {
    mEspSkipCount++;
  }

  return (mEspDirCount + mEspFileCount) >= (ARMDECK_ESP_ROWS * 2);
}

/* 用自研 FAT 列举当前目录（`mEspPathNames[1..mEspDepth]` 指定的路径）。 */
STATIC BOOLEAN
ArmdeckEspListDirViaFat (VOID)
{
  ARMDECK_FAT_ENTRY Ent;
  CHAR8             Name83[ARMDECK_ESP_NAME_MAX];
  UINT32            Cluster;
  UINT32            Depth;
  EFI_STATUS        Status;

  if (!ArmdeckEspFatMount ()) {
    mEspFatStep = 2;
    return FALSE;
  }

  /* 自根簇逐级下钻到当前目录；ArmdeckFatLookup 要的是大写 8.3 名。 */
  Cluster = mEspFatVol.RootCluster;
  for (Depth = 1; Depth <= mEspDepth; Depth++) {
    AsciiStrCpyS (Name83, sizeof (Name83), mEspPathNames[Depth]);
    ArmdeckEspUpper (Name83);

    Status = ArmdeckFatLookup (0, &mEspFatVol, Cluster, Name83, &Ent);
    if (EFI_ERROR (Status) || !Ent.IsDirectory) {
      mEspFatStep = 3;
      return FALSE;
    }
    Cluster = Ent.FirstCluster;
  }

  mEspDirCount  = 0;
  mEspFileCount = 0;
  mEspRawCount  = 0;
  mEspSkipCount = 0;

  Status = ArmdeckFatEnumDir (0, &mEspFatVol, Cluster, ArmdeckEspFatEnumCb,
                              NULL);
  if (EFI_ERROR (Status)) {
    mEspFatStep = 4;
    return FALSE;
  }

  ArmdeckEspSortNames (mEspDirNames, mEspDirShortNames, mEspDirCount);
  ArmdeckEspSortNames (mEspFileNames, mEspFileShortNames, mEspFileCount);
  mEspFatStep = 5;
  return TRUE;
}

/* ------------------------------------------------ FatFs 卷 (b470) */

STATIC BOOLEAN
ArmdeckEspVolumeIsRaw (VOID)
{
  return (mEspVolPick < mEspVolCount) && mEspVolRaw[mEspVolPick];
}

/* 组装 FatFs 路径："9:\dir1\dir2\leaf"。Leaf 可为 NULL/空串。 */
STATIC VOID
ArmdeckEspBuildFatFsPath (
  OUT CHAR8        *Out,
  IN  UINTN         OutSize,
  IN  CONST CHAR8  *Leaf
  )
{
  UINT32 Depth;

  AsciiSPrint (Out, OutSize, "%u:\\", ARMDECK_FATFS_ESP_DRIVE);
  for (Depth = 1; Depth <= mEspDepth; Depth++) {
    AsciiStrCatS (Out, OutSize, mEspPathNames[Depth]);
    AsciiStrCatS (Out, OutSize, "\\");
  }
  if ((Leaf != NULL) && (Leaf[0] != '\0')) {
    AsciiStrCatS (Out, OutSize, Leaf);
  }
}

/* 挂载当前选中的自研卷（固定用 ARMDECK_FATFS_ESP_DRIVE）。 */
STATIC BOOLEAN
ArmdeckEspFatFsMount (VOID)
{
  if (!ArmdeckEspVolumeIsRaw ()) {
    return FALSE;
  }
  if (mEspFatFsMounted && (mEspFatFsVolIndex == mEspVolPick)) {
    return TRUE;
  }
  mEspFatFsMounted = FALSE;
  if (ArmdeckFatFsMountAt (ARMDECK_FATFS_ESP_DRIVE, mEspVolBio[mEspVolPick],
                           mEspVolLba[mEspVolPick]) != EFI_SUCCESS) {
    ArmdeckLog ("[ABL] fatfs: mount vol %u failed\n", mEspVolPick);
    mEspFatStep = 2;
    return FALSE;
  }
  mEspFatFsMounted  = TRUE;
  mEspFatFsVolIndex = mEspVolPick;
  ArmdeckLog ("[ABL] fatfs: mounted vol %u lba=%u\n", mEspVolPick,
              mEspVolLba[mEspVolPick]);
  return TRUE;
}

/* 用 FatFs 列举当前目录（FAT12/16/32 + exFAT）。 */
STATIC BOOLEAN
ArmdeckEspListDirViaFatFs (VOID)
{
  DIR      D;
  FILINFO  Fi;
  FRESULT  Fr;
  CHAR8    Path[ARMDECK_ESP_SEL_PATH_MAX];

  if (!ArmdeckEspFatFsMount ()) {
    return FALSE;
  }

  ArmdeckEspBuildFatFsPath (Path, sizeof (Path), NULL);
  Fr = f_opendir (&D, Path);
  if (Fr != FR_OK) {
    mEspFatStep = 3;
    return FALSE;
  }

  mEspDirCount  = 0;
  mEspFileCount = 0;
  mEspRawCount  = 0;
  mEspSkipCount = 0;

  for (;;) {
    ZeroMem (&Fi, sizeof (Fi));
    Fr = f_readdir (&D, &Fi);
    if ((Fr != FR_OK) || (Fi.fname[0] == '\0')) {
      break;
    }
    mEspRawCount++;
    if ((mEspRawCount & 0x07) == 0) {
      ArmdeckUsbService ();
    }
    if ((AsciiStrCmp (Fi.fname, ".") == 0) ||
        (AsciiStrCmp (Fi.fname, "..") == 0)) {
      mEspSkipCount++;
      continue;
    }
    if ((Fi.fattrib & AM_DIR) != 0) {
      if (mEspDirCount < ARMDECK_ESP_ROWS) {
        AsciiStrCpyS (mEspDirNames[mEspDirCount], ARMDECK_ESP_NAME_MAX,
                      Fi.fname);
        AsciiStrCpyS (mEspDirShortNames[mEspDirCount], ARMDECK_ESP_NAME_MAX,
                      Fi.fname);
        mEspDirCount++;
      }
    } else if (ArmdeckEspNameIsEfi (Fi.fname)) {
      if (mEspFileCount < ARMDECK_ESP_ROWS) {
        AsciiStrCpyS (mEspFileNames[mEspFileCount], ARMDECK_ESP_NAME_MAX,
                      Fi.fname);
        AsciiStrCpyS (mEspFileShortNames[mEspFileCount], ARMDECK_ESP_NAME_MAX,
                      Fi.fname);
        mEspFileCount++;
      }
    } else {
      mEspSkipCount++;
    }
  }

  f_closedir (&D);
  ArmdeckEspSortNames (mEspDirNames, mEspDirShortNames, mEspDirCount);
  ArmdeckEspSortNames (mEspFileNames, mEspFileShortNames, mEspFileCount);
  mEspFatStep = 5;
  return TRUE;
}

/* 用 FatFs 读文件（路径 = 当前目录 + Name）。 */
STATIC EFI_STATUS
ArmdeckEspReadFileViaFatFs (
  IN  CONST CHAR8  *Name,
  OUT VOID         **OutBuf,
  OUT UINTN        *OutSize
  )
{
  FIL      Fil;
  FRESULT  Fr;
  CHAR8    Path[ARMDECK_ESP_SEL_PATH_MAX];
  UINT     Size;
  UINT     Read = 0;
  VOID     *Buf;

  *OutBuf = NULL;
  *OutSize = 0;

  if (!ArmdeckEspFatFsMount ()) {
    return EFI_NOT_READY;
  }

  ArmdeckEspBuildFatFsPath (Path, sizeof (Path), Name);
  Fr = f_open (&Fil, Path, FA_READ);
  if (Fr != FR_OK) {
    return EFI_NOT_FOUND;
  }

  Size = (UINT)f_size (&Fil);
  if ((Size == 0) || (Size > 0x40000000U)) {
    f_close (&Fil);
    return EFI_NOT_FOUND;
  }

  Buf = AllocatePool (Size);
  if (Buf == NULL) {
    f_close (&Fil);
    return EFI_OUT_OF_RESOURCES;
  }

  /* 分块读：内核镜像十几 MB，单次读完会让 fastboot 事件停摆太久。 */
  {
    UINTN Done = 0;

    Fr = FR_OK;
    while (Done < Size) {
      UINT   Chunk = (UINT)((Size - Done) > (1U << 20) ? (1U << 20)
                                                      : (Size - Done));
      UINT   Got = 0;

      ArmdeckUsbService ();
      Fr = f_read (&Fil, (UINT8 *)Buf + Done, Chunk, &Got);
      if ((Fr != FR_OK) || (Got != Chunk)) {
        break;
      }
      Done += Got;
    }
    Read = (UINT)Done;
  }
  f_close (&Fil);
  if ((Fr != FR_OK) || (Read != Size)) {
    FreePool (Buf);
    return EFI_VOLUME_CORRUPTED;
  }

  ArmdeckLog ("[ABL] fatfs: read '%a' %u bytes\n", Path, Size);
  *OutBuf = Buf;
  *OutSize = Size;
  return EFI_SUCCESS;
}

/* 枚举当前栈深度对应的目录，把子目录与 .EFI 文件分别归入 mEspDirNames[] /
 * mEspFileNames[]。"."、".." 以及非 ASCII 名字一律计入跳过数。 */
STATIC VOID
ArmdeckEspListDir (VOID)
{
  EFI_FILE_PROTOCOL *Dir = mEspDirs[mEspDepth];
  UINT8              InfoBuf[sizeof (EFI_FILE_INFO) + 1024];
  EFI_FILE_INFO     *FileInfo;
  CHAR8              Name[ARMDECK_ESP_NAME_MAX];
  UINTN              InfoSize;
  EFI_STATUS         Status;

  mEspDirCount  = 0;
  mEspFileCount = 0;
  mEspRawCount  = 0;
  mEspSkipCount = 0;
  mEspTop       = 0;
  mEspPick      = 0;

  /* b470: 自研枚举的卷没有固件根句柄，直接走 FatFs（FAT + exFAT）。 */
  if (ArmdeckEspVolumeIsRaw ()) {
    (VOID)ArmdeckEspListDirViaFatFs ();
    return;
  }

  /* 优先自研 FAT：它列出的名字一律是 8.3，而进子目录时 Lookup 用的也是同一
   * 份名字，两边一致才能下钻。固件 SFS 在根目录会给出长名（如 "EFI.disabled"、
   * "System Volume Information"），但子目录它列不出内容、必须回退自研 FAT，
   * 长名拿去 8.3 表里查就查不到，表现为进子目录全空。 */
  if (ArmdeckEspListDirViaFat ()) {
    return;
  }

  if (Dir == NULL) {
    return;
  }

  (VOID)Dir->SetPosition (Dir, 0);
  for (;;) {
    InfoSize = sizeof (InfoBuf);
    Status   = Dir->Read (Dir, &InfoSize, InfoBuf);
    if (EFI_ERROR (Status) || (InfoSize < sizeof (EFI_FILE_INFO))) {
      break;
    }

    mEspRawCount++;

    FileInfo = (EFI_FILE_INFO *)InfoBuf;
    if ((FileInfo->FileName[0] == L'.') &&
        ((FileInfo->FileName[1] == L'\0') ||
         ((FileInfo->FileName[1] == L'.') && (FileInfo->FileName[2] == L'\0')))) {
      mEspSkipCount++;
      continue;
    }

    if (!ArmdeckEspCopyName (FileInfo->FileName, Name, sizeof (Name))) {
      mEspSkipCount++;
      continue;
    }

    if ((FileInfo->Attribute & EFI_FILE_DIRECTORY) != 0) {
      if (mEspDirCount < ARMDECK_ESP_ROWS) {
        AsciiStrCpyS (mEspDirNames[mEspDirCount], ARMDECK_ESP_NAME_MAX, Name);
        AsciiStrCpyS (mEspDirShortNames[mEspDirCount], ARMDECK_ESP_NAME_MAX,
                      Name);
        mEspDirCount++;
      }
    } else if (ArmdeckEspNameIsEfi (Name)) {
      if (mEspFileCount < ARMDECK_ESP_ROWS) {
        AsciiStrCpyS (mEspFileNames[mEspFileCount], ARMDECK_ESP_NAME_MAX, Name);
        AsciiStrCpyS (mEspFileShortNames[mEspFileCount], ARMDECK_ESP_NAME_MAX,
                      Name);
        mEspFileCount++;
      }
    } else {
      mEspSkipCount++;
    }

    if ((mEspDirCount + mEspFileCount) >= (ARMDECK_ESP_ROWS * 2)) {
      break;
    }
  }

  /* 固件 FAT 驱动枚举子目录返回空时（XBL 裁剪版只支持路径查找），改用自研
   * FAT 直读块再列一次。根目录固件枚举正常，不需要回退。 */
  if ((mEspRawCount == 0) && (mEspDepth > 0)) {
    if (ArmdeckEspListDirViaFat ()) {
      return;
    }
  }

  ArmdeckEspSortNames (mEspDirNames, mEspDirShortNames, mEspDirCount);
  ArmdeckEspSortNames (mEspFileNames, mEspFileShortNames, mEspFileCount);
}

STATIC BOOLEAN
ArmdeckEspVolExists (
  IN UINT64       Bytes,
  IN CONST CHAR8  *Label
  );

/* b470: 不走固件文件系统，直接按整盘 BlockIo 解析分区表，再用我们的 FatFs
 * （FAT12/16/32 + exFAT）试挂每个分区。挂上就作为"自研卷"加入列表；浏览和读
 * 文件走 ArmdeckEspListDirViaFatFs()/ArmdeckEspReadFileViaFatFs()。 */
STATIC VOID
ArmdeckEspScanRawVolumes (VOID)
{
  EFI_HANDLE  *Handles = NULL;
  UINTN        HandleCount = 0;
  UINTN        Idx;
  UINT32       Pass;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                          &gEfiBlockIoProtocolGuid, NULL,
                                          &HandleCount, &Handles)) ||
      (Handles == NULL)) {
    return;
  }

  for (Pass = 0; Pass < 2; Pass++) {
    for (Idx = 0; (Idx < HandleCount) && (mEspVolCount < ARMDECK_ESP_VOL_MAX);
         Idx++) {
      EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;
      UINT32                  Kind;
      ARMDECK_PART_INFO       Parts[24];
      UINT32                  PartCount;
      UINT32                  j;
      BOOLEAN                 Synth = FALSE;

      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx],
                                          &gEfiBlockIoProtocolGuid,
                                          (VOID **)&Bio)) ||
          (Bio == NULL) || (Bio->Media == NULL) ||
          Bio->Media->LogicalPartition ||
          (!Bio->Media->MediaPresent) || (Bio->Media->BlockSize < 512)) {
        continue;
      }

      Kind = ArmdeckSdDeviceKind (Handles[Idx]);
      if (Kind == ARMDECK_BLK_USB) {
        continue;
      }
      if (((Kind == ARMDECK_BLK_SD) || Bio->Media->RemovableMedia) !=
          (Pass == 0)) {
        continue;
      }

      PartCount = ArmdeckCollectPartitions (Bio, Parts, ARRAY_SIZE (Parts));
      if (PartCount == 0) {
        /* b483: 没有分区表 = "superfloppy"（出厂格式化的 SDXC/exFAT 卡基本都
         * 是这样：引导扇区直接在 LBA 0）。以前这里直接跳过，于是这种卡在
         * "浏览分区文件/启动选项"里完全看不到。合成一个覆盖整盘的伪分区，
         * 交给 FatFs 判断能不能挂上（非 FAT 会在挂载时失败，不会误报）。 */
        UINT64 WholeBlocks = Bio->Media->LastBlock + 1;
        UINT64 WholeBytes  = WholeBlocks * Bio->Media->BlockSize;

        if (WholeBytes < 64ULL * 1024 * 1024) {
          continue;
        }
        Parts[0].StartLba  = 0;
        Parts[0].Sectors   = WholeBytes >> 9;
        Synth              = TRUE;
        PartCount          = 1;
      }
      for (j = 0; (j < PartCount) && (mEspVolCount < ARMDECK_ESP_VOL_MAX); j++) {
        UINT64  Bytes;
        CHAR8   Label[16];
        CHAR8   FsType[8];
        UINT32  Serial = 0;
        BOOLEAN Dup = FALSE;

        if ((Parts[j].StartLba == 0) && !(Synth && (j == 0))) {
          continue;
        }

        /* 先按容量 + 卷标和 A1 已收的卷去重。 */
        Serial = 0;
        ArmdeckReadVolumeLabel (Bio, Parts[j].StartLba, Label, sizeof (Label),
                                FsType, sizeof (FsType), &Serial);
        Bytes = Parts[j].Sectors * 512U;
        if (ArmdeckEspVolExists (Bytes, Label)) {
          Dup = TRUE;
        }
        if (Dup) {
          continue;
        }

        ArmdeckUsbService ();
        if (ArmdeckFatFsMountAt (ARMDECK_FATFS_ESP_DRIVE, Bio,
                                 Parts[j].StartLba) != EFI_SUCCESS) {
          continue;
        }

        mEspVolRoots[mEspVolCount]     = NULL;
        mEspVolHandles[mEspVolCount]   = NULL;
        mEspVolBio[mEspVolCount]       = Bio;
        mEspVolLba[mEspVolCount]       = Parts[j].StartLba;
        mEspVolRaw[mEspVolCount]       = TRUE;
        mEspVolBytes[mEspVolCount]     = Bytes;
        mEspVolRemovable[mEspVolCount] = Bio->Media->RemovableMedia;
        mEspVolHasBoot[mEspVolCount]   = FALSE;
        mEspVolKind[mEspVolCount]      = Kind;
        if (((Kind == ARMDECK_BLK_OTHER) || (Kind == ARMDECK_BLK_UNKNOWN)) &&
            Bio->Media->RemovableMedia) {
          mEspVolKind[mEspVolCount] = ARMDECK_BLK_SD;
        }
        mEspVolPart[mEspVolCount]      = j + 1;
        mEspVolSerial[mEspVolCount]    = Serial;
        if (Label[0] != '\0') {
          AsciiStrCpyS (mEspVolLabel[mEspVolCount],
                        sizeof (mEspVolLabel[mEspVolCount]), Label);
        } else {
          AsciiSPrint (mEspVolLabel[mEspVolCount],
                       sizeof (mEspVolLabel[mEspVolCount]), "Part%u", j + 1);
        }
        if (FsType[0] != '\0') {
          AsciiStrCpyS (mEspVolFs[mEspVolCount],
                        sizeof (mEspVolFs[mEspVolCount]), FsType);
        }

        ArmdeckLog ("[ABL] esp-scan: raw vol %u kind=%a label=%a size=%uMB\n",
                    mEspVolCount,
                    ArmdeckSdKindName (mEspVolKind[mEspVolCount]),
                    mEspVolLabel[mEspVolCount],
                    (UINT32)(mEspVolBytes[mEspVolCount] >> 20));
        mEspVolCount++;
      }
    }
  }

  FreePool (Handles);
}

/* 已收录的卷里有没有同样容量 + 同样卷标的（两遍枚举去重用）。 */
STATIC BOOLEAN
ArmdeckEspVolExists (
  IN UINT64       Bytes,
  IN CONST CHAR8  *Label
  )
{
  UINT32 i;

  for (i = 0; i < mEspVolCount; i++) {
    if (mEspVolBytes[i] != Bytes) {
      continue;
    }
    if ((Label == NULL) || (Label[0] == '\0') ||
        (mEspVolLabel[i][0] == '\0') ||
        (AsciiStrCmp (mEspVolLabel[i], Label) == 0)) {
      return TRUE;
    }
  }
  return FALSE;
}

/* b483: A3 —— 只给"分区"BlockIo、没有整盘句柄的固件。部分 XBL（Odin2P 实测）
 * 只由 PartitionDxe 给每个分区的 BlockIo（LogicalPartition = TRUE），整盘句柄
 * 一个都没有，于是 A2 的 "整盘 → 自己解析分区表" 什么都看不到，内置存储的
 * FAT 分区（efi / modem 等）就一个都不显示。
 *
 * 这里把每个逻辑分区自己当卷（LBA 0 = 分区起点）试挂一次 FatFs；能挂上的才算，
 * 容量 + 卷标去重，不会和 A2/A1 重复。非 FAT 分区挂载失败，静默跳过。 */
STATIC VOID
ArmdeckEspScanLogicalVolumes (VOID)
{
  EFI_HANDLE  *Handles = NULL;
  UINTN        HandleCount = 0;
  UINTN        Idx;

  mEspLogicalProbes = 0;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                          &gEfiBlockIoProtocolGuid, NULL,
                                          &HandleCount, &Handles)) ||
      (Handles == NULL)) {
    return;
  }

  for (Idx = 0; (Idx < HandleCount) && (mEspVolCount < ARMDECK_ESP_VOL_MAX);
       Idx++) {
    EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;
    UINT32                  Kind;
    UINT64                  Bytes;
    CHAR8                   Label[16];
    CHAR8                   FsType[8];
    UINT32                  Serial = 0;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx],
                                        &gEfiBlockIoProtocolGuid,
                                        (VOID **)&Bio)) ||
        (Bio == NULL) || (Bio->Media == NULL) ||
        (!Bio->Media->LogicalPartition) ||
        (!Bio->Media->MediaPresent) || (Bio->Media->BlockSize < 512)) {
      continue;
    }

    Kind = ArmdeckSdDeviceKind (Handles[Idx]);
    if (Kind == ARMDECK_BLK_USB) {
      continue;
    }

    Bytes = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
    if (Bytes < 1ULL * 1024 * 1024) {
      continue;
    }

    ArmdeckReadVolumeLabel (Bio, 0, Label, sizeof (Label), FsType,
                            sizeof (FsType), &Serial);
    if (ArmdeckEspVolExists (Bytes, Label)) {
      continue;
    }
    if (Serial != 0) {
      UINT32 k;
      BOOLEAN Dup = FALSE;

      /* 同一个卷（A2 用 GPT 长度算容量，可能和固件报的差几个扇区）：
       * 卷序列号相同就是同一个 FAT/exFAT 卷。 */
      for (k = 0; k < mEspVolCount; k++) {
        if (mEspVolSerial[k] == Serial) {
          Dup = TRUE;
          break;
        }
      }
      if (Dup) {
        continue;
      }
    }

    mEspLogicalProbes++;
    ArmdeckUsbService ();
    if (ArmdeckFatFsMountAt (ARMDECK_FATFS_ESP_DRIVE, Bio, 0) != EFI_SUCCESS) {
      continue;
    }

    mEspVolRoots[mEspVolCount]     = NULL;
    /* A3 拿到的是"分区 BlockIo"句柄，不是固件 SimpleFileSystem 句柄 ——
     * 这里必须留 NULL（和 A2 自研卷一致），否则 EFI 链式加载会拿一个没有
     * SFS 协议的句柄去 LoadImage。 */
    mEspVolHandles[mEspVolCount]   = NULL;
    mEspVolBio[mEspVolCount]       = Bio;
    mEspVolLba[mEspVolCount]       = 0;
    mEspVolRaw[mEspVolCount]       = TRUE;
    mEspVolBytes[mEspVolCount]     = Bytes;
    mEspVolRemovable[mEspVolCount] = Bio->Media->RemovableMedia;
    mEspVolHasBoot[mEspVolCount]   = FALSE;
    mEspVolKind[mEspVolCount]      = Kind;
    if (((Kind == ARMDECK_BLK_OTHER) || (Kind == ARMDECK_BLK_UNKNOWN)) &&
        Bio->Media->RemovableMedia) {
      mEspVolKind[mEspVolCount] = ARMDECK_BLK_SD;
    }
    mEspVolPart[mEspVolCount]   = ArmdeckVolPartNum (Handles[Idx]);
    mEspVolSerial[mEspVolCount] = Serial;
    if (Label[0] != '\0') {
      AsciiStrCpyS (mEspVolLabel[mEspVolCount],
                    sizeof (mEspVolLabel[mEspVolCount]), Label);
    } else {
      AsciiSPrint (mEspVolLabel[mEspVolCount],
                   sizeof (mEspVolLabel[mEspVolCount]), "Part%u",
                   mEspVolPart[mEspVolCount]);
    }
    if (FsType[0] != '\0') {
      AsciiStrCpyS (mEspVolFs[mEspVolCount], sizeof (mEspVolFs[mEspVolCount]),
                    FsType);
    }

    ArmdeckLog ("[ABL] esp-scan: part vol %u kind=%a label=%a size=%uMB\n",
                mEspVolCount, ArmdeckSdKindName (mEspVolKind[mEspVolCount]),
                mEspVolLabel[mEspVolCount],
                (UINT32)(mEspVolBytes[mEspVolCount] >> 20));
    mEspVolCount++;
  }

  FreePool (Handles);
}

/* b470: 卷枚举两遍，读写全部用我们自己的 FatFs（支持 FAT12/16/32 + exFAT）。
 *   A1 固件 SimpleFileSystem 句柄 → 该句柄自己的分区 BlockIo → FatFs(LBA 0)
 *   A2 整盘 BlockIo → 自己的 GPT/MBR 解析 → 分区 LBA → FatFs
 * 固件的 FAT 驱动只负责"给出分区句柄"，不参与列目录/读文件。 */
STATIC UINT32
ArmdeckEspScanVolumes (VOID)
{
  EFI_HANDLE  *Handles = NULL;
  UINTN        HandleCount = 0;
  UINTN        Idx;
  UINT32       Pass;

  mEspVolCount = 0;
  mEspSfsCount = 0;

  /* b480: A2 先跑（整盘 BlockIo + 自己的 GPT/MBR + FatFs）。它能看到所有
   * FAT/exFAT 分区，不依赖固件 FAT 驱动（EDK2 的 FAT 驱动不支持 exFAT，
   * 只靠 A1 会漏掉 exFAT 分区）。 */
  ArmdeckEspScanRawVolumes ();

  /* A1 随后只做两件事：给 A2 已发现的卷补上固件句柄（EFI 链式加载要用），
   * 以及 A2 一个卷都没有时用固件卷兜底。 */
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                           &gEfiSimpleFileSystemProtocolGuid,
                                           NULL, &HandleCount, &Handles)) &&
      (Handles != NULL)) {
    mEspSfsCount = (UINT32)HandleCount;
    for (Pass = 0; Pass < 2; Pass++) {
      for (Idx = 0; (Idx < HandleCount) && (mEspVolCount < ARMDECK_ESP_VOL_MAX);
           Idx++) {
        EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;
        UINT32                  Kind;
        UINT64                  Bytes;
        UINT32                  Serial = 0;
        UINT32                  k;
        INT32                   Found = -1;
        CHAR8                   Label[16];
        CHAR8                   FsType[8];

        if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx],
                                            &gEfiBlockIoProtocolGuid,
                                            (VOID **)&Bio)) ||
            (Bio == NULL) || (Bio->Media == NULL) ||
            (!Bio->Media->MediaPresent) || (Bio->Media->BlockSize == 0)) {
          continue;
        }

        Kind = ArmdeckSdDeviceKind (Handles[Idx]);
        if (Kind == ARMDECK_BLK_USB) {
          continue;
        }
        if (((Kind == ARMDECK_BLK_SD) || Bio->Media->RemovableMedia) !=
            (Pass == 0)) {
          continue;
        }

        Bytes = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
        ArmdeckReadVolumeLabel (Bio, 0, Label, sizeof (Label), FsType,
                                sizeof (FsType), &Serial);

        for (k = 0; k < mEspVolCount; k++) {
          if ((Serial != 0) && (mEspVolSerial[k] == Serial) &&
              (AsciiStrCmp (mEspVolFs[k], FsType) == 0)) {
            Found = (INT32)k;
            break;
          }
          if ((Serial == 0) && (mEspVolSerial[k] == 0) &&
              (mEspVolBytes[k] == Bytes) &&
              (AsciiStrCmp (mEspVolLabel[k], Label) == 0)) {
            Found = (INT32)k;
            break;
          }
        }

        if (Found >= 0) {
          /* 同一个卷：把固件句柄补上（A2 卷本来没有）。 */
          if (mEspVolHandles[Found] == NULL) {
            mEspVolHandles[Found] = Handles[Idx];
          }
          continue;
        }

        if (mEspVolCount != 0) {
          /* A2 已经给出列表，A1 只负责补句柄，不再加卷（避免重复）。 */
          continue;
        }

        if (ArmdeckFatFsMountAt (ARMDECK_FATFS_ESP_DRIVE, Bio, 0) !=
            EFI_SUCCESS) {
          continue;
        }

        mEspVolRoots[mEspVolCount]     = NULL;
        mEspVolHandles[mEspVolCount]   = Handles[Idx];
        mEspVolBio[mEspVolCount]       = Bio;
        mEspVolLba[mEspVolCount]       = 0;
        mEspVolRaw[mEspVolCount]       = TRUE;
        mEspVolBytes[mEspVolCount]     = Bytes;
        mEspVolRemovable[mEspVolCount] = Bio->Media->RemovableMedia;
        mEspVolHasBoot[mEspVolCount]   = FALSE;
        mEspVolKind[mEspVolCount]      = Kind;
        if (((Kind == ARMDECK_BLK_OTHER) || (Kind == ARMDECK_BLK_UNKNOWN)) &&
            Bio->Media->RemovableMedia) {
          mEspVolKind[mEspVolCount] = ARMDECK_BLK_SD;
        }
        mEspVolPart[mEspVolCount]   = ArmdeckVolPartNum (Handles[Idx]);
        mEspVolSerial[mEspVolCount] = Serial;
        if (Label[0] != '\0') {
          AsciiStrCpyS (mEspVolLabel[mEspVolCount],
                        sizeof (mEspVolLabel[mEspVolCount]), Label);
        } else {
          AsciiSPrint (mEspVolLabel[mEspVolCount],
                       sizeof (mEspVolLabel[mEspVolCount]), "Part%u",
                       mEspVolPart[mEspVolCount]);
        }
        if (FsType[0] != '\0') {
          AsciiStrCpyS (mEspVolFs[mEspVolCount],
                        sizeof (mEspVolFs[mEspVolCount]), FsType);
        }
        mEspVolCount++;
      }
    }
    FreePool (Handles);
  }

  /* b483: A3 —— 没有整盘句柄的机器（Odin2P）：直接试挂逻辑分区。 */
  ArmdeckEspScanLogicalVolumes ();

  return mEspVolCount;
}

/* 关闭当前所选卷上打开的所有子目录句柄（卷根句柄本身由 mEspVolRoots[] 持有，
 * 不在这里关闭）。 */
STATIC VOID
ArmdeckEspCloseStack (VOID)
{
  UINT32 Depth;

  for (Depth = 1; Depth <= mEspDepth; Depth++) {
    if (mEspDirs[Depth] != NULL) {
      mEspDirs[Depth]->Close (mEspDirs[Depth]);
      mEspDirs[Depth] = NULL;
    }
  }

  ZeroMem (mEspPathNames, sizeof (mEspPathNames));
  mEspDepth = 0;
}

/* b382: 失败 / 返回主菜单前的"干净状态"复位：清块设备覆盖、关目录栈、复位
 * STATIC 与显示。目的——失败一次后再进菜单、再操作一切如常（不留脏句柄 /
 * 脏块设备覆盖，也不会把下次浏览挂到别的分区上）。**不碰 NV 里已保存的选定**
 * （BootEspRestoreSelection 只读）。 */
STATIC VOID
ArmdeckEspResetState (VOID)
{
  ArmdeckSdSetBlockIo (NULL);
  ArmdeckEspCloseStack ();
  mEspFatMounted  = FALSE;
  mEspFatVolIndex = 0xFFFFFFFF;
  mEspFatFsMounted = FALSE;
  mEspFatFsVolIndex = 0xFFFFFFFF;
  mEspFatStep     = 0;
  mEspMounted     = 0;
  mEspScanStatus  = 0;
  DrawUIResetDisplay ();
}

/* 进入页面：首次调用时给卡上电、驱动固件 SD 栈并扫描卷；之后只刷新当前视图。
 * 返回值仅供调用方参考。 */
STATIC UINT32
ArmdeckEspOpen (VOID)
{
  /* 每次进入浏览器都清掉上一次的启动诊断。 */
  mEspBootAttempted = 0;
  mEspBootSize      = 0;
  mEspBootSubsys    = 0;
  mEspBootDbgVa     = 0;
  mEspBootDbgSz     = 0;
  mEspBootChars     = 0;
  mEspBootImageBase = 0;
  mEspBootDevPathLen = 0;

  /* 每次进入都重新扫描：首次进来时盘可能还没就绪、或用户刚插上卡，缓存
   * mEspScanned 会让第二次进来认不到盘。同时关掉上一次的目录栈、重置卷状态，
   * 免得第二次进来还停在上次的子目录。 */

  ArmdeckEspCloseStack ();
  mEspScanStatus  = 0;
  mEspVolPick     = 0;
  mEspMounted     = 0;
  mEspFatMounted  = FALSE;
  mEspFatVolIndex = 0xFFFFFFFF;
  mEspFatFsMounted = FALSE;
  mEspFatFsVolIndex = 0xFFFFFFFF;
  mSdBringUpTries = 30;
  (VOID)ArmdeckSdBringUp ();
  /* 进页不碰 USB host（b127 起就不在进页 bring-up；host 只在 BootESP 的
   * SD 读失败回退里按需拉起）。 */

  DrawUIResetDisplay ();
  if (ArmdeckEspScanVolumes () == 0) {
    mEspScanStatus = 1;              /* 没有任何 SimpleFileSystem 卷 */
  }
  mEspScanned = 1;

  if (mEspVolCount == 0) {
    /* 有卷，但一个都不"可引导"。 */
    mEspScanStatus = 2;
  }

  if (mEspMounted != 0) {
    ArmdeckEspListDir ();
    return (mEspDirCount + mEspFileCount);
  }

  return mEspVolCount;
}

/* 选中 mEspVolPick 对应的卷并列出其根目录。 */
STATIC VOID
ArmdeckMenuEspOpenVolume (UINT32 Index)
{
  if (Index >= mEspVolCount) {
    return;
  }
  if (!mEspVolRaw[Index] && (mEspVolRoots[Index] == NULL)) {
    return;
  }

  ArmdeckEspCloseStack ();
  mEspVolPick    = Index;
  mEspMounted    = 1;
  mEspCardBytes  = mEspVolBytes[Index];
  mEspDirs[0]    = mEspVolRoots[Index];
  ArmdeckEspListDir ();
}

STATIC EFI_STATUS ArmdeckMenuEspStartFile (OPTION_MENU_INFO *OptionMenuInfo, IN UINT32 FileIndex);
STATIC VOID ArmdeckEspShowLogPage (OPTION_MENU_INFO *OptionMenuInfo, UINT32 Page);
/* b382: 浏览 ESP 的统一失败出口（显示原因 + 复位干净状态，绝不静默换分区/文件）。 */
STATIC VOID ArmdeckEspFailExit (OPTION_MENU_INFO *OptionMenuInfo, IN CONST CHAR8 *Reason);

/* 为当前视图重绘浏览器：未选卷时列出所有可引导的卷，选中后列出目录内容。
 * 各行依次为：标题、状态行、分隔线、条目，以及末尾的 ".."/"返回"项，这样第一个
 * 可选项就是真实条目。 */
/* b415: 填充 ESP 条目窗口（只写 OPTION_ITEM 行 + mEspMenuArg）。
 * 全页绘制和滚动重排共用；*Rows 是菜单数组写入位置，返回后指向条目块末尾。 */
STATIC VOID
ArmdeckEspFillItems (UINT32 *Rows)
{
  UINT32 D = mEspDirCount, F = mEspFileCount;
  UINT32 Total, k;
  CHAR8  Label[MAX_MSG_SIZE];
  CHAR8  Prefix[MAX_MSG_SIZE];

  if (mEspMounted == 0) {
    Total = mEspVolCount;                     /* 只列卷；返回/重选分区固定底部 */
    if (Total == 0) {
      /* b478: 一个卷都没有时给一行「返回主菜单」，电源键直接可用，
       * 不用再长按（以前整页没有可选项，只能长按退出）。 */
      Total = 1;
    }
  } else {
    Total = 1 + D + F;                        /* .. + 目录 + 文件 */
  }
  mEspItemTotal = Total;
  if (mEspPick >= Total) {
    mEspPick = 0;
  }
  if (mEspTop > mEspPick) {
    mEspTop = mEspPick;
  }
  if (mEspPick >= (mEspTop + mEspVisible)) {
    mEspTop = mEspPick - mEspVisible + 1;
  }

  ArmdeckEspPathPrefix (Prefix, sizeof (Prefix), mEspVolPick);

  for (k = 0; (k < mEspVisible) && ((mEspTop + k) < Total) &&
              (*Rows < (ARMDECK_ESP_MENU_MAX - 1)); k++) {
    UINT32 It = mEspTop + k;
    UINT32 Arg = 0xFFFFFFFF;

    if (mEspMounted == 0) {
      if (mEspVolCount == 0) {
        mEspMenuArg[*Rows] = 0xFFFFFFFF;
        SetMenuMsgInfo (&mArmdeckEspMenu[*Rows],
                        ArmdeckMenuLangIsEnglish () ? "> Back to menu"
                                                    : "> 返回主菜单",
                        COMMON_FACTOR, BGR_WHITE, BGR_BLACK, OPTION_ITEM, 0,
                        ARMDECK_BACK);
        (*Rows)++;
      } else if (It < mEspVolCount) {
        if (mEspVolFs[It][0] != '\0') {
          AsciiSPrint (Label, sizeof (Label), "> %uMB %a:P%u %a [%a]",
                       (UINT32)(mEspVolBytes[It] >> 20),
                       ArmdeckSdKindName (mEspVolKind[It]), mEspVolPart[It],
                       mEspVolLabel[It], mEspVolFs[It]);
        } else {
          AsciiSPrint (Label, sizeof (Label), "> %uMB %a:P%u %a",
                       (UINT32)(mEspVolBytes[It] >> 20),
                       ArmdeckSdKindName (mEspVolKind[It]), mEspVolPart[It],
                       mEspVolLabel[It]);
        }
        Arg = It;
        mEspMenuArg[*Rows] = Arg;
        SetMenuMsgInfo (&mArmdeckEspMenu[*Rows], Label, COMMON_FACTOR,
                        BGR_CYAN, BGR_BLACK, OPTION_ITEM, 0, ARMDECK_ESP_DIR);
        (*Rows)++;
      }
    } else {
      if (It == 0) {
        mEspMenuArg[*Rows] = 0xFFFFFFFF;
        SetMenuMsgInfo (&mArmdeckEspMenu[(*Rows)++], "> ..", COMMON_FACTOR,
                        BGR_WHITE, BGR_BLACK, OPTION_ITEM, 0, ARMDECK_ESP_UP);
      } else if (It <= D) {
        AsciiSPrint (Label, sizeof (Label), "> %a\\%a\\", Prefix,
                     mEspDirNames[It - 1]);
        Arg = It - 1;
        mEspMenuArg[*Rows] = Arg;
        SetMenuMsgInfo (&mArmdeckEspMenu[*Rows], Label, COMMON_FACTOR,
                        BGR_CYAN, BGR_BLACK, OPTION_ITEM, 0, ARMDECK_ESP_DIR);
        (*Rows)++;
      } else if (It <= (D + F)) {
        AsciiSPrint (Label, sizeof (Label), "> %a\\%a", Prefix,
                     mEspFileNames[It - 1 - D]);
        Arg = It - 1 - D;
        mEspMenuArg[*Rows] = Arg;
        SetMenuMsgInfo (&mArmdeckEspMenu[*Rows], Label, COMMON_FACTOR,
                        BGR_WHITE, BGR_BLACK, OPTION_ITEM, 0, ARMDECK_ESP_FILE);
        (*Rows)++;
      }
    }
  }
}

STATIC EFI_STATUS
ArmdeckMenuEspPaint (OPTION_MENU_INFO *OptionMenuInfo)
{
  /* 目录模式下每行要放下"SD:Part1\EFI\BOOT\...\名字"，80 字节不够，放宽到
   * MAX_MSG_SIZE（SetMenuMsgInfo 内部也按这个上限拷贝）。 */
  CHAR8  Prefix[MAX_MSG_SIZE];
  CHAR8  Diag[64];
  UINT32 Rows = 0;
  UINT32 i;

  /* b413: 不再单独 ClearScreen。下面 ArmdeckUiMenuShow → UiPageBeginEx 会用
   * ARMDECK_UI_BG 填满整屏，列表卡/说明卡也会整块重画；多一次全屏清屏只会
   * 让切目录/回卷时多闪一帧（行数变化由整页底色覆盖，不会残留旧行）。 */

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));

  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_ESP_FILES;

  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++],
                  ArmdeckMenuLangIsEnglish () ? "\xE2\x80\x8B" "Browse ESP"
                                              : "浏览 ESP 分区",
                  BIG_FACTOR, BGR_CYAN, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++],
                  ArmdeckMenuLangIsEnglish ()
                      ? "\xE2\x80\x8B" "Vol:scroll Pwr:ok Hold:back/reselect"
                      : "音量:滚动 电源:确认 长按:返回/重选分区",
                  COMMON_FACTOR, BGR_SILVER, BGR_BLACK, COMMON, 0, NOACTION);

  /* 诊断行：卷模式下 n<卷数> e<扫描状态> s<其中 SD 卷数> fs<固件 SFS 句柄数>
   * d<整盘 BlockIo 数（不含 U 盘）> x<其中 DevicePath 认成 SD 的个数>
   * f<SD 补丁 patched/sites><A|B 命中的特征码版本> p<A3 探测的逻辑分区数>；
   * 目录模式下 V<卷序号> <容量>MB d<目录数> n<.efi 数> t<原始条目> k<跳过数>
   * F<FAT Mount 失败步>.<SD 块读失败步> io<SD BlockIo 就绪> lb<FAT LBA>
   * s<FAT 回退步> sz<选中盘 GB>。 */
  if (mEspMounted == 0) {
    {
      UINT32      SdVols = 0;
      CONST CHAR8 *FixVar;

      for (i = 0; (i < mEspVolCount) && (Rows < ARMDECK_ESP_MENU_MAX); i++) {
        if (mEspVolKind[i] == ARMDECK_BLK_SD) {
          SdVols++;
        }
      }
      FixVar = (mSdFixVarB != 0) ? "B" : ((mSdFixVarA != 0) ? "A" : "");
      AsciiSPrint (Diag, sizeof (Diag),
                   "n%u e%u s%u fs%u d%u x%u f%u/%u%a p%u", mEspVolCount,
                   mEspScanStatus, SdVols, mEspSfsCount, mSdDiskTotal,
                   mSdDiskSd, mSdFixPatched, mSdFixSites, FixVar,
                   mEspLogicalProbes);
    }
  } else {
    AsciiSPrint (Diag, sizeof (Diag),
                 "V%u d%u n%u t%u k%u s%u F%u.%u io%u lb%x D%x R%x C%u sz%uGB",
                 mEspVolPick, mEspDirCount, mEspFileCount, mEspRawCount,
                 mEspSkipCount, mEspFatStep, mFatFail, mSdBlkFail,
                 (mSdXblBlockIo != NULL) ? 1 : 0, mSdXblFatLba,
                 mEspFatVol.DataStartLba, mEspFatVol.RootCluster,
                 mEspFatVol.SectorsPerCluster, (UINT32)(mSdXblBytes >> 30));
  }
  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], Diag, COMMON_FACTOR, BGR_SILVER,
                  BGR_BLACK, COMMON, 0, NOACTION);

  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], "____________________",
                  COMMON_FACTOR, BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);

  /* b88: 统一条目列表 + 窗口滚动。
   *   卷模式：  [vol0..volN-1] + 返回
   *   目录模式：[..] + 目录... + 文件... + 选择其它分区 + 返回
   * 只渲染 [mEspTop, mEspTop+VISIBLE) 这段。 */
  mEspVisible = ArmdeckUiListCapacity (ARMDECK_UI_PX_TITLE, 0);
  if (mEspVisible < 1) {
    mEspVisible = 1;
  }
  mEspFirstItemRow = Rows;
  ArmdeckEspFillItems (&Rows);
  mEspShown        = Rows - mEspFirstItemRow;
  /* 全页重绘会覆盖之前的滚动请求。 */
  mEspRepaintRequested = FALSE;

  /* 分隔线：把可滚动列表和下面的固定行隔开。 */
  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], "____________________",
                  COMMON_FACTOR, BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);

  /* 底部固定操作行：不参与滚动，用长按音量键触发。 */
  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++],
                  ArmdeckMenuLangIsEnglish ()
                      ? "\xE2\x80\x8B" "> Back to menu (hold Vol-Up)"
                      : "> 返回菜单(长按音量上)",
                  COMMON_FACTOR, BGR_WHITE, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++],
                  ArmdeckMenuLangIsEnglish ()
                      ? "\xE2\x80\x8B" "> Reselect volume (hold Vol-Dn)"
                      : "> 重选分区(长按音量下)",
                  COMMON_FACTOR, BGR_WHITE, BGR_BLACK, COMMON, 0, NOACTION);


  /* 启动诊断。行1：R/L/S = 读/LoadImage/StartImage 的 EFI_STATUS 低位，
   * Z = 读到的字节数，B = PE Subsystem。行2：U/W = DEBUG 数据目录 VA/Size，
   * F = COFF Characteristics，P = FileDevicePath 路径长度。 */
  if (mEspBootAttempted) {
    AsciiSPrint (Diag, sizeof (Diag), "R%x L%x S%x Z%u B%x", mEspBootReadStatus,
                 mEspBootLoadStatus, mEspBootStartStatus, mEspBootSize,
                 mEspBootSubsys);
    SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], Diag, COMMON_FACTOR, BGR_YELLOW,
                    BGR_BLACK, COMMON, 0, NOACTION);

    AsciiSPrint (Diag, sizeof (Diag), "U%x W%x F%x P%x", mEspBootDbgVa,
                 mEspBootDbgSz, mEspBootChars, mEspBootDevPathLen);
    SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], Diag, COMMON_FACTOR, BGR_YELLOW,
                    BGR_BLACK, COMMON, 0, NOACTION);
  }

  {
    ARMDECK_UI_MENU Cfg;
    CHAR8           Title[128];
    CHAR8           Desc[512];
    BOOLEAN         En = ArmdeckMenuLangIsEnglish ();
    UINT32          Sel;

    ArmdeckUiTextClean (mArmdeckEspMenu[0].Msg, Title, sizeof (Title), FALSE,
                        TRUE);
    /* 说明卡 = 页面级提示：当前路径 + 操作方式（底部两条长按提示原来在列表
     * 里，现在都收进说明卡，列表只留真正可点的项）。 */
    if (mEspMounted == 0) {
      AsciiStrCpyS (Desc, sizeof (Desc),
                    En ? "Pick a bootable volume. Vol moves, Power opens it."
                       : "选择要浏览的可引导分区；音量键移动，电源键进入。");
    } else {
      AsciiSPrint (Desc, sizeof (Desc),
                   En ? "Path: %a\nVol moves, Power opens/boots.\n"
                        "Hold Vol-Up: back to menu. Hold Vol-Dn: reselect volume."
                      : "路径：%a\n音量键移动，电源键进入/启动；"
                        "长按音量上返回菜单，长按音量下重选分区。",
                   Prefix);
    }
    if (mEspFailReason[0] != '\0') {
      AsciiStrnCatS (Desc, sizeof (Desc), "\n", 1);
      AsciiStrnCatS (Desc, sizeof (Desc), mEspFailReason,
                     AsciiStrLen (mEspFailReason));
    }

    ZeroMem (&Cfg, sizeof (Cfg));
    Cfg.Title       = Title;
    Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
    Cfg.Footer      = En ? "VOL  Move    POWER  Open"
                         : "音量键 移动    电源键 打开";
    Cfg.FooterRight = En ? "Hold Vol-Up: menu    Hold Vol-Dn: reselect volume"
                         : "长按音量上 返回菜单    长按音量下 重选分区";
    Cfg.PageDesc    = Desc;
    Cfg.DescHeading = En ? "Info" : "说明";
    Sel = (mEspItemTotal != 0 && mEspPick >= mEspTop) ? (mEspPick - mEspTop) : 0;
    Cfg.Selection   = Sel;
    (VOID)ArmdeckUiMenuShow (OptionMenuInfo, mArmdeckEspMenu, Rows, &Cfg);
    mEspLastTop = mEspTop;
    mEspLastSel = Sel;
    /* b415: 预切片窗口的总条目数只有页面自己知道（渲染器的列表永远"全可见"），
     * 滚动条按 0..mEspShown-1 这段行单独画。 */
    ArmdeckUiScrollBarFor (0, mEspShown, mEspItemTotal, mEspTop);
  }

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_ESP_FILES;
  OptionMenuInfo->Info.TimeoutTime = 0;
  if (mEspItemTotal != 0) {
    OptionMenuInfo->Info.OptionIndex =
        (mEspPick >= mEspTop) ? (mEspPick - mEspTop) : 0;
  }

  return EFI_SUCCESS;
}

/* 进入 mEspDirNames[Index] 对应的子目录。 */
STATIC VOID
ArmdeckMenuEspEnterDir (UINT32 Index)
{
  EFI_FILE_PROTOCOL *Child = NULL;
  CHAR16             Uni[ARMDECK_ESP_NAME_MAX];

  if ((Index >= mEspDirCount) || ((mEspDepth + 1) >= ARMDECK_ESP_STACK_MAX)) {
    return;
  }

  if (EFI_ERROR (AsciiStrToUnicodeStrS (mEspDirNames[Index], Uni,
                                        ARMDECK_ESP_NAME_MAX))) {
    return;
  }

  /* 固件 FAT 打不开子目录时也照样下钻：句柄留 NULL，列举交给自研 FAT，
   * 这样 XBL 裁剪版 FAT 驱动也能浏览完整目录树。 */
  Child = NULL;
  if (mEspDirs[mEspDepth] != NULL) {
    (VOID)mEspDirs[mEspDepth]->Open (mEspDirs[mEspDepth], &Child, Uni,
                                     EFI_FILE_MODE_READ, 0);
  }

  mEspDepth++;
  mEspDirs[mEspDepth] = Child;
  /* path 里存 8.3 短名：自研 FAT 的 Lookup 只认短名；长名只用于显示。 */
  AsciiStrCpyS (mEspPathNames[mEspDepth], ARMDECK_ESP_NAME_MAX,
                mEspDirShortNames[Index]);
  ArmdeckEspListDir ();
}

/* 对当前高亮行执行动作。由按键处理程序调用。 */
EFI_STATUS
ArmdeckMenuEspAction (OPTION_MENU_INFO *OptionMenuInfo)
{
  UINT32     Index;
  UINT32     OptionItem;
  UINT32     Action;
  EFI_STATUS Status = EFI_SUCCESS;

  Index = OptionMenuInfo->Info.OptionIndex;
  if (Index >= OptionMenuInfo->Info.OptionNum) {
    return EFI_INVALID_PARAMETER;
  }

  OptionItem = OptionMenuInfo->Info.OptionItems[Index];
  Action     = OptionMenuInfo->Info.MsgInfo[OptionItem].Action;

  /* b88: 目标序号从 Paint 记录的行参数里取（滚动窗口下 Index 不再等于序号）。 */

  switch (Action) {
  case ARMDECK_ESP_DIR:
    if (mEspMounted == 0) {
      ArmdeckMenuEspOpenVolume (mEspMenuArg[OptionItem]);
    } else {
      ArmdeckMenuEspEnterDir (mEspMenuArg[OptionItem]);
    }
    /* b382: 卷挂不上、目录也一个条目都列不出来（自研 FAT 与固件枚举都空）→
     * 统一失败出口，绝不静默换分区/换盘。 */
    if ((mEspMounted != 0) && (mEspDirCount == 0) && (mEspFileCount == 0) &&
        (mEspRawCount == 0) && (mEspFatStep == 2)) {
      ArmdeckEspFailExit (OptionMenuInfo, "Volume mount failed. Back to menu.");
      break;
    }
    ArmdeckMenuEspPaint (OptionMenuInfo);
    break;

  case ARMDECK_ESP_FILE:
    {
      UINT32 FileIndex = mEspMenuArg[OptionItem];
      CHAR8  Dir[160];
      CHAR8  ShortName[ARMDECK_ESP_NAME_MAX];
      CHAR8  DispName[ARMDECK_ESP_NAME_MAX];
      ARMDECK_PICK_FILE_KIND PickKind = ARMDECK_PICK_FILE_EFI;
      UINT32 Depth;

      if (FileIndex >= mEspFileCount) {
        break;
      }
      AsciiStrCpyS (ShortName, sizeof (ShortName),
                    mEspFileShortNames[FileIndex]);
      AsciiStrCpyS (DispName, sizeof (DispName), mEspFileNames[FileIndex]);
      Dir[0] = '\\';
      Dir[1] = '\0';
      for (Depth = 1; Depth <= mEspDepth; Depth++) {
        if (Depth > 1) {
          AsciiStrCatS (Dir, sizeof (Dir), "\\");
        }
        AsciiStrCatS (Dir, sizeof (Dir), mEspPathNames[Depth]);
      }
      if (!ArmdeckEspNameIsKernel (ShortName) &&
          !ArmdeckEspNameIsKernel (DispName)) {
        PickKind = ARMDECK_PICK_FILE_EFI;
      } else if ((AsciiStriCmp (ShortName, "boot.img") == 0) ||
                 (AsciiStriCmp (DispName, "boot.img") == 0) ||
                 (AsciiStriCmp (ShortName, "KERNEL") == 0) ||
                 (AsciiStriCmp (DispName, "KERNEL") == 0)) {
        PickKind = ARMDECK_PICK_FILE_BOOTIMG;
      } else {
        PickKind = ARMDECK_PICK_FILE_LINUX;
      }
      if (!ArmdeckBootOptionsPickFile (mEspVolKind[mEspVolPick],
                                       mEspVolPart[mEspVolPick],
                                       mEspVolBytes[mEspVolPick],
                                       mEspVolLabel[mEspVolPick],
                                       PickKind, Dir, ShortName, DispName)) {
        ArmdeckEspFailExit (OptionMenuInfo,
                            "Save selected file failed. Back to menu.");
        break;
      }
      ArmdeckLog ("[ABL] esp: picked file kind=%u dir=%a file=%a\n",
                  (UINT32)PickKind, Dir, ShortName);
      ArmdeckEspResetState ();
      VerifiedBootMenuRedrawMenu (OptionMenuInfo);
    }
    break;

  case ARMDECK_ESP_UP:
    if (mEspDepth > 0) {
      if (mEspDirs[mEspDepth] != NULL) {
        mEspDirs[mEspDepth]->Close (mEspDirs[mEspDepth]);
        mEspDirs[mEspDepth] = NULL;
      }
      mEspDepth--;
      ArmdeckEspListDir ();
    } else {
      /* 已经在所选卷的根目录，返回卷列表。 */
      ArmdeckEspCloseStack ();
      mEspMounted = 0;
      mEspVolPick = 0;
    }
    ArmdeckMenuEspPaint (OptionMenuInfo);
    break;

  case ARMDECK_ESP_VOLSEL:
    /* v201: 无论当前在哪个深度，直接回卷列表。 */
    ArmdeckEspCloseStack ();
    mEspMounted = 0;
    mEspVolPick = 0;
    ArmdeckMenuEspPaint (OptionMenuInfo);
    break;

  default:
    break;
  }

  return Status;
}

/* b88: 浏览 ESP 条目滚动（Delta = -1 上 / +1 下）。 */
VOID
ArmdeckEspScroll (OPTION_MENU_INFO *OptionMenuInfo, IN INTN Delta)
{
  UINT32 Sel;

  if (mEspItemTotal == 0) {
    return;
  }
  if (Delta < 0) {
    mEspPick = (mEspPick == 0) ? (mEspItemTotal - 1) : (mEspPick - 1);
  } else {
    mEspPick = (mEspPick + 1) % mEspItemTotal;
  }
  if (mEspPick < mEspTop) {
    mEspTop = mEspPick;
  }
  if (mEspPick >= (mEspTop + mEspVisible)) {
    mEspTop = mEspPick - mEspVisible + 1;
  }

  /* b415: 通知里只更新选中项/窗口起点（内存），绘制交给应用上下文的
   * ArmdeckEspServiceRepaint()；同步 OptionIndex，电源键不会选错条目。 */
  Sel = (mEspPick >= mEspTop) ? (mEspPick - mEspTop) : 0;
  if (OptionMenuInfo != NULL) {
    OptionMenuInfo->Info.OptionIndex = Sel;
  }
  mEspRepaintRequested = TRUE;
  /* b416: 行/窗口绘制在按键通知里同步完成（与主菜单的 HighlightRows 同一条
   * 已证明安全的路径）；b415 的"等应用上下文服务"没有真正刷新列表，回退。
   * 说明卡仍是静态的、不在通知里重画。 */
  ArmdeckEspServiceRepaint ();
}

/* b415: 应用上下文消费 ESP 滚动请求。
 *  - 同窗口：只重画旧/新两行；
 *  - 跨窗口（mEspTop 变了）：重建条目行（同步 mEspMenuArg/动作）后只重画可见
 *    窗口 + 滚动条；
 *  - 说明卡（页面级静态）/header/底部栏都不碰。 */
VOID
ArmdeckEspServiceRepaint (VOID)
{
  UINT32 Sel;
  UINT32 i;
  UINT32 Rows;
  CHAR8  Label[MAX_MSG_SIZE];

  if (!mEspRepaintRequested) {
    return;
  }
  mEspRepaintRequested = FALSE;
  if (mEspItemTotal == 0) {
    return;
  }

  Sel = (mEspPick >= mEspTop) ? (mEspPick - mEspTop) : 0;
  if (mEspTop != mEspLastTop) {
    Rows = mEspFirstItemRow;
    ArmdeckEspFillItems (&Rows);
    mEspShown = Rows - mEspFirstItemRow;
    for (i = 0; i < mEspShown; i++) {
      UINT32 Item = mEspFirstItemRow + i;

      ArmdeckUiTextClean (mArmdeckEspMenu[Item].Msg, Label, sizeof (Label),
                          TRUE, FALSE);
      ArmdeckUiSetRow (i, Label,
                       ArmdeckUiAccent (mArmdeckEspMenu[Item].FgColor));
    }
    ArmdeckUiRedrawListWindow (Sel);
    mEspLastTop = mEspTop;
  } else {
    ArmdeckUiHighlightRows (mEspLastSel, Sel);
  }
  ArmdeckUiScrollBarFor (0, mEspShown, mEspItemTotal, mEspTop);
  mEspLastSel = Sel;
}

/* 浏览 ESP 页的长按动作：长按音量上 = 返回主菜单，长按音量下 = 重选分区。
 * 短按（滚动）由 MenuKeysDetection 的 MenuKeysHandler 直接调 ArmdeckEspScroll()。 */
VOID
ArmdeckEspLongPress (OPTION_MENU_INFO *OptionMenuInfo, IN INTN Delta)
{
  if (Delta < 0) {
    /* 长按音量上：退出浏览器，回主菜单。关掉目录栈，别把子目录状态留到下次。 */
    ArmdeckLog ("[ABL] esp: long vol-up -> back to menu\n");
    /* b382: 回主菜单前复位干净状态（清 BlockIo 覆盖 / 关目录栈 / 复位 STATIC /
     * 复位显示），别把子目录或别盘的块设备状态留到下次。 */
    ArmdeckEspResetState ();
    VerifiedBootMenuRedrawMenu (OptionMenuInfo);
  } else {
    /* 长按音量下：关掉目录栈，回到卷列表重选分区。 */
    ArmdeckLog ("[ABL] esp: long vol-down -> reselect volume\n");
    ArmdeckEspCloseStack ();
    mEspMounted = 0;
    mEspVolPick = 0;
    ArmdeckMenuEspPaint (OptionMenuInfo);
  }
}

/* 打开浏览器：扫描卷并绘制初始视图（卷列表）。 */
EFI_STATUS
ArmdeckMenuShowEspFileScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  (VOID)ArmdeckEspOpen ();
  /* 进「浏览 ESP」时把当前日志落一次盘（受“日志写到SD卡”开关控制，默认关）。 */
  ArmdeckLogDumpToSd ();
  return ArmdeckMenuEspPaint (OptionMenuInfo);
}

/* 读回选中的文件并交给固件镜像加载器启动。文件通过 EFI_FILE_PROTOCOL 读取，
 * 与卷选择使用同一条路径。 */
/* 自研 FAT 回退读文件：按 `mEspPathNames[1..mEspDepth]` + Name 走 8.3 路径读入内存。
 * 固件 FAT 读不了子目录内容时用它。 */
STATIC EFI_STATUS
ArmdeckEspReadFileViaFat (
  IN  CONST CHAR8  *Name,
  OUT VOID         **OutBuf,
  OUT UINTN        *OutSize
  )
{
  EFI_STATUS         Status;
  ARMDECK_FAT_ENTRY  Ent;
  CHAR8              Name83[ARMDECK_ESP_NAME_MAX];
  UINT32             Cluster;
  UINT32             Depth;
  UINT32             BytesRead = 0;
  VOID               *Buf = NULL;

  *OutBuf = NULL;
  *OutSize = 0;

  if (!ArmdeckEspFatMount ()) {
    return EFI_NOT_READY;
  }

  ArmdeckLog ("[ABL] fat: vol spc=%u root=%u clusters=%u\n",
              mEspFatVol.SectorsPerCluster, mEspFatVol.RootCluster,
              mEspFatVol.ClusterCount);

  Cluster = mEspFatVol.RootCluster;
  for (Depth = 1; Depth <= mEspDepth; Depth++) {
    AsciiStrCpyS (Name83, sizeof (Name83), mEspPathNames[Depth]);
    ArmdeckEspUpper (Name83);
    Status = ArmdeckFatLookup (0, &mEspFatVol, Cluster, Name83, &Ent);
    ArmdeckLog ("[ABL] fat: dir %a in cluster %u -> %r\n", Name83, Cluster,
                Status);
    if (EFI_ERROR (Status) || !Ent.IsDirectory) {
      return EFI_NOT_FOUND;
    }
    Cluster = Ent.FirstCluster;
  }

  AsciiStrCpyS (Name83, sizeof (Name83), Name);
  ArmdeckEspUpper (Name83);
  Status = ArmdeckFatLookup (0, &mEspFatVol, Cluster, Name83, &Ent);
  ArmdeckLog ("[ABL] fat: file %a in cluster %u -> %r, size=%u\n", Name83,
              Cluster, Status, Ent.Size);
  if (EFI_ERROR (Status) || Ent.IsDirectory || (Ent.Size == 0)) {
    return EFI_NOT_FOUND;
  }

  Buf = AllocatePool (Ent.Size);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = ArmdeckFatReadFile (0, &mEspFatVol, &Ent, Ent.Size, Buf, &BytesRead);
  if (EFI_ERROR (Status) || (BytesRead == 0)) {
    FreePool (Buf);
    return EFI_LOAD_ERROR;
  }
  if (BytesRead != Ent.Size) {
    ArmdeckLog ("[ABL] fat: short read %u/%u\n", BytesRead, Ent.Size);
    FreePool (Buf);
    return EFI_VOLUME_CORRUPTED;
  }

  {
    CHAR8   AsciiPath[ARMDECK_ESP_SEL_PATH_MAX];
    UINT32  D;

    AsciiStrCpyS (AsciiPath, sizeof (AsciiPath), "\\");
    for (D = 1; D <= mEspDepth; D++) {
      AsciiStrCatS (AsciiPath, sizeof (AsciiPath), mEspPathNames[D]);
      AsciiStrCatS (AsciiPath, sizeof (AsciiPath), "\\");
    }
    AsciiStrCatS (AsciiPath, sizeof (AsciiPath), Name);
  }

  ArmdeckLog ("[ABL] fat: read '%a' ok, %u bytes\n", Name, BytesRead);

  *OutBuf = Buf;
  *OutSize = BytesRead;
  return EFI_SUCCESS;
}

/* b78: 从 kernel 镜像里挑出与选中机型匹配的 DTB，装进 UEFI 配置表
 * (gFdtTableGuid)，BootLinux 会从那里取 FDT。照 Armdeck 的
 * ArmdeckAndroidKernelRange / ArmdeckScanFdt / ArmdeckInstallFdtBlob。 */
STATIC CONST UINT8 mArmdeckFdtMagic[4] = { 0xD0, 0x0D, 0xFE, 0xED };

STATIC VOID *
ArmdeckEspScanFdt (IN CONST UINT8 *Buf, IN UINTN Size, IN CONST CHAR8 *Model,
                   OUT UINTN *OutSize)
{
  UINTN Off;

  for (Off = 0; (Off + 0x28) <= Size; Off++) {
    UINT32       Total;
    CONST CHAR8 *M;
    INT32        ML;

    if (CompareMem (Buf + Off, mArmdeckFdtMagic, 4) != 0) {
      continue;
    }
    if (fdt_check_header ((VOID *)(Buf + Off)) != 0) {
      continue;
    }
    Total = (UINT32)fdt_totalsize ((VOID *)(Buf + Off));
    if ((Total < 0x28) || ((UINT64)Off + Total > Size)) {
      continue;
    }
    if ((Model != NULL) && (Model[0] != '\0')) {
      M = fdt_getprop ((VOID *)(Buf + Off), 0, "model", &ML);
      if ((M == NULL) || (ML <= 0) ||
          (AsciiStrnCmp (M, Model, AsciiStrLen (Model)) != 0)) {
        continue;
      }
    }
    if (OutSize != NULL) {
      *OutSize = Total;
    }
    return (VOID *)(Buf + Off);
  }
  return NULL;
}

/* b110: XBL 预留 kernel 区间顶部的固定 DTB 落址（与 BootLinux 的
 * DeviceTreeLoadAddr 同一算法）：KernelBaseAddr + KernelSize - (2MB + Page)。
 * 用它取代此前的 AllocateAnyPages 随机暂存区，消除偶发地址撞车。 */
STATIC EFI_PHYSICAL_ADDRESS
ArmdeckEspDtbFixedAddr (VOID)
{
  UINT64 Base = 0;
  UINT64 Size = 0;
  UINTN  DataSize;
  UINT64 Addr;

  DataSize = sizeof (Base);
  if (EFI_ERROR (gRT->GetVariable (L"KernelBaseAddr", &gQcomTokenSpaceGuid,
                                   NULL, &DataSize, &Base))) {
    return 0;
  }
  DataSize = sizeof (Size);
  if (EFI_ERROR (gRT->GetVariable (L"KernelSize", &gQcomTokenSpaceGuid,
                                   NULL, &DataSize, &Size))) {
    return 0;
  }
  if ((Base == 0) || (Size < (DT_SIZE_2MB + 2 * EFI_PAGE_SIZE))) {
    return 0;
  }
  Addr = Base + Size - (DT_SIZE_2MB + EFI_PAGE_SIZE);
  Addr &= ~((UINT64)EFI_PAGE_SIZE - 1);
  return (EFI_PHYSICAL_ADDRESS)Addr;
}

STATIC EFI_STATUS
ArmdeckEspInstallFdt (IN CONST UINT8 *Buf, IN UINTN Size, IN CONST CHAR8 *Model)
{
  CONST boot_img_hdr *Hdr = (CONST boot_img_hdr *)Buf;
  CONST UINT8        *Range = Buf;
  UINTN               RangeSize = Size;
  VOID               *Fdt;
  UINTN               FdtSize = 0;
  EFI_PHYSICAL_ADDRESS Pages = 0;
  UINTN                PageCount;
  VOID                *Copy;

  /* Android boot image：只在 kernel 区间里找内嵌 DTB。 */
  if ((Size >= sizeof (boot_img_hdr)) &&
      (CompareMem (Buf, BOOT_MAGIC, BOOT_MAGIC_SIZE) == 0)) {
    UINT32 P = Hdr->page_size ? Hdr->page_size : 0x800;
    UINT32 K = Hdr->kernel_size;
    if ((K != 0) && (((UINT64)P + K) <= Size)) {
      Range     = Buf + P;
      RangeSize = K;
    }
  }

  Fdt = ArmdeckEspScanFdt (Range, RangeSize, Model, &FdtSize);
  if (Fdt == NULL) {
    ArmdeckLog ("[ABL] kernel: no matching DTB (model='%a')\n",
                (Model != NULL) ? Model : "");
    return EFI_NOT_FOUND;
  }

  PageCount = EFI_SIZE_TO_PAGES (FdtSize + 0x400);
  Copy      = NULL;
  /* b110: 照 RockNix —— DTB 暂存区落固定地址（XBL 预留 kernel 区顶部），不再
   * 用 AllocateAnyPages 随机地址（随机地址偶发撞保留区导致开机随机失败）。 */
  Pages = ArmdeckEspDtbFixedAddr ();
  if ((Pages != 0) &&
      (EFI_ERROR (gBS->AllocatePages (AllocateAddress, EfiACPIReclaimMemory,
                                      PageCount, &Pages)) || (Pages == 0))) {
    Pages = 0;
  }
  if (Pages == 0) {
    /* 固定区不可用时才回退随机地址，保证仍能开机。 */
    ArmdeckLog ("[ABL] kernel: fixed DTB addr unavailable, fallback any\n");
    if (EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiACPIReclaimMemory,
                                       PageCount, &Pages)) || (Pages == 0)) {
      return EFI_OUT_OF_RESOURCES;
    }
  }
  Copy = (VOID *)(UINTN)Pages;
  /* 照 RockNix：原样拷贝选中的 DTB，不做 fdt_open_into 重打包（重排会改动
   * DTB 内部布局）。后续需要空间时由 UpdateDeviceTree 自己 fdt_open_into。 */
  CopyMem (Copy, Fdt, FdtSize);
  {
    UINTN Used = (UINTN)fdt_totalsize (Copy);
    if ((Used == 0) || (Used > PageCount * EFI_PAGE_SIZE)) {
      Used = FdtSize;
    }
    WriteBackDataCacheRange (Copy, Used);
  }
  if (EFI_ERROR (gBS->InstallConfigurationTable (&gFdtTableGuid, Copy))) {
    gBS->FreePages (Pages, PageCount);
    return EFI_DEVICE_ERROR;
  }
  /* b110: 不再把 DTB 暂存区 promote 成 SystemMemory（RockNix 标准引导无此步；
   * 该区只在引导期作 config table 源，BootLinux 会拷到 DeviceTreeLoadAddr）。 */
  ArmdeckLog ("[ABL] kernel: DTB staged at 0x%Lx (%u bytes)\n",
              (UINT64)(UINTN)Copy, (UINT32)FdtSize);
  {
    INT32        MdlLen = 0;
    CONST CHAR8 *DtbM = fdt_getprop (Fdt, 0, "model", &MdlLen);
    CHAR8        MdlBuf[64];

    MdlBuf[0] = '\0';
    if ((DtbM != NULL) && (MdlLen > 0)) {
      UINTN N = ((UINTN)MdlLen < (sizeof (MdlBuf) - 1)) ? (UINTN)MdlLen
                                                        : (sizeof (MdlBuf) - 1);
      CopyMem (MdlBuf, DtbM, N);
      MdlBuf[N] = '\0';
    }
    ArmdeckLog ("[ABL] kernel: DTB installed (%u bytes) req='%a' dtb='%a'\n",
                (UINT32)FdtSize, (Model != NULL) ? Model : "", MdlBuf);
  }
  return EFI_SUCCESS;
}


/* ---- 跳 EFI 前统一收尾 ---- */

STATIC CHAR8  mEspGrubDtbNames[32][ARMDECK_ESP_NAME_MAX];
STATIC UINT32 mEspGrubDtbCount;

STATIC BOOLEAN
ArmdeckEspGrubDtbCb (
  IN CONST ARMDECK_FAT_ENTRY  *Entry,
  IN VOID                     *Context
  )
{
  UINTN Len;

  (VOID)Context;
  if ((Entry == NULL) || Entry->IsDirectory) {
    return FALSE;
  }
  Len = AsciiStrLen (Entry->Name);        /* 8.3 短名，大写 */
  if ((Len >= 4) && (AsciiStrCmp (Entry->Name + Len - 4, ".DTB") == 0)) {
    if (mEspGrubDtbCount < ARRAY_SIZE (mEspGrubDtbNames)) {
      AsciiStrCpyS (mEspGrubDtbNames[mEspGrubDtbCount], ARMDECK_ESP_NAME_MAX,
                    Entry->Name);
      mEspGrubDtbCount++;
    }
  }
  return FALSE;
}

/* 用自研 FAT 扫卷里 \boot\grub\*.dtb，按选中机型的 model 装 FDT 表。命中返回 TRUE。 */
STATIC BOOLEAN
ArmdeckEspInstallGrubFdt (
  IN EFI_HANDLE   FsHandle,
  IN CONST CHAR8  *Model
  )
{
  ARMDECK_FAT_ENTRY Ent;
  CHAR8             Name83[ARMDECK_ESP_NAME_MAX];
  UINT32            GrubCluster;
  UINT32            i;
  EFI_STATUS        Status;

  /* b382: 没有机型就没有可匹配的 model —— 一个 DTB 都不装（不再"不匹配机型也
   * 装第一个"）。匹配不到就返回失败，由调用方走统一失败出口。 */
  if ((Model == NULL) || (Model[0] == '\0')) {
    ArmdeckLog ("[ABL] esp: grub dtb: no model selected, skip\n");
    return FALSE;
  }

  if (!ArmdeckEspFatMountHandle (FsHandle, (UINT32)(UINTN)FsHandle)) {
    return FALSE;
  }

  GrubCluster = mEspFatVol.RootCluster;
  AsciiStrCpyS (Name83, sizeof (Name83), "BOOT");
  if (EFI_ERROR (ArmdeckFatLookup (0, &mEspFatVol, GrubCluster, Name83, &Ent)) ||
      !Ent.IsDirectory) {
    return FALSE;
  }
  GrubCluster = Ent.FirstCluster;
  AsciiStrCpyS (Name83, sizeof (Name83), "GRUB");
  if (EFI_ERROR (ArmdeckFatLookup (0, &mEspFatVol, GrubCluster, Name83, &Ent)) ||
      !Ent.IsDirectory) {
    return FALSE;
  }
  GrubCluster = Ent.FirstCluster;

  mEspGrubDtbCount = 0;
  if (EFI_ERROR (ArmdeckFatEnumDir (0, &mEspFatVol, GrubCluster,
                                    ArmdeckEspGrubDtbCb, NULL))) {
    return FALSE;
  }
  ArmdeckLog ("[ABL] esp: grub dtb candidates=%u model='%a'\n",
              mEspGrubDtbCount, (Model != NULL) ? Model : "");

  for (i = 0; i < mEspGrubDtbCount; i++) {
    ARMDECK_FAT_ENTRY De;
    UINT8             *Buf;
    UINT32             Rd = 0;

    if (EFI_ERROR (ArmdeckFatLookup (0, &mEspFatVol, GrubCluster,
                                     mEspGrubDtbNames[i], &De)) ||
        De.IsDirectory || (De.Size == 0)) {
      continue;
    }
    Buf = AllocatePool (De.Size);
    if (Buf == NULL) {
      continue;
    }
    Status = ArmdeckFatReadFile (0, &mEspFatVol, &De, De.Size, Buf, &Rd);
    if (!EFI_ERROR (Status) && (Rd != 0) &&
        !EFI_ERROR (ArmdeckEspInstallFdt (Buf, Rd, Model))) {
      ArmdeckLog ("[ABL] esp: grub dtb '%a' installed\n", mEspGrubDtbNames[i]);
      FreePool (Buf);
      return TRUE;
    }
    FreePool (Buf);
  }
  return FALSE;
}

/* 跳 EFI 前收尾：装 FDT 表 + 恢复 splash + 回收内存 + 关 GOP 旋转。装不上返回
 * EFI_NOT_FOUND，由调用方走统一失败出口（提示 + 回主菜单），绝不挑默认 DTB。 */
STATIC EFI_STATUS
ArmdeckEspEfiPreJumpFor (
  IN EFI_HANDLE  FsHandle
  )
{
  CHAR8        Mdl[64];
  CONST CHAR8 *ReclaimSource = "dtb";

  Mdl[0] = '\0';
  (VOID)ArmdeckGetModelSelection (Mdl, sizeof (Mdl));
  if (!ArmdeckEspInstallGrubFdt (FsHandle, Mdl)) {
    /* 合法尝试链第二环：内核路径那套（扫 \boot\grub + boot image 内嵌 DTB，均按
     * 机型精确匹配）。 */
    if (EFI_ERROR (ArmdeckInstallMatchingFdt (FsHandle))) {
      /* 两个合法尝试都失败：不再挑任何默认 DTB，交给调用方提示并回主菜单。 */
      ArmdeckLog ("[ABL] esp: no FDT (grub dtb / boot image) for '%a'\n", Mdl);
      return EFI_NOT_FOUND;
    }
  }

  /* 图形启动日志正占着屏幕时不要用启动 logo 盖掉它；EFI 失败返回时日志
   * 还能保留，方便看到最后停在哪一步。 */
  if (!ArmdeckBootLogActive ()) {
    RestoreBootLogoBitBuffer ();
  }
  ArmdeckLoadEfiReclaimBeforeStart (&ReclaimSource);

  /* 跳 EFI 前关掉 GOP 旋转：GRUB/镜像加载要看到真实面板几何。
   * （曾试过保留旋转让 GRUB 横屏，实测不行且影响启动，已回退。） */
  GopRotateDisable ();
  return EFI_SUCCESS;
}

/* v250: 单独一页，用菜单自绘把这次 boot log 的最近若干行铺出来。ConOut 的
 * 字符网格是菜单旋转时按 1080 宽建立的，关旋转也不会重算，只有五六行；菜单
 * 自绘（DrawMenu）不受这个限制。 */
#define ARMDECK_ESP_LOG_LINES  20
STATIC
VOID
ArmdeckEspShowLogPage (OPTION_MENU_INFO *OptionMenuInfo, UINT32 Page)
{
  CONST CHAR8  *Buf;
  UINTN         Len;
  UINTN         Begins[ARMDECK_ESP_LOG_LINES];
  UINT32        Have = 0;
  UINT32        Rows = 0;
  UINT32        k;
  CHAR8         Diag[MAX_MSG_SIZE];
  CHAR8         Label[48];
  CHAR8         Desc[1024];

  (VOID)Page;
  Desc[0] = '\0';
  if (mEspFailReason[0] != '\0') {
    AsciiStrnCatS (Desc, sizeof (Desc), mEspFailReason,
                   AsciiStrLen (mEspFailReason));
  }

  Buf = ArmdeckDebugRingBuffer ();
  Len = ArmdeckDebugRingLength ();

  if ((Buf != NULL) && (Len != 0)) {
    UINTN Pos = Len;

    if (Buf[Len - 1] == (CHAR8)'\n') {
      Pos = Len - 1;
    }
    while ((Pos > 0) && (Have < ARMDECK_ESP_LOG_LINES)) {
      UINTN Start = Pos;

      while ((Start > 0) && (Buf[Start - 1] != (CHAR8)'\n')) {
        Start--;
      }
      Begins[Have++] = Start;
      if (Start == 0) {
        break;
      }
      Pos = Start - 1;
    }
  }

  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++],
                  ArmdeckMenuLangIsEnglish () ? "\xE2\x80\x8B" "Boot log"
                                              : "启动日志",
                  BIG_FACTOR, BGR_CYAN, BGR_BLACK, COMMON, 0, NOACTION);
  if (mEspFailReason[0] != '\0') {
    SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], mEspFailReason, COMMON_FACTOR,
                    BGR_YELLOW, BGR_BLACK, COMMON, 0, NOACTION);
  }

  /* Begins[] 自后向前收集，倒序输出才是时间顺序。 */
  for (k = Have; k > 0; k--) {
    UINTN Start = Begins[k - 1];
    UINTN End   = (k == Have) ? Len : Begins[k];
    CHAR8 Line[MAX_MSG_SIZE];
    UINTN N = 0;

    while ((Start + N < End) && (N < (MAX_MSG_SIZE - 1))) {
      if (Buf[Start + N] == (CHAR8)'\n') {
        break;
      }
      Line[N] = Buf[Start + N];
      N++;
    }
    Line[N] = '\0';

    SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], Line, COMMON_FACTOR, BGR_SILVER,
                    BGR_BLACK, COMMON, 0, NOACTION);
    if (Desc[0] != '\0') {
      AsciiStrnCatS (Desc, sizeof (Desc), "\n", 1);
    }
    AsciiStrnCatS (Desc, sizeof (Desc), Line, AsciiStrLen (Line));
  }

  if (mEspBootAttempted) {
    AsciiSPrint (Diag, sizeof (Diag), "R%x L%x S%x Z%u B%x P%x", mEspBootReadStatus,
                 mEspBootLoadStatus, mEspBootStartStatus, mEspBootSize,
                 mEspBootSubsys, mEspBootDevPathLen);
    SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], Diag, COMMON_FACTOR, BGR_YELLOW,
                    BGR_BLACK, COMMON, 0, NOACTION);
  }

  AsciiSPrint (Label, sizeof (Label),
               ArmdeckMenuLangIsEnglish () ? "\xE2\x80\x8B" "> Back"
                                           : "> 返回");
  SetMenuMsgInfo (&mArmdeckEspMenu[Rows++], Label, COMMON_FACTOR, BGR_WHITE,
                  BGR_BLACK, OPTION_ITEM, 0, ARMDECK_BACK);

  {
    ARMDECK_UI_MENU Cfg;
    CHAR8           Title[128];
    BOOLEAN         En = ArmdeckMenuLangIsEnglish ();

    ArmdeckUiTextClean (mArmdeckEspMenu[0].Msg, Title, sizeof (Title), FALSE,
                        TRUE);
    ZeroMem (&Cfg, sizeof (Cfg));
    Cfg.Title       = Title;
    Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
    Cfg.Footer      = En ? "VOL  Scroll    POWER  Back"
                         : "音量键 滚动    电源键 返回";
    Cfg.FooterRight = En ? "Hold Vol-Up: menu    Hold Vol-Dn: reselect volume"
                         : "长按音量上 返回菜单    长按音量下 重选分区";
    Cfg.PageDesc    = (Desc[0] != '\0') ? Desc
                                        : (En ? "No boot log." : "没有启动日志。");
    Cfg.DescHeading = En ? "Log" : "日志";
    (VOID)ArmdeckUiMenuShow (OptionMenuInfo, mArmdeckEspMenu, Rows, &Cfg);
  }
  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_ESP_FILES;
  OptionMenuInfo->Info.TimeoutTime = 0;
}

/* b382: 浏览 ESP 的统一失败出口 —— 记录原因到 mEspFailReason、复位干净状态，
 * 复用"启动日志页"（页首以黄字常显 mEspFailReason，并列出本次启动日志）；该页
 * 的「返回」动作回主菜单。浏览区的所有失败（挂载 / 读文件 / 找不到 DTB / 内核
 * 启动失败…）都走这里，**绝不静默换分区、换文件或切 USB**。 */
STATIC VOID
ArmdeckEspFailExit (
  OPTION_MENU_INFO  *OptionMenuInfo,
  IN CONST CHAR8    *Reason
  )
{
  if ((Reason != NULL) && (Reason[0] != '\0')) {
    AsciiStrnCpyS (mEspFailReason, sizeof (mEspFailReason), Reason,
                   sizeof (mEspFailReason) - 1);
  }
  ArmdeckLog ("[ABL] esp: FAIL: %a\n",
              (mEspFailReason[0] != '\0') ? mEspFailReason : "(unspecified)");

  /* 干净状态：清块设备覆盖、关目录栈、复位 STATIC、复位显示。 */
  ArmdeckEspResetState ();

  /* 显示失败原因（日志页含 mEspFailReason + "> 返回"）。 */
  ArmdeckEspShowLogPage (OptionMenuInfo, 0);
}

/* 引导一个已读入内存的文件（.EFI 链式加载）：跳前统一收尾（装 FDT / splash /
 * 回收 / 关旋转）→ 标准 LoadImage(DevicePath)（失败回退内存 buffer）→
 * StartImage。浏览 ESP（选文件）与启动 ESP（用上次选定）都调它，保证一致。 */
EFI_STATUS
ArmdeckEspBootFile (
  IN EFI_HANDLE     FsHandle,
  IN CONST CHAR16  *FullPath,
  IN CONST CHAR8   *AsciiName,
  IN VOID          *Buffer,
  IN UINTN          Size
  )
{
  EFI_STATUS                Status;
  EFI_DEVICE_PATH_PROTOCOL *DevPath = NULL;
  EFI_HANDLE                ImageHandle = NULL;

  mEspBootAttempted   = 1;
  mEspBootLoadStatus  = 0;
  mEspBootStartStatus = 0;

  /* 跳 EFI 前统一收尾。b382: 装不上匹配的 DTB 就直接返回错误，由调用方走统一
   * 失败出口（提示 + 回主菜单），绝不挑默认 DTB。 */
  Status = ArmdeckEspEfiPreJumpFor (FsHandle);
  if (EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] esp: pre-jump FDT failed %r\n", Status);
    return Status;
  }

  if ((FullPath != NULL) && (*FullPath != L'\0') && (FsHandle != NULL)) {
    DevPath = FileDevicePath (FsHandle, FullPath);
  }
  mEspBootDevPathLen = (DevPath != NULL)
                         ? (UINT32)GetDevicePathSize (DevPath) : 0;
  ArmdeckLog ("[ABL] esp: boot \'%a\' handle=0x%Lx devpath=0x%Lx len=%u\n",
              (AsciiName != NULL) ? AsciiName : "?",
              (UINT64)(UINTN)FsHandle, (UINT64)(UINTN)DevPath,
              mEspBootDevPathLen);

  /* 1) 标准路径（与 ROCKNIX 一致）：让固件按 DevicePath 自己加载 .EFI。 */
  Status = gBS->LoadImage (FALSE, gImageHandle, DevPath, NULL, 0,
                           &ImageHandle);
  mEspBootLoadStatus = (UINT32)Status;
  ArmdeckLog ("[ABL] esp: LoadImage(devpath) -> %r img=0x%Lx\n", Status,
              (UINT64)(UINTN)ImageHandle);
  ArmdeckLogDumpToSd ();
  if (EFI_ERROR (Status)) {
    /* 2) 回退：用已读入内存的 buffer（等价 ROCKNIX 的 "trying raw FAT"）。 */
    Status = gBS->LoadImage (FALSE, gImageHandle, DevPath, Buffer, Size,
                             &ImageHandle);
    mEspBootLoadStatus = (UINT32)Status;
    ArmdeckLog ("[ABL] esp: LoadImage(buf) -> %r\n", Status);
    ArmdeckLogDumpToSd ();
  }

  if (EFI_ERROR (Status)) {
    /* 与 ROCKNIX 一致：不再用自研 peload 的大栈直跳（绕过 StartImage 会让 GRUB
     * 拿不到合法的 EFI_LOADED_IMAGE_PROTOCOL / 镜像句柄 → 起来后崩）。 */
    if (DevPath != NULL) {
      FreePool (DevPath);
      DevPath = NULL;
    }
    ArmdeckLoadEfiReclaimAfterStart ();
    GopRotateRestore ();
    return Status;
  }

  if (DevPath != NULL) {
    FreePool (DevPath);
    DevPath = NULL;
  }
  BootEspCommitSelection ();
  ArmdeckLog ("[ABL] esp: StartImage ...\n");
  Status = gBS->StartImage (ImageHandle, NULL, NULL);
  mEspBootStartStatus = (UINT32)Status;
  ArmdeckLog ("[ABL] esp: StartImage -> %r\n", Status);
  if (EFI_ERROR (Status)) {
    (VOID)gBS->UnloadImage (ImageHandle);
  }
  ArmdeckLoadEfiReclaimAfterStart ();
  GopRotateRestore ();
  return Status;
}

STATIC EFI_STATUS
ArmdeckMenuEspStartFile (OPTION_MENU_INFO *OptionMenuInfo, IN UINT32 FileIndex)
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL *File = NULL;
  EFI_FILE_INFO     *FileInfo = NULL;
  CHAR16             Uni[ARMDECK_ESP_NAME_MAX];
  VOID              *Buffer = NULL;
  UINTN              Size = 0;
  UINTN              InfoSize = 0;
  UINTN              ReadSize;
  EFI_HANDLE         ImageHandle = NULL;
  CHAR16             FullPath[ARMDECK_ESP_SEL_PATH_MAX];
  EFI_DEVICE_PATH_PROTOCOL *DevPath = NULL;

  FullPath[0] = L'\0';

  if ((mEspDepth >= ARMDECK_ESP_STACK_MAX) || (FileIndex >= mEspFileCount)) {
    return EFI_NOT_FOUND;
  }

  /* 浏览器只负责「选」，两条引导方式不同、不能混：
   *   - 内核镜像名（KERNEL / zImage / Image / vmlinux / initrd…）→ 交给 CFW 引导链
   *     （ArmdeckCfwBoot.c，\\KERNEL 优先那条）。先 ExitMenuKeysDetection() 关掉按键
   *     定时器，再 **RestoreTPL(TPL_APPLICATION)** 把上下文从事件通知的
   *     TPL_CALLBACK 降到应用级（否则引导链里的 TPL 升降会让 EDK2 核心记账失衡、
   *     踩断言而黑屏），然后直接跑引导链。
   *   - 其余（.EFI）= 链式加载，继续走下面原来的 StartImage 路径。 */
  ArmdeckLog ("[ABL] esp: select long='%a' short='%a'\n",
              mEspFileNames[FileIndex], mEspFileShortNames[FileIndex]);
  if (ArmdeckEspNameIsKernel (mEspFileNames[FileIndex]) ||
      ArmdeckEspNameIsKernel (mEspFileShortNames[FileIndex])) {
    ArmdeckLog ("[ABL] esp: pick '%a' -> direct kernel boot\n",
                mEspFileNames[FileIndex]);
    /* 照 SM8550：**直接读选中的内核文件并引导**，不走 ArmdeckBootCfw 的
     * "Scanning devices" 扫描。前置准备（显示/事件/SD→SDHC/静默/SilentBootMode）
     * 都在 ArmdeckBootKernelBuffer 里补齐。 */
    if (ArmdeckEspVolumeIsRaw ()) {
      Status = ArmdeckEspReadFileViaFatFs (mEspFileShortNames[FileIndex],
                                           &Buffer, &ReadSize);
    } else {
      Status = ArmdeckEspReadFileViaFat (mEspFileShortNames[FileIndex],
                                         &Buffer, &ReadSize);
    }
    if (EFI_ERROR (Status)) {
      ArmdeckLog ("[ABL] esp: kernel self read failed %r\n", Status);
      ArmdeckEspFailExit (OptionMenuInfo,
                          "Kernel read failed. Back to menu.");
      return EFI_SUCCESS;
    }

    /* 记下选定（主菜单「启动 ESP」下次能直接用同一文件；内核/EFI 都记）。 */
    {
      CHAR8  SelPath[ARMDECK_ESP_SEL_PATH_MAX];
      UINT32 Depth;
      CHAR16 SelFull[ARMDECK_ESP_SEL_PATH_MAX];

      AsciiStrCpyS (SelPath, ARRAY_SIZE (SelPath), "\\");
      for (Depth = 1; Depth <= mEspDepth; Depth++) {
        AsciiStrCatS (SelPath, ARRAY_SIZE (SelPath), mEspPathNames[Depth]);
        AsciiStrCatS (SelPath, ARRAY_SIZE (SelPath), "\\");
      }
      AsciiStrCatS (SelPath, ARRAY_SIZE (SelPath),
                    mEspFileShortNames[FileIndex]);
      if ((mEspVolHandles[mEspVolPick] != NULL) &&
          !EFI_ERROR (AsciiStrToUnicodeStrS (SelPath, SelFull,
                                             ARRAY_SIZE (SelFull)))) {
        BootEspSetSelection (mEspVolHandles[mEspVolPick], SelFull);
      }
    }

    /* 没匹配到 DTB 就不要往下走（否则 BootLinux 返 0xE → 落到 fastboot）：
     * 提示后回主菜单。DTB 在这里装好，ArmdeckBootKernelBuffer 不再重复装。 */
    /* 我们自己的 FAT 卷：先读同目录的 dtbs.img（固件 FAT 未必读得了子目录）；
     * 不行且还有固件句柄时再退回固件路径。 */
    Status = EFI_NOT_FOUND;
    if (ArmdeckEspVolumeIsRaw ()) {
      VOID  *DtbBuf = NULL;
      UINTN  DtbSize = 0;

      if (!EFI_ERROR (ArmdeckEspReadFileViaFatFs ("dtbs.img", &DtbBuf,
                                                  &DtbSize)) &&
          (DtbBuf != NULL)) {
        Status = ArmdeckInstallMatchingFdtFromBuffer (DtbBuf, DtbSize);
        FreePool (DtbBuf);
      }
    }
    if (EFI_ERROR (Status) && (mEspVolHandles[mEspVolPick] != NULL)) {
      Status = ArmdeckInstallMatchingFdt (mEspVolHandles[mEspVolPick]);
    }
    if (EFI_ERROR (Status)) {
      ArmdeckLog ("[ABL] esp: no matching DTB, back to menu\n");
      FreePool (Buffer);
      ArmdeckEspFailExit (OptionMenuInfo,
                          "No matching DTB. Back to menu.");
      return EFI_SUCCESS;
    }

    gBS->RestoreTPL (TPL_APPLICATION);
    ExitMenuKeysDetection ();
    Status = ArmdeckBootKernelBuffer (Buffer, ReadSize,
                                      mEspVolHandles[mEspVolPick]);
    if (EFI_ERROR (Status)) {
      ArmdeckLog ("[ABL] esp: kernel boot failed %r\n", Status);
      ArmdeckEspFailExit (OptionMenuInfo,
                          "Kernel boot failed. Back to menu.");
    }
    return Status;
  }
  /* b470: 自研枚举的卷没有固件 SimpleFileSystem 句柄，无法构造 FileDevicePath，
   * 也不能安全调用固件的 LoadImage；这里只支持内核条目（\\ARMDECK\\Image.gz）。 */
  if ((mEspVolHandles[mEspVolPick] == NULL) && ArmdeckEspVolumeIsRaw ()) {
    ArmdeckEspFailExit (OptionMenuInfo,
                        "该分区没有固件文件系统句柄，EFI 启动不可用；"
                        "可用「启动选项」里的内核条目启动。");
    return EFI_SUCCESS;
  }

  /* v265: 一进来就把选择存下来（放最前面，避免后续加载流程出岔子时没保存）。
   * 拼接出卷根起算的完整路径，交给 BootEspSetSelection()（它同时写内存 + NV）。 */
  {
    CHAR8  AsciiPath[ARMDECK_ESP_SEL_PATH_MAX];
    UINT32 Depth;

    AsciiStrCpyS (AsciiPath, ARRAY_SIZE (AsciiPath), "\\");
    for (Depth = 1; Depth <= mEspDepth; Depth++) {
      AsciiStrCatS (AsciiPath, ARRAY_SIZE (AsciiPath), mEspPathNames[Depth]);
      AsciiStrCatS (AsciiPath, ARRAY_SIZE (AsciiPath), "\\");
    }
    AsciiStrCatS (AsciiPath, ARRAY_SIZE (AsciiPath),
                  mEspFileShortNames[FileIndex]);

    ArmdeckLog ("[ABL] esp: selection path \"%a\"\n", AsciiPath);
    if (!EFI_ERROR (AsciiStrToUnicodeStrS (AsciiPath, FullPath,
                                           ARRAY_SIZE (FullPath)))) {
      BootEspSetSelection (mEspVolHandles[mEspVolPick], FullPath);
    } else {
      ArmdeckLog ("[ABL] esp: selection path too long\n");
    }
  }

  mEspBootAttempted   = 1;
  mEspBootReadStatus  = 0;
  mEspBootLoadStatus  = 0;
  mEspBootStartStatus = 0;

  /* 不碰 fastboot USB 栈（不 Start 也不 Stop）：交给 XBL/OS 自己处理。 */

  if (EFI_ERROR (AsciiStrToUnicodeStrS (mEspFileNames[FileIndex], Uni,
                                        ARMDECK_ESP_NAME_MAX))) {
    return EFI_NOT_FOUND;
  }

  /* 先试固件 FAT（多级路径 Open + Read）。XBL 的 FAT 驱动读不了子目录内容时
   * （同一张卡上子目录枚举就是空的），这几步会失败或读出 0 字节 —— 统一退到
   * 自研 FAT。 */
  ArmdeckLog ("[ABL] fat: firmware open '%a' ...\n", mEspFileNames[FileIndex]);
  if (mEspDirs[mEspDepth] != NULL) {
    Status = mEspDirs[mEspDepth]->Open (mEspDirs[mEspDepth], &File, Uni,
                                        EFI_FILE_MODE_READ, 0);
  } else {
    Status = EFI_NOT_FOUND;
  }
  ArmdeckLog ("[ABL] fat: firmware open -> %r\n", Status);
  if (!EFI_ERROR (Status) && (File != NULL)) {
    Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
    if ((Status == EFI_BUFFER_TOO_SMALL) && (InfoSize != 0)) {
      FileInfo = AllocatePool (InfoSize);
      if (FileInfo != NULL) {
        Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, FileInfo);
        if (!EFI_ERROR (Status) && (FileInfo->FileSize != 0)) {
          Size   = (UINTN)FileInfo->FileSize;
          Buffer = AllocatePool (Size);
          if (Buffer != NULL) {
            ReadSize = Size;
            Status   = File->Read (File, &ReadSize, Buffer);
            if (EFI_ERROR (Status) || (ReadSize == 0)) {
              FreePool (Buffer);
              Buffer = NULL;
            }
          }
        }
        FreePool (FileInfo);
        FileInfo = NULL;
      }
    }
    File->Close (File);
  }

  /* 固件 FAT 有时"成功"却读出空/垃圾（它的子目录读取本就不靠谱）。做个极小
   * 完整性检查：PE 镜像必须以 "MZ" (0x5A4D) 开头，否则丢弃、改走自研 FAT。 */
  ArmdeckLog ("[ABL] fat: firmware read %Lu bytes, MZ=%u\n",
              (UINT64)ReadSize,
              ((Buffer != NULL) && (ReadSize >= 2) &&
               (((UINT8 *)Buffer)[0] == 'M') && (((UINT8 *)Buffer)[1] == 'Z'))
                  ? 1U
                  : 0U);
  if ((Buffer != NULL) &&
      ((ReadSize < 2) || (((UINT8 *)Buffer)[0] != 'M') ||
       (((UINT8 *)Buffer)[1] != 'Z'))) {
    ArmdeckLog ("[ABL] fat: firmware buffer unusable, discarding\n");
    FreePool (Buffer);
    Buffer = NULL;
  }

  if (Buffer == NULL) {
    ArmdeckLog ("[ABL] fat: falling back to our own FAT reader\n");
    Status = ArmdeckEspReadFileViaFat (mEspFileShortNames[FileIndex], &Buffer,
                                       &ReadSize);
    if (EFI_ERROR (Status)) {
      ArmdeckLog ("[ABL] fat: self read failed %r\n", Status);
      mEspBootReadStatus = (UINT32)Status;
      ArmdeckEspFailExit (OptionMenuInfo,
                          "ESP file read failed. Back to menu.");
      return EFI_SUCCESS;
    }
  }

  /* v211: 头部/节表/SECURITY 都已确认正常（K=L=1000, M=Z, C=D=0）。剩下两个
   * 能让 EDK2 报 EFI_UNSUPPORTED 的点：DEBUG 数据目录（会按其 Size 逐条读
   * debug entry，越界即失败），以及重定位/加载阶段（Characteristics 的
   * RELOCS_STRIPPED 位、ImageBase）。这里把这几项取出来。 */
  mEspBootSize      = (UINT32)ReadSize;
  mEspBootSubsys    = 0;
  mEspBootDbgVa     = 0;
  mEspBootDbgSz     = 0;
  mEspBootChars     = 0;
  mEspBootImageBase = 0;
  if ((Buffer != NULL) && (ReadSize >= 0x60)) {
    CONST UINT8 *P = (CONST UINT8 *)Buffer;
    UINT32       PeOff = (UINT32)P[0x3C] | ((UINT32)P[0x3D] << 8) |
                         ((UINT32)P[0x3E] << 16) | ((UINT32)P[0x3F] << 24);

    if ((PeOff + 0xC0) <= ReadSize) {
      CONST UINT8 *Q = P + PeOff;
      CONST UINT8 *O = Q + 0x18; /* Optional Header 起点 */

      mEspBootSubsys    = (UINT32)O[0x44] | ((UINT32)O[0x45] << 8);
      mEspBootChars     = (UINT32)Q[0x16] | ((UINT32)Q[0x17] << 8);
      mEspBootImageBase = (UINT32)O[0x18] | ((UINT32)O[0x19] << 8) |
                          ((UINT32)O[0x1A] << 16) | ((UINT32)O[0x1B] << 24);
      /* DataDirectory[DEBUG] = index 6，位于 OptionalHeader + 0x70 + 6*8。 */
      mEspBootDbgVa     = (UINT32)O[0xA0] | ((UINT32)O[0xA1] << 8) |
                          ((UINT32)O[0xA2] << 16) | ((UINT32)O[0xA3] << 24);
      mEspBootDbgSz     = (UINT32)O[0xA4] | ((UINT32)O[0xA5] << 8) |
                          ((UINT32)O[0xA6] << 16) | ((UINT32)O[0xA7] << 24);

      {
        UINT32 Machine = (UINT32)Q[4] | ((UINT32)Q[5] << 8);
        UINT32 Nsec    = (UINT32)Q[6] | ((UINT32)Q[7] << 8);
        UINT32 Entry   = (UINT32)O[0x10] | ((UINT32)O[0x11] << 8) |
                         ((UINT32)O[0x12] << 16) | ((UINT32)O[0x13] << 24);
        UINT32 SizeImg = (UINT32)O[0x38] | ((UINT32)O[0x39] << 8) |
                         ((UINT32)O[0x3A] << 16) | ((UINT32)O[0x3B] << 24);
        UINT32 SizeHdr = (UINT32)O[0x3C] | ((UINT32)O[0x3D] << 8) |
                         ((UINT32)O[0x3E] << 16) | ((UINT32)O[0x3F] << 24);
        /* DataDirectory[6] = BASERELOC，位于 OptionalHeader + 0x70 + 6*8。 */
        UINT32 RelVa   = (UINT32)O[0xA0] | ((UINT32)O[0xA1] << 8) |
                         ((UINT32)O[0xA2] << 16) | ((UINT32)O[0xA3] << 24);
        UINT32 RelSz   = (UINT32)O[0xA4] | ((UINT32)O[0xA5] << 8) |
                         ((UINT32)O[0xA6] << 16) | ((UINT32)O[0xA7] << 24);

        ArmdeckLog ("[ABL] pe: machine=0x%x subsys=%u nsec=%u chars=0x%x\n",
                    Machine, mEspBootSubsys, Nsec, mEspBootChars);
        ArmdeckLog ("[ABL] pe: imagebase=0x%x sizeofimage=0x%x entry=0x%x\n",
                    mEspBootImageBase, SizeImg, Entry);
        ArmdeckLog ("[ABL] pe: sizehdr=0x%x debug=0x%x/0x%x reloc=0x%x/0x%x\n",
                    SizeHdr, mEspBootDbgVa, mEspBootDbgSz, RelVa, RelSz);
      }
    }
  }

  ArmdeckLog ("[ABL] fat: file size=%u, image %s\n", (UINT32)ReadSize,
              (Buffer != NULL) ? "read" : "none");
  if ((FullPath[0] != L'\0') && (mEspVolPick < mEspVolCount)) {
    ArmdeckLog ("[ABL] esp: vol %u pick, FAT spc=%u root=%u clusters=%u\n",
                (UINT32)mEspVolPick, mEspFatVol.SectorsPerCluster,
                mEspFatVol.RootCluster, mEspFatVol.ClusterCount);
  }

  /* .EFI：与「启动 ESP」共用同一套链式加载（装 FDT / 收尾都在里面）。失败
   * （装不上 DTB、LoadImage/StartImage 失败…）走统一失败出口。 */
  Status = ArmdeckEspBootFile (mEspVolHandles[mEspVolPick], FullPath,
                               mEspFileNames[FileIndex], Buffer, ReadSize);
  if (EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] esp: efi boot failed %r\n", Status);
    ArmdeckEspFailExit (OptionMenuInfo,
                        "ESP image failed to start. Back to menu.");
  }
  return Status;
}
