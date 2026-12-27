/** @file
  LK 风格「启动选项」：FatFs 扫描 Linux 引导目录与所有 .EFI，列表启动，
  并持久化「上次启动」记录。

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/FileSystemInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/ArmdeckBootEntries.h>
#include <Library/ArmdeckBootLog.h>
#include <Library/ArmdeckEspBrowse.h>
#include <Library/ArmdeckFatFs.h>
#include <Library/ArmdeckLib.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckModel.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/BootImage.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/VerifiedBootMenu.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleFileSystem.h>

#include "ArmdeckInternal.h"
#include "FatFs/ff.h"

#define BE_MAX_ENTRIES   96
#define BE_LINUX_MAX     64
#define BE_EFI_MAX       64
#define BE_PATH_LEN      192
#define BE_NAME_LEN      64
#define BE_LABEL_LEN     76
#define BE_MAX_DEPTH     8
#define BE_MENU_ROWS     28
#define BE_VISIBLE_MAX   12

#define BE_KIND_ANDROID  0
#define BE_KIND_LINUX    1
#define BE_KIND_BOOTIMG  2
#define BE_KIND_EFI      3
#define BE_KIND_BROWSE   4
#define BE_KIND_BACK     5

#define BE_LAST_MAGIC    0x54424C41U /* 'ALBT' */
#define BE_LAST_BLOCK    2U          /* misc 倒数第 3 块：0=ESP,1=设置 */

typedef struct {
  UINT32                 Kind;
  UINT32                 Vol;
  UINT8                  Drive;
  CHAR8                  Dir[BE_PATH_LEN];
  CHAR8                  Kernel[BE_NAME_LEN];
  CHAR8                  Initrd[BE_NAME_LEN];
  CHAR8                  Dtb[BE_NAME_LEN];
  CHAR8                  Path[BE_PATH_LEN];
  CHAR8                  Label[BE_LABEL_LEN];
  UINT32                 KernelSize;
  UINT32                 InitrdSize;
  UINT32                 DtbSize;
  /* 说明卡缓存：0=未算 1=已命中 2=未选机型 3=没有匹配 4=单机型 board.dtb */
  UINT8                  FdtMatchState;
  CHAR8                  FdtMatch[BE_NAME_LEN];
  CHAR8                  FdtTag[16];
} BE_ENTRY;

typedef struct {
  EFI_HANDLE             Handle;   /* 固件卷；我们自己枚举的卷为 NULL */
  EFI_BLOCK_IO_PROTOCOL  *Bio;     /* 固件卷=分区 Bio；自研卷=整盘 Bio */
  UINT8                  Drive;
  UINT32                 Kind;
  UINT32                 Part;
  UINT64                 Bytes;
  CHAR8                  Tag[16];
  CHAR8                  Label[16];
  BOOLEAN                Mounted;
} BE_VOLUME;

typedef struct {
  UINT32  Magic;
  UINT32  Crc;
  UINT32  VolKind;
  UINT32  Part;
  UINT32  Kind;
  CHAR8   Path[BE_PATH_LEN];
  CHAR8   Kernel[BE_NAME_LEN];
  CHAR8   Initrd[BE_NAME_LEN];
  CHAR8   Dtb[BE_NAME_LEN];
  CHAR8   Label[BE_LABEL_LEN];
} BE_LAST_RECORD;

STATIC BE_VOLUME        mBeVol[ARMDECK_FATFS_DRIVES];
STATIC UINT32           mBeVolCount;

STATIC BE_ENTRY         mLinux[BE_LINUX_MAX];
STATIC UINT32           mLinuxCount;
STATIC BE_ENTRY         mEfi[BE_EFI_MAX];
STATIC UINT32           mEfiCount;

STATIC BE_ENTRY         mItems[BE_MAX_ENTRIES];
STATIC UINT32           mItemCount;

STATIC UINT32           mBeTop;
STATIC UINT32           mBePick;
STATIC UINT32           mBeVisible;
STATIC UINT32           mBeLastTop;
STATIC UINT32           mBeLastSel;
STATIC BOOLEAN          mBeScanned;

STATIC BE_LAST_RECORD   mLast;
STATIC BOOLEAN          mLastLoaded;
STATIC CHAR8            mLastError[96];

/* 直启路径的“跳内核前交接”：只在实际调用 ArmdeckBootKernelBuffer 之前执行。 */
STATIC VOID             (*mBePreJumpHook)(VOID);

/* ---------------------------------------------------------------- helpers */

STATIC BOOLEAN
BeAsciiEqual (
  IN CONST CHAR8  *A,
  IN CONST CHAR8  *B
  )
{
  if ((A == NULL) || (B == NULL)) {
    return FALSE;
  }

  while ((*A != '\0') && (*B != '\0')) {
    CHAR8 Ca = *A++;
    CHAR8 Cb = *B++;
    if ((Ca >= 'a') && (Ca <= 'z')) {
      Ca = (CHAR8)(Ca - 0x20);
    }
    if ((Cb >= 'a') && (Cb <= 'z')) {
      Cb = (CHAR8)(Cb - 0x20);
    }
    if (Ca != Cb) {
      return FALSE;
    }
  }

  return (*A == '\0') && (*B == '\0');
}

STATIC BOOLEAN
BeEndsWith (
  IN CONST CHAR8  *Name,
  IN CONST CHAR8  *Suffix
  )
{
  UINTN NameLen;
  UINTN SuffixLen;
  UINTN i;

  if ((Name == NULL) || (Suffix == NULL)) {
    return FALSE;
  }
  NameLen   = AsciiStrLen (Name);
  SuffixLen = AsciiStrLen (Suffix);
  if (NameLen < SuffixLen) {
    return FALSE;
  }

  for (i = 0; i < SuffixLen; i++) {
    CHAR8 A = Name[NameLen - SuffixLen + i];
    CHAR8 B = Suffix[i];
    if ((A >= 'a') && (A <= 'z')) {
      A = (CHAR8)(A - 0x20);
    }
    if ((B >= 'a') && (B <= 'z')) {
      B = (CHAR8)(B - 0x20);
    }
    if (A != B) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC BOOLEAN
BeNameIsKernel (
  IN CONST CHAR8  *Name
  )
{
  return BeAsciiEqual (Name, "Image.gz") || BeAsciiEqual (Name, "Image") ||
         BeAsciiEqual (Name, "vmlinuz");
}

STATIC BOOLEAN
BeNameIsInitrd (
  IN CONST CHAR8  *Name
  )
{
  return BeAsciiEqual (Name, "initramfs.gz") || BeAsciiEqual (Name, "initrd.gz") ||
         BeAsciiEqual (Name, "initrd.img") || BeAsciiEqual (Name, "initramfs.img");
}

STATIC UINT32
BeCrc (
  IN CONST UINT8  *Data,
  IN UINTN        Size
  )
{
  UINT32 Crc = 0x811C9DC5U;
  UINTN  i;

  for (i = 0; i < Size; i++) {
    Crc ^= Data[i];
    Crc *= 16777619U;
  }

  return Crc;
}

STATIC UINT32
BePartNum (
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

STATIC VOID
BeResetVolumes (
  VOID
  )
{
  UINT32 i;

  for (i = 0; i < ARMDECK_FATFS_DRIVES; i++) {
    if (mBeVol[i].Mounted) {
      ArmdeckFatFsUnmount ((UINT8)i);
    }
    ZeroMem (&mBeVol[i], sizeof (mBeVol[i]));
  }
  mBeVolCount = 0;
  mBeScanned  = FALSE;
}

STATIC BOOLEAN
BeVolExists (
  IN UINT64       Bytes,
  IN CONST CHAR8  *Label
  );

/* 第一遍：固件 SimpleFileSystem 句柄只用来"发现分区"，读写全部用我们自己的
 * FatFs（该句柄自己的分区 BlockIo + LBA 0）。这样不依赖固件 FAT 驱动能不能读
 * 子目录，也不要求 BlockSize==512（FatFs 的 diskio 层有 bounce）。 */
STATIC VOID
BeScanVolumes (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       HandleCount;
  UINTN       Idx;
  UINT32      Pass;

  Status = gBS->LocateHandleBuffer (ByProtocol,
                                    &gEfiSimpleFileSystemProtocolGuid, NULL,
                                    &HandleCount, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (HandleCount == 0)) {
    return;
  }

  /* 先放 SD / 可移动卷，再放内置卷。 */
  for (Pass = 0; Pass < 2; Pass++) {
    for (Idx = 0; (Idx < HandleCount) &&
                   (mBeVolCount < ARMDECK_FATFS_DRIVES); Idx++) {
      EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;
      UINT32                  Kind;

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

      /* b474: 固件有时会给同一个分区挂两个 SFS 句柄，按容量+卷标去重。 */
      {
        CHAR8  Label[16];
        UINT64 Bytes;

        Bytes = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
        Label[0] = '\0';
        ArmdeckReadVolumeLabel (Bio, 0, Label, sizeof (Label), NULL, 0, NULL);
        if (BeVolExists (Bytes, Label)) {
          continue;
        }
      }

      ArmdeckUsbService ();
      if (ArmdeckFatFsMountAt ((UINT8)mBeVolCount, Bio, 0) != EFI_SUCCESS) {
        continue;
      }

      mBeVol[mBeVolCount].Handle  = Handles[Idx];
      mBeVol[mBeVolCount].Bio     = Bio;
      mBeVol[mBeVolCount].Drive   = (UINT8)mBeVolCount;
      mBeVol[mBeVolCount].Kind    = Kind;
      mBeVol[mBeVolCount].Part    = BePartNum (Handles[Idx]);
      mBeVol[mBeVolCount].Bytes   = (Bio->Media->LastBlock + 1) *
                                    Bio->Media->BlockSize;
      mBeVol[mBeVolCount].Mounted = TRUE;
      AsciiStrCpyS (mBeVol[mBeVolCount].Tag,
                    sizeof (mBeVol[mBeVolCount].Tag),
                    ((Kind == ARMDECK_BLK_SD) || Bio->Media->RemovableMedia)
                        ? "SD"
                        : "内置");
      ArmdeckReadVolumeLabel (Bio, 0, mBeVol[mBeVolCount].Label,
                              sizeof (mBeVol[mBeVolCount].Label), NULL, 0, NULL);
      if (mBeVol[mBeVolCount].Label[0] == '\0') {
        AsciiSPrint (mBeVol[mBeVolCount].Label,
                     sizeof (mBeVol[mBeVolCount].Label), "Part%u",
                     mBeVol[mBeVolCount].Part);
      }

      DEBUG ((EFI_D_ERROR,
              "[ABL] bootopt: vol %u %a part=%u label=%a\n",
              mBeVolCount, mBeVol[mBeVolCount].Tag, mBeVol[mBeVolCount].Part,
              mBeVol[mBeVolCount].Label));
      mBeVolCount++;
    }
  }

  FreePool (Handles);
}

/* 已收录的卷里有没有同样容量 + 同样卷标的（两遍枚举去重用）。 */
STATIC BOOLEAN
BeVolExists (
  IN UINT64       Bytes,
  IN CONST CHAR8  *Label
  )
{
  UINT32 i;

  for (i = 0; i < mBeVolCount; i++) {
    if (mBeVol[i].Bytes != Bytes) {
      continue;
    }
    if ((Label == NULL) || (Label[0] == '\0') ||
        (mBeVol[i].Label[0] == '\0') || (AsciiStrCmp (mBeVol[i].Label, Label) == 0)) {
      return TRUE;
    }
  }
  return FALSE;
}

/* ------------------------------------------------ raw volume scan (b470) */

/* b470: 不经过固件的 FatDxe/PartitionDxe，直接按整盘 BlockIo 解析分区表，
 * 再用我们自己的 FatFs（支持 FAT12/16/32 + exFAT）挂载每个分区。这样即使固件
 * 的 SimpleFileSystem 一个卷都不给（Odin3 实测就是这样），启动选项也能扫到
 * SD 卡上的 \ARMDECK\Image.gz。 */
STATIC VOID
BeScanRawVolumes (
  VOID
  )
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

  /* 与固件扫描同一套顺序：先 SD / 可移动，再内置。 */
  for (Pass = 0; Pass < 2; Pass++) {
    for (Idx = 0; (Idx < HandleCount) && (mBeVolCount < ARMDECK_FATFS_DRIVES);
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
        /* b483: superfloppy（没有分区表的整卡 FAT/exFAT，出厂 SDXC 卡基本都
         * 这样）。合成覆盖整盘的伪分区，交给 FatFs 判断（非 FAT 会挂载失败）。 */
        UINT64 WholeBytes = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;

        if (WholeBytes < 64ULL * 1024 * 1024) {
          continue;
        }
        Parts[0].StartLba = 0;
        Parts[0].Sectors  = WholeBytes >> 9;
        Synth             = TRUE;
        PartCount         = 1;
      }
      for (j = 0; (j < PartCount) && (mBeVolCount < ARMDECK_FATFS_DRIVES); j++) {
        CHAR8  RawLabel[16];
        UINT64 RawBytes;

        if ((Parts[j].StartLba == 0) && !(Synth && (j == 0))) {
          continue;
        }

        /* 第一遍已经从 SFS 句柄收过的分区，这里跳过。 */
        RawBytes = Parts[j].Sectors * 512U;
        RawLabel[0] = '\0';
        ArmdeckReadVolumeLabel (Bio, Parts[j].StartLba, RawLabel,
                              sizeof (RawLabel), NULL, 0, NULL);
        if (BeVolExists (RawBytes, RawLabel)) {
          continue;
        }

        ArmdeckUsbService ();
        if (ArmdeckFatFsMountAt ((UINT8)mBeVolCount, Bio,
                                 Parts[j].StartLba) != EFI_SUCCESS) {
          continue;
        }

        mBeVol[mBeVolCount].Handle  = NULL;
        mBeVol[mBeVolCount].Bio     = Bio;
        mBeVol[mBeVolCount].Drive   = (UINT8)mBeVolCount;
        mBeVol[mBeVolCount].Kind    = Kind;
        mBeVol[mBeVolCount].Part    = j + 1;
        mBeVol[mBeVolCount].Bytes   = Parts[j].Sectors * 512U;
        mBeVol[mBeVolCount].Mounted = TRUE;
        AsciiStrCpyS (mBeVol[mBeVolCount].Tag,
                      sizeof (mBeVol[mBeVolCount].Tag),
                      ((Kind == ARMDECK_BLK_SD) ||
                       Bio->Media->RemovableMedia) ? "SD" : "内置");
        AsciiStrCpyS (mBeVol[mBeVolCount].Label,
                      sizeof (mBeVol[mBeVolCount].Label),
                      (RawLabel[0] != '\0') ? RawLabel : "");
        if (mBeVol[mBeVolCount].Label[0] == '\0') {
          AsciiSPrint (mBeVol[mBeVolCount].Label,
                       sizeof (mBeVol[mBeVolCount].Label), "Part%u", j + 1);
        }

        DEBUG ((EFI_D_ERROR,
                "[ABL] bootopt: raw vol %u %a part=%u label=%a\n",
                mBeVolCount, mBeVol[mBeVolCount].Tag, mBeVol[mBeVolCount].Part,
                mBeVol[mBeVolCount].Label));
        mBeVolCount++;
      }
    }
  }

  FreePool (Handles);
}

/* b483: A3 —— 只有"分区"BlockIo、没有整盘句柄的固件（Odin2P 实测）。把每个
 * 逻辑分区当卷试挂 FatFs（分区内 LBA 0），能挂上才收；A2/A1 已经收过的按
 * 容量 + 卷标去重。 */
STATIC VOID
BeScanPartVolumes (
  VOID
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN        HandleCount = 0;
  UINTN        Idx;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                          &gEfiBlockIoProtocolGuid, NULL,
                                          &HandleCount, &Handles)) ||
      (Handles == NULL)) {
    return;
  }

  for (Idx = 0; (Idx < HandleCount) && (mBeVolCount < ARMDECK_FATFS_DRIVES);
       Idx++) {
    EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;
    UINT32                  Kind;
    UINT64                  Bytes;
    CHAR8                   Label[16];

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
    Label[0] = '\0';
    ArmdeckReadVolumeLabel (Bio, 0, Label, sizeof (Label), NULL, 0, NULL);
    if (BeVolExists (Bytes, Label)) {
      continue;
    }

    ArmdeckUsbService ();
    if (ArmdeckFatFsMountAt ((UINT8)mBeVolCount, Bio, 0) != EFI_SUCCESS) {
      continue;
    }

    mBeVol[mBeVolCount].Handle  = NULL;   /* 分区 BlockIo 句柄 ≠ SFS 句柄 */
    mBeVol[mBeVolCount].Bio     = Bio;
    mBeVol[mBeVolCount].Drive   = (UINT8)mBeVolCount;
    mBeVol[mBeVolCount].Kind    = Kind;
    mBeVol[mBeVolCount].Part    = BePartNum (Handles[Idx]);
    mBeVol[mBeVolCount].Bytes   = Bytes;
    mBeVol[mBeVolCount].Mounted = TRUE;
    AsciiStrCpyS (mBeVol[mBeVolCount].Tag,
                  sizeof (mBeVol[mBeVolCount].Tag),
                  ((Kind == ARMDECK_BLK_SD) || Bio->Media->RemovableMedia)
                      ? "SD"
                      : "内置");
    AsciiStrCpyS (mBeVol[mBeVolCount].Label,
                  sizeof (mBeVol[mBeVolCount].Label), Label);
    if (mBeVol[mBeVolCount].Label[0] == '\0') {
      AsciiSPrint (mBeVol[mBeVolCount].Label,
                   sizeof (mBeVol[mBeVolCount].Label), "Part%u",
                   mBeVol[mBeVolCount].Part);
    }

    DEBUG ((EFI_D_ERROR, "[ABL] bootopt: part vol %u %a part=%u label=%a\n",
            mBeVolCount, mBeVol[mBeVolCount].Tag, mBeVol[mBeVolCount].Part,
            mBeVol[mBeVolCount].Label));
    mBeVolCount++;
  }

  FreePool (Handles);
}

STATIC VOID
BeEnsureVolumes (
  VOID
  )
{
  if (mBeVolCount == 0) {
    mSdBringUpTries = 30;
    (VOID)ArmdeckSdBringUp ();

    /* b475: 先走 A2（整盘 BlockIo → 自己的 GPT/MBR → FatFs）。它不依赖固件
     * 的分区/文件系统驱动，也不会和 A1 撞成两份；只有它一个卷都没找到时，
     * 才退回 A1（固件 SFS 句柄 → 该句柄的分区 BlockIo → FatFs）。 */
    BeScanRawVolumes ();
    if (mBeVolCount == 0) {
      BeScanVolumes ();
    }
    /* b483: A1 也没有（固件连 SFS 句柄都不给）时，直接试挂逻辑分区。 */
    if (mBeVolCount == 0) {
      BeScanPartVolumes ();
    }
  }
}

/* ---------------------------------------------------------------- entries */

STATIC VOID
BeReadTitle (
  IN  UINT32       Vol,
  IN  CONST CHAR8  *Dir,
  OUT CHAR8        *Out,
  IN  UINTN        OutSize
  )
{
  CHAR8  Path[BE_PATH_LEN];
  VOID   *Buf;
  UINTN  Len;
  UINTN  i;
  UINTN  N;

  if ((Out == NULL) || (OutSize == 0) || (Dir == NULL) || (Dir[0] == '\0')) {
    return;
  }
  Out[0] = '\0';

  if ((Dir[0] == '\\') && (Dir[1] == '\0')) {
    AsciiSPrint (Path, sizeof (Path), "\\title.txt");
  } else if (Dir[AsciiStrLen (Dir) - 1] == '\\') {
    AsciiSPrint (Path, sizeof (Path), "%a%a", Dir, "title.txt");
  } else {
    AsciiSPrint (Path, sizeof (Path), "%a\\title.txt", Dir);
  }

  Buf = NULL;
  Len = 0;
  if (EFI_ERROR (ArmdeckFatFsReadFile (mBeVol[Vol].Drive, Path, &Buf, &Len)) ||
      (Buf == NULL)) {
    return;
  }

  N = (Len < (OutSize - 1)) ? Len : (OutSize - 1);
  for (i = 0; i < N; i++) {
    if ((((CHAR8 *)Buf)[i] == '\r') || (((CHAR8 *)Buf)[i] == '\n')) {
      break;
    }
    Out[i] = ((CHAR8 *)Buf)[i];
  }
  Out[i] = '\0';
  while ((i > 0) && (Out[i - 1] == ' ')) {
    Out[--i] = '\0';
  }
  FreePool (Buf);
}

STATIC VOID
BeAddLinux (
  IN UINT32       Vol,
  IN CONST CHAR8  *Dir,
  IN CONST CHAR8  *Kernel,
  IN CONST CHAR8  *Initrd,
  IN CONST CHAR8  *Dtb,
  IN UINT32       KernelSize,
  IN UINT32       InitrdSize,
  IN UINT32       DtbSize,
  IN UINT32       Kind
  )
{
  BE_ENTRY *E;
  CHAR8     Rel[BE_PATH_LEN];

  if (mLinuxCount >= BE_LINUX_MAX) {
    return;
  }

  E = &mLinux[mLinuxCount];
  ZeroMem (E, sizeof (*E));
  E->Kind       = Kind;
  E->Vol        = Vol;
  E->Drive      = mBeVol[Vol].Drive;
  E->KernelSize = KernelSize;
  E->InitrdSize = InitrdSize;
  E->DtbSize    = DtbSize;
  AsciiStrnCpyS (E->Dir, sizeof (E->Dir), (Dir != NULL) ? Dir : "\\",
                 sizeof (E->Dir) - 1);
  if (Kernel != NULL) {
    AsciiStrnCpyS (E->Kernel, sizeof (E->Kernel), Kernel,
                   sizeof (E->Kernel) - 1);
  }
  if (Initrd != NULL) {
    AsciiStrnCpyS (E->Initrd, sizeof (E->Initrd), Initrd,
                   sizeof (E->Initrd) - 1);
  }
  if (Dtb != NULL) {
    AsciiStrnCpyS (E->Dtb, sizeof (E->Dtb), Dtb, sizeof (E->Dtb) - 1);
  }

  Rel[0] = '\0';
  if ((E->Dir[0] == '\\') && (E->Dir[1] != '\0')) {
    AsciiStrnCpyS (Rel, sizeof (Rel), E->Dir + 1, sizeof (Rel) - 1);
  } else if (E->Dir[0] != '\\') {
    AsciiStrnCpyS (Rel, sizeof (Rel), E->Dir, sizeof (Rel) - 1);
  }

  {
    CHAR8        Name[BE_LABEL_LEN];
    CONST CHAR8  *P;
    CONST CHAR8  *Last;

    Name[0] = '\0';

    if (Kind == BE_KIND_BOOTIMG) {
      AsciiSPrint (Name, sizeof (Name), "%a",
                   BeAsciiEqual (E->Kernel, "boot.img") ? "boot.img"
                                                        : "ROCKNIX KERNEL");
    } else {
      BeReadTitle (Vol, Dir, Name, sizeof (Name));
      if (Name[0] == '\0') {
        if (Rel[0] != '\0') {
          /* LK 的子目录条目用目录名；这里取最后一级。 */
          Last = Rel;
          for (P = Rel; *P != '\0'; P++) {
            if (*P == '\\') {
              Last = P + 1;
            }
          }
          AsciiStrnCpyS (Name, sizeof (Name), Last, sizeof (Name) - 1);
        } else {
          AsciiStrCpyS (Name, sizeof (Name), "卡根目录");
        }
      }
    }

    AsciiSPrint (E->Label, sizeof (E->Label), "%a:%a", mBeVol[Vol].Tag, Name);
  }

  mLinuxCount++;
}

STATIC VOID
BeAddEfi (
  IN UINT32       Vol,
  IN CONST CHAR8  *Path,
  IN UINT32       Size
  )
{
  BE_ENTRY *E;
  CONST CHAR8 *Rel;

  if (mEfiCount >= BE_EFI_MAX) {
    return;
  }

  E = &mEfi[mEfiCount];
  ZeroMem (E, sizeof (*E));
  E->Kind       = BE_KIND_EFI;
  E->Vol        = Vol;
  E->Drive      = mBeVol[Vol].Drive;
  E->KernelSize = Size;
  AsciiStrnCpyS (E->Path, sizeof (E->Path), Path, sizeof (E->Path) - 1);

  Rel = (E->Path[0] == '\\') ? E->Path + 1 : E->Path;
  AsciiSPrint (E->Label, sizeof (E->Label), "%a:%a", mBeVol[Vol].Tag, Rel);
  mEfiCount++;
}

STATIC VOID
BeScanDir (
  IN UINT32       Vol,
  IN CONST CHAR8  *Dir,
  IN UINT32       Depth
  )
{
  DIR      D;
  FILINFO  Fi;
  FRESULT  Fr;
  CHAR8    Full[BE_PATH_LEN];
  CHAR8    Kernel[BE_NAME_LEN];
  CHAR8    Initrd[BE_NAME_LEN];
  CHAR8    Dtb[BE_NAME_LEN];
  CHAR8    BootImg[BE_NAME_LEN];
  UINT32   KernelSize;
  UINT32   InitrdSize;
  UINT32   DtbSize;
  UINT32   BootImgSize;
  BOOLEAN  HaveKernel;
  BOOLEAN  Root;

  if (Depth > BE_MAX_DEPTH) {
    return;
  }

  AsciiSPrint (Full, sizeof (Full), "%u:%a", (UINT32)mBeVol[Vol].Drive, Dir);
  Fr = f_opendir (&D, Full);
  if (Fr != FR_OK) {
    return;
  }

  ZeroMem (Kernel, sizeof (Kernel));
  ZeroMem (Initrd, sizeof (Initrd));
  ZeroMem (Dtb, sizeof (Dtb));
  ZeroMem (BootImg, sizeof (BootImg));
  KernelSize  = 0;
  InitrdSize  = 0;
  DtbSize     = 0;
  BootImgSize = 0;
  HaveKernel  = FALSE;
  Root        = (Depth == 0);

  while (TRUE) {
    ZeroMem (&Fi, sizeof (Fi));
    Fr = f_readdir (&D, &Fi);
    if ((Fr != FR_OK) || (Fi.fname[0] == '\0')) {
      break;
    }
    if ((Fi.fattrib & AM_DIR) != 0) {
      continue;
    }

    if (BeNameIsKernel (Fi.fname)) {
      if (!HaveKernel || BeAsciiEqual (Fi.fname, "Image.gz") ||
          (!BeAsciiEqual (Kernel, "Image.gz") &&
           BeAsciiEqual (Fi.fname, "Image"))) {
        AsciiStrnCpyS (Kernel, sizeof (Kernel), Fi.fname,
                       sizeof (Kernel) - 1);
        KernelSize  = (UINT32)Fi.fsize;
        HaveKernel  = TRUE;
      }
    } else if (BeNameIsInitrd (Fi.fname)) {
      if ((Initrd[0] == '\0') || BeAsciiEqual (Fi.fname, "initramfs.gz")) {
        AsciiStrnCpyS (Initrd, sizeof (Initrd), Fi.fname,
                       sizeof (Initrd) - 1);
        InitrdSize = (UINT32)Fi.fsize;
      }
    } else if (BeAsciiEqual (Fi.fname, "dtbs.img") ||
               BeAsciiEqual (Fi.fname, "board.dtb")) {
      if ((Dtb[0] == '\0') || BeAsciiEqual (Fi.fname, "dtbs.img")) {
        AsciiStrnCpyS (Dtb, sizeof (Dtb), Fi.fname, sizeof (Dtb) - 1);
        DtbSize = (UINT32)Fi.fsize;
      }
    } else if (BeEndsWith (Fi.fname, ".efi") &&
               (mBeVol[Vol].Handle != NULL)) {
      /* 自研枚举的卷没有固件句柄，无法构造 FileDevicePath，不列 .EFI。 */
      CHAR8 FullPath[BE_PATH_LEN];
      if (Dir[0] == '\\' && Dir[1] == '\0') {
        AsciiSPrint (FullPath, sizeof (FullPath), "\\%a", Fi.fname);
      } else if (Dir[AsciiStrLen (Dir) - 1] == '\\') {
        AsciiSPrint (FullPath, sizeof (FullPath), "%a%a", Dir, Fi.fname);
      } else {
        AsciiSPrint (FullPath, sizeof (FullPath), "%a\\%a", Dir, Fi.fname);
      }
      BeAddEfi (Vol, FullPath, (UINT32)Fi.fsize);
    }

    if (Root &&
        (BeAsciiEqual (Fi.fname, "KERNEL") ||
         BeAsciiEqual (Fi.fname, "boot.img"))) {
      if ((BootImg[0] == '\0') || BeAsciiEqual (Fi.fname, "KERNEL")) {
        AsciiStrnCpyS (BootImg, sizeof (BootImg), Fi.fname,
                       sizeof (BootImg) - 1);
        BootImgSize = (UINT32)Fi.fsize;
      }
    }
  }

  f_closedir (&D);

  if (HaveKernel) {
    BeAddLinux (Vol, Dir, Kernel, Initrd, Dtb, KernelSize, InitrdSize,
                DtbSize, BE_KIND_LINUX);
  }
  if (Root && (BootImg[0] != '\0')) {
    BeAddLinux (Vol, Dir, BootImg, NULL, NULL, BootImgSize, 0, 0,
                BE_KIND_BOOTIMG);
  }

  if (Depth >= BE_MAX_DEPTH) {
    return;
  }

  /* 第二遍专门下钻目录：FILINFO 的名字只在下一次 readdir 前有效，所以
   * 不在第一遍里递归。 */
  Fr = f_opendir (&D, Full);
  if (Fr != FR_OK) {
    return;
  }
  while (TRUE) {
    CHAR8 Child[BE_PATH_LEN];

    ZeroMem (&Fi, sizeof (Fi));
    Fr = f_readdir (&D, &Fi);
    if ((Fr != FR_OK) || (Fi.fname[0] == '\0')) {
      break;
    }
    if ((Fi.fattrib & AM_DIR) == 0) {
      continue;
    }
    if (BeAsciiEqual (Fi.fname, ".") || BeAsciiEqual (Fi.fname, "..")) {
      continue;
    }
    /* ARMDECK.prev / ARMDECK.new are update rollback/staging copies, not
     * separate boot entries. Hide them from the boot-options list. */
    if (BeAsciiEqual (Fi.fname, "ARMDECK.prev") ||
        BeAsciiEqual (Fi.fname, "ARMDECK.new")) {
      continue;
    }

    if (Dir[0] == '\\' && Dir[1] == '\0') {
      AsciiSPrint (Child, sizeof (Child), "\\%a", Fi.fname);
    } else if (Dir[AsciiStrLen (Dir) - 1] == '\\') {
      AsciiSPrint (Child, sizeof (Child), "%a%a", Dir, Fi.fname);
    } else {
      AsciiSPrint (Child, sizeof (Child), "%a\\%a", Dir, Fi.fname);
    }
    BeScanDir (Vol, Child, Depth + 1);
  }
  f_closedir (&D);
}

STATIC VOID
BeScanEntries (
  VOID
  )
{
  UINT32 i;

  if (mBeScanned) {
    return;
  }

  BeEnsureVolumes ();
  mLinuxCount = 0;
  mEfiCount   = 0;
  ZeroMem (mLinux, sizeof (mLinux));
  ZeroMem (mEfi, sizeof (mEfi));

  for (i = 0; i < mBeVolCount; i++) {
    if (mBeVol[i].Mounted) {
      BeScanDir (i, "\\", 0);
    }
  }

  mBeScanned = TRUE;
  DEBUG ((EFI_D_ERROR, "[ABL] bootopt: %u linux, %u efi entries\n",
          mLinuxCount, mEfiCount));
}

STATIC VOID
BeBuildItems (
  VOID
  )
{
  UINT32 i;

  mItemCount = 0;

  ZeroMem (&mItems[mItemCount], sizeof (mItems[mItemCount]));
  mItems[mItemCount].Kind = BE_KIND_ANDROID;
  AsciiStrCpyS (mItems[mItemCount].Label, BE_LABEL_LEN, "Android（正常启动）");
  mItemCount++;

  for (i = 0; (i < mLinuxCount) && (mItemCount < BE_MAX_ENTRIES); i++) {
    mItems[mItemCount] = mLinux[i];
    mItemCount++;
  }
  for (i = 0; (i < mEfiCount) && (mItemCount < BE_MAX_ENTRIES); i++) {
    mItems[mItemCount] = mEfi[i];
    mItemCount++;
  }

  ZeroMem (&mItems[mItemCount], sizeof (mItems[mItemCount]));
  mItems[mItemCount].Kind = BE_KIND_BROWSE;
  AsciiStrCpyS (mItems[mItemCount].Label, BE_LABEL_LEN, "浏览分区文件");
  mItemCount++;

  ZeroMem (&mItems[mItemCount], sizeof (mItems[mItemCount]));
  mItems[mItemCount].Kind = BE_KIND_BACK;
  AsciiStrCpyS (mItems[mItemCount].Label, BE_LABEL_LEN, "返回主菜单");
  mItemCount++;
}

/* -------------------------------------------------------------- last boot */

STATIC VOID
BeSaveLast (
  IN CONST BE_ENTRY  *Entry
  )
{
  BE_LAST_RECORD Rec;
  UINT32         Size;
  EFI_STATUS     Status;

  if ((Entry == NULL) ||
      ((Entry->Kind != BE_KIND_LINUX) && (Entry->Kind != BE_KIND_BOOTIMG) &&
       (Entry->Kind != BE_KIND_EFI)) ||
      (Entry->Vol >= mBeVolCount)) {
    return;
  }

  ZeroMem (&Rec, sizeof (Rec));
  Rec.Magic   = BE_LAST_MAGIC;
  Rec.VolKind = mBeVol[Entry->Vol].Kind;
  Rec.Part    = mBeVol[Entry->Vol].Part;
  Rec.Kind    = Entry->Kind;
  AsciiStrnCpyS (Rec.Path, sizeof (Rec.Path),
                 (Entry->Kind == BE_KIND_EFI) ? Entry->Path : Entry->Dir,
                 sizeof (Rec.Path) - 1);
  AsciiStrnCpyS (Rec.Kernel, sizeof (Rec.Kernel), Entry->Kernel,
                 sizeof (Rec.Kernel) - 1);
  AsciiStrnCpyS (Rec.Initrd, sizeof (Rec.Initrd), Entry->Initrd,
                 sizeof (Rec.Initrd) - 1);
  AsciiStrnCpyS (Rec.Dtb, sizeof (Rec.Dtb), Entry->Dtb,
                 sizeof (Rec.Dtb) - 1);
  AsciiStrnCpyS (Rec.Label, sizeof (Rec.Label), Entry->Label,
                 sizeof (Rec.Label) - 1);
  Rec.Crc = BeCrc ((CONST UINT8 *)&Rec.VolKind,
                   sizeof (Rec) - OFFSET_OF (BE_LAST_RECORD, VolKind));

  CopyMem (&mLast, &Rec, sizeof (mLast));
  mLastLoaded = TRUE;
  mLastError[0] = '\0';

  Size = sizeof (Rec);
  (VOID)ArmdeckSettingsMiscBlockIo (TRUE, BE_LAST_BLOCK, &Rec, Size);
  Status = gRT->SetVariable (L"ArmdeckLastBoot", &gQcomTokenSpaceGuid,
                             EFI_VARIABLE_BOOTSERVICE_ACCESS |
                                 EFI_VARIABLE_RUNTIME_ACCESS |
                                 EFI_VARIABLE_NON_VOLATILE,
                             sizeof (Rec), &Rec);
  ArmdeckLog ("[ABL] bootopt: last record kind=%u part=%u crc=%x var=%r\n",
              Rec.Kind, Rec.Part, Rec.Crc, Status);
}

STATIC VOID
BeLoadLast (
  VOID
  )
{
  UINTN       Size;
  EFI_STATUS  Status;
  BE_LAST_RECORD Rec;

  if (mLastLoaded) {
    return;
  }
  mLastLoaded = TRUE;
  ZeroMem (&mLast, sizeof (mLast));
  mLastError[0] = '\0';

  Size = sizeof (mLast);
  Status = gRT->GetVariable (L"ArmdeckLastBoot", &gQcomTokenSpaceGuid, NULL,
                             &Size, &mLast);
  if ((Status != EFI_SUCCESS) || (Size != sizeof (mLast)) ||
      (mLast.Magic != BE_LAST_MAGIC) ||
      (mLast.Crc != BeCrc ((CONST UINT8 *)&mLast.VolKind,
                           sizeof (mLast) - OFFSET_OF (BE_LAST_RECORD, VolKind)))) {
    Size = sizeof (Rec);
    ZeroMem (&Rec, sizeof (Rec));
    if (ArmdeckSettingsMiscBlockIo (FALSE, BE_LAST_BLOCK, &Rec, Size) &&
        (Rec.Magic == BE_LAST_MAGIC) &&
        (Rec.Crc == BeCrc ((CONST UINT8 *)&Rec.VolKind,
                           sizeof (Rec) - OFFSET_OF (BE_LAST_RECORD, VolKind)))) {
      CopyMem (&mLast, &Rec, sizeof (mLast));
    } else {
      ZeroMem (&mLast, sizeof (mLast));
    }
  }

  if (mLast.Magic != BE_LAST_MAGIC) {
    AsciiStrCpyS (mLastError, sizeof (mLastError), "没有上次启动记录");
  }
}

STATIC BE_VOLUME *
BeFindVolume (
  IN UINT32  Kind,
  IN UINT32  Part
  )
{
  UINT32 i;

  for (i = 0; i < mBeVolCount; i++) {
    if ((mBeVol[i].Mounted) && (mBeVol[i].Kind == Kind) &&
        (mBeVol[i].Part == Part)) {
      return &mBeVol[i];
    }
  }

  return NULL;
}

STATIC EFI_STATUS
BeResolveLast (
  OUT BE_ENTRY  *Out
  )
{
  BE_VOLUME  *Vol;
  BE_LAST_RECORD *Rec;
  CHAR8       Full[BE_PATH_LEN];

  Out->Kind = 0xFF;
  mLastError[0] = '\0';
  BeLoadLast ();

  if (mLast.Magic != BE_LAST_MAGIC) {
    AsciiStrCpyS (mLastError, sizeof (mLastError), "没有上次启动记录");
    return EFI_NOT_FOUND;
  }

  BeEnsureVolumes ();
  Vol = BeFindVolume (mLast.VolKind, mLast.Part);
  if (Vol == NULL) {
    AsciiStrCpyS (mLastError, sizeof (mLastError),
                  "上次启动的分区已不存在");
    return EFI_NOT_FOUND;
  }

  Rec = &mLast;
  ZeroMem (Out, sizeof (*Out));
  Out->Kind  = Rec->Kind;
  Out->Vol   = (UINT32)(Vol - mBeVol);
  Out->Drive = Vol->Drive;
  AsciiStrnCpyS (Out->Dir, sizeof (Out->Dir), Rec->Path,
                 sizeof (Out->Dir) - 1);
  AsciiStrnCpyS (Out->Kernel, sizeof (Out->Kernel), Rec->Kernel,
                 sizeof (Out->Kernel) - 1);
  AsciiStrnCpyS (Out->Initrd, sizeof (Out->Initrd), Rec->Initrd,
                 sizeof (Out->Initrd) - 1);
  AsciiStrnCpyS (Out->Dtb, sizeof (Out->Dtb), Rec->Dtb,
                 sizeof (Out->Dtb) - 1);
  AsciiStrnCpyS (Out->Path, sizeof (Out->Path), Rec->Path,
                 sizeof (Out->Path) - 1);
  AsciiStrnCpyS (Out->Label, sizeof (Out->Label), Rec->Label,
                 sizeof (Out->Label) - 1);

  if (Rec->Kind == BE_KIND_EFI) {
    AsciiSPrint (Full, sizeof (Full), "%u:%a", (UINT32)Out->Drive,
                 Out->Path);
    {
      FILINFO Fi;
      if ((f_stat (Full, &Fi) != FR_OK) || ((Fi.fattrib & AM_DIR) != 0)) {
        AsciiStrCpyS (mLastError, sizeof (mLastError),
                      "上次启动的 EFI 文件已不存在");
        return EFI_NOT_FOUND;
      }
    }
  } else if (Rec->Kind == BE_KIND_LINUX) {
    if (Out->Kernel[0] == '\0') {
      AsciiStrCpyS (mLastError, sizeof (mLastError),
                    "上次启动记录缺少内核文件名");
      return EFI_NOT_FOUND;
    }
    AsciiSPrint (Full, sizeof (Full), "%u:%a\\%a", (UINT32)Out->Drive,
                 Out->Dir, Out->Kernel);
    {
      FILINFO Fi;
      if (f_stat (Full, &Fi) != FR_OK) {
        AsciiStrCpyS (mLastError, sizeof (mLastError),
                      "上次启动的内核文件已不存在");
        return EFI_NOT_FOUND;
      }
    }
  } else if (Rec->Kind == BE_KIND_BOOTIMG) {
    AsciiSPrint (Full, sizeof (Full), "%u:%a\\%a", (UINT32)Out->Drive,
                 Out->Dir, Out->Kernel);
    {
      FILINFO Fi;
      if (f_stat (Full, &Fi) != FR_OK) {
        AsciiStrCpyS (mLastError, sizeof (mLastError),
                      "上次启动的镜像已不存在");
        return EFI_NOT_FOUND;
      }
    }
  } else {
    AsciiStrCpyS (mLastError, sizeof (mLastError), "上次启动记录无效");
    return EFI_NOT_FOUND;
  }

  return EFI_SUCCESS;
}

/* ------------------------------------------------------------------- boot */

STATIC EFI_STATUS
BeReadFile (
  IN  CONST BE_ENTRY  *Entry,
  IN  CONST CHAR8     *Path,
  OUT VOID            **Buffer,
  OUT UINTN           *Size
  )
{
  return ArmdeckFatFsReadFile (Entry->Drive, Path, Buffer, Size);
}

STATIC VOID
BeReadCmdline (
  IN  CONST BE_ENTRY  *Entry,
  OUT CHAR8           *Out,
  IN  UINTN           OutSize
  )
{
  CHAR8   Path[BE_PATH_LEN];
  VOID    *Buf;
  UINTN   Len;
  UINTN   i;
  UINTN   N;

  if ((Out == NULL) || (OutSize == 0)) {
    return;
  }
  Out[0] = '\0';

  AsciiSPrint (Path, sizeof (Path), "%a\\cmdline.txt", Entry->Dir);
  Buf = NULL;
  Len = 0;
  if (EFI_ERROR (ArmdeckFatFsReadFile (Entry->Drive, Path, &Buf, &Len)) ||
      (Buf == NULL)) {
    return;
  }

  N = (Len < (OutSize - 1)) ? Len : (OutSize - 1);
  for (i = 0; i < N; i++) {
    CHAR8 Ch = ((CHAR8 *)Buf)[i];
    if ((Ch == '\r') || (Ch == '\n')) {
      break;
    }
    Out[i] = Ch;
  }
  Out[i] = '\0';
  while ((i > 0) && (Out[i - 1] == ' ')) {
    Out[--i] = '\0';
  }
  FreePool (Buf);
}

STATIC EFI_STATUS
BeBootLinux (
  IN CONST BE_ENTRY  *Entry
  )
{
  EFI_STATUS         Status;
  VOID              *Kernel;
  VOID              *Initrd;
  VOID              *Dtb;
  UINTN              KernelSize;
  UINTN              InitrdSize;
  UINTN              DtbSize;
  VOID               *AppendDtb;
  UINTN              AppendDtbSize;
  CHAR8              Path[BE_PATH_LEN];
  UINT8             *Image;
  UINTN              ImageSize;
  UINTN              Offset;
  boot_img_hdr      *Hdr;
  struct boot_img_hdr_v1 *Hdr1;
  struct boot_img_hdr_v2 *Hdr2;

  Kernel        = NULL;
  Initrd        = NULL;
  Dtb           = NULL;
  KernelSize    = 0;
  InitrdSize    = 0;
  DtbSize       = 0;
  AppendDtb     = NULL;
  AppendDtbSize = 0;

  ArmdeckBootLogBegin (Entry->Label,
                       (Entry->Kind == BE_KIND_BOOTIMG)
                           ? "正在加载 KERNEL..."
                           : "正在加载 Linux...");
  ArmdeckBootLogProgress (10, NULL);

  AsciiSPrint (Path, sizeof (Path), "%a\\%a", Entry->Dir, Entry->Kernel);
  Status = BeReadFile (Entry, Path, &Kernel, &KernelSize);
  if (EFI_ERROR (Status) || (Kernel == NULL)) {
    AsciiSPrint (mLastError, sizeof (mLastError), "读取内核失败: %a", Path);
    return EFI_LOAD_ERROR;
  }

  ArmdeckBootLogProgress (30,
                          (Entry->Kind == BE_KIND_BOOTIMG)
                              ? "正在准备启动参数..."
                              : "正在读取 initramfs...");

  if (Entry->Kind == BE_KIND_LINUX) {
    if (Entry->Initrd[0] != '\0') {
      AsciiSPrint (Path, sizeof (Path), "%a\\%a", Entry->Dir, Entry->Initrd);
      if (!EFI_ERROR (BeReadFile (Entry, Path, &Initrd, &InitrdSize))) {
        DEBUG ((EFI_D_ERROR, "[ABL] bootopt: initrd %a %u bytes\n",
                Entry->Initrd, (UINT32)InitrdSize));
      }
    }
    if (Entry->Dtb[0] != '\0') {
      AsciiSPrint (Path, sizeof (Path), "%a\\%a", Entry->Dir, Entry->Dtb);
      if (!EFI_ERROR (BeReadFile (Entry, Path, &Dtb, &DtbSize))) {
        DEBUG ((EFI_D_ERROR, "[ABL] bootopt: dtb %a %u bytes\n",
                Entry->Dtb, (UINT32)DtbSize));
      }
    }
  }

  ArmdeckBootLogProgress (55, "正在准备 DTB...");

  /* 先按原流程扫描 \boot\grub\*.dtb；没有再用条目目录里的 DTB/容器。
   * b470: 自研枚举的卷没有固件句柄，直接走容器 DTB。 */
  Status = EFI_NOT_FOUND;
  if (mBeVol[Entry->Vol].Handle != NULL) {
    Status = ArmdeckInstallMatchingFdt (mBeVol[Entry->Vol].Handle);
  }
  if (EFI_ERROR (Status) && (Dtb != NULL) && (DtbSize >= 0x28)) {
    Status = ArmdeckInstallMatchingFdtFromBuffer (Dtb, DtbSize);
  }
  if (EFI_ERROR (Status)) {
    AsciiSPrint (mLastError, sizeof (mLastError),
                 "没有匹配 DTB（请先在主菜单选择机型）");
    ArmdeckLog ("[ABL] bootopt: no matching DTB\n");
    if (Kernel != NULL) {
      FreePool (Kernel);
    }
    if (Initrd != NULL) {
      FreePool (Initrd);
    }
    if (Dtb != NULL) {
      FreePool (Dtb);
    }
    return EFI_NOT_FOUND;
  }

  /* 只 append 已安装的那一份 FDT，不能把整个 dtbs.img 容器写进 kernel 段
   * （LK 的 sd_dtbo_collapse 也是先挑一份）。 */
  if (!EFI_ERROR (ArmdeckGetInstalledFdt (&AppendDtb, &AppendDtbSize)) &&
      (AppendDtb != NULL) && (AppendDtbSize >= 0x28)) {
    /* use installed FDT */
  } else if ((Dtb != NULL) && (DtbSize >= 0x28)) {
    AppendDtb     = Dtb;
    AppendDtbSize = DtbSize;
  }

  ArmdeckBootLogProgress (75,
                          (Entry->Kind == BE_KIND_BOOTIMG)
                              ? "正在启动 KERNEL..."
                              : "正在组装启动镜像...");

  if (Entry->Kind == BE_KIND_BOOTIMG) {
    ArmdeckBootLogProgress (90, "正在启动 KERNEL...");
    if (mBePreJumpHook != NULL) {
      mBePreJumpHook ();
    }
    Status = ArmdeckBootKernelBuffer (Kernel, KernelSize,
                                      mBeVol[Entry->Vol].Handle);
    FreePool (Kernel);
    if (EFI_ERROR (Status)) {
      AsciiSPrint (mLastError, sizeof (mLastError),
                   "KERNEL 启动失败: %r", Status);
    }
    return Status;
  }

  /* 和 ROCKNIX 的 /KERNEL 一样用 v0：DTB 直接 append 在 kernel 段尾部。
   * 之前用 v2 + 独立 dtb 段，ABL 能跳但会黑屏；ROCKNIX KERNEL 的 v0
   * 布局已验证可启动。 */
  ImageSize = 2048 +
              ALIGN_VALUE (KernelSize + AppendDtbSize, 2048) +
              ALIGN_VALUE (InitrdSize, 2048);
  Image = AllocateZeroPool (ImageSize);
  if (Image == NULL) {
    FreePool (Kernel);
    if (Initrd != NULL) {
      FreePool (Initrd);
    }
    if (Dtb != NULL) {
      FreePool (Dtb);
    }
    return EFI_OUT_OF_RESOURCES;
  }

  Hdr = (boot_img_hdr *)Image;
  CopyMem (Hdr->magic, BOOT_MAGIC, BOOT_MAGIC_SIZE);
  Hdr->kernel_size    = (UINT32)(KernelSize + AppendDtbSize);
  Hdr->kernel_addr    = 0x10008000U;
  Hdr->ramdisk_size   = (UINT32)InitrdSize;
  Hdr->ramdisk_addr   = 0x16000000U;
  Hdr->second_size    = 0;
  Hdr->second_addr    = 0x10000000U;
  Hdr->tags_addr      = 0x10000100U;
  Hdr->page_size      = 2048;
  Hdr->header_version = 0;
  Hdr->os_version     = 0x180001A9U;
  {
    CHAR8 Extra[BOOT_ARGS_SIZE];

    Extra[0] = '\0';
    BeReadCmdline (Entry, Extra, sizeof (Extra));
    if (Extra[0] == '\0') {
      AsciiStrCpyS (Extra, sizeof (Extra),
                    "console=tty0 loglevel=8 ignore_loglevel rootwait");
    }
    AsciiStrnCpyS ((CHAR8 *)Hdr->cmdline, BOOT_ARGS_SIZE, Extra,
                   BOOT_ARGS_SIZE - 1);
  }

  Offset = 2048;
  CopyMem (Image + Offset, Kernel, KernelSize);
  if ((AppendDtb != NULL) && (AppendDtbSize != 0)) {
    CopyMem (Image + Offset + KernelSize, AppendDtb, AppendDtbSize);
  }
  Offset += ALIGN_VALUE (KernelSize + AppendDtbSize, 2048);
  if (InitrdSize != 0) {
    CopyMem (Image + Offset, Initrd, InitrdSize);
  }

  ArmdeckLog ("[ABL] bootopt: boot linux %a k=%u r=%u d=%u\n", Entry->Label,
              (UINT32)KernelSize, (UINT32)InitrdSize, (UINT32)DtbSize);

  ArmdeckBootLogProgress (95, "正在启动 Linux...");
  if (mBePreJumpHook != NULL) {
    mBePreJumpHook ();
  }
  Status = ArmdeckBootKernelBuffer (Image, ImageSize,
                                    mBeVol[Entry->Vol].Handle);
  if (EFI_ERROR (Status)) {
    AsciiSPrint (mLastError, sizeof (mLastError),
                 "Linux 启动失败: %r", Status);
  }
  FreePool (Image);
  FreePool (Kernel);
  if (Initrd != NULL) {
    FreePool (Initrd);
  }
  if (Dtb != NULL) {
    FreePool (Dtb);
  }
  return Status;
}

STATIC EFI_STATUS
BeBootEfi (
  IN CONST BE_ENTRY  *Entry
  )
{
  EFI_STATUS  Status;
  VOID        *Buffer;
  UINTN       Size;
  CHAR16      UniPath[BE_PATH_LEN];
  CONST CHAR8 *Name;

  Buffer = NULL;
  Size   = 0;

  if (mBeVol[Entry->Vol].Handle == NULL) {
    AsciiSPrint (mLastError, sizeof (mLastError),
                 "该分区没有固件文件系统句柄，EFI 启动不可用");
    return EFI_UNSUPPORTED;
  }

  ArmdeckBootLogBegin (Entry->Label, "正在加载 EFI...");
  ArmdeckBootLogProgress (15, NULL);

  Status = BeReadFile (Entry, Entry->Path, &Buffer, &Size);
  if (EFI_ERROR (Status) || (Buffer == NULL)) {
    AsciiSPrint (mLastError, sizeof (mLastError), "读取 EFI 失败: %a",
                 Entry->Path);
    return EFI_LOAD_ERROR;
  }

  ArmdeckBootLogProgress (60, "正在准备启动 EFI...");

  if (EFI_ERROR (AsciiStrToUnicodeStrS (Entry->Path, UniPath,
                                        ARRAY_SIZE (UniPath)))) {
    FreePool (Buffer);
    return EFI_INVALID_PARAMETER;
  }

  Name = Entry->Path;
  {
    CONST CHAR8 *P = Entry->Path;
    while (*P != '\0') {
      if ((*P == '\\') || (*P == '/')) {
        Name = P + 1;
      }
      P++;
    }
  }

  ArmdeckBootLogProgress (90, "正在启动 EFI...");
  Status = ArmdeckEspBootFile (mBeVol[Entry->Vol].Handle, UniPath, Name,
                               Buffer, Size);
  FreePool (Buffer);
  if (EFI_ERROR (Status)) {
    AsciiSPrint (mLastError, sizeof (mLastError), "EFI 启动失败: %r", Status);
  }
  return Status;
}

STATIC EFI_STATUS
BeBootEntry (
  IN CONST BE_ENTRY  *Entry
  )
{
  if (Entry->Kind == BE_KIND_EFI) {
    return BeBootEfi (Entry);
  }
  if ((Entry->Kind == BE_KIND_LINUX) || (Entry->Kind == BE_KIND_BOOTIMG)) {
    return BeBootLinux (Entry);
  }

  return EFI_UNSUPPORTED;
}

/* --------------------------------------------------------------- menu page */

STATIC UINT32
BeItemColor (
  IN UINT32  Kind
  )
{
  switch (Kind) {
  case BE_KIND_LINUX:
  case BE_KIND_BOOTIMG:
  case BE_KIND_ANDROID:
    return BGR_GREEN;
  case BE_KIND_EFI:
  case BE_KIND_BROWSE:
    return BGR_CYAN;
  default:
    return BGR_WHITE;
  }
}

STATIC UINT32
BeItemAction (
  IN UINT32  Kind
  )
{
  switch (Kind) {
  case BE_KIND_ANDROID:
    return ARMDECK_BOOT_ANDROID;
  case BE_KIND_LINUX:
  case BE_KIND_BOOTIMG:
  case BE_KIND_EFI:
    return ARMDECK_BOOT_PICK;
  case BE_KIND_BROWSE:
    return ARMDECK_BOOT_BROWSE;
  default:
    return ARMDECK_BACK;
  }
}

STATIC VOID
BeSizeStr (
  IN  UINT32  Size,
  OUT CHAR8   *Out,
  IN  UINTN   OutSize
  )
{
  if (Size >= (1024U * 1024U)) {
    AsciiSPrint (Out, OutSize, "%u.%u MB", Size >> 20,
                 ((Size >> 10) & 0x3FF) * 10 / 1024);
  } else if (Size >= 1024U) {
    AsciiSPrint (Out, OutSize, "%u KB", Size >> 10);
  } else {
    AsciiSPrint (Out, OutSize, "%u B", Size);
  }
}

/* 说明卡用：按当前机型实际匹配一次 dtbs.img，结果缓存进条目。
 * 与启动时的 ArmdeckInstallMatchingFdtFromBuffer() 共用同一套匹配逻辑。 */
STATIC VOID
BeResolveFdtMatch (
  IN OUT BE_ENTRY  *Entry
  )
{
  CHAR8  Path[BE_PATH_LEN];
  CHAR8  Sel[64];
  VOID   *Buf;
  UINTN  Size;

  if (Entry->FdtMatchState != 0) {
    return;
  }

  Entry->FdtMatchState = 3;
  Entry->FdtMatch[0]   = '\0';
  Entry->FdtTag[0]     = '\0';

  if ((Entry->Kind != BE_KIND_LINUX) || (Entry->Dtb[0] == '\0')) {
    return;
  }
  if (BeAsciiEqual (Entry->Dtb, "board.dtb")) {
    Entry->FdtMatchState = 4;
    return;
  }

  Sel[0] = '\0';
  if (EFI_ERROR (ArmdeckGetModelSelection (Sel, sizeof (Sel))) ||
      (Sel[0] == '\0')) {
    Entry->FdtMatchState = 2;
    return;
  }

  AsciiSPrint (Path, sizeof (Path), "%a\\%a", Entry->Dir, Entry->Dtb);
  Buf  = NULL;
  Size = 0;
  if (EFI_ERROR (BeReadFile (Entry, Path, &Buf, &Size)) || (Buf == NULL)) {
    return;
  }

  if (!EFI_ERROR (ArmdeckDescribeMatchingFdt (
                      Buf, Size,
                      Entry->FdtMatch, sizeof (Entry->FdtMatch),
                      Entry->FdtTag, sizeof (Entry->FdtTag)))) {
    Entry->FdtMatchState = 1;
  }

  FreePool (Buf);
}

STATIC VOID
BeItemDesc (
  IN OUT BE_ENTRY  *Entry,
  OUT CHAR8        *Desc,
  IN  UINTN        DescSize
  )
{
  CHAR8 KS[24];
  CHAR8 IS[24];
  CHAR8 DS[24];
  CHAR8 Cmd[160];
  CHAR8 Model[64];
  CHAR8 DtbLine[192];

  Model[0] = '\0';
  (VOID)ArmdeckGetModelSelection (Model, sizeof (Model));
  if (Model[0] == '\0') {
    AsciiStrCpyS (Model, sizeof (Model), "未选择");
  }

  switch (Entry->Kind) {
  case BE_KIND_ANDROID:
    AsciiStrCpyS (Desc, DescSize,
                  "使用正常启动流程，引导当前活动槽的 Android 系统。");
    break;
  case BE_KIND_LINUX:
    BeSizeStr (Entry->KernelSize, KS, sizeof (KS));
    BeSizeStr (Entry->InitrdSize, IS, sizeof (IS));
    BeSizeStr (Entry->DtbSize, DS, sizeof (DS));
    Cmd[0] = '\0';
    BeReadCmdline (Entry, Cmd, sizeof (Cmd));

    BeResolveFdtMatch (Entry);
    switch (Entry->FdtMatchState) {
    case 1:
      if (Entry->FdtTag[0] != '\0') {
        AsciiSPrint (DtbLine, sizeof (DtbLine), "%a -> %a (%a)",
                     Entry->Dtb, Entry->FdtMatch, Entry->FdtTag);
      } else {
        AsciiSPrint (DtbLine, sizeof (DtbLine), "%a -> %a",
                     Entry->Dtb, Entry->FdtMatch);
      }
      break;
    case 4:
      AsciiSPrint (DtbLine, sizeof (DtbLine), "%a（单机型）", Entry->Dtb);
      break;
    case 2:
      AsciiSPrint (DtbLine, sizeof (DtbLine), "%a（未选择机型）", Entry->Dtb);
      break;
    default:
      AsciiSPrint (DtbLine, sizeof (DtbLine), "%a（没有匹配到机型）",
                   Entry->Dtb);
      break;
    }

    AsciiSPrint (Desc, DescSize,
                 "V%u drv%u part%u %uMB %a\n"
                 "机型: %a\n"
                 "内核: %a  %a\n"
                 "initramfs: %a  %a\n"
                 "DTB: %a  %a\n"
                 "cmdline: %a",
                 Entry->Vol, (UINT32)Entry->Drive,
                 mBeVol[Entry->Vol].Part,
                 (UINT32)(mBeVol[Entry->Vol].Bytes >> 20),
                 mBeVol[Entry->Vol].Label,
                 Model,
                 Entry->Kernel, KS,
                 (Entry->Initrd[0] != '\0') ? Entry->Initrd : "无",
                 (Entry->Initrd[0] != '\0') ? IS : "-",
                 DtbLine,
                 (Entry->Dtb[0] != '\0') ? DS : "-",
                 (Cmd[0] != '\0') ? Cmd : "默认");
    break;
  case BE_KIND_BOOTIMG:
    BeSizeStr (Entry->KernelSize, KS, sizeof (KS));
    AsciiSPrint (Desc, DescSize,
                 "机型: %a\nAndroid boot image: %a  %a\ncmdline: 镜像头内",
                 Model, Entry->Kernel, KS);
    break;
  case BE_KIND_EFI:
    BeSizeStr (Entry->KernelSize, KS, sizeof (KS));
    AsciiSPrint (Desc, DescSize, "EFI: %a\n大小: %a", Entry->Path, KS);
    break;
  case BE_KIND_BROWSE:
    AsciiStrCpyS (Desc, DescSize,
                  "先选 FAT 分区，再浏览目录，直接引导 boot.img / 内核 / .EFI。");
    break;
  default:
    AsciiStrCpyS (Desc, DescSize, "返回主菜单。");
    break;
  }
}
STATIC VOID
BePaint (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  )
{
  STATIC MENU_MSG_INFO Menu[BE_MENU_ROWS];
  UINT32          Rows;
  UINT32          Visible;
  UINT32          Shown;
  UINT32          i;
  ARMDECK_UI_MENU Cfg;
  CHAR8           Desc[384];
  CHAR8           Title[96];
  BOOLEAN         En;

  En = ArmdeckMenuLangIsEnglish ();

  if (mItemCount == 0) {
    BeBuildItems ();
  }
  if (mItemCount == 0) {
    return;
  }
  if (mBePick >= mItemCount) {
    mBePick = 0;
  }

  Visible = ArmdeckUiListCapacity (ARMDECK_UI_PX_TITLE, 0);
  if (Visible < 3) {
    Visible = 3;
  }
  if (Visible > BE_VISIBLE_MAX) {
    Visible = BE_VISIBLE_MAX;
  }
  if (mBePick < mBeTop) {
    mBeTop = mBePick;
  }
  if (mBePick >= mBeTop + Visible) {
    mBeTop = mBePick - Visible + 1;
  }
  Shown = mItemCount - mBeTop;
  if (Shown > Visible) {
    Shown = Visible;
  }
  mBeVisible = Visible;

  Rows = 0;
  AsciiSPrint (Title, sizeof (Title), "启动选项 (TF/内部) n=%u", mBeVolCount);
  SetMenuMsgInfo (&Menu[Rows++], Title, BIG_FACTOR, BGR_CYAN, BGR_BLACK,
                  COMMON, 0, NOACTION);
  SetMenuMsgInfo (&Menu[Rows++],
                  "音量键 滚动    电源键 启动    长按音量上 返回",
                  COMMON_FACTOR, BGR_SILVER, BGR_BLACK, COMMON, 0, NOACTION);
  SetMenuMsgInfo (&Menu[Rows++], "____________________", COMMON_FACTOR,
                  BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);

  for (i = 0; i < Shown; i++) {
    BE_ENTRY *E = &mItems[mBeTop + i];
    SetMenuMsgInfo (&Menu[Rows++], E->Label, COMMON_FACTOR,
                    BeItemColor (E->Kind), BGR_BLACK, OPTION_ITEM, 0,
                    BeItemAction (E->Kind));
  }

  SetMenuMsgInfo (&Menu[Rows++], "____________________", COMMON_FACTOR,
                  BGR_SILVER, BGR_BLACK, LINEATION, 0, NOACTION);

  BeItemDesc (&mItems[mBePick], Desc, sizeof (Desc));

  ZeroMem (&Cfg, sizeof (Cfg));
  Cfg.Title       = Title;
  Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
  Cfg.Subtitle    = En ? "Select a boot entry" : "选择要启动的引导项";
  Cfg.Footer      = En ? "VOL  Move    POWER  Boot"
                       : "音量键 移动    电源键 启动";
  Cfg.FooterRight = En ? "Hold Vol-Up: menu"
                       : "长按音量上 返回菜单";
  Cfg.PageDesc    = Desc;
  Cfg.DescHeading = En ? "Info" : "说明";
  Cfg.Selection   = mBePick - mBeTop;
  Cfg.ListRows    = 0;

  (VOID)ArmdeckUiMenuShow (OptionMenuInfo, Menu, Rows, &Cfg);
  ArmdeckUiScrollBarFor (0, Shown, mItemCount, mBeTop);

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_BOOT_OPTIONS;
  OptionMenuInfo->Info.TimeoutTime = 0;
  OptionMenuInfo->Info.OptionIndex = mBePick - mBeTop;
  mBeLastTop = mBeTop;
  mBeLastSel = mBePick - mBeTop;
}

STATIC VOID
BeRepaintRows (
  VOID
  )
{
  UINT32 Sel;
  UINT32 i;
  CHAR8  Label[MAX_MSG_SIZE];

  if ((mBeVisible == 0) || (mItemCount == 0)) {
    return;
  }

  Sel = (mBePick >= mBeTop) ? (mBePick - mBeTop) : 0;

  if (mBeTop != mBeLastTop) {
    for (i = 0; (i < mBeVisible) && ((mBeTop + i) < mItemCount); i++) {
      BE_ENTRY *E = &mItems[mBeTop + i];

      ArmdeckUiTextClean (E->Label, Label, sizeof (Label), TRUE, FALSE);
      ArmdeckUiSetRow (i, Label, ArmdeckUiAccent (BeItemColor (E->Kind)));
    }
    ArmdeckUiRedrawListWindow (Sel);
    mBeLastTop = mBeTop;
  } else {
    ArmdeckUiHighlightRows (mBeLastSel, Sel);
  }

  ArmdeckUiScrollBarFor (0, mBeVisible, mItemCount, mBeTop);
  mBeLastSel = Sel;
}

EFI_STATUS
ArmdeckBootOptionsShow (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  )
{
  if (OptionMenuInfo == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ArmdeckBootLogDisable ();
  DrawUIResetDisplay ();
  BeResetVolumes ();
  BeScanEntries ();
  BeBuildItems ();
  mBeTop  = 0;
  mBePick = 0;
  BePaint (OptionMenuInfo);
  return EFI_SUCCESS;
}

VOID
ArmdeckBootOptionsScroll (
  IN OPTION_MENU_INFO  *OptionMenuInfo,
  IN INTN               Delta
  )
{
  if ((OptionMenuInfo == NULL) || (mItemCount == 0)) {
    return;
  }

  if (Delta < 0) {
    mBePick = (mBePick == 0) ? (mItemCount - 1) : (mBePick - 1);
  } else if (Delta > 0) {
    mBePick = (mBePick + 1) % mItemCount;
  } else {
    return;
  }

  if (mBeVisible == 0) {
    BePaint (OptionMenuInfo);
    return;
  }

  if (mBePick < mBeTop) {
    mBeTop = mBePick;
  }
  if (mBePick >= (mBeTop + mBeVisible)) {
    mBeTop = mBePick - mBeVisible + 1;
  }

  OptionMenuInfo->Info.OptionIndex = mBePick - mBeTop;

  /* 与「浏览 ESP」同一条增量刷新路径：同窗口只重画旧/新两行，跨窗口只重画
   * 可见列表窗口 + 滚动条，不重画 header。说明卡单独更新当前条目明细。 */
  BeRepaintRows ();

  {
    CHAR8 Desc[384];

    BeItemDesc (&mItems[mBePick], Desc, sizeof (Desc));
    ArmdeckUiShowDesc (Desc);
  }
}

VOID
ArmdeckBootOptionsCommitSelection (
  VOID
  )
{
  if ((mItemCount == 0) || (mBePick >= mItemCount)) {
    return;
  }

  if ((mItems[mBePick].Kind == BE_KIND_LINUX) ||
      (mItems[mBePick].Kind == BE_KIND_BOOTIMG) ||
      (mItems[mBePick].Kind == BE_KIND_EFI)) {
    BeSaveLast (&mItems[mBePick]);
  }
}

STATIC VOID
BeDirectJumpHook (
  VOID
  )
{
  /* 只有真正跳内核前才做交接：降 TPL、关按键事件、清屏/恢复 logo。
   * 这之前读文件/装 DTB/组装 boot image/打日志都还在菜单页面里。 */
  mBePreJumpHook = NULL;

  /* 关键：交接前先注销图形日志钩子。否则 Exit 清屏后，后面任何一条 DEBUG
   * 又会触发 LogDrawBody 只重画卡片正文，留下“四周黑的页面”闪一下。 */
  ArmdeckBootLogDisable ();

  gBS->RestoreTPL (TPL_APPLICATION);
  ExitMenuKeysDetection ();
}

VOID
ArmdeckBootOptionsBootNow (
  IN OPTION_MENU_INFO  *OptionMenuInfo
  )
{
  BE_ENTRY   *Entry;
  EFI_STATUS  Status;

  if ((OptionMenuInfo == NULL) || (mItemCount == 0) ||
      (mBePick >= mItemCount)) {
    return;
  }

  Entry = &mItems[mBePick];

  if (Entry->Kind == BE_KIND_BROWSE) {
    ArmdeckMenuShowEspFileScreen (OptionMenuInfo);
    return;
  }
  if (Entry->Kind == BE_KIND_BACK) {
    VerifiedBootMenuRedrawMenu (OptionMenuInfo);
    return;
  }
  if (Entry->Kind == BE_KIND_ANDROID) {
    return;
  }

  BeSaveLast (Entry);

  if (Entry->Kind == BE_KIND_EFI) {
    /* 与「浏览分区文件」完全同一条直启路径：菜单事件不销毁，EFI 在按键
     * 通知上下文里加载/StartImage。之前绕 ExitMenuKeysDetection 后黑屏，
     * 手选浏览器却能进，说明问题就在那条退出路径。 */
    ArmdeckBootLogBegin (Entry->Label, "正在加载 EFI...");
    Status = BeBootEfi (Entry);
    if (!EFI_ERROR (Status)) {
      ArmdeckBootLogDisable ();
      VerifiedBootMenuRedrawMenu (OptionMenuInfo);
      return;
    }

    ArmdeckBootLogFail ((mLastError[0] != '\0') ? mLastError
                                                 : "EFI 启动失败");
    gBS->Stall (3 * 1000 * 1000);
    ArmdeckBootLogDisable ();
    VerifiedBootMenuRedrawMenu (OptionMenuInfo);
    return;
  }

  if ((Entry->Kind == BE_KIND_LINUX) || (Entry->Kind == BE_KIND_BOOTIMG)) {
    /* 和原 ESP 浏览器选内核一致：先降到应用级 TPL，销毁按键事件，再启动。 */
    ArmdeckBootLogBegin (Entry->Label,
                         (Entry->Kind == BE_KIND_BOOTIMG)
                             ? "正在加载 KERNEL..."
                             : "正在加载 Linux...");
    mBePreJumpHook = BeDirectJumpHook;
    Status = BeBootLinux (Entry);
    mBePreJumpHook = NULL;
    if (EFI_ERROR (Status)) {
      ArmdeckBootLogBegin (Entry->Label, "启动失败");
      ArmdeckBootLogFail ((mLastError[0] != '\0') ? mLastError
                                                   : "Linux 启动失败");
      gBS->Stall (3 * 1000 * 1000);
    }
    return;
  }
}

/* -------------------------------------------------------------- boot last */

EFI_STATUS
ArmdeckBootEntriesBootLast (
  VOID
  )
{
  BE_ENTRY  Entry;
  EFI_STATUS Status;

  ArmdeckBootLogBegin (NULL, "正在准备启动...");

  Status = BeResolveLast (&Entry);
  if (EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] bootopt: last invalid: %a\n", mLastError);
    return Status;
  }

  ArmdeckLog ("[ABL] bootopt: boot last %a\n", Entry.Label);
  Status = BeBootEntry (&Entry);
  ArmdeckLog ("[ABL] bootopt: last boot returned %r\n", Status);
  return Status;
}

BOOLEAN
ArmdeckBootEntriesLastValid (
  VOID
  )
{
  BE_ENTRY Entry;

  return !EFI_ERROR (BeResolveLast (&Entry));
}

BOOLEAN
ArmdeckBootEntriesLastName (
  OUT CHAR8  *Out,
  IN  UINTN   Size
  )
{
  if ((Out == NULL) || (Size == 0)) {
    return FALSE;
  }
  Out[0] = '\0';
  BeLoadLast ();
  if (mLast.Magic != BE_LAST_MAGIC) {
    return FALSE;
  }
  AsciiStrCpyS (Out, Size, mLast.Label);
  return (Out[0] != '\0');
}

CONST CHAR8 *
ArmdeckBootEntriesLastError (
  VOID
  )
{
  return (mLastError[0] != '\0') ? mLastError : NULL;
}

VOID
ArmdeckBootEntriesClearLast (
  VOID
  )
{
  ZeroMem (&mLast, sizeof (mLast));
  mLastLoaded = TRUE;
  mLastError[0] = '\0';
  (VOID)gRT->SetVariable (L"ArmdeckLastBoot", &gQcomTokenSpaceGuid, 0, 0,
                          NULL);
}
