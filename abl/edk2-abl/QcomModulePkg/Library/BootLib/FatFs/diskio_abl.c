/** @file
  FatFs 的 ABL 底层盘接口：每个 FatFs 逻辑盘映射到一个 EFI_BLOCK_IO_PROTOCOL
  （通常是某个 FAT 分区）。FatFs 只传卷内 512 字节逻辑扇区号，这里换算到
  BlockIo 的介质块。

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Protocol/BlockIo.h>

#include "ff.h"
#include "diskio.h"

#define ARMDECK_FATFS_LOGICAL_SECTOR  512U

typedef struct {
  EFI_BLOCK_IO_PROTOCOL  *Bio;
  UINT32                  BaseLba;
  UINT32                  SectorSize;
  BOOLEAN                 Attached;
} ARMDECK_FATFS_DRIVE;

STATIC ARMDECK_FATFS_DRIVE  mFatFsDrive[FF_VOLUMES];

/*
 * 顺序读缓存：FatFs 上层按扇区读取大文件（Image.gz / initramfs.gz）时，每次
 * 只请求一个 4K 卷扇区；在 UFS + FatFs 组合下会变成上万次同步 ReadBlocks。
 * 缓存一次预读 256KB 连续数据，后续顺序请求直接命中，显著缩短 ABL 加载时间。
 * Sequential read cache: FatFs requests one 4K sector at a time; prefetch a
 * 256KB contiguous window so image reads become large ReadBlocks calls.
 */
#define ARMDECK_FATFS_CACHE_BYTES  (256U * 1024U)

typedef struct {
  BOOLEAN                    Valid;
  UINT8                      Drive;
  UINT64                     Offset;
  UINT32                     Bytes;
  UINT8                      Buf[ARMDECK_FATFS_CACHE_BYTES];
} ARMDECK_FATFS_READ_CACHE;

STATIC ARMDECK_FATFS_READ_CACHE  mFatFsReadCache;

STATIC VOID
ArmdeckFatFsReadCacheInvalidate (
  VOID
  )
{
  mFatFsReadCache.Valid  = FALSE;
  mFatFsReadCache.Bytes  = 0;
  mFatFsReadCache.Offset = 0;
}

BOOLEAN
ArmdeckFatFsAttachAt (
  IN UINT8                   Drive,
  IN EFI_BLOCK_IO_PROTOCOL   *Bio,
  IN UINT32                  BaseLba
  );

/**
  把一个 FatFs 逻辑盘绑定到 BlockIo。盘号必须 < FF_VOLUMES。
**/
/* 从 BlockIo 按字节偏移读一小段数据；设备块大小不是 512 时用对齐缓冲中转。 */
STATIC BOOLEAN
ArmdeckFatFsReadRaw (
  IN  EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN  UINT64                  ByteOff,
  OUT VOID                   *Dst,
  IN  UINTN                   Len
  )
{
  EFI_BLOCK_IO_MEDIA  *Media;
  UINT64               FirstBlock;
  UINT32               Skip;
  UINT64               Blocks;
  UINT8               *Buf;
  EFI_STATUS           Status;

  if ((Bio == NULL) || (Bio->Media == NULL) || (Dst == NULL) ||
      (Len == 0) || (Bio->Media->BlockSize == 0)) {
    return FALSE;
  }

  Media = Bio->Media;
  FirstBlock = ByteOff / Media->BlockSize;
  Skip       = (UINT32)(ByteOff % Media->BlockSize);
  Blocks     = ((UINT64)Skip + Len + Media->BlockSize - 1) /
               Media->BlockSize;
  if ((Skip == 0) && ((Len % Media->BlockSize) == 0)) {
    Status = Bio->ReadBlocks (Bio, Media->MediaId, (EFI_LBA)FirstBlock,
                              Len, Dst);
    return !EFI_ERROR (Status);
  }
  Buf = AllocatePool ((UINTN)(Blocks * Media->BlockSize));
  if (Buf == NULL) {
    return FALSE;
  }
  Status = Bio->ReadBlocks (Bio, Media->MediaId, (EFI_LBA)FirstBlock,
                            (UINTN)(Blocks * Media->BlockSize), Buf);
  if (!EFI_ERROR (Status)) {
    CopyMem (Dst, Buf + Skip, Len);
  }
  FreePool (Buf);
  return !EFI_ERROR (Status);
}

/*
 * 探测 FAT/exFAT 卷自身的逻辑扇区大小（512/1024/2048/4096）。
 * Odin3 的 UFS 逻辑块是 4096，mkfs.vfat 会生成 BPB_BytsPerSec=4096 的
 * FAT32；ABL 的 FatFs 必须按这个值读卷，不能固定按 512 处理。
 */
STATIC UINT32
ArmdeckFatFsProbeSectorSize (
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN UINT32                  BaseLba
  )
{
  UINT8   Sec[512];
  UINT32  Bps;
  UINT8   Shift;

  if (!ArmdeckFatFsReadRaw (Bio, (UINT64)BaseLba * 512U, Sec,
                            sizeof (Sec))) {
    return 512;
  }

  if (CompareMem (Sec + 3, "EXFAT   ", 8) == 0) {
    Shift = Sec[0x6C];
    if ((Shift >= 9) && (Shift <= 12)) {
      return 1U << Shift;
    }
    return 512;
  }

  Bps = (UINT32)Sec[0x0B] | ((UINT32)Sec[0x0C] << 8);
  if ((Bps >= 512) && (Bps <= 4096) && ((Bps & (Bps - 1)) == 0)) {
    return Bps;
  }
  return 512;
}

BOOLEAN
ArmdeckFatFsAttach (
  IN UINT8                   Drive,
  IN EFI_BLOCK_IO_PROTOCOL   *Bio
  )
{
  return ArmdeckFatFsAttachAt (Drive, Bio, 0);
}

BOOLEAN
ArmdeckFatFsAttachAt (
  IN UINT8                   Drive,
  IN EFI_BLOCK_IO_PROTOCOL   *Bio,
  IN UINT32                  BaseLba
  )
{
  if ((Drive >= FF_VOLUMES) || (Bio == NULL) || (Bio->Media == NULL) ||
      (!Bio->Media->MediaPresent) || (Bio->Media->BlockSize == 0)) {
    return FALSE;
  }

  ArmdeckFatFsReadCacheInvalidate ();
  mFatFsDrive[Drive].Bio        = Bio;
  mFatFsDrive[Drive].BaseLba    = BaseLba;
  mFatFsDrive[Drive].SectorSize = ArmdeckFatFsProbeSectorSize (Bio, BaseLba);
  mFatFsDrive[Drive].Attached   = TRUE;
  return TRUE;
}

VOID
ArmdeckFatFsDetach (
  IN UINT8  Drive
  )
{
  if (Drive < FF_VOLUMES) {
    ArmdeckFatFsReadCacheInvalidate ();
    mFatFsDrive[Drive].Bio        = NULL;
    mFatFsDrive[Drive].BaseLba    = 0;
    mFatFsDrive[Drive].SectorSize = 512;
    mFatFsDrive[Drive].Attached   = FALSE;
  }
}

STATIC EFI_BLOCK_IO_PROTOCOL *
ArmdeckFatFsBio (
  IN BYTE  pdrv
  )
{
  if ((pdrv >= FF_VOLUMES) || (!mFatFsDrive[pdrv].Attached)) {
    return NULL;
  }

  return mFatFsDrive[pdrv].Bio;
}

STATIC BOOLEAN
ArmdeckFatFsReadCacheRead (
  IN  BYTE    pdrv,
  IN  UINT64  ByteOff,
  OUT VOID    *Dst,
  IN  UINTN   Len
  )
{
  EFI_BLOCK_IO_PROTOCOL  *Bio;
  UINT64                  TotalBytes;
  UINT64                  Avail;
  UINTN                   Fill;

  Bio = ArmdeckFatFsBio (pdrv);
  if ((Bio == NULL) || (Bio->Media == NULL) || (Dst == NULL) || (Len == 0) ||
      (Len > ARMDECK_FATFS_CACHE_BYTES)) {
    return FALSE;
  }

  if (mFatFsReadCache.Valid &&
      (mFatFsReadCache.Drive == (UINT8)pdrv) &&
      (ByteOff >= mFatFsReadCache.Offset) &&
      ((ByteOff + Len) <=
       (mFatFsReadCache.Offset + mFatFsReadCache.Bytes))) {
    CopyMem (Dst, mFatFsReadCache.Buf +
             (UINTN)(ByteOff - mFatFsReadCache.Offset), Len);
    return TRUE;
  }

  TotalBytes = ((UINT64)Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
  if (ByteOff >= TotalBytes) {
    return FALSE;
  }
  Avail = TotalBytes - ByteOff;
  Fill  = (Avail < ARMDECK_FATFS_CACHE_BYTES)
              ? (UINTN)Avail
              : ARMDECK_FATFS_CACHE_BYTES;
  if (Fill < Len) {
    return FALSE;
  }

  if (!ArmdeckFatFsReadRaw (Bio, ByteOff, mFatFsReadCache.Buf, Fill)) {
    mFatFsReadCache.Valid = FALSE;
    return FALSE;
  }
  mFatFsReadCache.Valid  = TRUE;
  mFatFsReadCache.Drive  = (UINT8)pdrv;
  mFatFsReadCache.Offset = ByteOff;
  mFatFsReadCache.Bytes  = (UINT32)Fill;
  CopyMem (Dst, mFatFsReadCache.Buf, Len);
  return TRUE;
}

/* 以 512 字节为单位做一次读/写；设备块大小不是 512 时用对齐缓冲中转。 */
STATIC DRESULT
ArmdeckFatFsTransfer (
  IN BYTE        pdrv,
  IN OUT BYTE   *Buff,
  IN LBA_t       Sector,
  IN UINT        Count,
  IN BOOLEAN     Write
  )
{
  EFI_STATUS             Status;
  EFI_BLOCK_IO_PROTOCOL *Bio;
  EFI_BLOCK_IO_MEDIA    *Media;
  UINT32                 SectorSize;
  UINT64                 Offset;
  UINT64                 Bytes;
  UINT64                 FirstBlock;
  UINT32                 Skip;
  UINT64                 Blocks;
  UINT8                 *Bounce;

  Bio = ArmdeckFatFsBio (pdrv);
  if (Bio == NULL) {
    return RES_NOTRDY;
  }

  Media = Bio->Media;
  if (Write && Media->ReadOnly) {
    return RES_WRPRT;
  }

  SectorSize = mFatFsDrive[pdrv].SectorSize;
  if ((SectorSize < 512) || (SectorSize > 4096) ||
      ((SectorSize & (SectorSize - 1)) != 0)) {
    SectorSize = 512;
  }
  Offset = (UINT64)mFatFsDrive[pdrv].BaseLba *
           ARMDECK_FATFS_LOGICAL_SECTOR +
           (UINT64)Sector * SectorSize;
  Bytes  = (UINT64)Count * SectorSize;
  if (Bytes == 0) {
    return RES_OK;
  }
  if (Write) {
    ArmdeckFatFsReadCacheInvalidate ();
  } else if (Bytes <= ARMDECK_FATFS_CACHE_BYTES) {
    if (ArmdeckFatFsReadCacheRead (pdrv, Offset, Buff, (UINTN)Bytes)) {
      return RES_OK;
    }
  }

  FirstBlock = Offset / Media->BlockSize;
  Skip       = (UINT32)(Offset % Media->BlockSize);
  Blocks     = (Skip + Bytes + Media->BlockSize - 1) / Media->BlockSize;

  if ((Skip == 0) && ((Bytes % Media->BlockSize) == 0)) {
    if (Write) {
      Status = Bio->WriteBlocks (Bio, Media->MediaId, (EFI_LBA)FirstBlock,
                                 (UINTN)Bytes, Buff);
    } else {
      Status = Bio->ReadBlocks (Bio, Media->MediaId, (EFI_LBA)FirstBlock,
                                (UINTN)Bytes, Buff);
    }
    return EFI_ERROR (Status) ? RES_ERROR : RES_OK;
  }

  Bounce = AllocatePool ((UINTN)(Blocks * Media->BlockSize));
  if (Bounce == NULL) {
    return RES_ERROR;
  }
  ZeroMem (Bounce, (UINTN)(Blocks * Media->BlockSize));

  if (Write) {
    /* 读出未对齐的两端，叠上调用方数据再整块写回。 */
    Status = Bio->ReadBlocks (Bio, Media->MediaId, (EFI_LBA)FirstBlock,
                              (UINTN)(Blocks * Media->BlockSize), Bounce);
    if (!EFI_ERROR (Status)) {
      CopyMem (Bounce + Skip, Buff, (UINTN)Bytes);
      Status = Bio->WriteBlocks (Bio, Media->MediaId, (EFI_LBA)FirstBlock,
                                 (UINTN)(Blocks * Media->BlockSize), Bounce);
    }
  } else {
    Status = Bio->ReadBlocks (Bio, Media->MediaId, (EFI_LBA)FirstBlock,
                              (UINTN)(Blocks * Media->BlockSize), Bounce);
    if (!EFI_ERROR (Status)) {
      CopyMem (Buff, Bounce + Skip, (UINTN)Bytes);
    }
  }

  FreePool (Bounce);
  return EFI_ERROR (Status) ? RES_ERROR : RES_OK;
}

DSTATUS
disk_status (
  IN BYTE  pdrv
  )
{
  EFI_BLOCK_IO_PROTOCOL *Bio;

  Bio = ArmdeckFatFsBio (pdrv);
  if (Bio == NULL) {
    return STA_NOINIT | STA_NODISK;
  }
  if (!Bio->Media->MediaPresent) {
    return STA_NODISK;
  }

  return 0;
}

DSTATUS
disk_initialize (
  IN BYTE  pdrv
  )
{
  return disk_status (pdrv);
}

DRESULT
disk_read (
  IN BYTE   pdrv,
  IN BYTE  *buff,
  IN LBA_t  sector,
  IN UINT   count
  )
{
  return ArmdeckFatFsTransfer (pdrv, buff, sector, count, FALSE);
}

DRESULT
disk_write (
  IN BYTE         pdrv,
  IN CONST BYTE  *buff,
  IN LBA_t        sector,
  IN UINT         count
  )
{
  return ArmdeckFatFsTransfer (pdrv, (BYTE *)buff, sector, count, TRUE);
}

DRESULT
disk_ioctl (
  IN BYTE   pdrv,
  IN BYTE   cmd,
  OUT VOID  *buff
  )
{
  EFI_BLOCK_IO_PROTOCOL *Bio;
  EFI_BLOCK_IO_MEDIA    *Media;
  UINT32                 SectorSize;
  UINT64                 TotalBytes;
  UINT64                 BaseBytes;

  Bio = ArmdeckFatFsBio (pdrv);
  if (Bio == NULL) {
    return RES_NOTRDY;
  }
  Media = Bio->Media;
  SectorSize = mFatFsDrive[pdrv].SectorSize;
  if ((SectorSize < 512) || (SectorSize > 4096) ||
      ((SectorSize & (SectorSize - 1)) != 0)) {
    SectorSize = 512;
  }

  switch (cmd) {
  case CTRL_SYNC:
    if (Media->ReadOnly) {
      return RES_OK;
    }
    return EFI_ERROR (Bio->FlushBlocks (Bio)) ? RES_ERROR : RES_OK;

  case GET_SECTOR_COUNT:
    TotalBytes = ((UINT64)Media->LastBlock + 1) * Media->BlockSize;
    BaseBytes  = (UINT64)mFatFsDrive[pdrv].BaseLba *
                 ARMDECK_FATFS_LOGICAL_SECTOR;
    if (BaseBytes >= TotalBytes) {
      *(LBA_t *)buff = 0;
    } else {
      *(LBA_t *)buff = (LBA_t)((TotalBytes - BaseBytes) / SectorSize);
    }
    return RES_OK;

  case GET_SECTOR_SIZE:
    *(WORD *)buff = (WORD)SectorSize;
    return RES_OK;

  case GET_BLOCK_SIZE:
    *(FFDWORD *)buff = 1;
    return RES_OK;

  case CTRL_TRIM:
    return RES_OK;

  default:
    return RES_PARERR;
  }
}
