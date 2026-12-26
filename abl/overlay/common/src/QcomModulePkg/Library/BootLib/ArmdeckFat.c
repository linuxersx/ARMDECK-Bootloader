/** @file
   microSD 卡用的最小 FAT16/FAT32 读取器。

   卡通过 ArmdeckSdReadBlocks() 读取，它走固件自带 SD 驱动安装的 BlockIo handle。
   这里只实现加载器所需的那么点 FAT：解析 BPB、遍历一条目录链、拷出文件。全部按
   8.3 处理，这也是启动 FAT 卷在加载器所询问的路径上唯一会用到的形式。

   FAT16 与 FAT32 的区别都收敛在这里：
   - FAT16 的 FAT 大小是 16 位的（BPB 0x16），根目录是 FAT 之后的固定扇区区
     （BPB 0x11 给出项数），簇号是 16 位；
   - FAT32 的 FAT 大小是 32 位的（BPB 0x24），根目录本身是一条簇链
     （BPB 0x2C 给出首簇），簇号是 28 位。
   目录区 / 固定根目录区 / 数据区的推算见 ArmdeckFatMount()。

   Copyright (c) 2026, AYANEO. All rights reserved.

   SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/ArmdeckFat.h>
#include <Library/ArmdeckSd.h>

/* 可能中途放弃的步骤，通过 mFatFail 上报。 */
#define FAT_FAIL_NO_MEMORY  5U
#define FAT_FAIL_READ_BPB   1U
#define FAT_FAIL_NOT_FAT32  2U
#define FAT_FAIL_GEOMETRY   3U
#define FAT_FAIL_READ_ROOT  4U
#define FAT_FAIL_READ_DIR   6U
#define FAT_FAIL_CHAIN      7U
#define FAT_FAIL_WRITE      8U

#define FAT_ENTRY_BYTES     32U
#define FAT_ENTRY_FREE      0x00U
#define FAT_ENTRY_DELETED   0xE5U
#define FAT_ATTR_LFN        0x0FU
#define FAT_ATTR_VOLUME     0x08U
#define FAT_ATTR_DIRECTORY  0x10U
#define FAT_FIRST_VALID     2U
#define FAT_EOC32           0x0FFFFFF8U
#define FAT_EOC16           0xFFF8U
#define FAT_FAT12_MAX       4085U

/* 簇链遍历有上限，避免损坏的 FAT 让菜单陷入死循环。 */
#define FAT_CLUSTER_BUDGET  65536U

/* 单次 SD 读最多搬多少字节：连续文件按此合并大块读。取值参考早期实现的 1MB
 * 对齐块，这里放大到 4MB 以减少调用次数。 */
#define FAT_READ_CHUNK_BYTES  0x400000U

UINT32  mFatFail                           = 0;
UINT32  mFatEntries                        = 0;
CHAR8   mFatFirst[ARMDECK_FAT_NAME_MAX]    = { 0 };

STATIC
UINT16
FatRead16 (
  IN CONST UINT8  *Data
  )
{
  return (UINT16)(Data[0] | ((UINT16)Data[1] << 8));
}

STATIC
UINT32
FatRead32 (
  IN CONST UINT8  *Data
  )
{
  return (UINT32)Data[0] | ((UINT32)Data[1] << 8) |
         ((UINT32)Data[2] << 16) | ((UINT32)Data[3] << 24);
}

STATIC
CHAR8
FatUpper (
  IN CHAR8  Ch
  )
{
  if ((Ch >= 'a') && (Ch <= 'z')) {
    return (CHAR8)(Ch - 'a' + 'A');
  }

  return Ch;
}

STATIC
UINT32
FatClusterBytes (
  IN CONST ARMDECK_FAT_VOLUME  *Volume
  )
{
  return Volume->SectorsPerCluster * Volume->BytesPerSector;
}

STATIC
UINT32
FatClusterLba (
  IN CONST ARMDECK_FAT_VOLUME  *Volume,
  IN UINT32                    Cluster
  )
{
  return Volume->DataStartLba +
         ((Cluster - FAT_FIRST_VALID) * Volume->SectorsPerCluster);
}

/* FAT16 与 FAT32 的"链尾"标记不同，判断有效簇时按位宽选阈值。 */
STATIC
BOOLEAN
FatIsEoc (
  IN CONST ARMDECK_FAT_VOLUME  *Volume,
  IN UINT32                    Cluster
  )
{
  if (Volume->FatBits == 32) {
    return Cluster >= FAT_EOC32;
  }

  /* FAT12 与 FAT16 的链尾标记都是 0xFF8。 */
  return Cluster >= FAT_EOC16;
}

STATIC
UINT32
FatEocValue (
  IN CONST ARMDECK_FAT_VOLUME  *Volume
  )
{
  return (Volume->FatBits == 32) ? FAT_EOC32 : FAT_EOC16;
}

/* 从目录项拼出 "NAME.EXT" 并与 Name83 比较。两侧都转成大写：FAT 存储的短名
 * 是大写的，调用方传入的未必。 */
STATIC
BOOLEAN
FatNameMatches (
  IN CONST UINT8  *Entry,
  IN CONST CHAR8  *Name83
  )
{
  CHAR8  Name[ARMDECK_FAT_NAME_MAX];
  UINTN  Index;
  UINTN  Out;

  Out = 0;
  for (Index = 0; (Index < 8) && (Entry[Index] != (UINT8)' '); Index++) {
    Name[Out++] = (CHAR8)Entry[Index];
  }

  if (Entry[8] != (UINT8)' ') {
    Name[Out++] = '.';
    for (Index = 8; (Index < 11) && (Entry[Index] != (UINT8)' '); Index++) {
      Name[Out++] = (CHAR8)Entry[Index];
    }
  }

  Name[Out] = '\0';

  for (Index = 0; Index < Out; Index++) {
    if (FatUpper (Name[Index]) != FatUpper (Name83[Index])) {
      return FALSE;
    }
  }

  return Name83[Out] == '\0';
}

STATIC
VOID
FatCopyName (
  IN CONST UINT8  *Entry,
  OUT CHAR8       *Name,
  IN UINTN        NameSize
  )
{
  UINTN  Index;
  UINTN  Out;

  if ((Name == NULL) || (NameSize == 0)) {
    return;
  }

  ZeroMem (Name, NameSize);

  Out = 0;
  for (Index = 0; (Index < 8) && (Entry[Index] != (UINT8)' ') &&
       (Out + 1 < NameSize); Index++) {
    Name[Out++] = (CHAR8)Entry[Index];
  }

  if ((Entry[8] != (UINT8)' ') && (Out + 1 < NameSize)) {
    Name[Out++] = '.';
    for (Index = 8; (Index < 11) && (Entry[Index] != (UINT8)' ') &&
         (Out + 1 < NameSize); Index++) {
      Name[Out++] = (CHAR8)Entry[Index];
    }
  }
}

/* FAT16/FAT32 的链项读取按扇区做：512 字节可放 256 个 16 位项或 128 个 32 位
 * 项。连续文件在 FAT 上是顺序走的，缓存最近读过的那个 FAT 扇区，可把"每簇一次
 * SD 读"降到"每扇区一次"。任何 FAT 写入都必须调用 FatInvalidateCache()。 */
STATIC UINT8    mFatSecBuf[512];
STATIC UINT32   mFatSecLba;
STATIC BOOLEAN  mFatSecValid = FALSE;

STATIC VOID
FatInvalidateCache (
  VOID
  )
{
  mFatSecValid = FALSE;
}

/* 读取第一个 FAT 中的一项。FAT16 项宽 2 字节、FAT32 项宽 4 字节；512 是 2 的
 * 倍数，所以 FAT16 项不会跨扇区。 */
STATIC
EFI_STATUS
FatNextCluster (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  UINT32                    Cluster,
  OUT UINT32                    *Next
  )
{
  EFI_STATUS  Status;
  UINT8       Sector[512];
  UINT32      Width;
  UINT32      Offset;
  UINT32      Lba;

  /* FAT12：项宽 1.5 字节，第 N 项在 N*3/2 处，奇偶项取法不同。 */
  if (Volume->FatBits == 12) {
    UINT8   Sector2[512];
    UINT32  Off  = Cluster + (Cluster / 2);
    UINT32  Base = Volume->FatStartLba + (Off / Volume->BytesPerSector);
    UINT32  Rem  = Off % Volume->BytesPerSector;
    UINT8   B0, B1;

    Status = ArmdeckSdReadBlocks (Rca, Base, 1, Sector);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    B0 = Sector[Rem];
    if ((Rem + 1) < Volume->BytesPerSector) {
      B1 = Sector[Rem + 1];
    } else {
      Status = ArmdeckSdReadBlocks (Rca, Base + 1, 1, Sector2);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      B1 = Sector2[0];
    }

    if ((Cluster & 1) != 0) {
      *Next = (UINT32)(((B0 >> 4) | (B1 << 4)) & 0x0FFFU);
    } else {
      *Next = (UINT32)((B0 | ((UINT32)(B1 & 0x0FU) << 8)) & 0x0FFFU);
    }

    return EFI_SUCCESS;
  }

  Width  = (Volume->FatBits == 16) ? 2U : 4U;
  Offset = Cluster * Width;
  Lba    = Volume->FatStartLba + (Offset / Volume->BytesPerSector);

  if (!mFatSecValid || (mFatSecLba != Lba)) {
    Status = ArmdeckSdReadBlocks (Rca, Lba, 1, mFatSecBuf);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    mFatSecLba   = Lba;
    mFatSecValid = TRUE;
  }

  if (Volume->FatBits == 16) {
    *Next = FatRead16 (mFatSecBuf + (Offset % Volume->BytesPerSector));
  } else {
    *Next = FatRead32 (mFatSecBuf + (Offset % Volume->BytesPerSector)) & 0x0FFFFFFFU;
  }

  return EFI_SUCCESS;
}

/* 目录项回调：Ent 指向 32 字节目录项，BlockLba/BlockSectors 是它所在那块
 * （固定根目录块或某个簇）的位置，EntOffset 是块内偏移。返回 TRUE 结束遍历，
 * 之后 FatDirWalk 会读回该块（写路径要用）。 */
typedef
BOOLEAN
(*FAT_DIR_ENT_CB) (
  IN CONST UINT8  *Ent,
  IN CONST CHAR8  *LongName,      /* 该 8.3 项对应的 LFN 长名，无则空串 */
  IN UINT32        BlockLba,
  IN UINT32        BlockSectors,
  IN UINT32        EntOffset,
  IN VOID          *Context
  );

/* 把一个 LFN 目录项里的 13 个 UTF-16 字符写进 Lfn 的对应段。LFN 段按倒序出现，
 * 段序号 Ent[0]&0x1F（1..N），按 (seq-1)*13 定位，所以逐条写不用管顺序。非
 * ASCII 码位写 '?'（菜单小字库只预烤 ASCII）。0x0000 是填充，忽略。 */
STATIC
VOID
FatLfnAdd (
  IN OUT CHAR8    *Lfn,
  IN UINTN         LfnSize,
  IN CONST UINT8  *Ent
  )
{
  STATIC CONST UINT8  Off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24,
                                  28, 30 };
  UINT32  Seq;
  UINTN   Base;
  UINTN   I;

  if ((Lfn == NULL) || (LfnSize == 0)) {
    return;
  }

  Seq  = Ent[0] & 0x1FU;
  Base = (Seq > 0) ? ((Seq - 1) * 13) : 0;

  for (I = 0; I < 13; I++) {
    UINT16  Ch = (UINT16)(Ent[Off[I]] | ((UINT16)Ent[Off[I] + 1] << 8));

    if (Ch == 0x0000) {
      continue;
    }
    if ((Base + I + 1) >= LfnSize) {
      break;
    }
    Lfn[Base + I]    = (Ch < 0x80) ? (CHAR8)Ch : '?';
    Lfn[Base + I + 1] = '\0';
  }
}

/* 遍历一个目录：DirCluster == 0 且卷是 FAT16 时走固定根目录区（连续扇区，无
 * 簇链）；否则按簇链走（FAT32 根目录、以及所有子目录）。 */
STATIC
EFI_STATUS
FatDirWalk (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  UINT32                    DirCluster,
  IN  FAT_DIR_ENT_CB            Cb,
  IN  VOID                      *Context
  )
{
  EFI_STATUS  Status;
  UINT8       *Blk;
  UINT32      BlkBytes;
  UINT32      Budget;
  CHAR8       Lfn[ARMDECK_FAT_LFN_MAX];
  BOOLEAN     LfnValid;

  if ((Volume == NULL) || (Cb == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  BlkBytes = FatClusterBytes (Volume);
  Blk      = AllocatePool (BlkBytes);
  if (Blk == NULL) {
    mFatFail = FAT_FAIL_NO_MEMORY;
    return EFI_OUT_OF_RESOURCES;
  }

  Lfn[0]   = '\0';
  LfnValid = FALSE;

  if ((DirCluster == 0) && (Volume->FatBits != 32)) {
    /* FAT16/FAT12 固定根目录区：RootDirSectors 个连续扇区。按簇大小分块读。 */
    UINT32  Lba  = Volume->RootDirLba;
    UINT32  Left = Volume->RootDirSectors;

    while (Left > 0) {
      UINT32  Secs  = (Left < Volume->SectorsPerCluster)
                      ? Left : Volume->SectorsPerCluster;
      UINT32  Bytes = Secs * Volume->BytesPerSector;
      UINT32  Off;

      Status = ArmdeckSdReadBlocks (Rca, Lba, Secs, Blk);
      if (EFI_ERROR (Status)) {
        FreePool (Blk);
        mFatFail = FAT_FAIL_READ_ROOT;
        return Status;
      }

      for (Off = 0; (Off + FAT_ENTRY_BYTES) <= Bytes;
           Off += FAT_ENTRY_BYTES) {
        CONST UINT8  *Ent = Blk + Off;

        if (Ent[0] == FAT_ENTRY_FREE) {
          FreePool (Blk);
          return EFI_SUCCESS;
        }
        if (Ent[0] == FAT_ENTRY_DELETED) {
          Lfn[0]   = '\0';
          LfnValid = FALSE;
          continue;
        }
        if (Ent[11] == FAT_ATTR_LFN) {
          FatLfnAdd (Lfn, sizeof (Lfn), Ent);
          LfnValid = TRUE;
          continue;
        }

        if (Cb (Ent, LfnValid ? Lfn : "", Lba, Secs, Off, Context)) {
          FreePool (Blk);
          return EFI_SUCCESS;
        }
        Lfn[0]   = '\0';
        LfnValid = FALSE;
      }

      Lba  += Secs;
      Left -= Secs;
    }

    FreePool (Blk);
    return EFI_SUCCESS;
  }

  /* 簇链目录。 */
  {
    UINT32  Cluster = DirCluster;

    Budget = 0;
    while ((Cluster >= FAT_FIRST_VALID) && !FatIsEoc (Volume, Cluster) &&
           (Budget < FAT_CLUSTER_BUDGET)) {
      UINT32  Off;
      UINT32  Lba = FatClusterLba (Volume, Cluster);

      Status = ArmdeckSdReadBlocks (Rca, Lba, Volume->SectorsPerCluster, Blk);
      if (EFI_ERROR (Status)) {
        FreePool (Blk);
        mFatFail = FAT_FAIL_READ_DIR;
        return Status;
      }

      for (Off = 0; (Off + FAT_ENTRY_BYTES) <= BlkBytes;
           Off += FAT_ENTRY_BYTES) {
        CONST UINT8  *Ent = Blk + Off;

        if (Ent[0] == FAT_ENTRY_FREE) {
          FreePool (Blk);
          return EFI_SUCCESS;
        }
        if (Ent[0] == FAT_ENTRY_DELETED) {
          Lfn[0]   = '\0';
          LfnValid = FALSE;
          continue;
        }
        if (Ent[11] == FAT_ATTR_LFN) {
          FatLfnAdd (Lfn, sizeof (Lfn), Ent);
          LfnValid = TRUE;
          continue;
        }

        if (Cb (Ent, LfnValid ? Lfn : "", Lba,
                Volume->SectorsPerCluster, Off, Context)) {
          FreePool (Blk);
          return EFI_SUCCESS;
        }
        Lfn[0]   = '\0';
        LfnValid = FALSE;
      }

      Status = FatNextCluster (Rca, Volume, Cluster, &Cluster);
      if (EFI_ERROR (Status)) {
        FreePool (Blk);
        mFatFail = FAT_FAIL_CHAIN;
        return Status;
      }

      Budget++;
    }
  }

  FreePool (Blk);
  return EFI_SUCCESS;
}

/* 挂载时统计根目录第一屏的项数，只用于诊断显示。 */
STATIC
BOOLEAN
FatMountRootCb (
  IN CONST UINT8  *Ent,
  IN CONST CHAR8  *LongName,
  IN UINT32        BlockLba,
  IN UINT32        BlockSectors,
  IN UINT32        EntOffset,
  IN VOID          *Context
  )
{
  (VOID)LongName;
  (VOID)BlockLba;
  (VOID)BlockSectors;
  (VOID)EntOffset;
  (VOID)Context;

  if ((Ent[0] == FAT_ENTRY_DELETED) || (Ent[11] == FAT_ATTR_LFN) ||
      ((Ent[11] & FAT_ATTR_VOLUME) != 0)) {
    return FALSE;
  }

  mFatEntries++;
  if (mFatFirst[0] == '\0') {
    FatCopyName (Ent, mFatFirst, sizeof (mFatFirst));
  }

  return FALSE;
}

/**
 * 读取某个卷的 FAT16/FAT32 引导扇区并推算其几何参数。
 * 契约见 ArmdeckFat.h。
 **/
EFI_STATUS
ArmdeckFatMount (
  IN  UINT32              Rca,
  IN  UINT32              PartitionLba,
  OUT ARMDECK_FAT_VOLUME  *Volume
  )
{
  EFI_STATUS  Status;
  UINT8       Bpb[512];

  UINT32      RootEntryCount;
  UINT32      FatSize16;
  UINT32      TotalSectors16;
  UINT32      TotalSectors32;
  UINT32      FatSize32;
  UINT32      RootCluster32;
  UINT32      DataSectors;

  FatInvalidateCache ();
  mFatFail     = 0;
  mFatEntries  = 0;
  mFatFirst[0] = '\0';

  if (Volume == NULL) {
    mFatFail = FAT_FAIL_GEOMETRY;
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Volume, sizeof (*Volume));
  ZeroMem (Bpb, sizeof (Bpb));

  Status = ArmdeckSdReadBlocks (Rca, PartitionLba, 1, Bpb);
  if (EFI_ERROR (Status)) {
    mFatFail = FAT_FAIL_READ_BPB;
    return Status;
  }

  Volume->PartitionLba      = PartitionLba;
  Volume->BytesPerSector    = FatRead16 (Bpb + 0x0B);
  Volume->SectorsPerCluster = Bpb[0x0D];
  Volume->ReservedSectors   = FatRead16 (Bpb + 0x0E);
  Volume->NumFats           = Bpb[0x10];
  RootEntryCount            = FatRead16 (Bpb + 0x11);
  TotalSectors16            = FatRead16 (Bpb + 0x13);
  FatSize16                 = FatRead16 (Bpb + 0x16);
  TotalSectors32            = FatRead32 (Bpb + 0x20);
  FatSize32                 = FatRead32 (Bpb + 0x24);
  RootCluster32             = FatRead32 (Bpb + 0x2C);

  /* 先校验通用几何，避免判型时按 BytesPerSector 做除法出现除零。块层按 512
   * 字节扇区搬运，因此扇区大小不是 512 的卷无法用它遍历。 */
  if ((Volume->BytesPerSector != 512) ||
      (Volume->SectorsPerCluster == 0) ||
      (Volume->SectorsPerCluster > ARMDECK_FAT_CLUSTER_SECTORS_MAX) ||
      (Volume->NumFats == 0)) {
    mFatFail = FAT_FAIL_GEOMETRY;
    return EFI_UNSUPPORTED;
  }

  /* 判型以 16 位 FAT 大小（BPB 0x16）为准：非 0 ⇒ FAT12/FAT16；为 0 而 32 位
   * FAT 大小（BPB 0x24）非 0 ⇒ FAT32。很多 FAT16 卷在 0x24 处也留了非零字节，
   * 所以不能拿 FatSize32 == 0 去卡 FAT16。 */
  if (FatSize16 != 0) {
    if (RootEntryCount == 0) {
      /* 16 位 FAT 却没有固定根目录项数，几何不可用。 */
      mFatFail = FAT_FAIL_NOT_FAT32;
      return EFI_UNSUPPORTED;
    }
    Volume->FatBits        = 16;
    Volume->FatSizeSectors = FatSize16;
    Volume->RootCluster    = 0;                 /* 根目录是固定区，不是簇 */
    Volume->RootDirSectors =
        ((RootEntryCount * FAT_ENTRY_BYTES) + Volume->BytesPerSector - 1) /
        Volume->BytesPerSector;
  } else if (FatSize32 != 0) {
    Volume->FatBits        = 32;
    Volume->FatSizeSectors = FatSize32;
    Volume->RootCluster    = RootCluster32;
    Volume->RootDirSectors = 0;
  } else {
    mFatFail = FAT_FAIL_NOT_FAT32;
    return EFI_UNSUPPORTED;
  }

  if ((Volume->FatBits == 32) && (Volume->RootCluster < FAT_FIRST_VALID)) {
    mFatFail = FAT_FAIL_GEOMETRY;
    return EFI_UNSUPPORTED;
  }

  Volume->TotalSectors = (TotalSectors32 != 0) ? TotalSectors32 : TotalSectors16;
  Volume->FatStartLba  = PartitionLba + Volume->ReservedSectors;
  Volume->RootDirLba   = Volume->FatStartLba +
                         (Volume->NumFats * Volume->FatSizeSectors);
  Volume->DataStartLba = Volume->RootDirLba + Volume->RootDirSectors;

  if (Volume->TotalSectors <=
      (Volume->ReservedSectors +
       (Volume->NumFats * Volume->FatSizeSectors) + Volume->RootDirSectors)) {
    mFatFail = FAT_FAIL_GEOMETRY;
    return EFI_UNSUPPORTED;
  }

  DataSectors = Volume->TotalSectors -
                (Volume->ReservedSectors +
                 (Volume->NumFats * Volume->FatSizeSectors) +
                 Volume->RootDirSectors);
  Volume->ClusterCount = DataSectors / Volume->SectorsPerCluster;

  /* 同样是 16 位 FAT 大小，簇数 < 4085 的是 FAT12（12 位项），否则 FAT16。 */
  if ((Volume->FatBits == 16) && (Volume->ClusterCount < FAT_FAT12_MAX)) {
    Volume->FatBits = 12;
  }

  /* 读根目录第一块并记下第一个目录项，证明该卷确实能被遍历。 */
  (VOID)FatDirWalk (Rca, Volume, Volume->RootCluster, FatMountRootCb, NULL);

  DEBUG ((DEBUG_INFO,
          "ArmdeckFat: vol @%u fat%u spc=%u fatsec=%u root=%u rootdir=%u "
          "clusters=%u first=%a\n",
          PartitionLba, Volume->FatBits, Volume->SectorsPerCluster,
          Volume->FatSizeSectors, Volume->RootCluster, Volume->RootDirSectors,
          Volume->ClusterCount, mFatFirst));
  return EFI_SUCCESS;
}

typedef struct {
  CONST CHAR8        *Name83;
  ARMDECK_FAT_ENTRY  *Entry;
} FAT_LOOKUP_CTX;

STATIC
BOOLEAN
FatLookupCb (
  IN CONST UINT8  *Ent,
  IN CONST CHAR8  *LongName,
  IN UINT32        BlockLba,
  IN UINT32        BlockSectors,
  IN UINT32        EntOffset,
  IN VOID          *Context
  )
{
  FAT_LOOKUP_CTX  *C = (FAT_LOOKUP_CTX *)Context;

  (VOID)BlockLba;
  (VOID)BlockSectors;
  (VOID)EntOffset;

  if ((Ent[0] == FAT_ENTRY_DELETED) || (Ent[11] == FAT_ATTR_LFN) ||
      ((Ent[11] & FAT_ATTR_VOLUME) != 0)) {
    return FALSE;
  }

  if (FatNameMatches (Ent, C->Name83) ||
      ((LongName != NULL) && (LongName[0] != '\0') &&
       (AsciiStriCmp (LongName, C->Name83) == 0))) {
    ZeroMem (C->Entry, sizeof (*C->Entry));
    FatCopyName (Ent, C->Entry->Name, sizeof (C->Entry->Name));
    if ((LongName != NULL) && (LongName[0] != '\0')) {
      AsciiStrCpyS (C->Entry->LongName, sizeof (C->Entry->LongName), LongName);
    }
    C->Entry->FirstCluster = ((UINT32)FatRead16 (Ent + 0x14) << 16) |
                             FatRead16 (Ent + 0x1A);
    C->Entry->Size        = FatRead32 (Ent + 0x1C);
    C->Entry->IsDirectory = (Ent[11] & FAT_ATTR_DIRECTORY) != 0;
    return TRUE;
  }

  return FALSE;
}

/**
 * 在目录中查找一个 8.3 名称。
 * 契约见 ArmdeckFat.h。
 **/
EFI_STATUS
ArmdeckFatLookup (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  UINT32                    DirCluster,
  IN  CONST CHAR8               *Name83,
  OUT ARMDECK_FAT_ENTRY         *Entry
  )
{
  FAT_LOOKUP_CTX  Ctx;

  if ((Volume == NULL) || (Name83 == NULL) || (Entry == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Entry, sizeof (*Entry));
  Ctx.Name83 = Name83;
  Ctx.Entry  = Entry;

  (VOID)FatDirWalk (Rca, Volume, DirCluster, FatLookupCb, &Ctx);

  if (Entry->Name[0] != '\0') {
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

/**
 * 把文件从已挂载的卷拷贝到调用方内存。
 * 契约见 ArmdeckFat.h。
 **/
EFI_STATUS
ArmdeckFatReadFile (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  CONST ARMDECK_FAT_ENTRY   *Entry,
  IN  UINT32                    BufferSize,
  OUT VOID                      *Buffer,
  OUT UINT32                    *BytesRead
  )
{
  EFI_STATUS  Status;
  UINT8       *ClusterBuf;
  UINT32      ClusterBytes;
  UINT32      Cluster;
  UINT32      Remaining;
  UINT8       *Out;
  UINT32      Budget;
  UINT32      MaxClusters;

  if ((Volume == NULL) || (Entry == NULL) || (Buffer == NULL) ||
      (BytesRead == NULL) || (Entry->IsDirectory)) {
    return EFI_INVALID_PARAMETER;
  }

  *BytesRead = 0;

  if (BufferSize < Entry->Size) {
    return EFI_BUFFER_TOO_SMALL;
  }

  ClusterBytes = FatClusterBytes (Volume);
  ClusterBuf   = NULL;

  Cluster   = Entry->FirstCluster;
  Remaining = Entry->Size;
  Out       = Buffer;
  Budget    = 0;
  /* 预算按文件实际簇数给（原来固定 65536：簇小于 1KB 的大文件会被静默截断）。 */
  MaxClusters = (Entry->Size + ClusterBytes - 1) / ClusterBytes + 2;

  /* 连续文件在盘上是顺序落的：把相邻的簇合并成一次 SD 读，最多 1MB，直接读进
   * 调用方缓冲（整簇对齐，无需中转）。末尾不足一簇的尾巴单独裁。 */
  while ((Remaining > 0) && (Cluster >= FAT_FIRST_VALID) &&
         !FatIsEoc (Volume, Cluster) && (Budget < MaxClusters)) {
    UINT32  Left;
    UINT32  Run;
    UINT32  Next;
    UINT32  RunBytes;

    Left = Remaining / ClusterBytes;
    if (Left == 0) {
      /* 只剩不足一簇的尾巴，读满这一簇再裁。 */
      ClusterBuf = AllocatePool (ClusterBytes);
      if (ClusterBuf == NULL) {
        mFatFail = FAT_FAIL_NO_MEMORY;
        return EFI_OUT_OF_RESOURCES;
      }

      Status = ArmdeckSdReadBlocks (Rca, FatClusterLba (Volume, Cluster),
                                    Volume->SectorsPerCluster, ClusterBuf);
      if (EFI_ERROR (Status)) {
        FreePool (ClusterBuf);
        mFatFail = FAT_FAIL_READ_DIR;
        return Status;
      }

      CopyMem (Out, ClusterBuf, Remaining);
      *BytesRead += Remaining;
      Budget++;
      Remaining = 0;
      break;
    }

    Run = 1;
    while ((Run < Left) &&
           (Run < (FAT_READ_CHUNK_BYTES / ClusterBytes) + 1) &&
           ((Budget + Run) < MaxClusters)) {
      Status = FatNextCluster (Rca, Volume, Cluster + Run - 1, &Next);
      if (EFI_ERROR (Status)) {
        mFatFail = FAT_FAIL_CHAIN;
        return Status;
      }

      if (Next != (Cluster + Run)) {
        break;
      }

      Run++;
    }

    RunBytes = Run * ClusterBytes;
    Status = ArmdeckSdReadBlocks (Rca, FatClusterLba (Volume, Cluster),
                                  Run * Volume->SectorsPerCluster, Out);
    if (EFI_ERROR (Status)) {
      mFatFail = FAT_FAIL_READ_DIR;
      return Status;
    }

    Out        += RunBytes;
    Remaining  -= RunBytes;
    *BytesRead += RunBytes;
    Budget     += Run;

    if (Remaining == 0) {
      break;
    }

    Status = FatNextCluster (Rca, Volume, Cluster + Run - 1, &Cluster);
    if (EFI_ERROR (Status)) {
      mFatFail = FAT_FAIL_CHAIN;
      return Status;
    }
  }

  if (ClusterBuf != NULL) {
    FreePool (ClusterBuf);
  }
  if (Remaining != 0) {
    mFatFail = FAT_FAIL_CHAIN;
    return EFI_VOLUME_CORRUPTED;
  }
  return EFI_SUCCESS;
}

typedef struct {
  ARMDECK_FAT_ENUM_CB  Cb;
  VOID                 *Context;
} FAT_ENUM_CTX;

STATIC
BOOLEAN
FatEnumCb (
  IN CONST UINT8  *Ent,
  IN CONST CHAR8  *LongName,
  IN UINT32        BlockLba,
  IN UINT32        BlockSectors,
  IN UINT32        EntOffset,
  IN VOID          *Context
  )
{
  FAT_ENUM_CTX      *C = (FAT_ENUM_CTX *)Context;
  ARMDECK_FAT_ENTRY Entry;

  (VOID)BlockLba;
  (VOID)BlockSectors;
  (VOID)EntOffset;

  if ((Ent[0] == FAT_ENTRY_DELETED) || (Ent[11] == FAT_ATTR_LFN) ||
      ((Ent[11] & FAT_ATTR_VOLUME) != 0)) {
    return FALSE;
  }

  ZeroMem (&Entry, sizeof (Entry));
  FatCopyName (Ent, Entry.Name, sizeof (Entry.Name));
  if ((LongName != NULL) && (LongName[0] != '\0')) {
    AsciiStrCpyS (Entry.LongName, sizeof (Entry.LongName), LongName);
  }
  Entry.FirstCluster = ((UINT32)FatRead16 (Ent + 0x14) << 16) |
                       FatRead16 (Ent + 0x1A);
  Entry.Size        = FatRead32 (Ent + 0x1C);
  Entry.IsDirectory = (Ent[11] & FAT_ATTR_DIRECTORY) != 0;

  return C->Cb (&Entry, C->Context);
}

/**
 * 遍历一条目录链中的每一个目录项。
 * 契约见 ArmdeckFat.h。
 **/
EFI_STATUS
ArmdeckFatEnumDir (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  UINT32                    DirCluster,
  IN  ARMDECK_FAT_ENUM_CB       Callback,
  IN  VOID                      *Context
  )
{
  FAT_ENUM_CTX  Ctx;

  if ((Volume == NULL) || (Callback == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Ctx.Cb      = Callback;
  Ctx.Context = Context;

  return FatDirWalk (Rca, Volume, DirCluster, FatEnumCb, &Ctx);
}

/* 小端写入一个 32 位值。 */
STATIC
VOID
FatWrite32 (
  OUT UINT8   *Data,
  IN  UINT32  Value
  )
{
  Data[0] = (UINT8)(Value & 0xFF);
  Data[1] = (UINT8)((Value >> 8) & 0xFF);
  Data[2] = (UINT8)((Value >> 16) & 0xFF);
  Data[3] = (UINT8)((Value >> 24) & 0xFF);
}

/* 把第一个 FAT 中的一项改成 Value，并同步写回所有 FAT 副本。FAT16 只写低 16
 * 位，FAT32 保留高 4 位。 */
STATIC
EFI_STATUS
FatWriteEntry (
  IN UINT32                    Rca,
  IN CONST ARMDECK_FAT_VOLUME  *Volume,
  IN UINT32                    Cluster,
  IN UINT32                    Value
  )
{
  EFI_STATUS  Status;
  UINT8       Sector[512];
  UINT32      Width;
  UINT32      Offset;
  UINT32      Off;
  UINT32      Lba;
  UINT32      Fat;

  FatInvalidateCache ();

  /* FAT12：项宽 1.5 字节，且可能落在两个扇区的边界上，按 12 位读改写。 */
  if (Volume->FatBits == 12) {
    UINT8   Sector2[512];
    UINT32  Pos   = Cluster + (Cluster / 2);
    UINT32  Base  = Volume->FatStartLba + (Pos / Volume->BytesPerSector);
    UINT32  Rem   = Pos % Volume->BytesPerSector;
    BOOLEAN Cross = ((Rem + 1) >= Volume->BytesPerSector);
    UINT8   B0, B1;

    Status = ArmdeckSdReadBlocks (Rca, Base, 1, Sector);
    if (EFI_ERROR (Status)) {
      mFatFail = FAT_FAIL_WRITE;
      return Status;
    }
    B0 = Sector[Rem];
    if (Cross) {
      Status = ArmdeckSdReadBlocks (Rca, Base + 1, 1, Sector2);
      if (EFI_ERROR (Status)) {
        mFatFail = FAT_FAIL_WRITE;
        return Status;
      }
      B1 = Sector2[0];
    } else {
      B1 = Sector[Rem + 1];
    }

    if ((Cluster & 1) != 0) {
      B0 = (UINT8)((B0 & 0x0FU) | ((Value << 4) & 0xF0U));
      B1 = (UINT8)((B1 & 0xF0U) | ((Value >> 4) & 0x0FU));
    } else {
      B0 = (UINT8)(Value & 0xFFU);
      B1 = (UINT8)((B1 & 0xF0U) | ((Value >> 8) & 0x0FU));
    }

    Sector[Rem] = B0;
    if (Cross) {
      Sector2[0] = B1;
    } else {
      Sector[Rem + 1] = B1;
    }

    for (Fat = 0; Fat < Volume->NumFats; Fat++) {
      UINT32  FatBase = Base + (Fat * Volume->FatSizeSectors);

      Status = ArmdeckSdWriteBlocks (Rca, FatBase, 1, Sector);
      if (EFI_ERROR (Status)) {
        mFatFail = FAT_FAIL_WRITE;
        return Status;
      }
      if (Cross) {
        Status = ArmdeckSdWriteBlocks (Rca, FatBase + 1, 1, Sector2);
        if (EFI_ERROR (Status)) {
          mFatFail = FAT_FAIL_WRITE;
          return Status;
        }
      }
    }

    return EFI_SUCCESS;
  }

  Width  = (Volume->FatBits == 16) ? 2U : 4U;
  Offset = Cluster * Width;
  Off    = Offset % Volume->BytesPerSector;
  Lba    = Volume->FatStartLba + (Offset / Volume->BytesPerSector);

  Status = ArmdeckSdReadBlocks (Rca, Lba, 1, Sector);
  if (EFI_ERROR (Status)) {
    mFatFail = FAT_FAIL_WRITE;
    return Status;
  }

  if (Volume->FatBits == 16) {
    Sector[Off]     = (UINT8)(Value & 0xFF);
    Sector[Off + 1] = (UINT8)((Value >> 8) & 0xFF);
  } else {
    /* FAT32 的高 4 位是保留位，只改低 28 位。 */
    FatWrite32 (Sector + Off,
                (FatRead32 (Sector + Off) & 0xF0000000U) |
                (Value & 0x0FFFFFFFU));
  }

  for (Fat = 0; Fat < Volume->NumFats; Fat++) {
    Status = ArmdeckSdWriteBlocks (Rca,
                                   Lba + (Fat * Volume->FatSizeSectors), 1,
                                   Sector);
    if (EFI_ERROR (Status)) {
      mFatFail = FAT_FAIL_WRITE;
      return Status;
    }
  }

  return EFI_SUCCESS;
}

/* 释放一条簇链：把链上每个 FAT 项清零。 */
STATIC
EFI_STATUS
FatFreeChain (
  IN UINT32                    Rca,
  IN CONST ARMDECK_FAT_VOLUME  *Volume,
  IN UINT32                    FirstCluster
  )
{
  UINT32  Cluster;
  UINT32  Budget;

  Cluster = FirstCluster;
  Budget  = 0;

  while ((Cluster >= FAT_FIRST_VALID) && !FatIsEoc (Volume, Cluster) &&
         (Budget < FAT_CLUSTER_BUDGET)) {
    UINT32  Next;

    if (EFI_ERROR (FatNextCluster (Rca, Volume, Cluster, &Next))) {
      mFatFail = FAT_FAIL_WRITE;
      return EFI_DEVICE_ERROR;
    }
    if (EFI_ERROR (FatWriteEntry (Rca, Volume, Cluster, 0))) {
      return EFI_DEVICE_ERROR;
    }

    Cluster = Next;
    Budget++;
  }

  return EFI_SUCCESS;
}

/* 把 "NAME.EXT" 编码进目录项的名字字段（8+3，空格填充）。 */
STATIC
VOID
FatEncode83 (
  IN  CONST CHAR8  *Name83,
  OUT UINT8        *Ent
  )
{
  UINTN  In;
  UINTN  Out;

  ZeroMem (Ent, 11);

  In = 0;
  for (Out = 0; (Out < 8) && (Name83[In] != '\0') && (Name83[In] != '.'); Out++) {
    Ent[Out] = (UINT8)FatUpper (Name83[In++]);
  }
  for (; Out < 8; Out++) {
    Ent[Out] = (UINT8)' ';
  }

  if (Name83[In] == '.') {
    In++;
  }

  for (Out = 8; (Out < 11) && (Name83[In] != '\0'); Out++) {
    Ent[Out] = (UINT8)FatUpper (Name83[In++]);
  }
  for (; Out < 11; Out++) {
    Ent[Out] = (UINT8)' ';
  }
}

typedef struct {
  CONST CHAR8  *Name83;
  UINT32        SlotLba;
  UINT32        SlotSectors;
  UINT32        SlotOffset;
  UINT32        OldCluster;
  BOOLEAN       Found;
} FAT_WRITE_CTX;

STATIC
BOOLEAN
FatWriteFindCb (
  IN CONST UINT8  *Ent,
  IN CONST CHAR8  *LongName,
  IN UINT32        BlockLba,
  IN UINT32        BlockSectors,
  IN UINT32        EntOffset,
  IN VOID          *Context
  )
{
  FAT_WRITE_CTX  *C = (FAT_WRITE_CTX *)Context;

  (VOID)LongName;

  if (Ent[0] == FAT_ENTRY_FREE) {
    /* 从这里往后的槽都是空闲的，取第一个作为新建位置并结束扫描。 */
    if (!C->Found) {
      C->SlotLba     = BlockLba;
      C->SlotSectors = BlockSectors;
      C->SlotOffset  = EntOffset;
      C->Found       = TRUE;
    }

    return TRUE;
  }

  if (Ent[0] == FAT_ENTRY_DELETED) {
    if (!C->Found) {
      C->SlotLba     = BlockLba;
      C->SlotSectors = BlockSectors;
      C->SlotOffset  = EntOffset;
      C->Found       = TRUE;
    }

    return FALSE;
  }

  if ((Ent[11] == FAT_ATTR_LFN) || ((Ent[11] & FAT_ATTR_VOLUME) != 0)) {
    return FALSE;
  }

  if (FatNameMatches (Ent, C->Name83)) {
    C->SlotLba     = BlockLba;
    C->SlotSectors = BlockSectors;
    C->SlotOffset  = EntOffset;
    C->OldCluster  = ((UINT32)FatRead16 (Ent + 0x14) << 16) |
                     FatRead16 (Ent + 0x1A);
    C->Found = TRUE;
    return TRUE;
  }

  return FALSE;
}

/**
 * 把内存中的数据写成一个文件（覆盖同名文件）。
 * 契约见 ArmdeckFat.h。
 **/
EFI_STATUS
ArmdeckFatWriteFile (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  CONST CHAR8               *Name83,
  IN  CONST VOID                *Data,
  IN  UINT32                    Size,
  OUT UINT32                    *BytesWritten OPTIONAL
  )
{
  EFI_STATUS     Status;
  UINT8          *ClusterBuf;
  UINT32         *Alloc;
  UINT32         ClusterBytes;
  UINT32         Need;
  UINT32         Found;
  UINT32         Index;
  UINT32         Cluster;
  FAT_WRITE_CTX  Ctx;

  if (BytesWritten != NULL) {
    *BytesWritten = 0;
  }

  if ((Volume == NULL) || (Name83 == NULL) ||
      ((Data == NULL) && (Size > 0))) {
    return EFI_INVALID_PARAMETER;
  }

  ClusterBytes = FatClusterBytes (Volume);
  Need         = (Size + ClusterBytes - 1) / ClusterBytes;

  ClusterBuf = AllocatePool (ClusterBytes);
  if (ClusterBuf == NULL) {
    mFatFail = FAT_FAIL_NO_MEMORY;
    return EFI_OUT_OF_RESOURCES;
  }

  /* 1) 在根目录里找同名项（覆盖）或第一个空闲槽（新建）。 */
  ZeroMem (&Ctx, sizeof (Ctx));
  Ctx.Name83 = Name83;
  (VOID)FatDirWalk (Rca, Volume, Volume->RootCluster, FatWriteFindCb, &Ctx);

  if (!Ctx.Found) {
    /* 根目录已满：本写路径不扩目录，够用即止。 */
    FreePool (ClusterBuf);
    mFatFail = FAT_FAIL_WRITE;
    return EFI_OUT_OF_RESOURCES;
  }

  /* 2) 覆盖已有文件时先释放它的旧簇链。 */
  if (Ctx.OldCluster >= FAT_FIRST_VALID) {
    Status = FatFreeChain (Rca, Volume, Ctx.OldCluster);
    if (EFI_ERROR (Status)) {
      FreePool (ClusterBuf);
      return Status;
    }
  }

  /* 3) 分配一条大小合适的新簇链。先在 FAT 里按序找空闲簇，边找边标记成 EOC
   *    以免重复分配；不足时把已占用的还回去。 */
  Alloc = NULL;
  if (Need > 0) {
    Alloc = AllocatePool ((UINTN)Need * sizeof (UINT32));
    if (Alloc == NULL) {
      FreePool (ClusterBuf);
      mFatFail = FAT_FAIL_NO_MEMORY;
      return EFI_OUT_OF_RESOURCES;
    }
  }

  Found = 0;
  for (Cluster = FAT_FIRST_VALID;
       (Cluster < (Volume->ClusterCount + FAT_FIRST_VALID)) && (Found < Need);
       Cluster++) {
    UINT32  Next;

    if (EFI_ERROR (FatNextCluster (Rca, Volume, Cluster, &Next))) {
      break;
    }

    if (Next != 0) {
      continue;
    }

    Alloc[Found++] = Cluster;
    if (EFI_ERROR (FatWriteEntry (Rca, Volume, Cluster, FatEocValue (Volume)))) {
      break;
    }
  }

  if (Found < Need) {
    UINT32  Undo;

    for (Undo = 0; Undo < Found; Undo++) {
      (VOID)FatWriteEntry (Rca, Volume, Alloc[Undo], 0);
    }

    if (Alloc != NULL) {
      FreePool (Alloc);
    }

    FreePool (ClusterBuf);
    mFatFail = FAT_FAIL_WRITE;
    return EFI_OUT_OF_RESOURCES;
  }

  /* 4) 链好 FAT，再把数据逐簇写下去。 */
  for (Index = 0; Index < Need; Index++) {
    UINT32  Value;

    Value = (Index + 1 < Need) ? Alloc[Index + 1] : FatEocValue (Volume);
    Status = FatWriteEntry (Rca, Volume, Alloc[Index], Value);
    if (EFI_ERROR (Status)) {
      goto Fail;
    }
  }

  for (Index = 0; Index < Need; Index++) {
    UINT32  Off;
    UINT32  Chunk;

    Off   = Index * ClusterBytes;
    Chunk = Size - Off;
    if (Chunk > ClusterBytes) {
      Chunk = ClusterBytes;
    }

    ZeroMem (ClusterBuf, ClusterBytes);
    if (Chunk > 0) {
      CopyMem (ClusterBuf, (CONST UINT8 *)Data + Off, Chunk);
    }

    Status = ArmdeckSdWriteBlocks (Rca,
                                   FatClusterLba (Volume, Alloc[Index]),
                                   Volume->SectorsPerCluster, ClusterBuf);
    if (EFI_ERROR (Status)) {
      goto Fail;
    }
  }

  /* 5) 更新目录项：8.3 名 + 起始簇 + 大小。时间字段留 0（本机不显示）。写回
   *    到 FatDirWalk 给出的那块（FAT16 固定根目录时块可能小于一个簇）。 */
  Status = ArmdeckSdReadBlocks (Rca, Ctx.SlotLba, Ctx.SlotSectors, ClusterBuf);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  ZeroMem (ClusterBuf + Ctx.SlotOffset, FAT_ENTRY_BYTES);
  FatEncode83 (Name83, ClusterBuf + Ctx.SlotOffset);
  ClusterBuf[Ctx.SlotOffset + 11] = 0x20U; /* ATTR_ARCHIVE */

  FatWrite32 (ClusterBuf + Ctx.SlotOffset + 28, Size);
  if (Need > 0) {
    UINT32  First;

    First = Alloc[0];
    ClusterBuf[Ctx.SlotOffset + 20] = (UINT8)((First >> 16) & 0xFF);
    ClusterBuf[Ctx.SlotOffset + 21] = (UINT8)((First >> 24) & 0xFF);
    ClusterBuf[Ctx.SlotOffset + 26] = (UINT8)(First & 0xFF);
    ClusterBuf[Ctx.SlotOffset + 27] = (UINT8)((First >> 8) & 0xFF);
  }

  Status = ArmdeckSdWriteBlocks (Rca, Ctx.SlotLba, Ctx.SlotSectors, ClusterBuf);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  if (Alloc != NULL) {
    FreePool (Alloc);
  }

  FreePool (ClusterBuf);

  if (BytesWritten != NULL) {
    *BytesWritten = Size;
  }

  DEBUG ((DEBUG_INFO,
          "ArmdeckFat: wrote %a (%u bytes, %u clusters, slot @%u+%u)\n",
          Name83, Size, Need, Ctx.SlotLba, Ctx.SlotOffset));
  return EFI_SUCCESS;

Fail:
  if (Alloc != NULL) {
    UINT32  Undo;

    for (Undo = 0; Undo < Found; Undo++) {
      (VOID)FatWriteEntry (Rca, Volume, Alloc[Undo], 0);
    }

    FreePool (Alloc);
  }

  FreePool (ClusterBuf);
  mFatFail = FAT_FAIL_WRITE;
  return Status;
}
