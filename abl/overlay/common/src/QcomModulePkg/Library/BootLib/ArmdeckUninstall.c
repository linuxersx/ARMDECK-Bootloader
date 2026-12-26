/** @file
  ARMDECK 卸载内部存储上的 Linux（CFW）：删掉 userdata 之后的所有分区，
  并把 userdata 扩展到磁盘末尾。照 Armdeck 的 ArmdeckUninstall.c 移植。

  判定"装了 CFW"：磁盘 GPT 里存在名为 userdata 的分区，且它之后还有分区。
  执行：把 userdata 之后的分区表项清零，userdata 的 EndingLBA 扩到
  LastUsableLBA，然后写回主/备 GPT（重算两处 CRC）并重启。不可逆。

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Guid/Gpt.h>
#include <Protocol/BlockIo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include <Library/ArmdeckUninstall.h>
#include <Library/ArmdeckLog.h>

/* Linux filesystem data GUID：0FC63DAF-8483-4772-8E79-3D69D8477DE4 */
STATIC EFI_GUID mArmdeckLinuxFsGuid = {
  0x0FC63DAF, 0x8483, 0x4772,
  { 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4 }
};

STATIC EFI_BLOCK_IO_PROTOCOL *mArmdeckCfwBlockIo = NULL;

STATIC BOOLEAN
ArmdeckGptEntryEmpty (
  IN CONST EFI_PARTITION_ENTRY  *Entry
  )
{
  EFI_GUID  Zero;
  ZeroMem (&Zero, sizeof (Zero));
  return CompareGuid (&Entry->PartitionTypeGUID, &Zero);
}

STATIC BOOLEAN
ArmdeckGptNameIsUserdata (
  IN CONST EFI_PARTITION_ENTRY  *Entry
  )
{
  return StrCmp (Entry->PartitionName, L"userdata") == 0;
}

STATIC EFI_STATUS
ArmdeckReadGpt (
  IN  EFI_BLOCK_IO_PROTOCOL        *BlockIo,
  OUT EFI_PARTITION_TABLE_HEADER  **Header,
  OUT EFI_PARTITION_ENTRY        **Entries,
  OUT UINTN                        *EntryCount,
  OUT UINTN                        *EntrySize
  )
{
  EFI_STATUS                   Status;
  UINT32                       BlockSize;
  EFI_PARTITION_TABLE_HEADER  *Hdr;
  UINTN                        LogicalBytes;
  UINTN                        AllocBytes;
  VOID                        *Array;

  *Header = NULL;
  *Entries = NULL;
  BlockSize = BlockIo->Media->BlockSize;
  Hdr = AllocateZeroPool (BlockSize);
  if (Hdr == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 1, BlockSize,
                                Hdr);
  if (EFI_ERROR (Status) || (Hdr->Header.Signature != EFI_PTAB_HEADER_ID)) {
    FreePool (Hdr);
    return EFI_NOT_FOUND;
  }

  *EntryCount  = Hdr->NumberOfPartitionEntries;
  *EntrySize   = Hdr->SizeOfPartitionEntry;
  LogicalBytes = (UINTN)Hdr->NumberOfPartitionEntries * Hdr->SizeOfPartitionEntry;
  AllocBytes   = ALIGN_VALUE (LogicalBytes, BlockSize);
  Array        = AllocateZeroPool (AllocBytes);
  if (Array == NULL) {
    FreePool (Hdr);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId,
                                Hdr->PartitionEntryLBA, AllocBytes, Array);
  if (EFI_ERROR (Status)) {
    FreePool (Array);
    FreePool (Hdr);
    return Status;
  }

  *Header = Hdr;
  *Entries = Array;
  return EFI_SUCCESS;
}

STATIC BOOLEAN
ArmdeckGptHasCfwAfterUserdata (
  IN EFI_PARTITION_ENTRY  *Entries,
  IN UINTN                 EntryCount,
  IN UINTN                 EntrySize
  )
{
  UINTN                Index;
  BOOLEAN              SawUserdata;
  EFI_PARTITION_ENTRY *Entry;

  SawUserdata = FALSE;
  for (Index = 0; Index < EntryCount; Index++) {
    Entry = (EFI_PARTITION_ENTRY *)((UINT8 *)Entries + Index * EntrySize);
    if (ArmdeckGptEntryEmpty (Entry)) {
      continue;
    }
    if (SawUserdata) {
      return TRUE;
    }
    if (ArmdeckGptNameIsUserdata (Entry)) {
      SawUserdata = TRUE;
    }
  }
  return FALSE;
}

/* 找"内部存储整盘"：非可移动、非逻辑分区、有有效 GPT。找到就缓存到
 * mArmdeckCfwBlockIo。（b372：不再要求 userdata 之后有分区；那个判断交给
 * ArmdeckUninstallCfwInstalled / 列表函数。） */
STATIC VOID
ArmdeckFindInternalDisk (
  VOID
  )
{
  EFI_STATUS                   Status;
  EFI_HANDLE                  *Handles;
  UINTN                        Count;
  UINTN                        Index;
  EFI_BLOCK_IO_PROTOCOL       *BlockIo;
  EFI_PARTITION_TABLE_HEADER  *Header;
  EFI_PARTITION_ENTRY         *Entries;
  UINTN                        EntryCount;
  UINTN                        EntrySize;

  if (mArmdeckCfwBlockIo != NULL) {
    return;
  }

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL,
                                     &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    BlockIo = NULL;
    Status  = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid,
                                   (VOID **)&BlockIo);
    if (EFI_ERROR (Status) || (BlockIo == NULL) || (BlockIo->Media == NULL)) {
      continue;
    }
    if (!BlockIo->Media->MediaPresent || BlockIo->Media->RemovableMedia ||
        BlockIo->Media->LogicalPartition) {
      continue;
    }

    Header  = NULL;
    Entries = NULL;
    Status  = ArmdeckReadGpt (BlockIo, &Header, &Entries, &EntryCount,
                              &EntrySize);
    if (EFI_ERROR (Status)) {
      continue;
    }

    /* 有 GPT 的内部整盘就是它（第一块 UFS 通常是唯一一块）。 */
    mArmdeckCfwBlockIo = BlockIo;
    FreePool (Entries);
    FreePool (Header);
    break;
  }

  FreePool (Handles);
}

/* 内部存储上是否装了 CFW（= GPT 里 userdata 之后还有分区）。 */
BOOLEAN
ArmdeckUninstallCfwInstalled (
  VOID
  )
{
  EFI_STATUS                   Status;
  EFI_PARTITION_TABLE_HEADER  *Header;
  EFI_PARTITION_ENTRY         *Entries;
  UINTN                        EntryCount;
  UINTN                        EntrySize;
  BOOLEAN                      HasCfw;

  ArmdeckFindInternalDisk ();
  if (mArmdeckCfwBlockIo == NULL) {
    return FALSE;
  }

  Header  = NULL;
  Entries = NULL;
  Status  = ArmdeckReadGpt (mArmdeckCfwBlockIo, &Header, &Entries, &EntryCount,
                            &EntrySize);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  HasCfw = ArmdeckGptHasCfwAfterUserdata (Entries, EntryCount, EntrySize);
  FreePool (Entries);
  FreePool (Header);
  return HasCfw;
}

/* b372: 列出内部存储上"能读出名字"的分区给卸载确认页。WillDelete 标记
 * userdata 及其之后的项（执行时会删/扩这些，别的都不动）。返回填充数量。 */
UINT32
ArmdeckListInternalParts (
  OUT ARMDECK_PART_INFO  *Out,
  IN  UINT32              Max
  )
{
  EFI_STATUS                   Status;
  EFI_PARTITION_TABLE_HEADER  *Header;
  EFI_PARTITION_ENTRY         *Entries;
  EFI_PARTITION_ENTRY         *Entry;
  UINTN                        EntryCount;
  UINTN                        EntrySize;
  UINTN                        Index;
  UINTN                        BlockSize;
  UINT32                       Count;
  BOOLEAN                      SawUserdata;

  if ((Out == NULL) || (Max == 0)) {
    return 0;
  }

  ArmdeckFindInternalDisk ();
  if (mArmdeckCfwBlockIo == NULL) {
    return 0;
  }

  Status = ArmdeckReadGpt (mArmdeckCfwBlockIo, &Header, &Entries, &EntryCount,
                           &EntrySize);
  if (EFI_ERROR (Status)) {
    return 0;
  }

  BlockSize   = mArmdeckCfwBlockIo->Media->BlockSize;
  Count       = 0;
  SawUserdata = FALSE;
  for (Index = 0; (Index < EntryCount) && (Count < Max); Index++) {
    CHAR8 Name[ARMDECK_PART_NAME_MAX];

    Entry = (EFI_PARTITION_ENTRY *)((UINT8 *)Entries + Index * EntrySize);
    if (ArmdeckGptEntryEmpty (Entry)) {
      continue;
    }

    /* 只列能读出名字的分区（空名/乱码一律跳过）。 */
    if (EFI_ERROR (UnicodeStrToAsciiStrS (Entry->PartitionName, Name,
                                          sizeof (Name))) ||
        (Name[0] == '\0')) {
      continue;
    }

    if (ArmdeckGptNameIsUserdata (Entry)) {
      SawUserdata = TRUE;
    }

    AsciiStrCpyS (Out[Count].Name, sizeof (Out[Count].Name), Name);
    Out[Count].Bytes =
        ((UINT64)Entry->EndingLBA - (UINT64)Entry->StartingLBA + 1) *
        (UINT64)BlockSize;
    Out[Count].WillDelete = SawUserdata;
    Count++;
  }

  FreePool (Entries);
  FreePool (Header);
  return Count;
}


STATIC EFI_STATUS
ArmdeckWriteGptCrc (
  IN EFI_PARTITION_TABLE_HEADER  *Header,
  IN VOID                        *Entries,
  IN UINTN                        ArrayBytes
  )
{
  EFI_STATUS  Status;
  UINT32      Crc;

  Crc    = 0;
  Status = gBS->CalculateCrc32 (Entries, ArrayBytes, &Crc);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Header->PartitionEntryArrayCRC32 = Crc;
  Header->Header.CRC32             = 0;
  Status = gBS->CalculateCrc32 (Header, Header->Header.HeaderSize, &Crc);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Header->Header.CRC32 = Crc;
  return EFI_SUCCESS;
}

/* 删掉 userdata 之后的分区并把 userdata 扩到 LastUsableLBA，写回主/备 GPT。
 * 成功后重写 GPT 并重启；任何失败都返回（不清除任何东西）。 */
VOID
ArmdeckUninstallCfw (
  VOID
  )
{
  EFI_STATUS                   Status;
  EFI_BLOCK_IO_PROTOCOL       *BlockIo;
  EFI_PARTITION_TABLE_HEADER  *Header;
  EFI_PARTITION_ENTRY         *Entries;
  EFI_PARTITION_ENTRY         *Entry;
  EFI_PARTITION_ENTRY         *Userdata;
  UINTN                        EntryCount;
  UINTN                        EntrySize;
  UINTN                        ArrayBytes;
  UINTN                        Index;
  UINTN                        BlockSize;
  UINTN                        EntryBlocks;
  EFI_LBA                      AlternateLba;
  EFI_LBA                      BackupEntryLba;
  BOOLEAN                      SawUserdata;

  ArmdeckFindInternalDisk ();
  BlockIo = mArmdeckCfwBlockIo;
  if (BlockIo == NULL) {
    ArmdeckLog ("[ABL] uninstall: no CFW disk to uninstall\n");
    return;
  }

  Status = ArmdeckReadGpt (BlockIo, &Header, &Entries, &EntryCount, &EntrySize);
  if (EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] uninstall: read gpt -> %r\n", Status);
    return;
  }

  Userdata    = NULL;
  SawUserdata = FALSE;
  for (Index = 0; Index < EntryCount; Index++) {
    Entry = (EFI_PARTITION_ENTRY *)((UINT8 *)Entries + Index * EntrySize);
    if (ArmdeckGptEntryEmpty (Entry)) {
      continue;
    }
    if (!SawUserdata) {
      if (ArmdeckGptNameIsUserdata (Entry)) {
        Userdata    = Entry;
        SawUserdata = TRUE;
      }
    } else {
      ZeroMem (&Entry->PartitionTypeGUID, sizeof (EFI_GUID));
      ZeroMem (&Entry->UniquePartitionGUID, sizeof (EFI_GUID));
      ZeroMem (Entry->PartitionName, sizeof (Entry->PartitionName));
    }
  }

  if (Userdata != NULL) {
    CopyMem (&Userdata->PartitionTypeGUID, &mArmdeckLinuxFsGuid,
             sizeof (EFI_GUID));
    StrCpyS (Userdata->PartitionName, 36, L"userdata");
    Userdata->EndingLBA = Header->LastUsableLBA;
  }

  ArrayBytes = EntryCount * EntrySize;
  Status     = ArmdeckWriteGptCrc (Header, Entries, ArrayBytes);
  if (EFI_ERROR (Status)) {
    FreePool (Entries);
    FreePool (Header);
    return;
  }

  BlockSize = BlockIo->Media->BlockSize;
  Status    = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, 1,
                                    BlockSize, Header);
  if (EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] uninstall: write primary header -> %r\n", Status);
    FreePool (Entries);
    FreePool (Header);
    return;
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId,
                                 Header->PartitionEntryLBA,
                                 ALIGN_VALUE (ArrayBytes, BlockSize), Entries);
  if (EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] uninstall: write primary array -> %r\n", Status);
    FreePool (Entries);
    FreePool (Header);
    return;
  }

  /* 备份 GPT：放在磁盘最后一个块，条目数组紧挨它前面。 */
  AlternateLba   = Header->AlternateLBA;
  EntryBlocks    = (ArrayBytes + BlockSize - 1) / BlockSize;
  BackupEntryLba = AlternateLba - EntryBlocks;
  Header->MyLBA             = AlternateLba;
  Header->AlternateLBA      = PRIMARY_PART_HEADER_LBA;
  Header->PartitionEntryLBA = BackupEntryLba;
  Status = ArmdeckWriteGptCrc (Header, Entries, ArrayBytes);
  if (EFI_ERROR (Status)) {
    FreePool (Entries);
    FreePool (Header);
    return;
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId,
                                 BackupEntryLba,
                                 ALIGN_VALUE (ArrayBytes, BlockSize), Entries);
  if (EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] uninstall: write backup array -> %r\n", Status);
  } else {
    Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId,
                                   AlternateLba, BlockSize, Header);
    ArmdeckLog ("[ABL] uninstall: write backup header -> %r\n", Status);
  }

  BlockIo->FlushBlocks (BlockIo);
  FreePool (Entries);
  FreePool (Header);

  ArmdeckLog ("[ABL] uninstall: done, rebooting\n");
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
}
