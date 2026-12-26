/** @file
  LoadEFI reclaim: promote reserved DRAM and drop Kernel / ABOOT FV staging.

  FUN_00049fac / 49c88 / reclaim stretch of 477ac.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Board.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UpdateDeviceTree.h>
#include <Library/ArmdeckLog.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/BootLinux.h>
#include <Protocol/EFIRamPartition.h>

typedef struct {
  CHAR8  Name[32];
  UINT64 MemBase;
  UINT64 MemSize;
} ARMDECK_MEM_REGION_INFO;

typedef
EFI_STATUS
(EFIAPI *ARMDECK_GET_MEM_INFO) (
  IN  CHAR8 *Name,
  OUT VOID  *Info
  );

typedef
EFI_STATUS
(EFIAPI *ARMDECK_OPEN_LIB) (
  IN  CHAR8  *Name,
  IN  UINTN   Unused,
  OUT VOID  **Interface
  );

typedef struct {
  CONST CHAR8     *Name;
  EFI_MEMORY_TYPE  MemType;
} ARMDECK_RELEASE_LABEL;

STATIC CONST ARMDECK_RELEASE_LABEL mArmdeckReleaseLabels[] = {
    { "ABOOT FV",    EfiBootServicesCode },
    { "MPSS EFS",    EfiBootServicesData },
    { "Log Buffer",  EfiBootServicesData },
    { "XBL Ramdump", EfiBootServicesData },
    { "Log_Buffer",  EfiBootServicesData },
    { "XBL_Ramdump", EfiBootServicesData },
};

STATIC EFI_PHYSICAL_ADDRESS mKernelStagingBase = 0;
STATIC UINT64               mKernelStagingSize = 0;
STATIC BOOLEAN              mUefiPlatSkipLogged = FALSE;



STATIC EFI_STATUS
ArmdeckLookupMemRegion (
  IN  CONST CHAR8         *Name,
  OUT EFI_PHYSICAL_ADDRESS *Base,
  OUT UINT64               *Size
  )
{
  EFI_STATUS                  Status;
  VOID                       *Plat;
  VOID                       *Inner;
  VOID                       *Cfg;
  ARMDECK_OPEN_LIB            OpenLib;
  ARMDECK_GET_MEM_INFO        GetInfo;
  ARMDECK_MEM_REGION_INFO     Info;
  EFI_RAMPARTITION_PROTOCOL  *Ram;
  PreLoadedImageEntry        *Table;
  UINT32                      Count;
  UINT32                      Index;

  *Base = 0;
  *Size = 0;
  Plat = NULL;
  Status = gBS->LocateProtocol (&gArmdeckUefiPlatGuid, NULL, &Plat);
  if (!EFI_ERROR (Status) && (Plat != NULL)) {
    Inner = *(VOID **)((UINT8 *)Plat + 0x18);
    if (Inner != NULL) {
      OpenLib = *(ARMDECK_OPEN_LIB *)((UINT8 *)Inner + 0x10);
      if (OpenLib != NULL) {
        Cfg = NULL;
        Status = OpenLib ("UEFI Config Lib", 0, &Cfg);
        if (!EFI_ERROR (Status) && (Cfg != NULL)) {
          GetInfo = *(ARMDECK_GET_MEM_INFO *)((UINT8 *)Cfg + 8);
          if (GetInfo != NULL) {
            ZeroMem (&Info, sizeof (Info));
            Status = GetInfo ((CHAR8 *)Name, &Info);
            if (!EFI_ERROR (Status) && (Info.MemBase != 0) &&
                (Info.MemSize != 0) &&
                ((Info.MemBase & 0xFFF) == 0) &&
                ((Info.MemSize & 0xFFF) == 0)) {
              *Base = Info.MemBase;
              *Size = Info.MemSize;
              return EFI_SUCCESS;
            }
          }
        }
      }
    }

    GetInfo = *(ARMDECK_GET_MEM_INFO *)((UINT8 *)Plat + 8);
    if (GetInfo != NULL) {
      ZeroMem (&Info, sizeof (Info));
      Status = GetInfo ((CHAR8 *)Name, &Info);
      if (!EFI_ERROR (Status) && (Info.MemBase != 0) && (Info.MemSize != 0) &&
          ((Info.MemBase & 0xFFF) == 0) && ((Info.MemSize & 0xFFF) == 0)) {
        *Base = Info.MemBase;
        *Size = Info.MemSize;
        return EFI_SUCCESS;
      }
    }
  } else if (!mUefiPlatSkipLogged) {
    DEBUG ((EFI_D_ERROR, "UEFIPLAT: Lookup absent uefiplat - SKIPPED\n"));
    mUefiPlatSkipLogged = TRUE;
  }

  Ram = NULL;
  Status = gBS->LocateProtocol (&gEfiRamPartitionProtocolGuid, NULL,
                                (VOID **)&Ram);
  if (EFI_ERROR (Status) || (Ram == NULL) ||
      (Ram->GetPreLoadedImageTable == NULL)) {
    return EFI_NOT_FOUND;
  }

  Count = 0;
  Status = Ram->GetPreLoadedImageTable (Ram, NULL, &Count);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    Count = 32;
  }

  Table = AllocateZeroPool (Count * sizeof (PreLoadedImageEntry));
  if (Table == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = Ram->GetPreLoadedImageTable (Ram, Table, &Count);
  if (EFI_ERROR (Status)) {
    FreePool (Table);
    return Status;
  }

  for (Index = 0; Index < Count; Index++) {
    if (AsciiStrCmp (Table[Index].Name, Name) != 0) {
      continue;
    }

    if ((Table[Index].Base == 0) || (Table[Index].Size == 0) ||
        ((Table[Index].Base & 0xFFF) != 0) ||
        ((Table[Index].Size & 0xFFF) != 0)) {
      break;
    }

    *Base = Table[Index].Base;
    *Size = Table[Index].Size;
    FreePool (Table);
    return EFI_SUCCESS;
  }

  FreePool (Table);
  return EFI_NOT_FOUND;
}

/* -------------------------------------------------------------------------
 * 以下为「跳 EFI 前的内存回收」，与 OpenABL 的 LoadEfiReclaimBeforeStart/AfterStart
 * 对齐（见 docs 对比）。差异：释放 Kernel 暂存区时避开我们固定的 DTB 窗口。
 * ---------------------------------------------------------------------- */

/* 把 SoC RAM partition 表里所有可用（AvailableLength!=0）的 carveout promote 成
 * SystemMemory，让 GRUB/内核能用这些 XBL 保留区。返回是否命中该表。 */
STATIC BOOLEAN
ArmdeckPromoteDram (
  VOID
  )
{
  EFI_STATUS          Status;
  RamPartitionEntry  *Parts;
  UINT32              Num;
  UINT32              Index;

  Parts = NULL;
  Num   = 0;
  Status = ReadRamPartitions (&Parts, &Num);
  if (EFI_ERROR (Status) || (Parts == NULL) || (Num == 0)) {
    return FALSE;
  }

  for (Index = 0; Index < Num; Index++) {
    if (Parts[Index].AvailableLength == 0) {
      continue;
    }
    ArmdeckPromoteRamRange (Parts[Index].Base, Parts[Index].AvailableLength);
  }
  return TRUE;
}

/* 把某个 label 占的内存交还给内核（已是 System 就 FreePages，否则改成 SystemMemory
 * 再按 MemType 重新 AllocateAddress）。 */
STATIC VOID
ArmdeckReleaseLabel (
  IN CONST CHAR8     *Name,
  IN EFI_MEMORY_TYPE  MemType
  )
{
  EFI_STATUS                       Status;
  EFI_PHYSICAL_ADDRESS             Base = 0;
  UINT64                           Size = 0;
  UINTN                            Pages;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Gcd;
  BOOLEAN                          IsSystem;

  if (EFI_ERROR (ArmdeckLookupMemRegion (Name, &Base, &Size))) {
    ArmdeckLog ("[ABL] esp: release %a: not present - skip\n", Name);
    return;
  }

  Pages    = EFI_SIZE_TO_PAGES (Size);
  IsSystem = FALSE;
  if ((gDS != NULL) &&
      !EFI_ERROR (gDS->GetMemorySpaceDescriptor (Base, &Gcd))) {
    IsSystem = (Gcd.GcdMemoryType == EfiGcdMemoryTypeSystemMemory);
  }

  if (IsSystem) {
    Status = gBS->FreePages (Base, Pages);
  } else if (gDS != NULL) {
    gDS->RemoveMemorySpace (Base, Size);
    Status = gDS->AddMemorySpace (EfiGcdMemoryTypeSystemMemory, Base, Size,
                                  EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT |
                                  EFI_MEMORY_WB);
  } else {
    Status = EFI_UNSUPPORTED;
  }

  if (!EFI_ERROR (Status)) {
    gBS->AllocatePages (AllocateAddress, MemType, Pages, &Base);
  }
  ArmdeckLog ("[ABL] esp: release %a 0x%Lx 0x%Lx: %r\n", Name, Base, Size,
              Status);
}

/* 我们（RockNix 式）固定的 DTB 落址：KernelBaseAddr + KernelSize - (2MB+Page)。
 * 释放 Kernel 暂存区时用它划出禁区，避免把 DTB 页 Free 掉。 */
STATIC UINT64
ArmdeckKernelTopDtbAddr (
  VOID
  )
{
  UINT64 Base = 0;
  UINT64 Size = 0;
  UINTN  D;

  D = sizeof (Base);
  if (EFI_ERROR (gRT->GetVariable (L"KernelBaseAddr", &gQcomTokenSpaceGuid,
                                   NULL, &D, &Base))) {
    return 0;
  }
  D = sizeof (Size);
  if (EFI_ERROR (gRT->GetVariable (L"KernelSize", &gQcomTokenSpaceGuid, NULL,
                                   &D, &Size))) {
    return 0;
  }
  if ((Base == 0) || (Size < (DT_SIZE_2MB + 2 * EFI_PAGE_SIZE))) {
    return 0;
  }
  return (Base + Size - (DT_SIZE_2MB + EFI_PAGE_SIZE)) &
         ~((UINT64)EFI_PAGE_SIZE - 1);
}

VOID
ArmdeckLoadEfiReclaimBeforeStart (
  OUT CONST CHAR8 **ReclaimSource
  )
{
  EFI_STATUS           Status;
  EFI_PHYSICAL_ADDRESS Base = 0;
  UINT64               Size = 0;
  UINT64               FreeEnd;
  UINT64               DtbAddr;
  UINTN                Index;

  if (ReclaimSource != NULL) {
    *ReclaimSource = "dtb";
  }

  if (ArmdeckPromoteDram () && (ReclaimSource != NULL)) {
    *ReclaimSource = "SoC carveout table";
  }
  ArmdeckLog ("[ABL] esp: RECLAIM SOURCE = %a\n",
              (ReclaimSource != NULL) ? *ReclaimSource : "dtb");

  mKernelStagingBase = 0;
  mKernelStagingSize = 0;
  Status = ArmdeckLookupMemRegion ("Kernel", &Base, &Size);
  if (!EFI_ERROR (Status)) {
    FreeEnd = Base + Size;
    DtbAddr = ArmdeckKernelTopDtbAddr ();
    if ((DtbAddr > Base) && (DtbAddr < FreeEnd)) {
      FreeEnd = DtbAddr;          /* 保留顶部 DTB 窗口不释放 */
    }
    if (FreeEnd > Base) {
      Status = gBS->FreePages (Base, EFI_SIZE_TO_PAGES (FreeEnd - Base));
      ArmdeckLog ("[ABL] esp: release kernel staging 0x%Lx 0x%Lx: %r\n", Base,
                  FreeEnd - Base, Status);
      if (!EFI_ERROR (Status)) {
        mKernelStagingBase = Base;
        mKernelStagingSize = FreeEnd - Base;
      }
    }
  }

  for (Index = 0; Index < ARRAY_SIZE (mArmdeckReleaseLabels); Index++) {
    ArmdeckReleaseLabel (mArmdeckReleaseLabels[Index].Name,
                         mArmdeckReleaseLabels[Index].MemType);
  }
}

VOID
ArmdeckLoadEfiReclaimAfterStart (
  VOID
  )
{
  EFI_STATUS           Status;
  UINTN                Pages;
  EFI_PHYSICAL_ADDRESS Base;

  if ((mKernelStagingBase == 0) || (mKernelStagingSize == 0)) {
    return;
  }
  Pages  = EFI_SIZE_TO_PAGES (mKernelStagingSize);
  Base   = mKernelStagingBase;
  Status = gBS->AllocatePages (AllocateAddress, EfiReservedMemoryType, Pages,
                               &Base);
  ArmdeckLog ("[ABL] esp: re-reserve kernel staging 0x%Lx 0x%Lx: %r\n",
              mKernelStagingBase, mKernelStagingSize, Status);
  mKernelStagingBase = 0;
  mKernelStagingSize = 0;
}
