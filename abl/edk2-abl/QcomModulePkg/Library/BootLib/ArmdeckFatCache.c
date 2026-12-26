/** @file
  FatCacheFix (FUN_0004c14c).

  Chipid 0x164 only (SM8250). No-op on SM8750. Walks the FatDxe object behind
  SimpleFileSystem ('fatv' signature at -0x18) and, if stride/masks
  match DISK_CACHE, caps the FAT GroupMask to the data cache's.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/SimpleFileSystem.h>

#define ARMDECK_FATV_SIGNATURE   SIGNATURE_32 ('f', 'a', 't', 'v')
#define ARMDECK_FATCACHE_SCAN    0x1FD1U
#define ARMDECK_DISKCACHE_HDR    0x28U
#define ARMDECK_CACHE_TAG_SIZE   0x18U

VOID
ArmdeckFatCacheFix (
  VOID
  )
{
  EFI_STATUS                       Status;
  UINT32                           ChipId;
  BOOLEAN                          Affected;
  EFI_HANDLE                      *Handles;
  UINTN                            Count;
  UINTN                            Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  UINT32                          *Sig;
  UINT8                           *Base;
  UINT64                           FatBase;
  UINT64                           DataBase;
  UINT64                           DataLimit;
  UINT64                           CachePtr;
  UINTN                            Off;
  UINT64                          *FatCache;
  UINT64                          *DataCache;
  UINT64                          *Slot;
  UINT64                           A;
  UINT64                           B;
  UINTN                            Stride;
  UINT64                           FatMask;
  UINT64                           DataMask;

  ChipId = ArmdeckBoardChipId ();
  Affected = ArmdeckBoardFatCacheFix ();
  DEBUG ((EFI_D_ERROR, "FatCacheFix: SoC chipid 0x%x affected=%a\n", ChipId,
          Affected ? "yes" : "no"));
  if (!Affected) {
    return;
  }

  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol,
                                    &gEfiSimpleFileSystemProtocolGuid, NULL,
                                    &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    Fs = NULL;
    Status = gBS->HandleProtocol (Handles[Index],
                                  &gEfiSimpleFileSystemProtocolGuid,
                                  (VOID **)&Fs);
    if (EFI_ERROR (Status) || (Fs == NULL)) {
      continue;
    }

    Sig = (UINT32 *)((UINT8 *)Fs - 0x18);
    if (*Sig != ARMDECK_FATV_SIGNATURE) {
      continue;
    }

    Base = (UINT8 *)Fs;
    FatBase = *(UINT64 *)(Base + 0x38);
    DataBase = *(UINT64 *)(Base + 0x40);
    DataLimit = *(UINT64 *)(Base + 0x30);
    CachePtr = *(UINT64 *)(Base + 0x50);
    if ((FatBase == 0) || (CachePtr == 0) ||
        (FatBase >= DataBase) || (DataBase >= DataLimit)) {
      continue;
    }

    FatCache = NULL;
    DataCache = NULL;
    for (Off = 0; (Off + 0x70) < ARMDECK_FATCACHE_SCAN; Off += 8) {
      Slot = (UINT64 *)(Base + Off + 0x58);
      A = Slot[0];
      B = Slot[1];
      if ((FatCache == NULL) && (A == FatBase) &&
          (B == (CachePtr + FatBase))) {
        FatCache = Slot;
      }

      if ((DataCache == NULL) && (A == DataBase) && (B == DataLimit)) {
        DataCache = Slot;
      }
    }

    if ((FatCache == NULL) || (DataCache == NULL) ||
        ((UINTN)FatCache > (UINTN)DataCache)) {
      continue;
    }

    Stride = (UINTN)DataCache - (UINTN)FatCache;
    if ((Stride < (ARMDECK_DISKCACHE_HDR + 1)) ||
        (((Stride - ARMDECK_DISKCACHE_HDR) % ARMDECK_CACHE_TAG_SIZE) != 0)) {
      DEBUG ((EFI_D_ERROR,
              "FatCacheFix: layout unconfirmed (stride 0x%lx FatMask %lu DataMask %lu) -- skipping, block-IO reader will handle (handle %p)\n",
              (UINT64)Stride, (UINT64)0, (UINT64)0, (VOID *)Handles[Index]));
      continue;
    }

    DataMask = DataCache[4];
    FatMask = FatCache[4];
    if ((DataMask != ((Stride - ARMDECK_DISKCACHE_HDR) / ARMDECK_CACHE_TAG_SIZE) - 1) ||
        (((DataMask + 1) & DataMask) != 0) ||
        ((FatMask >> 16) != 0) ||
        (((FatMask + 1) & FatMask) != 0)) {
      DEBUG ((EFI_D_ERROR,
              "FatCacheFix: layout unconfirmed (stride 0x%lx FatMask %lu DataMask %lu) -- skipping, block-IO reader will handle (handle %p)\n",
              (UINT64)Stride, FatMask, DataMask, (VOID *)Handles[Index]));
      continue;
    }

    if (DataMask < FatMask) {
      DEBUG ((EFI_D_ERROR,
              "FatCacheFix: capped FAT GroupMask %lu -> %lu (handle %p)\n",
              FatMask, DataMask, (VOID *)Handles[Index]));
      FatCache[4] = DataMask;
    }
  }

  FreePool (Handles);
}
