/** @file
  BootCFW: LoadEFI + BootImg (FUN_000477ac / 49c88 / 49e58 / 45824 /
  45d80).

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Guid/Fdt.h>
#include <Guid/FileInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BootImage.h>
#include <Library/BootLinux.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UpdateDeviceTree.h>
#include <Library/ArmdeckLog.h>
#include <Library/VerifiedBoot.h>
#include <Library/ShutdownServices.h>
#include <Protocol/BlockIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <libfdt.h>

/* 从 ArmdeckCfwPkg 挪过来：为真时 BootLinux.c 的 DTBImgCheckAndAppendDT 从
 * gFdtTableGuid 取 DTB（ArmdeckInstallFdtBlob/ArmdeckBootKernelBuffer 会置它）。 */
BOOLEAN gArmdeckUseTableDtb = FALSE;

STATIC CONST CHAR16 *mEfiPaths[] = {
    L"\\EFI\\BOOT\\BOOTAA64.EFI",
    L"\\EFI\\BOOT\\BOOTARM.EFI",
};

STATIC CONST CHAR16 *mImgPaths[] = {
    L"\\KERNEL",
    L"\\boot\\Image",
    L"\\kernel.img",
    L"\\boot.img",
};

STATIC BOOLEAN
ArmdeckRangesOverlap (
  IN UINT64 A0,
  IN UINT64 A1,
  IN UINT64 B0,
  IN UINT64 B1
  )
{
  return (A0 < B1) && (B0 < A1);
}

STATIC BOOLEAN
ArmdeckDisplayReservedExempt (
  IN UINT64 Start,
  IN UINT64 End
  )
{
  EFI_STATUS                     Status;
  UINTN                          Size;
  struct DisplaySplashBufferInfo Splash;
  UINT64                         SplashStart;
  UINT64                         SplashEnd;

  Size = sizeof (Splash);
  Status = gRT->GetVariable (L"DisplaySplashBufferInfo", &gQcomTokenSpaceGuid,
                             NULL, &Size, &Splash);
  if (EFI_ERROR (Status) || (Splash.uFrameSize == 0)) {
    return FALSE;
  }

  SplashStart = Splash.uFrameAddr;
  SplashEnd = SplashStart + Splash.uFrameSize;
  if (ArmdeckRangesOverlap (Start, End, SplashStart, SplashEnd)) {
    DEBUG ((EFI_D_ERROR,
            "LoadEFI: display reserved @0x%lx 0x%lx exempt from promote\n",
            SplashStart, (UINT64)Splash.uFrameSize));
    return TRUE;
  }

  return FALSE;
}

VOID
ArmdeckPromoteRamRange (
  IN UINT64 Phys,
  IN UINT64 Size
  )
{
  EFI_STATUS                           Status;
  UINTN                                MapSize;
  UINTN                                MapKey;
  UINTN                                DescSize;
  UINT32                               DescVer;
  EFI_MEMORY_DESCRIPTOR               *Map;
  EFI_MEMORY_DESCRIPTOR               *Desc;
  UINTN                                Index;
  UINTN                                Count;
  UINT64                               DtbEnd;
  UINT64                               RStart;
  UINT64                               REnd;
  UINT64                               OvStart;
  UINT64                               OvEnd;
  UINT64                               OvSize;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR      Gcd;

  if ((Size == 0) || (gDS == NULL)) {
    return;
  }

  DtbEnd = Phys + Size;
  MapSize = 0;
  Map = NULL;
  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return;
  }

  MapSize += 2 * DescSize;
  Map = AllocateZeroPool (MapSize);
  if (Map == NULL) {
    return;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return;
  }

  Count = MapSize / DescSize;
  for (Index = 0; Index < Count; Index++) {
    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescSize);
    if (Desc->Type > EfiLoaderCode) {
      continue;
    }

    RStart = Desc->PhysicalStart;
    REnd = RStart + EFI_PAGES_TO_SIZE (Desc->NumberOfPages);
    OvStart = (RStart > Phys) ? RStart : Phys;
    OvEnd = (REnd < DtbEnd) ? REnd : DtbEnd;
    if (OvStart >= OvEnd) {
      continue;
    }

    if (ArmdeckDisplayReservedExempt (OvStart, OvEnd)) {
      continue;
    }

    OvStart = OvStart & ~0xFFFULL;
    OvEnd = (OvEnd + 0xFFF) & ~0xFFFULL;
    if (OvEnd <= OvStart) {
      continue;
    }

    OvSize = OvEnd - OvStart;
    Status = gDS->GetMemorySpaceDescriptor (OvStart, &Gcd);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = gDS->RemoveMemorySpace (OvStart, OvSize);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = gDS->AddMemorySpace (EfiGcdMemoryTypeSystemMemory, OvStart, OvSize,
                                  EFI_MEMORY_WB);
    DEBUG ((EFI_D_ERROR, "LoadEFI: DTB promote (%a) @0x%lx 0x%lx: %r\n",
            "dtb", OvStart, OvSize, Status));
  }

  FreePool (Map);
}

STATIC CONST UINT8 mArmdeckFdtMagic[4] = { 0xD0, 0x0D, 0xFE, 0xED };

#define ARMDECK_KERNEL_WINDOW  0x2000000U
#define ARMDECK_FDT_USB_PAD    0x400U

STATIC EFI_STATUS
ArmdeckInstallFdtBlob (
  IN CONST VOID  *Fdt,
  IN UINTN        FdtSize,
  IN CONST CHAR8 *Model
  )
{
  EFI_STATUS           Status;
  UINTN                Pages;
  UINTN                BufBytes;
  EFI_PHYSICAL_ADDRESS FdtPages;
  VOID                *FdtCopy;
  INT32                FdtRet;
  UINTN                Used;

  if ((Fdt == NULL) || (FdtSize < 0x28)) {
    return EFI_INVALID_PARAMETER;
  }

  BufBytes = FdtSize + ARMDECK_FDT_USB_PAD;
  Pages = EFI_SIZE_TO_PAGES (BufBytes);
  FdtPages = 0;
  Status = gBS->AllocatePages (AllocateAnyPages, EfiACPIReclaimMemory, Pages,
                               &FdtPages);
  if (EFI_ERROR (Status) || (FdtPages == 0)) {
    DEBUG ((EFI_D_ERROR, "LoadEFI: FDT copy failed for '%a'\n",
            (Model != NULL) ? Model : ""));
    return EFI_OUT_OF_RESOURCES;
  }

  FdtCopy = (VOID *)(UINTN)FdtPages;
  FdtRet = fdt_open_into (Fdt, FdtCopy, (INT32)(Pages * EFI_PAGE_SIZE));
  if (FdtRet != 0) {
    CopyMem (FdtCopy, Fdt, FdtSize);
  }

  ArmdeckUsbPatchLoadedFdt (FdtCopy);
  Used = (UINTN)fdt_totalsize (FdtCopy);
  if ((Used == 0) || (Used > Pages * EFI_PAGE_SIZE)) {
    Used = FdtSize;
  }

  WriteBackDataCacheRange (FdtCopy, Used);
  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, FdtCopy);
  DEBUG ((EFI_D_ERROR, "LoadEFI: FDT config table for '%a' (%u bytes): %r\n",
          (Model != NULL) ? Model : "", (UINT32)Used, Status));
  if (EFI_ERROR (Status)) {
    gBS->FreePages (FdtPages, Pages);
    return Status;
  }

  ArmdeckPromoteRamRange ((UINT64)(UINTN)FdtCopy, Used);

  return EFI_SUCCESS;
}

STATIC VOID *
ArmdeckScanFdt (
  IN CONST UINT8 *Buf,
  IN UINTN        Size,
  IN CONST CHAR8 *Model,
  OUT UINTN      *FdtSize
  )
{
  UINTN        Off;
  CONST CHAR8 *FdtModel;
  INT32        ModelLen;
  UINT32       Total;

  if (FdtSize != NULL) {
    *FdtSize = 0;
  }

  if ((Buf == NULL) || (Size < 0x28)) {
    return NULL;
  }

  for (Off = 0; Off + 0x28 <= Size; Off++) {
    if (CompareMem (Buf + Off, mArmdeckFdtMagic, sizeof (mArmdeckFdtMagic)) !=
        0) {
      continue;
    }

    if (fdt_check_header (Buf + Off) != 0) {
      continue;
    }

    Total = fdt_totalsize (Buf + Off);
    if ((Total < 0x28) || ((UINT64)Off + Total > Size)) {
      continue;
    }

    if ((Model != NULL) && (Model[0] != '\0')) {
      FdtModel = fdt_getprop (Buf + Off, 0, "model", &ModelLen);
      if ((FdtModel == NULL) || (ModelLen <= 0) ||
          (AsciiStrnCmp (FdtModel, Model, AsciiStrLen (Model)) != 0)) {
        continue;
      }
    }

    if (FdtSize != NULL) {
      *FdtSize = Total;
    }

    return (VOID *)(Buf + Off);
  }

  return NULL;
}

STATIC CONST UINT8 *
ArmdeckAndroidKernelRange (
  IN CONST UINT8 *Buf,
  IN UINTN        Size,
  OUT UINTN      *RangeSize
  )
{
  CONST boot_img_hdr *Hdr;
  UINT32              Page;
  UINT32              Kernel;
  UINTN               Start;
  UINTN               Win;

  *RangeSize = Size;
  if ((Buf == NULL) || (Size < sizeof (boot_img_hdr)) ||
      (CompareMem (Buf, BOOT_MAGIC, BOOT_MAGIC_SIZE) != 0)) {
    return Buf;
  }

  Hdr = (CONST boot_img_hdr *)Buf;
  Page = Hdr->page_size;
  if (Page == 0) {
    Page = 0x800;
  }

  Kernel = Hdr->kernel_size;
  if ((Kernel == 0) || (((UINT64)Page + Kernel) > Size)) {
    return NULL;
  }

  Start = Page;
  Win = Kernel;
  if (Kernel > ARMDECK_KERNEL_WINDOW) {
    Start = (UINTN)Page + Kernel - ARMDECK_KERNEL_WINDOW;
    Win = ARMDECK_KERNEL_WINDOW;
    if (CompareMem (Buf + Start, mArmdeckFdtMagic,
                    sizeof (mArmdeckFdtMagic)) == 0) {
      DEBUG ((EFI_D_ERROR,
              "LoadImgFromHandle: DTB chain reaches window start, widening\n"));
      Start = Page;
      Win = Kernel;
    }
  }

  *RangeSize = Win;
  return Buf + Start;
}

STATIC EFI_STATUS
ArmdeckInstallFdtFromBootImage (
  IN EFI_HANDLE    FsHandle,
  IN CONST CHAR8  *Model
  )
{
  EFI_STATUS    Status;
  UINTN         PathIndex;
  VOID         *Buffer;
  UINTN         Size;
  CONST UINT8  *Range;
  UINTN         RangeSize;
  VOID         *Fdt;
  UINTN         FdtSize;

  for (PathIndex = 0; PathIndex < ARRAY_SIZE (mImgPaths); PathIndex++) {
    Buffer = NULL;
    Size = 0;
    Status = ArmdeckReadPath (FsHandle, mImgPaths[PathIndex], &Buffer, &Size);
    if (EFI_ERROR (Status) || (Buffer == NULL) || (Size < 0x28)) {
      if (Buffer != NULL) {
        FreePool (Buffer);
      }
      continue;
    }

    Range = ArmdeckAndroidKernelRange (Buffer, Size, &RangeSize);
    Fdt = NULL;
    FdtSize = 0;
    if (Range != NULL) {
      Fdt = ArmdeckScanFdt (Range, RangeSize, Model, &FdtSize);
    }

    if (Fdt != NULL) {
      Status = ArmdeckInstallFdtBlob (Fdt, FdtSize, Model);
      FreePool (Buffer);
      return Status;
    }

    FreePool (Buffer);
  }

  return EFI_NOT_FOUND;
}

EFI_STATUS
ArmdeckGetInstalledFdt (
  OUT VOID   **Fdt,
  OUT UINTN  *FdtSize
  )
{
  UINTN  Index;

  if ((Fdt == NULL) || (FdtSize == NULL) || (gST == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *Fdt     = NULL;
  *FdtSize = 0;

  for (Index = 0; Index < gST->NumberOfTableEntries; Index++) {
    if (CompareGuid (&gST->ConfigurationTable[Index].VendorGuid,
                     &gFdtTableGuid)) {
      VOID *TableFdt = gST->ConfigurationTable[Index].VendorTable;

      if ((TableFdt != NULL) && (fdt_check_header (TableFdt) == 0)) {
        *Fdt     = TableFdt;
        *FdtSize = (UINTN)fdt_totalsize (TableFdt);
        return EFI_SUCCESS;
      }
    }
  }

  return EFI_NOT_FOUND;
}

EFI_STATUS
ArmdeckInstallMatchingFdtFromBuffer (
  IN VOID   *Buffer,
  IN UINTN  Size
  )
{
  CHAR8  Model[64];
  VOID   *Fdt;
  UINTN  FdtSize;

  if ((Buffer == NULL) || (Size < 0x28) ||
      EFI_ERROR (ArmdeckGetModelSelection (Model, sizeof (Model)))) {
    return EFI_NOT_FOUND;
  }

  Fdt = ArmdeckScanFdt (Buffer, Size, Model, &FdtSize);
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  return ArmdeckInstallFdtBlob (Fdt, FdtSize, Model);
}

STATIC UINT32
ArmdeckBe32 (
  IN CONST UINT8  *P
  )
{
  return ((UINT32)P[0] << 24) | ((UINT32)P[1] << 16) |
         ((UINT32)P[2] << 8) | (UINT32)P[3];
}

/* 只查询不安装：给说明卡显示“按当前机型会命中哪一份 FDT”。
 * 匹配规则与 ArmdeckInstallMatchingFdtFromBuffer() 完全一致。 */
EFI_STATUS
ArmdeckDescribeMatchingFdt (
  IN  VOID   *Buffer,
  IN  UINTN  Size,
  OUT CHAR8  *Model,
  IN  UINTN  ModelSize,
  OUT CHAR8  *Tag,
  IN  UINTN  TagSize
  )
{
  CHAR8        Sel[64];
  VOID         *Fdt;
  UINTN        FdtSize;
  CONST CHAR8  *FdtModel;
  INT32        ModelLen;
  UINT32       EntSize, Count, EntOff, FdtOff, I;
  UINT8        *E;

  if ((Model != NULL) && (ModelSize != 0)) {
    Model[0] = '\0';
  }
  if ((Tag != NULL) && (TagSize != 0)) {
    Tag[0] = '\0';
  }
  if ((Buffer == NULL) || (Size < 0x28) ||
      EFI_ERROR (ArmdeckGetModelSelection (Sel, sizeof (Sel)))) {
    return EFI_NOT_FOUND;
  }

  Fdt = ArmdeckScanFdt (Buffer, Size, Sel, &FdtSize);
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  if ((Model != NULL) && (ModelSize != 0)) {
    FdtModel = fdt_getprop (Fdt, 0, "model", &ModelLen);
    if ((FdtModel != NULL) && (ModelLen > 0)) {
      AsciiStrnCpyS (Model, ModelSize, FdtModel, ModelSize - 1);
    }
  }

  /* dtbs.img 是 Android DTBO 表：把命中的 FDT 对应到条目的 custom tag，
   * 显示成和 LK 一样的 “model (tag)”。不是容器就留空。 */
  if ((Tag != NULL) && (TagSize != 0) && (Size >= 32) &&
      (ArmdeckBe32 ((CONST UINT8 *)Buffer) == 0xD7B7AB1EU)) {
    EntSize = ArmdeckBe32 ((CONST UINT8 *)Buffer + 12);
    Count   = ArmdeckBe32 ((CONST UINT8 *)Buffer + 16);
    EntOff  = ArmdeckBe32 ((CONST UINT8 *)Buffer + 20);
    FdtOff  = (UINT32)((UINT8 *)Fdt - (UINT8 *)Buffer);

    if ((EntSize >= 32) && (Count <= 64) &&
        ((UINT64)EntOff + (UINT64)Count * EntSize <= Size)) {
      for (I = 0; I < Count; I++) {
        UINT32 DtbSize, DtbOff;

        E      = (UINT8 *)Buffer + EntOff + I * EntSize;
        DtbSize = ArmdeckBe32 (E);
        DtbOff  = ArmdeckBe32 (E + 4);
        if ((DtbOff <= FdtOff) && (FdtOff < DtbOff + DtbSize)) {
          /* custom[0..15] 在条目偏移 16 处，NUL 结尾的 ASCII。 */
          AsciiStrnCpyS (Tag, TagSize, (CONST CHAR8 *)E + 16, TagSize - 1);
          break;
        }
      }
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
ArmdeckInstallMatchingFdt (
  IN EFI_HANDLE FsHandle
  )
{
  EFI_STATUS                       Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL               *Root;
  EFI_FILE_PROTOCOL               *Dir;
  EFI_FILE_INFO                   *Info;
  UINTN                            InfoSize;
  CHAR8                            Model[64];
  CHAR16                           GrubName[96];
  VOID                            *FileBuf;
  UINTN                            FileSize;
  CHAR16                           Path[128];
  CONST CHAR8                     *FdtModel;
  INT32                            ModelLen;
  UINT32                           FdtSize;
  BOOLEAN                          Installed;
  BOOLEAN                          HaveModel;

  HaveModel = !EFI_ERROR (ArmdeckGetModelSelection (Model, sizeof (Model)));

  /* b382: 没有"当前有效机型"就没有可精确匹配的 DTB —— 不再回落到"默认 DTB"
   * （\boot\grub\*.dtb 的第一份、或 boot image 内嵌的第一份，那都是擅自挑别的
   * DTB）。直接返回 EFI_NOT_FOUND，由调用方提示并回主菜单。 */
  if (!HaveModel) {
    ArmdeckLog ("[ABL] fdt: no model selected, no matching DTB\n");
    return EFI_NOT_FOUND;
  }

  ZeroMem (GrubName, sizeof (GrubName));
  if (!EFI_ERROR (ArmdeckGetGrubSelection (GrubName, ARRAY_SIZE (GrubName))) &&
      ArmdeckNameEndsWithDtb (GrubName)) {
    UnicodeSPrint (Path, sizeof (Path), L"\\boot\\grub\\%s", GrubName);
    FileBuf = NULL;
    FileSize = 0;
    Status = ArmdeckReadPath (FsHandle, Path, &FileBuf, &FileSize);
    if (!EFI_ERROR (Status) && (FileBuf != NULL) &&
        (fdt_check_header (FileBuf) == 0)) {
      FdtSize = fdt_totalsize (FileBuf);
      Status = ArmdeckInstallFdtBlob (FileBuf, FdtSize, Model);
      FreePool (FileBuf);
      return Status;
    }

    if (FileBuf != NULL) {
      FreePool (FileBuf);
    }
  }

  Status = gBS->HandleProtocol (FsHandle, &gEfiSimpleFileSystemProtocolGuid,
                                (VOID **)&Fs);
  if (EFI_ERROR (Status)) {
    return ArmdeckInstallFdtFromBootImage (FsHandle, Model);
  }

  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status)) {
    return ArmdeckInstallFdtFromBootImage (FsHandle, Model);
  }

  Status = Root->Open (Root, &Dir, L"\\boot\\grub", EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    Root->Close (Root);
    return ArmdeckInstallFdtFromBootImage (FsHandle, Model);
  }

  Info = AllocateZeroPool (0x250);
  if (Info == NULL) {
    Dir->Close (Dir);
    Root->Close (Root);
    return ArmdeckInstallFdtFromBootImage (FsHandle, Model);
  }

  Installed = FALSE;
  while (TRUE) {
    InfoSize = 0x250;
    ZeroMem (Info, 0x250);
    Status = Dir->Read (Dir, &InfoSize, Info);
    if (EFI_ERROR (Status) || (InfoSize == 0)) {
      break;
    }

    if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
      continue;
    }

    if (!ArmdeckNameEndsWithDtb (Info->FileName)) {
      continue;
    }

    UnicodeSPrint (Path, sizeof (Path), L"\\boot\\grub\\%s", Info->FileName);
    FileBuf = NULL;
    FileSize = 0;
    Status = ArmdeckReadPath (FsHandle, Path, &FileBuf, &FileSize);
    if (EFI_ERROR (Status) || (FileBuf == NULL)) {
      continue;
    }

    if (fdt_check_header (FileBuf) != 0) {
      DEBUG ((EFI_D_ERROR, "ModelImageCb: no DTB magic in payload\n"));
      FreePool (FileBuf);
      continue;
    }

    FdtModel = fdt_getprop (FileBuf, 0, "model", &ModelLen);
    if ((FdtModel == NULL) || (ModelLen <= 0) ||
        (AsciiStrnCmp (FdtModel, Model, AsciiStrLen (Model)) != 0)) {
      FreePool (FileBuf);
      continue;
    }

    FdtSize = fdt_totalsize (FileBuf);
    Status = ArmdeckInstallFdtBlob (FileBuf, FdtSize, Model);
    FreePool (FileBuf);
    Installed = !EFI_ERROR (Status);
    break;
  }

  FreePool (Info);
  Dir->Close (Dir);
  Root->Close (Root);

  if (!Installed) {
    return ArmdeckInstallFdtFromBootImage (FsHandle, Model);
  }

  return EFI_SUCCESS;
}





/* 直接引导内存里的一份 Android boot image（「浏览 ESP」选中 KERNEL / 启动 ESP 用）：
 * 从内嵌 DTB 里挑当前机型那份装进 gFdtTableGuid，再 LoadImageAndAuth + BootLinux。
 * 不再做 ArmdeckBootCfw 那套 "Scanning devices" 扫描/连接。Buffer 由调用方释放。 */
EFI_STATUS
ArmdeckBootKernelBuffer (
  IN VOID        *Buffer,
  IN UINTN        Size,
  IN EFI_HANDLE   FsHandle
  )
{
  EFI_STATUS Status;
  BootInfo   Info;

  if ((Buffer == NULL) || (Size < sizeof (boot_img_hdr)) ||
      (CompareMem (Buffer, BOOT_MAGIC, BOOT_MAGIC_SIZE) != 0)) {
    DEBUG ((EFI_D_ERROR, "BootKernelBuffer: not an Android boot image\n"));
    return EFI_UNSUPPORTED;
  }

  /* 显示/事件准备——ArmdeckBootCfw 一开始就做，直接引导这条路必须补上。 */
  ArmdeckDisplayPrepare ();
  ArmdeckSignalBootCfwEvents ();

  /* 装 DTB：**按原流程**——用主菜单「选择机型」选的 model，和 ArmdeckBootImg 一样
   * 调 ArmdeckInstallMatchingFdt(卷)：先扫卷上 \boot\grub\*.dtb 里 model 匹配的那份，
   * 找不到再退回 boot image 内嵌 DTB。装进 gFdtTableGuid。 */
  /* DTB 由调用方（「浏览 ESP」选 KERNEL 处）在退出菜单前装好：装不上时那边会
   * 提示并回主菜单，而不是落到 fastboot。这里不再重复装。 */
  (VOID)FsHandle;

  /* 引导 Linux 的前置准备——与 ArmdeckBootCfw 相同，只少了 "Scanning devices"
   * 指示与 LoadEfi/BootImg 的卷扫描。**ArmdeckMmioFixes 必须保留**：它把 SD
   * 强制成 SDHC，否则内核早期访问 SD 会挂（ARMADA/ROCKNIX 都在 SD 上）。 */
  ArmdeckConnectControllers ();
  ArmdeckUsbSetDtPatch (FALSE);
  ArmdeckAblUsbHostBringUp (FALSE);
  ArmdeckFatCacheFix ();
  ArmdeckMmioFixes ();
  ArmdeckConnectStorage ();

  ZeroMem (&Info, sizeof (Info));
  Info.MultiSlotBoot = PartitionHasMultiSlot (L"boot");
  Info.Images[0].Name = "boot";
  Info.Images[0].ImageBuffer = Buffer;
  Info.Images[0].ImageSize = Size;
  Info.NumLoadedImages = 1;
  Info.SilentBootMode = SILENT_MODE;

  (VOID)ClearUnbootable ();
  /* 关键：上面 ArmdeckInstallFdtBlob 只把 DTB 装进 gFdtTableGuid，还得置这个开关
   * 让 BootLinux 的 DTBImgCheckAndAppendDT 从配置表取 DTB（否则它走内嵌 DTB 路、
   * 找不到就返回 EFI_NOT_FOUND → BootLinux 返回 0xE）。CFW 那条路是在调用方置的，
   * 直接引导必须自己补。 */
  {
    extern BOOLEAN gArmdeckUseTableDtb;
    gArmdeckUseTableDtb = TRUE;
  }
  gArmdeckSkipDtbo = TRUE;
  gArmdeckLinuxBoot = TRUE;
  ArmdeckLogDumpToSd ();
  Status = LoadImageAndAuth (&Info, FALSE, FALSE
#ifndef USE_DUMMY_BCC
                             , &BccParamsRecvdFromAVB
#endif
                            );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "BootKernelBuffer: LoadImageAndAuth -> %r\n", Status));
    gArmdeckSkipDtbo = FALSE;
    gArmdeckLinuxBoot = FALSE;
    FreeVerifiedBootResource (&Info);
    return Status;
  }

  ArmdeckLogDumpToSd ();
  Status = BootLinux (&Info);
  DEBUG ((EFI_D_ERROR, "BootKernelBuffer: BootLinux -> %r\n", Status));
  gArmdeckSkipDtbo = FALSE;
  gArmdeckLinuxBoot = FALSE;
  ArmdeckAblUsbHostTeardown ();
  return Status;
}

