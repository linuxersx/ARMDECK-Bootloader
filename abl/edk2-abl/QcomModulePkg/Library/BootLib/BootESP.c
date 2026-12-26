/**
  BootESP - load and start \EFI\BOOT\BOOTAA64.EFI from any mounted FS.

  This function is intended to be called from ABL to transfer control
  to the ESP boot loader. It performs the following high-level steps:
  - Connect all controllers so that file systems are available
  - Signal a few firmware GUID events (Detect SD, ReadyToBoot, EndOfDxe)
  - Search all SimpleFileSystem volumes for "\\EFI\\BOOT\\BOOTAA64.EFI"
  - Call LoadImage/StartImage directly using a synthesized device path

*/
#include <Library/BaseLib.h>
#include <Library/BootESP.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Uefi.h>

#include <Guid/EventGroup.h>
#include <Protocol/DevicePath.h>
#include <Protocol/EFIDisplayPwr.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/MenuKeysDetection.h>
#include <Library/FastbootMenu.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckFat.h>
#include <Library/ArmdeckUsbHost.h>
#include <Protocol/BlockIo.h>
#include <Library/ArmdeckLog.h>
#include <Library/DrawUI.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckUiRender.h>
#include <Library/ArmdeckEspBrowse.h>
#include <Library/ArmdeckLib.h>
#include "ArmdeckInternal.h"
#include <Library/ShutdownServices.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/LinuxLoaderLib.h>

STATIC CONST CHAR16 BootA64Path[] = L"\\EFI\\BOOT\\BOOTAA64.EFI";

/* ESP 浏览器里选定的卷与文件。记录下来之后，"启动 ESP"菜单项就直接启动用户
 * 挑中的那一个；没有选定过时仍按默认路径搜索。 */
#define ARMDECK_ESP_SEL_PATH_MAX  192U

STATIC EFI_HANDLE mEspSelVolume = NULL;
STATIC CHAR16     mEspSelPath[ARMDECK_ESP_SEL_PATH_MAX];
STATIC BOOLEAN    mEspSelValid = FALSE;

/* v252: 把"浏览器选过的 EFI"持久化到 NV，重启后也能用。存的是卷的
 * DevicePath 文本 + 文件路径（句柄指针跨重启无效，不能存句柄）。 */
#define ARMDECK_ESP_SEL_VAR   L"ArmdeckEspSel"
#define ARMDECK_ESP_SEL_DEPTH 260U

/* 变量尽量小 —— XBL 的变量存储有大小限制，400 多字节写不进去（实测
 * SetVariable 失败、重启后 GetVariable 报 NOT FOUND）。路径用 ASCII 存。 */
#define ARMDECK_ESP_SEL_ASCII  96U
typedef struct {
  UINT32  Signature;                    /* 'ESEL' */
  UINT32  MediaId;                      /* BlockIo MediaId */
  UINT64  LastBlock;                    /* 分区最后一块号（同分区稳定） */
  CHAR8   FilePath[ARMDECK_ESP_SEL_ASCII];
  /* b379: 0 = SD/内置，1 = USB。放在末尾，这样旧记录读出来是 0（SD）。 */
  UINT32  VolumeKind;
} ARMDECK_ESP_SEL_BLOB;

/* b379: misc 读出来的那份记录单独缓存 —— 卷匹配可能因为"那个卷此刻还没
 * 枚举出来"（比如 SD 还没 bring-up）而失败，但主菜单仍应显示 misc 里的路径。
 * misc 只读一次（mEspSelMiscRead 保护），卷匹配每次调用都重试。 */
STATIC ARMDECK_ESP_SEL_BLOB mEspSelBlob;
STATIC BOOLEAN              mEspSelBlobValid = FALSE;
STATIC BOOLEAN              mEspSelMiscRead  = FALSE;

STATIC
BOOLEAN
BootEspVolumeId (
  IN  EFI_HANDLE  Volume,
  OUT UINT32      *MediaId,
  OUT UINT64      *LastBlock
  )
{
  EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;

  if ((Volume == NULL) ||
      EFI_ERROR (gBS->HandleProtocol (Volume, &gEfiBlockIoProtocolGuid,
                                      (VOID **)&Bio)) ||
      (Bio == NULL) || (Bio->Media == NULL)) {
    return FALSE;
  }

  if (MediaId != NULL) {
    *MediaId = Bio->Media->MediaId;
  }
  if (LastBlock != NULL) {
    *LastBlock = Bio->Media->LastBlock;
  }
  return TRUE;
}

/* v280: 按给定路径（如 "\EFI\BOOT\BOOTAA64.EFI"）用自研 FAT 逐级查、读出文件。
 * 路径来自 misc（浏览器选定时写入）。 */
STATIC
EFI_STATUS
BootEspReadEfiFromSd (
  IN  CONST CHAR8  *AsciiPath,
  OUT VOID         **OutBuf,
  OUT UINTN        *OutSize
  )
{
  EFI_STATUS          Status;
  ARMDECK_FAT_VOLUME  Vol;
  ARMDECK_FAT_ENTRY   Ent;
  UINT32              Cluster;
  UINT32              BytesRead = 0;
  UINT32              FatLba;
  VOID                *Buf = NULL;
  CHAR8               Seg[64];
  CONST CHAR8         *P;

  *OutBuf = NULL;
  *OutSize = 0;

  if ((AsciiPath == NULL) || (*AsciiPath == '\0')) {
    return EFI_INVALID_PARAMETER;
  }

  /* 只要恢复了"上次选定的卷"，就用**该卷自己的分区 BlockIo**（分区内 LBA 从
   * 0 起）—— SD / 内置 / U 盘一律如此。b382：没有选定的卷时不再退回
   * mSdXblFatLba 去读 SD，直接失败（绝不擅自换卷/换盘）。 */
  if ((mEspSelValid) && (mEspSelVolume != NULL)) {
    EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;

    if (EFI_ERROR (gBS->HandleProtocol (mEspSelVolume,
                                        &gEfiBlockIoProtocolGuid,
                                        (VOID **)&Bio)) ||
        (Bio == NULL) || (Bio->Media == NULL)) {
      ArmdeckLog ("[ABL] esp: sel vol has no BlockIo\n");
      return EFI_NOT_READY;
    }
    ArmdeckSdSetBlockIo (Bio);
    FatLba = 0;
    ArmdeckLog ("[ABL] esp: vol fat lba 0, path \"%a\"\n", AsciiPath);
  } else {
    /* 没有"上次选定的卷"就什么都不读：**绝不退回 mSdXblFatLba 读 SD**（那是
     * 擅自换卷/换盘）。直接失败，交给调用方提示并回主菜单。 */
    ArmdeckSdSetBlockIo (NULL);
    ArmdeckLog ("[ABL] esp: no selected volume\n");
    return EFI_NOT_READY;
  }

  Status = ArmdeckFatMount (0, FatLba, &Vol);
  ArmdeckLog ("[ABL] fat: mount -> %r\n", Status);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Cluster = Vol.RootCluster;
  P = AsciiPath;
  while (*P != '\0') {
    UINTN N = 0;

    if (*P == '\\') {
      P++;
      continue;
    }
    while ((*P != '\0') && (*P != '\\') && (N + 1 < sizeof (Seg))) {
      Seg[N++] = *P++;
    }
    Seg[N] = '\0';
    if (N == 0) {
      continue;
    }

    if (*P == '\\') {
      /* 还有下一段 -> 目录 */
      Status = ArmdeckFatLookup (0, &Vol, Cluster, Seg, &Ent);
      ArmdeckLog ("[ABL] fat: dir %a -> %r\n", Seg, Status);
      if (EFI_ERROR (Status) || !Ent.IsDirectory) {
        return EFI_NOT_FOUND;
      }
      Cluster = Ent.FirstCluster;
      continue;
    }

    /* 最后一段 -> 文件 */
    Status = ArmdeckFatLookup (0, &Vol, Cluster, Seg, &Ent);
    ArmdeckLog ("[ABL] fat: file %a -> %r size=%u\n", Seg, Status, Ent.Size);
    if (EFI_ERROR (Status) || Ent.IsDirectory || (Ent.Size == 0)) {
      return EFI_NOT_FOUND;
    }

    Buf = AllocatePool (Ent.Size);
    if (Buf == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    Status = ArmdeckFatReadFile (0, &Vol, &Ent, Ent.Size, Buf, &BytesRead);
    if (EFI_ERROR (Status) || (BytesRead == 0)) {
      FreePool (Buf);
      return EFI_LOAD_ERROR;
    }
    ArmdeckLog ("[ABL] fat: read %a ok, %u bytes\n", Seg, BytesRead);
    *OutBuf  = Buf;
    *OutSize = BytesRead;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

/* v288: misc 分区读写（照 ROCKNIX 用 GetBlkIOHandles 按 label 找分区）。
 * 只在就绪的时机调用（选文件时 / BootESP 里），不要放在菜单之前。 */
/**
  Read/write one block inside the `misc` partition, counted from the end.

  BlockFromEnd == 0 is the last block, 1 the one before it, and so on. The
  end of the partition is used so the Android bootloader_message at the head
  of `misc` is never touched. The buffer must be at least Size bytes; a whole
  block is read/written.
**/
BOOLEAN
BootEspMiscBlockIo (
  IN     BOOLEAN  Write,
  IN     UINT32   BlockFromEnd,
  IN OUT VOID     *Buf,
  IN     UINTN    Size
  )
{
  EFI_STATUS            Status;
  PartiSelectFilter     Filter;
  HandleInfo            Info[2];
  UINT32                MaxHandles = ARRAY_SIZE (Info);
  EFI_BLOCK_IO_PROTOCOL *Bio;
  EFI_PHYSICAL_ADDRESS  Page = 0;
  UINT64                Block;

  Filter.RootDeviceType = NULL;
  Filter.PartitionType  = NULL;
  Filter.VolumeName     = NULL;
  Filter.PartitionLabel = (CHAR16 *)L"misc";

  Status = GetBlkIOHandles (BLK_IO_SEL_PARTITIONED_GPT |
                                BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                                BLK_IO_SEL_MATCH_PARTITION_LABEL,
                            &Filter, Info, &MaxHandles);
  if (EFI_ERROR (Status) || (MaxHandles == 0)) {
    ArmdeckLog ("[ABL] esp: misc handle -> %r\n", Status);
    return FALSE;
  }

  Bio = Info[0].BlkIo;
  if ((Bio == NULL) || (Bio->Media == NULL)) {
    ArmdeckLog ("[ABL] esp: misc bio/media null\n");
    return FALSE;
  }
  if ((Bio->Media->BlockSize == 0) || (Bio->Media->LastBlock == 0) ||
      (Size > Bio->Media->BlockSize)) {
    ArmdeckLog ("[ABL] esp: misc bad geom bs=%u last=%Lu size=%u\n",
                (UINT32)Bio->Media->BlockSize, (UINT64)Bio->Media->LastBlock,
                (UINT32)Size);
    return FALSE;
  }

  if (BlockFromEnd >= (UINT32)Bio->Media->LastBlock) {
    ArmdeckLog ("[ABL] esp: misc bad from-end=%u last=%Lu\n", BlockFromEnd,
                (UINT64)Bio->Media->LastBlock);
    return FALSE;
  }
  Block = (UINT64)(Bio->Media->LastBlock - 1 - BlockFromEnd);

  if (Write) {
    EFI_STATUS  Ws;

    if (Bio->Media->ReadOnly) {
      ArmdeckLog ("[ABL] esp: misc read-only\n");
      return FALSE;
    }
    /* v292: XBL 的 UFS WriteBlocks 不接受栈缓冲（一律 Invalid Parameter），
     * 用 AllocatePages 的页对齐缓冲。写在倒数第二块。 */
    Ws = gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, 1, &Page);
    if (EFI_ERROR (Ws)) {
      ArmdeckLog ("[ABL] esp: misc alloc -> %r\n", Ws);
      return FALSE;
    }
    ZeroMem ((VOID *)(UINTN)Page, 4096);
    CopyMem ((VOID *)(UINTN)Page, Buf, Size);
    /* v293: WriteBlockToPartition 的 Offset 是**块号**（见其内部 Offset +=
     * WriteSize / BlockSize），不是字节偏移。传字节偏移一直是 Invalid Parameter。 */
    Ws = WriteBlockToPartition (
        Bio, Info[0].Handle, Block,
        (UINT64)Bio->Media->BlockSize, (VOID *)(UINTN)Page);
    ArmdeckLog ("[ABL] esp: misc write -> %r (bs=%u last=%Lu)\n", Ws,
                (UINT32)Bio->Media->BlockSize,
                (UINT64)Bio->Media->LastBlock);
    gBS->FreePages (Page, 1);
    return !EFI_ERROR (Ws);
  }

  {
    EFI_STATUS  Rs;

    Rs = gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, 1, &Page);
    if (EFI_ERROR (Rs)) {
      return FALSE;
    }
    ZeroMem ((VOID *)(UINTN)Page, 4096);
    Rs = Bio->ReadBlocks (Bio, Bio->Media->MediaId, (EFI_LBA)Block,
                          Bio->Media->BlockSize, (VOID *)(UINTN)Page);
    if (!EFI_ERROR (Rs)) {
      CopyMem (Buf, (VOID *)(UINTN)Page, Size);
    }
    gBS->FreePages (Page, 1);
    return !EFI_ERROR (Rs);
  }
}

STATIC
VOID
BootEspSaveSelection (
  IN EFI_HANDLE       Volume,
  IN CONST CHAR16     *Path
  )
{
  ARMDECK_ESP_SEL_BLOB  Blob;
  EFI_STATUS            Status;
  UINT32                MediaId = 0;
  UINT64                LastBlock = 0;

  ArmdeckLog ("[ABL] esp: save enter vol=0x%Lx path=%s grt=%u\n",
              (UINT64)(UINTN)Volume, (Path != NULL) ? "<p>" : "<null>",
              (UINT32)(gRT != NULL));
  if ((gRT == NULL) || (Volume == NULL) || (Path == NULL) || (*Path == L'\0')) {
    ArmdeckLog ("[ABL] esp: save bail (bad args)\n");
    return;
  }

  if (!BootEspVolumeId (Volume, &MediaId, &LastBlock)) {
    ArmdeckLog ("[ABL] esp: save bail (no BlockIo on vol)\n");
    return;
  }

  ZeroMem (&Blob, sizeof (Blob));
  Blob.Signature = 0x4C455345U; /* 'ESEL' */
  Blob.MediaId   = MediaId;
  Blob.LastBlock = LastBlock;
  /* b379: 记下卷类型（0=SD/内置，1=USB），主菜单显示路径时要用。 */
  Blob.VolumeKind = (ArmdeckSdDeviceKind (Volume) == ARMDECK_BLK_USB) ? 1 : 0;
  if (EFI_ERROR (UnicodeStrToAsciiStrS (Path, Blob.FilePath,
                                        ARRAY_SIZE (Blob.FilePath)))) {
    ArmdeckLog ("[ABL] esp: save bail (path to ascii failed)\n");
    return;
  }

  /* b379: 内存里同步留一份 —— 不重启时主菜单立即可用，也省掉再读 misc。 */
  CopyMem (&mEspSelBlob, &Blob, sizeof (mEspSelBlob));
  mEspSelBlobValid = TRUE;
  mEspSelMiscRead  = TRUE;

  Status = gRT->SetVariable (ARMDECK_ESP_SEL_VAR, &gQcomTokenSpaceGuid,
                          EFI_VARIABLE_NON_VOLATILE |
                              EFI_VARIABLE_BOOTSERVICE_ACCESS |
                            EFI_VARIABLE_RUNTIME_ACCESS,
                        sizeof (Blob), &Blob);
  ArmdeckLog ("[ABL] esp: save set media=%u last=%Lu -> %r\n", MediaId,
              LastBlock, Status);

  /* v288: 先试 misc（内置存储），再写 SD 文件做后备。 */
  {
    UINT8  Block[4096];

    ZeroMem (Block, sizeof (Block));
    CopyMem (Block, &Blob, sizeof (Blob));
    ArmdeckLog ("[ABL] esp: save misc -> %u\n",
                (UINT32)BootEspMiscBlockIo (TRUE, 0, Block, sizeof (Blob)));
  }

}

/* v276: 从 misc 分区读回上次选定，并把卷标识匹配到当前开机的句柄。
 * 暂时只做 misc（验证不卡），NV/SD 都不碰。 */
VOID
BootEspRestoreSelection (VOID)
{
  EFI_HANDLE            *Handles = NULL;
  UINTN                 Count = 0;
  UINTN                 i;

  /* b379: misc 只读一次（读它会碰块设备栈，不能反复做 —— 见 v288/b371）。
   * 读到的记录缓存在 mEspSelBlob，供显示和"可重试的"卷匹配用。
   * b381: **读失败不能锁死** —— 第一次调可能早于 UFS/misc 分区枚举完成，
   * 这时 BootEspMiscBlockIo 会失败；要留给后面的调用重试，否则永远 NOT FOUND。 */
  if (!mEspSelMiscRead) {
    UINT8    Block[4096];
    BOOLEAN  ReadOk;

    ZeroMem (Block, sizeof (Block));
    ZeroMem (&mEspSelBlob, sizeof (mEspSelBlob));
    ReadOk = BootEspMiscBlockIo (FALSE, 0, Block, sizeof (mEspSelBlob));
    if (!ReadOk) {
      mEspSelBlobValid = FALSE;
      ArmdeckLog ("[ABL] esp: restore misc not ready, will retry\n");
      return;
    }

    mEspSelMiscRead = TRUE;
    if (((ARMDECK_ESP_SEL_BLOB *)Block)->Signature == 0x4C455345U) {
      CopyMem (&mEspSelBlob, Block, sizeof (mEspSelBlob));
      mEspSelBlobValid = TRUE;
      ArmdeckLog ("[ABL] esp: restore misc media=%u last=%Lu kind=%u path=%a\n",
                  mEspSelBlob.MediaId, mEspSelBlob.LastBlock,
                  mEspSelBlob.VolumeKind, mEspSelBlob.FilePath);
    } else {
      /* b378: misc 里没有记录 —— 直接记"没有选定"，调用方走默认路径。 */
      mEspSelBlobValid = FALSE;
      ArmdeckLog ("[ABL] esp: restore misc miss, no selection\n");
    }
  }

  /* b379: 每次都重试卷匹配 —— 那个卷可能这次开机晚点才枚举出来
   * （SD 要等 bring-up、U 盘要插上/切换 host）。匹配失败不再锁死，下次再试。 */
  mEspSelValid   = FALSE;
  mEspSelVolume  = NULL;
  mEspSelPath[0] = L'\0';

  if (!mEspSelBlobValid) {
    return;
  }

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                                          &gEfiSimpleFileSystemProtocolGuid,
                                          NULL, &Count, &Handles)) ||
      (Handles == NULL)) {
    ArmdeckLog ("[ABL] esp: restore no sfs handles\n");
    return;
  }

  for (i = 0; i < Count; i++) {
    UINT32  MediaId = 0;
    UINT64  LastBlock = 0;

    if (!BootEspVolumeId (Handles[i], &MediaId, &LastBlock)) {
      continue;
    }
    if ((MediaId == mEspSelBlob.MediaId) &&
        (LastBlock == mEspSelBlob.LastBlock)) {
      if (EFI_ERROR (AsciiStrToUnicodeStrS (mEspSelBlob.FilePath, mEspSelPath,
                                            ARRAY_SIZE (mEspSelPath)))) {
        continue;
      }
      mEspSelVolume = Handles[i];
      mEspSelValid  = TRUE;
      ArmdeckLog ("[ABL] esp: restore matched vol %u\n", (UINT32)i);
      break;
    }
  }
  if (!mEspSelValid) {
    ArmdeckLog ("[ABL] esp: restore no volume matched yet (will retry)\n");
  }

  FreePool (Handles);
}

VOID
BootEspSetSelection (IN EFI_HANDLE Volume, IN CONST CHAR16 *Path)
{
  mEspSelValid  = FALSE;
  mEspSelPath[0] = L'\0';

  if ((Volume == NULL) || (Path == NULL) || (*Path == L'\0')) {
    mEspSelVolume = NULL;
    return;
  }

  if (StrLen (Path) >= ARRAY_SIZE (mEspSelPath)) {
    mEspSelVolume = NULL;
    return;
  }

  mEspSelVolume   = Volume;
  StrCpyS (mEspSelPath, ARRAY_SIZE (mEspSelPath), Path);
  mEspSelValid    = TRUE;

  BootEspSaveSelection (Volume, Path);
}

VOID
BootEspClearSelection (VOID)
{
  BootEspSetSelection (NULL, NULL);
}

/* 彻底清除"上次选定的 EFI"：内存缓存 + misc 记录 + NV 变量。用于设置页的
 * 「还原 ABL 为默认状态」。之后 BootEspGetSelection() 返回 FALSE、
 * BootEspGetSelectionText() 显示 "NOT FOUND"，下次启动按默认路径
 * \EFI\BOOT\BOOTAA64.EFI 搜索。 */
VOID
BootEspResetSelection (VOID)
{
  UINT8 Zero[16];

  mEspSelValid     = FALSE;
  mEspSelVolume    = NULL;
  mEspSelPath[0]   = L'\0';
  mEspSelBlobValid = FALSE;
  /* 置 TRUE：misc 已被清零，不要让 BootEspRestoreSelection 再回头读一遍。 */
  mEspSelMiscRead  = TRUE;
  ZeroMem (&mEspSelBlob, sizeof (mEspSelBlob));

  /* 整块写 0（Size 只要 <= 块大小；辅助函数先把页缓冲清零再拷贝）。 */
  ZeroMem (Zero, sizeof (Zero));
  (VOID)BootEspMiscBlockIo (TRUE, 0, Zero, sizeof (Zero));

  if (gRT != NULL) {
    (VOID)gRT->SetVariable (ARMDECK_ESP_SEL_VAR, &gQcomTokenSpaceGuid, 0, 0,
                            NULL);
  }
}

/* b371: 把"上次在浏览器里选定的 EFI"概括成短标签给主菜单用，例如
 * "SD:EFI\BOOT" / "USB:EFI\BOOT"（卷类型 + 目录，不含文件名）。没有选定
 * 或卷不可用时退回 "SD:EFI\BOOT"（默认路径）。 */
VOID
BootEspGetSelectionText (OUT CHAR8 *Out, IN UINTN Size)
{
  CONST CHAR8  *Kind = "SD";

  if ((Out == NULL) || (Size == 0)) {
    return;
  }
  Out[0] = '\0';

  /* b379: 直接显示 misc 里存着的路径 —— 不再依赖"卷此刻能否匹配到"，因为那个
   * 卷可能还没枚举出来（SD 未 bring-up 等）。mEspSelBlob 在菜单之前就读好了
   * （LinuxLoader.c 里调 BootEspRestoreSelection），这里只读内存，
   * **绝不碰 misc/UFS**，所以菜单绘制时调用是安全的。 */
  if ((!mEspSelBlobValid) || (mEspSelBlob.FilePath[0] == '\0')) {
    AsciiSPrint (Out, Size, "NOT FOUND");
    return;
  }

  if (mEspSelBlob.VolumeKind == 1) {
    Kind = "USB";
  }

  AsciiSPrint (Out, Size, "%a:%a", Kind, mEspSelBlob.FilePath);
}

/* v267: StartImage 之前再写一次。XBL 的变量写虽返回 Success，但落盘有延迟；
 * 菜单阶段写入后还要读文件/LoadImage，重启那次写可能没落盘。这里在交出去
 * 之前重写一次并稍作等待，尽量靠近落盘点。 */
VOID
BootEspCommitSelection (VOID)
{
  if (!mEspSelValid || (mEspSelVolume == NULL)) {
    return;
  }
  BootEspSaveSelection (mEspSelVolume, mEspSelPath);
  if (gBS != NULL) {
    gBS->Stall (200 * 1000);  /* 200 ms */
  }
}

BOOLEAN
BootEspGetSelection (OUT EFI_HANDLE *Volume,
                     OUT CHAR16 *Path,
                     IN  UINTN PathSize)
{
  /* v272: 这里不再自动恢复 —— 恢复要 ArmdeckSdBringUp()，在菜单按键回调里
   * 反复做会把菜单卡死。改由进入菜单时显式调一次 BootEspRestoreSelection()。 */

  if (Volume != NULL) {
    *Volume = mEspSelValid ? mEspSelVolume : NULL;
  }
  if ((Path != NULL) && (PathSize > 0)) {
    Path[0] = L'\0';
    if (mEspSelValid) {
      (VOID)StrCpyS (Path, PathSize, mEspSelPath);
    }
  }

  return mEspSelValid;
}

STATIC EFI_DISPLAY_POWER_PROTOCOL *mDisplayPowerProtocol = NULL;
/* v308: handle of the ExitBootServices display-off notify, so it can be
 * cancelled when the EFI app exits and ABL goes on to boot Android. */
STATIC EFI_EVENT                   mDisplayOffEvent = NULL;

// Initialize the Display Power Protocol if available
STATIC
VOID
InitializeDisplayPowerProtocol (VOID)
{
  EFI_STATUS Status;

  mDisplayPowerProtocol = NULL;
  Status = gBS->LocateProtocol (&gEfiDisplayPowerStateProtocolGuid, NULL,
                                (VOID **)&mDisplayPowerProtocol);
  if (EFI_ERROR (Status) || mDisplayPowerProtocol == NULL) {
    DEBUG ((DEBUG_INFO,
            "InitializeDisplayPowerProtocol: no display power protocol: %r\n",
            Status));
    mDisplayPowerProtocol = NULL;
    return;
  }

  // query current state and try a test set to ensure it's usable
  EFI_DISPLAY_POWER_STATE CurState = EfiDisplayPowerStateUnknown;
  Status = mDisplayPowerProtocol->GetDisplayPowerState (mDisplayPowerProtocol,
                                                        &CurState);
  if (!EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "InitializeDisplayPowerProtocol: current state=%d\n",
            CurState));
    // Try to set On briefly to validate Set function (ignore errors)
    (void)mDisplayPowerProtocol->SetDisplayPowerState (mDisplayPowerProtocol,
                                                       EfiDisplayPowerStateOn);
  }
}

// ExitBootServices notify callback
//
// b383: 不再在这里关显示电源。
// 从 ESP 启动 Linux 时，Linux 内核是在 ExitBootServices **之后**才接管并初始化
// 显示的；ABL 若在这里把显示电源关掉，内核就会在错误的电源状态下初始化屏幕，
// 表现为泛白 / 色彩异常 / 残影。Android 那条路本来就已 CancelDisplayOffCallback()
// （v308：否则触摸共享的电源被关会导致触屏 I2C 无应答），所以这个回调没有任何
// 正面作用 —— 直接不做事，把显示电源留给 OS 自己接管。
STATIC
VOID EFIAPI
DisableDisplayOnExitBootServices (IN EFI_EVENT Event, IN VOID *Context)
{
  (VOID)Event;
  (VOID)Context;
}

// Register callback for ExitBootServices to disable display
STATIC
VOID
RegisterExitBootServicesDisplayCallback (VOID)
{
  EFI_STATUS Status;

  Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_CALLBACK,
                             DisableDisplayOnExitBootServices, NULL,
                             &mDisplayOffEvent);
  if (EFI_ERROR (Status) || (mDisplayOffEvent == NULL)) {
    DEBUG ((DEBUG_INFO,
            "RegisterExitBootServicesDisplayCallback: CreateEvent failed: %r\n",
            Status));
    mDisplayOffEvent = NULL;
    return;
  }

  // keep event open so it fires at ExitBootServices
  DEBUG ((DEBUG_INFO, "RegisterExitBootServicesDisplayCallback: registered\n"));
}

/*
 * v308: 取消"ExitBootServices 时关显示"的回调。
 *
 * GRUB 主动退出、ABL 要继续引导 Android 之前必须调用它：那个回调会把显示电源
 * 关掉，而这块屏的触摸 IC 与面板共享电源 —— 关掉之后 Android 内核 probe 触摸时
 * I2C 完全无应答（实测 synaptics_dsx probe error -5 + `i2c_geni a90000.i2c:
 * I2C xfer timeout`），表现为触屏失效。
 *
 * ESP -> Linux 那条路不会走到这里，回调照旧生效（内核接管前正常关屏）。
 */
STATIC
VOID
CancelDisplayOffCallback (VOID)
{
  if (mDisplayOffEvent != NULL) {
    gBS->CloseEvent (mDisplayOffEvent);
    mDisplayOffEvent = NULL;
    ArmdeckLog ("[ABL] esp: display-off-on-exit callback cancelled\n");
  }
}

// Connect all handles/controllers so file systems become available
STATIC
VOID
ConnectAllControllers (VOID)
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles = NULL;
  UINTN HandleCount = 0;

  Status =
      gBS->LocateHandleBuffer (AllHandles, NULL, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO,
            "ConnectAllControllers: no handles found or LocateHandleBuffer "
            "failed: %r\n",
            Status));
    return;
  }

  for (UINTN i = 0; i < HandleCount; i++) {
    (void)gBS->ConnectController (Handles[i], NULL, NULL, TRUE);
  }

  gBS->FreePool (Handles);
}

// Create and signal a simple event-ex (notify-signal) for the given GUID
STATIC
VOID EFIAPI
SignalGuidEventCallback (IN EFI_EVENT Event, IN VOID *Context)
{
  DEBUG ((EFI_D_INFO, "SignalGuidEventCallback: signaled event\n"));
  ArmdeckLog ("[ABL] evt: notified\n");
  return;
}

STATIC
VOID
SignalGuidEvent (CONST EFI_GUID *EventGuid)
{
  EFI_STATUS Status;
  EFI_EVENT Event = NULL;
  EFI_TPL    SavedTpl;

  Status =
      gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                          SignalGuidEventCallback, NULL, EventGuid, &Event);
  if (EFI_ERROR (Status) || Event == NULL) {
    DEBUG ((DEBUG_INFO, "SignalGuidEvent: CreateEventEx failed for %g: %r\n",
            EventGuid, Status));
    return;
  }

  gBS->SignalEvent (Event);

  /* The fan-out callbacks are queued on the event list and only run once the
   * TPL drops below their notify level; closing the event straight away would
   * take that queued entry back off again, so drain the queue first.
   *
   * 排空后回到**进入时**的 TPL：无条件 RestoreTPL(TPL_APPLICATION) 在非应用
   * 上下文会让核心 TPL 记账失衡（见 docs/b138黑屏根因分析.md）。 */
  SavedTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  gBS->RestoreTPL (TPL_APPLICATION);
  (VOID)gBS->RaiseTPL (SavedTpl);

  gBS->CloseEvent (Event);
}

/* v279: 照浏览器那条路：自研 FAT 读出 \EFI\BOOT\BOOTAA64.EFI（固定路径），
 * 再 LoadImage（先 NULL 让固件读，失败再喂 buffer），最后 StartImage。 */
STATIC
EFI_STATUS
EFIAPI
LoadBootA64AndStart (VOID)
{
  EFI_STATUS                Status;
  VOID                      *Buffer = NULL;
  UINTN                     Size = 0;

  /* b382: 只按当前（SD/内置）选定的卷读文件；读不到就直接返回错误，**绝不切
   * USB host 重试**（失败交给上层提示并回主菜单）。 */
  {
    CHAR16  WPath[ARMDECK_ESP_SEL_PATH_MAX];
    CHAR8   APath[ARMDECK_ESP_SEL_ASCII];

    /* v280: 持久化恢复（读 misc），拿到上次选定的路径。没有就用默认路径。 */
    BootEspRestoreSelection ();

    if (mEspSelValid && (mEspSelPath[0] != L'\0')) {
      UnicodeStrToAsciiStrS (mEspSelPath, APath, sizeof (APath));
      ArmdeckLog ("[ABL] esp: use stored path %a\n", APath);
    } else {
      /* 不猜默认路径：没在「浏览 ESP」里选过就什么都不启动，交给 BootESP()
       * 入口提示用户去选。 */
      ArmdeckLog ("[ABL] esp: no stored path, nothing to boot\n");
      return EFI_NOT_FOUND;
    }

    Status = BootEspReadEfiFromSd (APath, &Buffer, &Size);
    if (EFI_ERROR (Status)) {
      ArmdeckLog ("[ABL] fat: read failed %r\n", Status);
      return Status;
    }

    /* 「启动 ESP」按选定文件类型自动分流：内核镜像 → bootcfw；否则 EFI 链式加载。
     * 与「浏览 ESP」选文件后的处理一致。 */
    if (ArmdeckEspNameIsKernel (APath)) {
      ArmdeckLog ("[ABL] esp: stored '%a' is kernel -> bootcfw\n", APath);
      /* 直引导必须先按机型装 DTB（ArmdeckBootKernelBuffer 不再自己装）；装不上
       * 返回错误，交给上层提示并回主菜单，不进 fastboot。 */
      if (EFI_ERROR (ArmdeckInstallMatchingFdt (mEspSelVolume))) {
        ArmdeckLog ("[ABL] esp: no matching DTB for stored kernel\n");
        FreePool (Buffer);
        return EFI_NOT_FOUND;
      }
      return ArmdeckBootKernelBuffer (Buffer, Size, mEspSelVolume);
    }

    (VOID)AsciiStrToUnicodeStrS (APath, WPath, ARRAY_SIZE (WPath));

    /* .EFI：与「浏览 ESP」共用同一套链式加载（peload / 装 FDT / 收尾都在里面）。 */
    return ArmdeckEspBootFile (mEspSelVolume, WPath, APath, Buffer, Size);
  }
}

/**
  Entry point called from ABL to boot ESP image.
*/

EFI_STATUS
EFIAPI
BootESP (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;
  /* v233: 菜单是自绘图形界面，会盖住 ConOut 的文字。切回文本控制台并清屏，
   * 让 [ABL] 引导日志逐行滚动可见。 */
  ExitMenuKeysDetection();
  // Backup Current TPL
  EFI_TPL CurrentTPL = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  // Reduce TPL to Application for further operations
  gBS->RestoreTPL (TPL_APPLICATION);

  // Only Register & Signal once
  STATIC BOOLEAN FirstCall = TRUE;
  if (FirstCall) {
    FirstCall = FALSE;
    // Initialize display protocol and register ExitBootServices callback
    InitializeDisplayPowerProtocol ();
    RegisterExitBootServicesDisplayCallback ();

    SignalGuidEvent (&gEfiEventReadyToBootGuid);
    /* v307: 不再触发 gEfiEndOfDxeEventGroupGuid。
     *
     * EndOfDxe 是"DXE 阶段结束、可以锁定"的信号，XBL 的一批 DXE driver
     * （触摸 / 显示 / 电源）收到后会做 shutdown/lock。正常 Android 引导路径
     * 从来不触发它，而"从 GRUB 返回后继续引导 Android"这条路上它已经被触发过，
     * 结果 Android 内核查触摸时 I2C 完全无应答 —— 实测 synaptics_dsx probe
     * 失败 (error -5) + `i2c_geni a90000.i2c: I2C xfer timeout`，触屏失效。
     *
     * ReadyToBoot 保留：XBL 的 SD/存储驱动挂在它上面（见 ArmdeckSd.c），
     * 去掉会影响读卡。 */
    /* SignalGuidEvent (&gEfiEndOfDxeEventGroupGuid); */
  }

  /* 恢复在 LoadBootA64AndStart() 里做（那时 UFS 才就绪）。 */
  /* v287: 自己拉一次 SD（快速模式，5 轮，避免全设备扫描卡很久），拿到
   * mSdXblFatLba 后读文件才有得用。 */

  mSdBringUpTries = 5;
  (VOID)ArmdeckSdBringUp ();
  mSdBringUpTries = 30;

  /* 先看有没有"上次在浏览器里选定的 EFI"。没选过就不猜默认路径：画提示、
   * 等按键，然后返回 EFI_ABORTED，由 LinuxLoader 重新进菜单让用户先去选。 */
  BootEspRestoreSelection ();

  if (!mEspSelValid || (mEspSelPath[0] == L'\0')) {
    EFI_INPUT_KEY  NoKey;
    UINT32         NoWait;
    ArmdeckLog ("[ABL] esp: no selection, back to menu\n");
    DrawMenuInit ();
    ArmdeckUiMessageShow (
        ArmdeckMenuLangIsEnglish () ? "Boot ESP" : "启动 ESP", 0,
        ArmdeckMenuLangIsEnglish ()
            ? "No EFI selected yet. Pick a .EFI file in Browse ESP first; "
              "press any key to go back."
            : "尚未选择要启动的 EFI。请先在「浏览 ESP」里选中一个 .EFI 文件。"
              "按任意键返回菜单",
        ArmdeckMenuLangIsEnglish () ? "Any key: back" : "任意键 返回");

    if ((gST != NULL) && (gST->ConIn != NULL)) {
      /* 不要在这里 gST->ConIn->Reset()：ConIn 是旧的 EFI_SIMPLE_TEXT_INPUT
       * 协议，而菜单的按键读取（KeyPad.c:GetKeyPress）走的是同一个
       * ConsoleInHandle 上的 EFI_SIMPLE_TEXT_INPUT_EX。在部分实现里用旧协议
       * Reset 会清掉/停掉底层键盘的共享状态，使回到主菜单后
       * ReadKeyStrokeEx 一直读不到键（菜单显示正常但按键全无反应）。这里只用
       * 轮询等待"任意键"，不动输入设备的复位状态。 */
      for (NoWait = 0; NoWait < 600; NoWait++) {   /* 最多 30 s */
        if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &NoKey))) {
          break;
        }
        gBS->Stall (50 * 1000);
      }
    }
    gBS->RestoreTPL (CurrentTPL);
    return EFI_ABORTED;
  }

  // Load and start BOOTAA64.EFI. The SimpleFileSystem search runs first; when
  // it comes up empty (the firmware never binds a file system to the SD slot)
  // fall back to reading the loader off the card through the SD driver's own
  // BlockIo handle.
  Status = LoadBootA64AndStart ();

  // Restore original TPL
  gBS->RaiseTPL (CurrentTPL);

  if (EFI_ERROR (Status)) {
    EFI_INPUT_KEY  Key;
    UINT32         Wait;


    /* 失败不回落系统、也不停在 fastboot —— 先画提示，然后重启；用户按住音量下
     * 即可进主菜单。绝不卡死。（worktree 暂无"下次开机强制进菜单"机制。） */
    ArmdeckLog ("[ABL] esp: boot failed %r\n", Status);

    DrawMenuInit ();
    ArmdeckUiMessageShow (
        ArmdeckMenuLangIsEnglish () ? "Boot ESP" : "启动 ESP",
        ArmdeckUiAccent (BGR_RED),
        ArmdeckMenuLangIsEnglish ()
            ? "No bootable ESP image found. Rebooting (hold Vol-Dn for the menu)."
            : "未找到可启动的 ESP 镜像。即将重启（按住音量下可进主菜单）",
        ArmdeckMenuLangIsEnglish () ? "Rebooting..." : "即将重启...");

    if ((gST != NULL) && (gST->ConIn != NULL)) {
      gST->ConIn->Reset (gST->ConIn, FALSE);
      for (Wait = 0; Wait < 60; Wait++) {   /* 最多 3 s，给用户看清提示 */
        if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
          break;
        }
        gBS->Stall (50 * 1000);
      }
    }

    RebootDevice (NORMAL_MODE);
  }

  /* v308: EFI 应用主动退出（GRUB 的 `exit`）。LinuxLoader 会继续引导 Android，
   * 先把 ExitBootServices 时关显示的回调取消 —— 否则那块回调会在 Android 引导
   * 的 ExitBootServices 上关掉显示/触摸共享的电源，导致触屏 I2C 无应答。 */
  CancelDisplayOffCallback ();

  return Status;
}
