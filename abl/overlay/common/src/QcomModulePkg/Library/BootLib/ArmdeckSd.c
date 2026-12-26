/**
 * Pocket Ace 的 microSD 槽（sdhc_2）SD 卡启动，走固件自带的 SD 驱动。

 * XBL 从不碰这个控制器：它只启动 UFS，所以该槽的 GCC 时钟分支处于关闭状态，
 * 也没有安装块设备。真正会驱动这个槽的驱动在 pre-OS 固件里，这里无法重新编译，
 * 所以本文件做的事和 ROCKNIX LinuxLoader 一样：
 *   - 给驱动的卡识别例程打补丁，让它不再申请本板不支持的 UHS 模式
 *     （FixSdccForceSdhc）；
 *   - 广播该驱动启动流程所等待的事件组；
 *   - 轮询 ConnectController()，直到它为该卡发布 BlockIo handle 并保存下来。
 * 此后加载器里的每一次块读取都走固件安装的 handle，这是该卡唯一能工作的路径。

 * 这里原先的寄存器级读取器（自己的 SDHCI 时钟、引脚复用和识别序列）已删除：
 * 它只能以 1 位宽、探测时钟运行，而固件路径才使用真实的位宽和时钟。

 * Copyright (c) 2026, Armdeck. SPDX-License-Identifier: BSD-2-Clause-Patent
 **/
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckLog.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Pi/PiDxeCis.h>
#include <Library/DxeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Library/ArmdeckFat.h>
#include <Library/ArmdeckEspBrowse.h>

/* 这版 MdePkg 的 DevicePath.h 早于 NVMe 节点（0x17）的定义，这里补上。 */
#ifndef MSG_NVME_DP
#define MSG_NVME_DP  0x17
#endif

/* 最近一次 ArmdeckSdReadBlocks() 的结果，显示在"系统信息"页。
 * BlkFail 是放弃的步骤：2 固件 BlockIo 读取失败，9 调用时没有缓冲区，
 * 10 尚未建立卡的 handle。BlkSig 在块尾带 MBR 签名时为 0xaa55；BlkWord0/1
 * 是块的前八个字节。BlkPart0Type/BlkPart0Lba 是第一个指向有效位置的 MBR
 * 分区项，BlkTypes 保存四个分区项的类型，因此一次启动即可证明分区表可读。 */
UINT32 mSdBlkFail;
UINT32 mSdBlkSig;
UINT32 mSdBlkWord0;
UINT32 mSdBlkWord1;
UINT32 mSdBlkPart0Type;
UINT32 mSdBlkPart0Lba;
UINT32 mSdBlkTypes;

/* 固件 SD 驱动绑定卡后安装的 BlockIo handle，以及其上 FAT 卷的 LBA。
 * ArmdeckSdBringUp() 填入这两个值；此后每次块读取都走固件。 */
EFI_BLOCK_IO_PROTOCOL  *mSdXblBlockIo = NULL;

/* b365: FAT 操作当前使用的 BlockIo —— 默认 NULL 表示用 SD 的 mSdXblBlockIo；
 * 「浏览 ESP」挂载 U 盘时由 ArmdeckSdSetBlockIo() 指向 U 盘分区的 BlockIo。 */
STATIC EFI_BLOCK_IO_PROTOCOL  *mSdAltBlockIo = NULL;

VOID
ArmdeckSdSetBlockIo (
  IN EFI_BLOCK_IO_PROTOCOL  *BlockIo
  )
{
  mSdAltBlockIo = BlockIo;
}

STATIC EFI_BLOCK_IO_PROTOCOL *
ArmdeckSdCurBlockIo (
  VOID
  )
{
  return (mSdAltBlockIo != NULL) ? mSdAltBlockIo : mSdXblBlockIo;
}
UINT64                 mSdXblBytes    = 0;
UINT32                 mSdXblFatLba   = 0;

STATIC VOID
EFIAPI
ArmdeckSdWakeNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
}

/**
 * 通过固件 SD 驱动安装的 BlockIo handle，从卡上读取一段 512 字节的块。

 * 必须先成功执行 ArmdeckSdBringUp()：没有它记住的 handle 就没有可读取的路径。
 * 首个块的 MBR 会在返回前解码到 mSdBlk* 全局变量，"系统信息"页据此显示分区表。

 * @param[in]  Rca     未使用。固件 handle 已经选好了卡，但保留该参数以免改动
 *                     FAT 读取方的调用点。
 * @param[in]  Lba     起始块地址，单位是 512 字节的块。
 * @param[in]  Count   要读取的块数，至少为 1。
 * @param[out] Buffer  Count * 512 字节，被块内容覆盖。

 * @retval EFI_SUCCESS       块已读入 Buffer。
 * @retval EFI_NOT_READY     尚无卡的 handle；见 mSdBlkFail == 10。
 * @retval EFI_DEVICE_ERROR  固件 BlockIo 读取失败；见 mSdBlkFail == 2。
 **/
EFI_STATUS
ArmdeckSdReadBlocks (
  IN  UINT32  Rca,
  IN  UINT32  Lba,
  IN  UINT32  Count,
  OUT UINT8   *Buffer
  )
{
  EFI_STATUS  Status;
  UINT32      Index;
  UINT8       EntType;
  UINT32      EntLba;

  (VOID)Rca;

  mSdBlkFail      = 0;
  mSdBlkSig       = 0;
  mSdBlkWord0     = 0;
  mSdBlkWord1     = 0;
  mSdBlkPart0Type = 0;
  mSdBlkPart0Lba  = 0;
  mSdBlkTypes     = 0;

  if ((Buffer == NULL) || (Count == 0)) {
    mSdBlkFail = 9;
    return EFI_INVALID_PARAMETER;
  }

  if ((ArmdeckSdCurBlockIo () == NULL) || (ArmdeckSdCurBlockIo ()->Media == NULL) ||
      (ArmdeckSdCurBlockIo ()->Media->BlockSize == 0) ||
      (!ArmdeckSdCurBlockIo ()->Media->MediaPresent)) {
    mSdBlkFail = 10;
    return EFI_NOT_READY;
  }

  Status = ArmdeckSdCurBlockIo ()->ReadBlocks (
                             ArmdeckSdCurBlockIo (),
                             ArmdeckSdCurBlockIo ()->Media->MediaId,
                             (EFI_LBA)Lba,
                             (UINTN)Count * ArmdeckSdCurBlockIo ()->Media->BlockSize,
                             Buffer
                             );
  if (EFI_ERROR (Status)) {
    mSdBlkFail = 2;
    return Status;
  }

  if (ArmdeckSdCurBlockIo ()->Media->BlockSize >= 512) {
    mSdBlkWord0 = (UINT32)Buffer[0] | ((UINT32)Buffer[1] << 8) |
                  ((UINT32)Buffer[2] << 16) | ((UINT32)Buffer[3] << 24);
    mSdBlkWord1 = (UINT32)Buffer[4] | ((UINT32)Buffer[5] << 8) |
                  ((UINT32)Buffer[6] << 16) | ((UINT32)Buffer[7] << 24);

    /* 真正的 MBR 以 0x55 0xaa 启动签名结尾，并在偏移 446 起携带四个 16 字节的
     * 分区项：类型在 +4，起始 LBA 在 +8。卡上的卷可能出现在任意一个项里，
     * 所以四个类型都保留用于显示，并取第一个真正指向有效位置的项。 */
    if ((Buffer[510] == 0x55U) && (Buffer[511] == 0xAAU)) {
      mSdBlkSig = 0xAA55U;
      for (Index = 0; Index < 4; Index++) {
        EntType = Buffer[446 + Index * 16 + 4];
        EntLba  = (UINT32)Buffer[446 + Index * 16 + 8] |
                  ((UINT32)Buffer[446 + Index * 16 + 9] << 8) |
                  ((UINT32)Buffer[446 + Index * 16 + 10] << 16) |
                  ((UINT32)Buffer[446 + Index * 16 + 11] << 24);
        mSdBlkTypes |= (UINT32)EntType << (24 - Index * 8);
        if ((mSdBlkPart0Lba == 0) && (EntType != 0) && (EntLba != 0)) {
          mSdBlkPart0Type = EntType;
          mSdBlkPart0Lba  = EntLba;
        }
      }
    }
  }

  DEBUG ((DEBUG_INFO, "ArmdeckSd: LBA %u x%u read, sig 0x%x types %08x part %u/%u\n",
          Lba, Count, mSdBlkSig, mSdBlkTypes, mSdBlkPart0Type, mSdBlkPart0Lba));
  return EFI_SUCCESS;
}

/**
 * 通过固件 SD 驱动安装的 BlockIo handle，往卡上写一段 512 字节的块。
 * 契约见 ArmdeckSd.h。
 **/
EFI_STATUS
ArmdeckSdWriteBlocks (
  IN UINT32       Rca,
  IN UINT32       Lba,
  IN UINT32       Count,
  IN CONST UINT8  *Buffer
  )
{
  (VOID)Rca;

  if ((Buffer == NULL) || (Count == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((ArmdeckSdCurBlockIo () == NULL) || (ArmdeckSdCurBlockIo ()->Media == NULL) ||
      (ArmdeckSdCurBlockIo ()->Media->BlockSize == 0) ||
      (!ArmdeckSdCurBlockIo ()->Media->MediaPresent)) {
    return EFI_NOT_READY;
  }

  if (ArmdeckSdCurBlockIo ()->Media->ReadOnly) {
    return EFI_WRITE_PROTECTED;
  }

  return ArmdeckSdCurBlockIo ()->WriteBlocks (
                               ArmdeckSdCurBlockIo (),
                               ArmdeckSdCurBlockIo ()->Media->MediaId,
                               (EFI_LBA)Lba,
                               (UINTN)Count * ArmdeckSdCurBlockIo ()->Media->BlockSize,
                               (VOID *)(UINTN)Buffer
                               );
}

/*
 * ROCKNIX LinuxLoader "FixSdccForceSdhc" 补丁的移植。
 *
 * 本平台上 SD 控制器由 ABL 运行前就已驻留内存的固件驱动，无法在此重新编译。
 * 该驱动开始识别卡时，用一条立即数为某个厂商寄存器赋值：
 *
 *     mov  w21, #0x8000            ; 0x52900015  build 0x41ff8000
 *     movk w21, #0x41ff, lsl #16   ; 0x72a83ff5  <-- bit 24 selects UHS/1.8 V
 *     ...
 *     mov  w23, #0x37              ; 0x528006f7
 *     ...
 *     mov  w25, #0x29              ; 0x52800539
 *
 * 位 24 置位时，驱动请求的 UHS 模式在本板上无法工作（识别期间 vqmmc 为 3.0 V），
 * 于是它永远不会为该卡发布 BlockIo handle，菜单也就看不到 SD。清掉该位
 * （0x41ff8000 -> 0x40ff8000）后，驱动的下一次尝试即可成功。
 *
 * 不同构建之间只有通配符所代表的两条指令不同，因此搜索锚定三个固定字，让中间
 * 两个字变化。只扫描可执行内存：该驱动位于 EfiLoaderCode / EfiBootServicesCode /
 * EfiRuntimeServicesCode。
 */
#define SD_FIX_LEAD   0x52900015U  /* movz w21, #0x8000          */
#define SD_FIX_OLD    0x72A83FF5U  /* movk w21, #0x41ff, lsl #16 */
#define SD_FIX_MID    0x528006F7U  /* mov  w23, #0x37            */
#define SD_FIX_TAIL   0x52800539U  /* mov  w25, #0x29            */
#define SD_FIX_NEW    0x72A81FF5U  /* movk w21, #0x40ff, lsl #16 */

/* 允许改写的最大位置数，与固件修正保持一致。 */
#define SD_FIX_SITE_MAX  16U

UINT32  mSdBringUpTries = 30;   /* v287: BootESP 里会调小，避免全设备扫描过久 */
UINT32  mSdFixSites;
UINT32  mSdFixPatched;
UINT64  mSdFixFirst;
UINT32  mSdFixScanMb;
UINT32  mSdFixDataHits;
UINT32  mSdFixSdStrHits;
UINT32  mSdFixBlkStrHits;
UINT32  mSdFixAnchorHits;
UINT32  mSdFixAnchorOld;
UINT32  mSdFixCodeMb;
UINT32  mSdFixDataMb;
UINT32  mSdXblRawPatHits;
UINT32  mSdXblRawAncHits;
UINT64  mSdXblRawLba;
UINT32  mSdXblRawHandles;
UINT32  mSdXblRawMb;
UINT32  mSdPartHits;
UINT64  mSdPartFirst;
UINT32  mSdPartPat0;
UINT32  mSdPartPat1;
UINT32  mSdUhsStrHits;
UINT32  mSdImgCount;
UINT32  mSdPreHits;
UINT32  mSdPatByteHits;
UINT32  mSdImgSdStr;
UINT32  mSdDpSdTotal;
UINT32  mSdDpInTotal;
UINT32  mSdDpUnTotal;

VOID
ArmdeckSdFixSdhc (
  VOID
  )
{
  STATIC BOOLEAN                  Done = FALSE;
  EFI_STATUS                      Status;
  EFI_MEMORY_DESCRIPTOR           *Map;
  EFI_MEMORY_DESCRIPTOR           *Desc;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Gcd;
  volatile UINT32                 *Slot;
  CONST UINT8                     *Site;
  UINTN                           MapSize;
  UINTN                           MapKey;
  UINTN                           DescSize;
  UINT32                          DescVer;
  UINTN                           Count;
  UINTN                           Index;
  UINT64                          Start;
  UINT64                          Length;
  UINT64                          Offset;
  UINT64                          Page;

  /* 修正是一次性的，所以第二次进入信息页无事可做。提前返回也能避免内存映射
   * 遍历和页属性修改出现在菜单的快路径上。 */
  if (Done) {
    return;
  }
  Done = TRUE;

  mSdFixSites    = 0;
  mSdFixPatched  = 0;
  mSdFixFirst    = 0;
  mSdFixScanMb   = 0;
  mSdFixDataHits = 0;
  mSdFixSdStrHits  = 0;
  mSdFixBlkStrHits = 0;
  mSdFixAnchorHits = 0;
  mSdFixAnchorOld  = 0;
  mSdFixCodeMb     = 0;
  mSdFixDataMb     = 0;
  mSdXblRawPatHits = 0;
  mSdXblRawAncHits = 0;
  mSdXblRawLba     = 0;
  mSdPartHits      = 0;
  mSdPartFirst     = 0;
  mSdPartPat0      = 0;
  mSdPartPat1      = 0;
  mSdUhsStrHits    = 0;
  mSdPreHits       = 0;
  mSdPatByteHits   = 0;

  MapSize  = 0;
  MapKey   = 0;
  DescSize = 0;
  DescVer  = 0;
  gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVer);
  if (DescSize == 0) {
    return;
  }

  /* 为两次 GetMemoryMap 之间映射可能增长的描述符留出余量。 */
  MapSize += 4 * DescSize;
  Map = NULL;
  Status = gBS->AllocatePool (EfiBootServicesData, MapSize, (VOID **)&Map);
  if (EFI_ERROR (Status) || (Map == NULL)) {
    return;
  }
  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    gBS->FreePool (Map);
    return;
  }

  Count = MapSize / DescSize;
  for (Index = 0; Index < Count; Index++) {
    BOOLEAN IsCode;

    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescSize);
    /* 精确复刻固件加载器自己的过滤条件：当 Type <= 5 时，仅保留类型 1、3、5
     * （LoaderCode、BootServicesCode、RuntimeServicesCode），掩码为
     * (1 << Type) & 0x2a。其余（含 MMIO、Reserved）一律不解引用；
     * 遍历那些窗口会导致设备宕机。 */
    if ((Desc->Type > 5) ||
        ((1u << Desc->Type) & 0x2Au) == 0) {
      continue;
    }

    IsCode = TRUE;

    Start  = Desc->PhysicalStart;
    Length = LShiftU64 (Desc->NumberOfPages, 12);
    mSdFixScanMb += (UINT32)((Length + 0xFFFFFULL) >> 20);
    if (IsCode) {
      mSdFixCodeMb += (UINT32)((Length + 0xFFFFFULL) >> 20);
    } else {
      mSdFixDataMb += (UINT32)((Length + 0xFFFFFULL) >> 20);
    }

    for (Offset = 0; (Offset + 24) <= Length; Offset += 4) {
      Site = (CONST UINT8 *)(UINTN)(Start + Offset);

      /* 探测固件驱动自己的字符串。"Sdcc"/"SD c"/"Sdhc" 只出现在高通的存储栈里，
       * 命中即证明 SD 驱动被加载并仍驻留在这段内存中。"Bloc"（BlockIo）是对照组：
       * 连它都没命中，说明是扫描本身有问题，而不是驱动不存在。 */
      {
        UINT32 Probe = *(CONST UINT32 *)Site;

        if ((Probe == 0x63636453U) ||    /* "Sdcc" */
            (Probe == 0x63204453U) ||    /* "SD c" */
            (Probe == 0x63686453U)) {    /* "Sdhc" */
          mSdFixSdStrHits++;
          if (CompareMem (Site, "SdccUhs", 7) == 0) {
            mSdUhsStrHits++;
          }
        } else if (Probe == 0x636F6C42U) {   /* "Bloc" */
          mSdFixBlkStrHits++;
        }

        /* ROCKNIX 的第二个修正以 PartitionDxe 驱动名为锚点：要改写的分支就紧跟在
         * 该字符串之后。记录该字符串以及两种固件分支变体是否存在，这样后续构建
         * 就能有依据地打补丁，而不是靠猜。 */
        if ((Probe == 0x74617250U) && (CompareMem (Site, "PartitionDxe", 12) == 0)) {
          if (mSdPartHits == 0) {
            mSdPartFirst = (UINT64)(UINTN)Site;
          }
          mSdPartHits++;
          if (*(CONST UINT32 *)(Site + 12) == 0x14000006U) {
            mSdPartPat0++;
          }
          if (*(CONST UINT32 *)(Site + 12) == 0x54000A61U) {
            mSdPartPat1++;
          }
        }
      }

      /* 逐字节复刻 ROCKNIX 的匹配器：0x15 是低成本预过滤，随后比较 24 字节，
       * 其中第 8-11 和第 16-19 字节按通配处理（w14 = 0xF0F00）。这些通配字节正是
       * 固件在不同版本间会变化的，硬性要求它们就永远匹配不上。 */
      if (Site[0] == 0x15) {
        STATIC CONST UINT8 Pat[24] = {
          0x15, 0x00, 0x90, 0x52, 0xF5, 0x3F, 0xA8, 0x72,
          0x00, 0x00, 0x00, 0x00, 0xF7, 0x06, 0x80, 0x52,
          0x00, 0x00, 0x00, 0x00, 0x39, 0x05, 0x80, 0x52
        };
        UINTN j;

        mSdPreHits++;
        for (j = 0; j < 24; j++) {
          if (((j >= 8) && (j <= 11)) || ((j >= 16) && (j <= 19))) {
            continue;
          }

          if (Site[j] != Pat[j]) {
            break;
          }
        }

        if (j == 24) {
          mSdPatByteHits++;
        }
      }

      /* 锚点匹配。不同固件版本间只有位置中间的那个字会变，所以锚定三个稳定的
       * 邻居字，并记录本构建在那里实际的值。只要有非零命中数加上该字的取值，
       * 就能重建本机 XBL 的精确 pattern。 */
      if ((*(CONST UINT32 *)(Site + 0)  == SD_FIX_LEAD) &&
          (*(CONST UINT32 *)(Site + 12) == SD_FIX_MID)  &&
          (*(CONST UINT32 *)(Site + 20) == SD_FIX_TAIL)) {
        if (mSdFixAnchorHits == 0) {
          mSdFixAnchorOld = *(CONST UINT32 *)(Site + 4);
        }
        mSdFixAnchorHits++;
      }

      /* 先做低成本预过滤：真正被改写的那个字是四个字里最罕见的。 */
      if (*(CONST UINT32 *)(Site + 4) != SD_FIX_OLD) {
        continue;
      }
      if ((*(CONST UINT32 *)(Site + 0)  != SD_FIX_LEAD) ||
          (*(CONST UINT32 *)(Site + 12) != SD_FIX_MID)  ||
          (*(CONST UINT32 *)(Site + 20) != SD_FIX_TAIL)) {
        continue;
      }

      if (!IsCode) {
        mSdFixDataHits++;
        continue;
      }

      mSdFixSites++;
      Slot = (volatile UINT32 *)(UINTN)(Start + Offset + 4);
      if (mSdFixFirst == 0) {
        mSdFixFirst = (UINT64)(UINTN)Slot;
      }
      if (mSdFixSites > SD_FIX_SITE_MAX) {
        continue;
      }

      /* 该页存放的是固件代码，DXE 将其映射为只读；高通还额外设置了私有的第 33
       * 位。清掉这两个位，确保该页为写回缓存，然后就地改写立即数。 */
      Page = (Start + Offset) & ~(UINT64)0xFFF;
      if (!EFI_ERROR (gDS->GetMemorySpaceDescriptor (Page, &Gcd))) {
        gDS->SetMemorySpaceAttributes (
               Page,
               0x1000,
               (Gcd.Attributes & ~(EFI_MEMORY_RP | LShiftU64 (1, 33))) |
                 EFI_MEMORY_WB
               );
      }

      WriteBackDataCacheRange ((VOID *)(UINTN)Slot, sizeof (*Slot));
      *Slot = SD_FIX_NEW;
      WriteBackDataCacheRange ((VOID *)(UINTN)Slot, sizeof (*Slot));
      InvalidateInstructionCacheRange ((VOID *)(UINTN)Slot, sizeof (*Slot));
      if (*Slot == SD_FIX_NEW) {
        mSdFixPatched++;
      }
    }
  }

  gBS->FreePool (Map);

  DEBUG ((DEBUG_INFO,
          "ArmdeckSd: FixSdcc sites=%u patched=%u first=0x%lx\n",
          mSdFixSites, mSdFixPatched, mSdFixFirst));
  ArmdeckLog ("[ABL] sd: fixsdcc sites=%u patched=%u first=0x%Lx\n",
              mSdFixSites, mSdFixPatched, mSdFixFirst);
}

/**
 * 扫描整设备的裸块 handle，寻找 SD 修正的字节序列。

 * 直接从存储读取固件不会触发异常，无论运行时内存映射是什么形状，因此它能回答
 * 内存扫描无法回答的问题：本机 XBL 镜像里究竟有没有这条指令序列，还是该 pattern
 * 根本不存在。
 **/
VOID
ArmdeckScanRawDisk (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Index;
  EFI_BLOCK_IO_PROTOCOL  *Bio;
  UINT8                  *Buf;
  UINTN                  BufSize;
  UINT64                 MaxLba;
  UINT64                 Lba;
  UINTN                  BlocksPerIo;
  UINTN                  Off;
  UINTN                  Limit;
  UINTN                  ThisBlocks;
  UINT32                 *W;

  mSdXblRawPatHits = 0;
  mSdXblRawAncHits = 0;
  mSdXblRawLba     = 0;
  mSdXblRawHandles = 0;
  mSdXblRawMb      = 0;

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiBlockIoProtocolGuid,
                   NULL,
                   &Count,
                   &Handles
                   );
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    return;
  }

  BufSize = 0x100000;   /* 每次读取 1 MB */
  Buf     = NULL;
  Status  = gBS->AllocatePool (EfiBootServicesData, BufSize, (VOID **)&Buf);
  if (EFI_ERROR (Status) || (Buf == NULL)) {
    gBS->FreePool (Handles);
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (
                     Handles[Index],
                     &gEfiBlockIoProtocolGuid,
                     (VOID **)&Bio
                     ))) {
      continue;
    }

    if ((Bio->Media == NULL) || (Bio->Media->LogicalPartition) ||
        (!Bio->Media->MediaPresent) || (Bio->Media->BlockSize == 0)) {
      continue;
    }

    mSdXblRawHandles++;

    BlocksPerIo = BufSize / Bio->Media->BlockSize;
    if (BlocksPerIo == 0) {
      continue;
    }

    MaxLba = Bio->Media->LastBlock + 1;
    if (MaxLba > (0x10000000ULL / Bio->Media->BlockSize)) {
      MaxLba = 0x10000000ULL / Bio->Media->BlockSize;   /* 上限 256 MB */
    }

    mSdXblRawMb += (UINT32)((MaxLba * Bio->Media->BlockSize) >> 20);

    for (Lba = 0; Lba < MaxLba; Lba += BlocksPerIo) {
      ThisBlocks = (UINTN)((MaxLba - Lba < BlocksPerIo) ? (MaxLba - Lba) : BlocksPerIo);
      Status     = Bio->ReadBlocks (
                          Bio,
                          Bio->Media->MediaId,
                          (EFI_LBA)Lba,
                          ThisBlocks * Bio->Media->BlockSize,
                          Buf
                          );
      if (EFI_ERROR (Status)) {
        break;
      }

      Limit = ThisBlocks * Bio->Media->BlockSize;
      for (Off = 0; (Off + 24) <= Limit; Off += 4) {
        W = (UINT32 *)(Buf + Off);
        if ((W[0] == SD_FIX_LEAD) && (W[3] == SD_FIX_MID) && (W[5] == SD_FIX_TAIL)) {
          mSdXblRawAncHits++;
          if (W[1] == SD_FIX_OLD) {
            if (mSdXblRawPatHits == 0) {
              mSdXblRawLba = Lba + (Off / Bio->Media->BlockSize);
            }
            mSdXblRawPatHits++;
          }
        }
      }
    }
  }

  gBS->FreePool (Buf);
  gBS->FreePool (Handles);
}

/**
 * 遍历已加载的驱动镜像，寻找 PartitionDxe 名称标记。

 * ROCKNIX 的第二个修正以字面字符串 "PartitionDxe" 为锚点：它改写紧跟该标记之后
 * 的分支。固件加载器通过枚举 EFI_LOADED_IMAGE_PROTOCOL 并遍历每个镜像自身的
 * ImageBase/ImageSize 来找到该字符串，这也是它唯一所在之处——全内存遍历找不到
 * 它，因为镜像的数据页不在遍历所访问的内存类型里。报告看到的镜像数、首个标记的
 * 位置，以及其后的分支是哪种固件变体，这样一旦确认目标就能加入改写。
 **/
VOID
ArmdeckScanLoadedImages (
  VOID
  )
{
  EFI_STATUS                 Status;
  EFI_HANDLE                 *Handles;
  UINTN                      Count;
  UINTN                      Index;
  EFI_LOADED_IMAGE_PROTOCOL  *Image;
  UINT8                      *Base;
  UINTN                      Size;
  UINTN                      Off;

  mSdImgCount   = 0;
  mSdPartHits   = 0;
  mSdPartFirst  = 0;
  mSdPartPat0   = 0;
  mSdPartPat1   = 0;
  mSdUhsStrHits = 0;
  mSdImgSdStr   = 0;

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiLoadedImageProtocolGuid,
                   NULL,
                   &Count,
                   &Handles
                   );
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (
                     Handles[Index],
                     &gEfiLoadedImageProtocolGuid,
                     (VOID **)&Image
                     ))) {
      continue;
    }

    if ((Image->ImageBase == NULL) || (Image->ImageSize < 32)) {
      continue;
    }

    mSdImgCount++;
    Base = (UINT8 *)Image->ImageBase;
    Size = (UINTN)Image->ImageSize;

    for (Off = 0; (Off + 16) <= Size; Off += 4) {
      UINT32 P = *(CONST UINT32 *)(Base + Off);

      /* SD 驱动自己的名称字符串就在它的镜像里。找到它们即证明 XBL 确实派发了该
       * 驱动，从而把"驱动从未加载"与"已加载但未绑定卡"区分开。 */
      if ((P == 0x63636453U) || (P == 0x63686453U)) {   /* "Sdcc" / "Sdhc" */
        mSdImgSdStr++;
      }

      if (P != 0x74617250U) {   /* "Part" */
        continue;
      }

      if (CompareMem (Base + Off, "PartitionDxe", 12) == 0) {
        if (mSdPartHits == 0) {
          mSdPartFirst = (UINT64)(UINTN)(Base + Off);
        }

        mSdPartHits++;
        if (*(CONST UINT32 *)(Base + Off + 12) == 0x14000006U) {
          mSdPartPat0++;
        }

        if (*(CONST UINT32 *)(Base + Off + 12) == 0x54000A61U) {
          mSdPartPat1++;
        }
      }
    }
  }

  gBS->FreePool (Handles);

  DEBUG ((DEBUG_INFO,
          "ArmdeckSd: LoadedImages=%u PartitionDxe=%u first=0x%lx pat=%u/%u\n",
          mSdImgCount, mSdPartHits, mSdPartFirst, mSdPartPat0, mSdPartPat1));
}

/**
 * 计算整卡 BlockIo handle 上 FAT 卷的 LBA。

 * 规则与"系统信息"页一致：优先 GPT，其中 EFI 系统分区优先于任何其它非空项；
 * 否则取第一个非空的 MBR 分区。找不到可用卷时返回 0。
 **/
/**
 * 收集卡上所有分区的起始 LBA（GPT 或 MBR；不判断文件系统类型，由调用方逐个
 * 用 ArmdeckFatMount() 判断是不是 FAT）。返回填入 Lbas 的个数（<= Max）。
 * 目的是让日志写到卡上**每一个** FAT 分区，而不是只写探测到的第一个。
 */
UINT32
ArmdeckSdCollectPartLbas (
  IN  EFI_BLOCK_IO_PROTOCOL  *Bio,
  OUT UINT32                 *Lbas,
  IN  UINT32                  Max
  )
{
  UINT8       Sec[512];
  UINT8       Sec1[512];
  UINT32      Count = 0;
  UINTN       Index;
  EFI_STATUS  Status;

  if ((Bio == NULL) || (Bio->Media == NULL) ||
      (Bio->Media->BlockSize != 512) || (Lbas == NULL) || (Max == 0)) {
    return 0;
  }

  ZeroMem (Sec, sizeof (Sec));
  Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, 0, sizeof (Sec), Sec);
  if (EFI_ERROR (Status) || (Sec[510] != 0x55) || (Sec[511] != 0xAA)) {
    return 0;
  }

  ZeroMem (Sec1, sizeof (Sec1));
  Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, 1, sizeof (Sec1), Sec1);
  if (!EFI_ERROR (Status) && (CompareMem (Sec1, "EFI PART", 8) == 0)) {
    UINT64  EntLba  = 0;
    UINT32  NumEnt  = 0;
    UINT32  EntSize = 0;
    UINTN   EntBytes;
    UINTN   MaxEnt;
    VOID    *Tbl = NULL;

    CopyMem (&EntLba, Sec1 + 72, 8);
    CopyMem (&NumEnt, Sec1 + 80, 4);
    CopyMem (&EntSize, Sec1 + 84, 4);
    if ((NumEnt == 0) || (EntSize < 128)) {
      return 0;
    }
    EntBytes = (UINTN)NumEnt * EntSize;
    if (EntBytes > 16384) {
      EntBytes = 16384;
    }
    EntBytes = (EntBytes / 512) * 512;
    MaxEnt   = EntBytes / EntSize;

    if ((EntBytes != 0) &&
        !EFI_ERROR (gBS->AllocatePool (EfiBootServicesData, EntBytes, &Tbl))) {
      ZeroMem (Tbl, EntBytes);
      Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, EntLba, EntBytes,
                                Tbl);
      if (!EFI_ERROR (Status)) {
        for (Index = 0; (Index < MaxEnt) && (Count < Max); Index++) {
          UINT8   *Ent   = (UINT8 *)Tbl + (Index * EntSize);
          UINT64   Start = 0;
          UINTN    B;
          BOOLEAN  Empty = TRUE;

          for (B = 0; B < 16; B++) {
            if (Ent[B] != 0) {
              Empty = FALSE;
              break;
            }
          }
          if (Empty) {
            continue;
          }
          CopyMem (&Start, Ent + 0x20, 8);
          Lbas[Count++] = (UINT32)Start;
        }
      }
      gBS->FreePool (Tbl);
    }
    return Count;
  }

  /* MBR：收集 4 个分区项里所有非空的。 */
  for (Index = 0; (Index < 4) && (Count < Max); Index++) {
    UINT8 *Ent = Sec + 0x1BE + (Index * 16);

    if ((Ent[4] != 0) && ((Ent[8] | Ent[9] | Ent[10] | Ent[11]) != 0)) {
      Lbas[Count++] = (UINT32)Ent[8] | ((UINT32)Ent[9] << 8) |
                      ((UINT32)Ent[10] << 16) | ((UINT32)Ent[11] << 24);
    }
  }
  return Count;
}

/* 一个 FAT 卷的根目录是否"可引导"：有 \EFI 文件夹，或有名字符合"文件过滤"
 * 的文件（.EFI 后缀 或 内核名）。复用 ArmdeckEspNameIsEfi，与「浏览 ESP」同一套。 */
STATIC BOOLEAN
ArmdeckSdFatRootBootableCb (
  IN CONST ARMDECK_FAT_ENTRY  *Entry,
  IN VOID                     *Context
  )
{
  CONST CHAR8 *Nm = (Entry->LongName[0] != '\0') ? Entry->LongName : Entry->Name;

  if (Entry->IsDirectory) {
    if (AsciiStriCmp (Nm, "EFI") == 0) {
      *(BOOLEAN *)Context = TRUE;
      return TRUE;
    }
    return FALSE;
  }

  if (ArmdeckEspNameIsEfi (Nm)) {
    *(BOOLEAN *)Context = TRUE;
    return TRUE;
  }
  return FALSE;
}

STATIC BOOLEAN
ArmdeckSdFatRootIsBootable (
  IN CONST ARMDECK_FAT_VOLUME  *Vol
  )
{
  BOOLEAN Found = FALSE;

  (VOID)ArmdeckFatEnumDir (0, Vol, Vol->RootCluster,
                           ArmdeckSdFatRootBootableCb, &Found);
  return Found;
}

/* 在该盘的各分区里挑一个"可引导"的 FAT 分区，返回其绝对起始 LBA；在没有完全
 * 命中的分区时返回 0（mSdXblFatLba 允许为 0）。**不再退回"第一个能挂上的 FAT
 * 分区"**（那是擅自换分区）。判据与「浏览 ESP」的卷过滤完全一致（见
 * ArmdeckSdFatRootIsBootable）。 */
STATIC UINT32
ArmdeckSdFindFatLba (
  EFI_BLOCK_IO_PROTOCOL  *Bio
  )
{
  UINT32             Lbas[32];
  UINT32             Count;
  UINT32             Idx;
  ARMDECK_FAT_VOLUME Vol;

  if ((Bio == NULL) || (Bio->Media == NULL) ||
      (Bio->Media->BlockSize != 512)) {
    return 0;
  }

  Count = ArmdeckSdCollectPartLbas (Bio, Lbas, ARRAY_SIZE (Lbas));
  for (Idx = 0; Idx < Count; Idx++) {
    if (EFI_ERROR (ArmdeckFatMount (0, Lbas[Idx], &Vol))) {
      continue;
    }
    if (ArmdeckSdFatRootIsBootable (&Vol)) {
      return Lbas[Idx];
    }
  }

  return 0;
}

/**
 * 判断 BlockIo handle 背后是哪种根设备。

 * XBL 给 SD 卡 BlockIo 打的 "RemovableMedia" 标记在机型之间并不一致（Pocket Ace
 * 上为真，部分机器上为假），因此不能拿它当唯一判据。DevicePath 里的 SD 控制器
 * 节点（MSG_SD_DP）才是可靠的标记；拿不到 DevicePath 时返回 ARMDECK_BLK_UNKNOWN，
 * 由调用方退回驱动的上报值。

 * @param[in]  Handle  BlockIo handle。

 * @return ARMDECK_BLK_* 之一。
 **/
UINT32
ArmdeckSdDeviceKind (
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Dp;
  EFI_DEVICE_PATH_PROTOCOL  *Node;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid,
                                      (VOID **)&Dp)) ||
      (Dp == NULL)) {
    return ARMDECK_BLK_UNKNOWN;
  }

  /* 按 DevicePath 的字节布局自己走链，避免为这一个判断再拉进 DevicePathLib
   * 依赖。任一节点长度为零就停，防止损坏的 DevicePath 造成死循环。 */
  for (Node = Dp;
       (Node->Type != END_DEVICE_PATH_TYPE) ||
       (Node->SubType != END_ENTIRE_DEVICE_PATH_SUBTYPE);
       Node = (EFI_DEVICE_PATH_PROTOCOL *)((UINT8 *)Node +
              ((UINT16)Node->Length[0] | ((UINT16)Node->Length[1] << 8)))) {
    UINT16 Len = (UINT16)Node->Length[0] | ((UINT16)Node->Length[1] << 8);

    if (Len < sizeof (EFI_DEVICE_PATH_PROTOCOL)) {
      break;
    }

    if (Node->Type != MESSAGING_DEVICE_PATH) {
      continue;
    }

    if (Node->SubType == MSG_SD_DP) {
      return ARMDECK_BLK_SD;
    }
    if (Node->SubType == MSG_EMMC_DP) {
      return ARMDECK_BLK_EMMC;
    }
    if (Node->SubType == MSG_UFS_DP) {
      return ARMDECK_BLK_UFS;
    }
    if ((Node->SubType == MSG_USB_DP) || (Node->SubType == MSG_USB_CLASS_DP) ||
        (Node->SubType == MSG_USB_WWID_DP)) {
      return ARMDECK_BLK_USB;
    }
    if (Node->SubType == MSG_NVME_DP) {
      return ARMDECK_BLK_NVME;
    }
    if (Node->SubType == MSG_SATA_DP) {
      return ARMDECK_BLK_SATA;
    }
    if (Node->SubType == MSG_SCSI_DP) {
      return ARMDECK_BLK_SCSI;
    }
  }

  /* 走到这里说明 DevicePath 里没有可用的总线节点：只剩硬件/厂商节点，或整个
   * DevicePath 都取不到。由调用方决定要不要退回 RemovableMedia 标记。 */
  return ARMDECK_BLK_OTHER;
}

/**
 * 把 ARMDECK_BLK_* 分类转成人可读的设备类型名。

 * @param[in]  Kind  ARMDECK_BLK_* 之一。

 * @return 静态字符串。
 **/
CONST CHAR8 *
ArmdeckSdKindName (
  IN UINT32  Kind
  )
{
  switch (Kind) {
    case ARMDECK_BLK_SD:
      return "SD";
    case ARMDECK_BLK_EMMC:
      return "EMMC";
    case ARMDECK_BLK_UFS:
      return "UFS";
    case ARMDECK_BLK_USB:
      return "USB";
    case ARMDECK_BLK_NVME:
      return "NVME";
    case ARMDECK_BLK_SATA:
      return "SATA";
    case ARMDECK_BLK_SCSI:
      return "SCSI";
    case ARMDECK_BLK_OTHER:
      return "HW";
    default:
      return "?";
  }
}

/**
 * 在固件的 BlockIo handle 中查找该卡并记住它。

 * 分两轮挑选，顺序即优先级：
 *   1. "XBL 标为可移动介质" 或 "DevicePath 指向 SD 控制器" 任一成立即认卡（两种
 *      信号分别对应 Pocket Ace 与其他机型，写成逻辑或才能兼顾）；
 *   2. 上一轮完全落空时的兜底：所有非逻辑分区整盘中容量最小的一个（内置
 *      UFS/eMMC 整盘通常远大于 SD 卡）。
 * 第一轮取容量最大的候选，避免选到容量异常的伪设备。

 * @retval TRUE   已找到卡；ArmdeckSdCurBlockIo ()/mSdXblFatLba 已设置。
 * @retval FALSE  尚无可用的；在一轮 ConnectController 之后再次调用。
 **/
STATIC BOOLEAN
ArmdeckSdFindCard (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_HANDLE             *Handles = NULL;
  UINTN                  Count   = 0;
  UINTN                  Index;
  UINT32                 Round;
  EFI_BLOCK_IO_PROTOCOL  *Bio;
  EFI_BLOCK_IO_PROTOCOL  *Best      = NULL;
  UINT64                 BestBytes = 0;
  UINT64                 Smallest  = 0;
  EFI_BLOCK_IO_PROTOCOL  *Fallback  = NULL;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL,
                                    &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    return FALSE;
  }

  for (Round = 0; (Round < 2) && (Best == NULL); Round++) {
    BestBytes = 0;

    for (Index = 0; Index < Count; Index++) {
      UINT32  Kind;
      UINT64  Bytes;

      if (EFI_ERROR (gBS->HandleProtocol (Handles[Index],
                                          &gEfiBlockIoProtocolGuid,
                                          (VOID **)&Bio))) {
        continue;
      }
      if ((Bio->Media == NULL) || Bio->Media->LogicalPartition ||
          (!Bio->Media->MediaPresent) || (Bio->Media->BlockSize == 0)) {
        continue;
      }

      Bytes = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
      Kind  = ArmdeckSdDeviceKind (Handles[Index]);

      if (Round == 0) {
        /* 两个信号任一成立即认卡：XBL 把它标成可移动介质，或 DevicePath 明确
         * 指向 SD 控制器。Pocket Ace 只有前者，Odin2 这类机器只有后者；把两者
         * 写成逻辑或才能同时兼容，写成与会把两边都弄丢。 */
        if (!(Bio->Media->RemovableMedia || (Kind == ARMDECK_BLK_SD))) {
          continue;
        }
        /* b380: U 盘同样是"可移动介质"，会和 SD 抢这个名额；显式排掉，否则
         * U 盘和 SD 同时插着时可能按容量把 U 盘选成 SD，mSdXblFatLba 就指错。 */
        if (Kind == ARMDECK_BLK_USB) {
          continue;
        }
      } else {
        /* 兜底：两个信号都没有。取所有整盘中容量最小的一个，因为内置 UFS/eMMC
         * 几乎总比卡大。只有上一轮完全落空时才会走到这里。 */
        /* b380: 兜底同样跳过 U 盘。 */
        if (Kind == ARMDECK_BLK_USB) {
          continue;
        }
        if ((Smallest == 0) || (Bytes < Smallest)) {
          Smallest = Bytes;
          Fallback = Bio;
        }
        continue;
      }

      if (Bytes > BestBytes) {
        BestBytes = Bytes;
        Best      = Bio;
      }
    }
  }

  if (Best == NULL) {
    Best      = Fallback;
    BestBytes = Smallest;
  }

  gBS->FreePool (Handles);

  if (Best == NULL) {
    return FALSE;
  }

  mSdXblBlockIo = Best;
  mSdXblBytes   = BestBytes;
  mSdXblFatLba  = ArmdeckSdFindFatLba (Best);
  return TRUE;
}

/**
 * 通过固件自带的 SD 驱动启动 microSD 卡。

 * 先修正 XBL 派发的驱动，再广播它启动流程所等待的事件组（并做一次 TPL 排空，
 * 让排队的回调在事件 handle 关闭前执行），同时轮询 ConnectController()。
 * 驱动一旦为该卡安装 BlockIo handle 就保存下来，此后每次 ArmdeckSdReadBlocks()
 * 都经由它。

 * @return  卡上 FAT 卷的 LBA；没有卡就绪时为 0。
 **/
UINT32
ArmdeckSdBringUp (
  VOID
  )
{
  STATIC CONST EFI_GUID EventGroups[] = {
    { 0x7ce88fb3, 0x4bd7, 0x4679,
      { 0x87, 0xa8, 0xa8, 0xd8, 0xde, 0xe5, 0x0d, 0x2b } },
    { 0x02ce967a, 0xdd7e, 0x4ffc,
      { 0x9e, 0xe7, 0x81, 0x0c, 0xf0, 0x47, 0x08, 0x80 } },
    { 0xb7972c36, 0x8a4c, 0x4a56,
      { 0x8b, 0x02, 0x11, 0x59, 0xb5, 0x2d, 0x4b, 0xfb } }
  };
  STATIC BOOLEAN Signalled = FALSE;
  UINT32         Try;
  EFI_TPL        SavedTpl;

  /* 卡已经就绪就直接返回：不要每次进浏览器都重扫一遍（每轮会对所有 handle
   * 做 ConnectController，等于反复枚举 USB，很慢）。 */
  if (mSdXblBlockIo != NULL) {
    return mSdXblFatLba;
  }

  /* b380: 从干净状态开始 —— 调用方（比如「浏览 ESP」挂载过 U 盘）可能留下
   * mSdAltBlockIo，别让它影响接下来的 SD 探测。 */
  ArmdeckSdSetBlockIo (NULL);

  if (mSdXblBlockIo != NULL) {
    return mSdXblFatLba;
  }

  ArmdeckSdFixSdhc ();

  if (!Signalled) {
    EFI_EVENT  Created[ARRAY_SIZE (EventGroups)];
    UINTN      GroupIndex;

    Signalled = TRUE;
    for (GroupIndex = 0; GroupIndex < ARRAY_SIZE (EventGroups); GroupIndex++) {
      Created[GroupIndex] = NULL;
      if (!EFI_ERROR (gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                                          ArmdeckSdWakeNotify, NULL,
                                          &EventGroups[GroupIndex],
                                          &Created[GroupIndex]))) {
        (VOID)gBS->SignalEvent (Created[GroupIndex]);
      }
    }

    /* CoreSignalEvent() 只是把扇出回调排入队列；它们要等 TPL 降到其通知级别以下
     * 才运行，而 CoreCloseEvent() 会把已排队的表项从链表上摘掉，所以在释放 handle
     * 之前先排空队列——"系统信息"页也需要同样的处理。
     *
     * 注意"降到应用级再回到**进入时**的 TPL"：无条件 RestoreTPL(TPL_APPLICATION)
     * 在非应用上下文（例如从菜单的事件通知回调里调进来时，当前 TPL 是
     * TPL_CALLBACK）会让核心的 TPL 记账失衡，DEBUG 构建会踩
     * CoreRestoreTpl()/锁释放的 ASSERT（见 docs/b138黑屏根因分析.md）。 */
    SavedTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
    gBS->RestoreTPL (TPL_APPLICATION);
    (VOID)gBS->RaiseTPL (SavedTpl);

    for (GroupIndex = 0; GroupIndex < ARRAY_SIZE (EventGroups); GroupIndex++) {
      if (Created[GroupIndex] != NULL) {
        gBS->CloseEvent (Created[GroupIndex]);
      }
    }
  }

  for (Try = 0; Try < mSdBringUpTries; Try++) {
    EFI_HANDLE *Handles = NULL;
    UINTN       Count   = 0;
    UINTN       Index;

    if (!EFI_ERROR (gBS->LocateHandleBuffer (AllHandles, NULL, NULL, &Count,
                                             &Handles)) &&
        (Handles != NULL)) {
      for (Index = 0; Index < Count; Index++) {
        (VOID)gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
      }
      gBS->FreePool (Handles);
    }

    if (ArmdeckSdFindCard ()) {
      break;
    }
    gBS->Stall (50000);
  }

  DEBUG ((DEBUG_INFO, "ArmdeckSdBringUp: card=%a bytes=%Lu fatLba=%u try=%u\n",
          (mSdXblBlockIo != NULL) ? "yes" : "no", mSdXblBytes, mSdXblFatLba,
          Try));

  return (mSdXblBlockIo != NULL) ? mSdXblFatLba : 0;
}
