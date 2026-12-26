/** @file
  Boot-time MMIO patches: FixSdccForceSdhc, GptClobberFix, SdccUhs.

  FUN_0004c628 / 4ca84 / 4c9d4 / 4c514. Writes only into already
  mapped code pages (not XBL). GPT/PMBR: chipid 0x164 (SM8250).
  SM4450: extra SdccDxe slot patch. Fingerprint is
  PE SizeOfImage 0x1E000 plus layout words at +0x150F0, then two slots.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/Cpu.h>
#include <Protocol/LoadedImage.h>

#define ARMDECK_SDHCI_OLD          0x72a83ff5u
#define ARMDECK_SDHCI_NEW          0x72a81ff5u
#define ARMDECK_SDHCI_WIN          24
#define ARMDECK_PMBR_NEEDLE        "PartitionDxe"
#define ARMDECK_PMBR_NEEDLE_LEN    12
#define ARMDECK_SCAN_PAD           0x20000U
#define ARMDECK_SM4450_SDCC_SIZE   0x1E000U
#define ARMDECK_SM4450_LAYOUT_OFF  0x150F0U
#define ARMDECK_SM4450_LAYOUT0     0x007C4000u
#define ARMDECK_SM4450_LAYOUT1     0x08804000u
#define ARMDECK_SM4450_SLOT0_OFF   0x527CU
#define ARMDECK_SM4450_SLOT0_OLD   0x360005A8u
#define ARMDECK_SM4450_SLOT0_NEW   0x1400002Du
#define ARMDECK_SM4450_SLOT1_OFF   0xB1C4U
#define ARMDECK_SM4450_SLOT1_OLD   0xB9400298u
#define ARMDECK_SM4450_SLOT1_NEW   0x52800058u

STATIC CONST UINT8 mSdhciPat[ARMDECK_SDHCI_WIN] = {
    0x15, 0x00, 0x90, 0x52, 0xf5, 0x3f, 0xa8, 0x72,
    0x00, 0x00, 0x00, 0x00, 0xf7, 0x06, 0x80, 0x52,
    0x00, 0x00, 0x00, 0x00, 0x39, 0x05, 0x80, 0x52
};

/* Bits 8-11 and 16-19 = wildcard (mask 0xf0f00). */
STATIC CONST UINT8 mSdhciMask[ARMDECK_SDHCI_WIN] = {
    1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 1, 1, 1, 1,
    0, 0, 0, 0, 1, 1, 1, 1
};

STATIC CONST UINT8 mGptPat0[] = {
    0x1f, 0x11, 0x00, 0xf1, 0xe1, 0x00, 0x00, 0x54,
    0xf9, 0x03, 0x13, 0xaa, 0x06, 0x00, 0x00, 0x14,
    0xe0, 0x03, 0x14, 0xaa, 0x14, 0x0a, 0x00, 0x94,
    0xf3, 0x03, 0x19, 0xaa, 0x54, 0x02, 0x00, 0x14,
    0xf9, 0x03, 0x1f, 0xaa, 0x80, 0x0b, 0x80, 0x52
};

STATIC CONST UINT8 mGptMask0[] = {
    1, 1, 1, 1, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 0, 0, 0, 0,
    1, 1, 1, 1, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1
};

STATIC CONST UINT8 mGptPat1[] = {
    0x64, 0x3d, 0x10, 0x33, 0x8c, 0x7c, 0x60, 0xb3,
    0x9f, 0x01, 0x1c, 0xeb, 0x61, 0x0a, 0x00, 0x54,
    0xe0, 0x03, 0x18, 0xaa, 0xe1, 0x03, 0x17, 0xaa,
    0xe2, 0x03, 0x1c, 0xaa, 0xe3, 0x03, 0x19, 0xaa,
    0x3a, 0x02, 0x00, 0x94, 0x0c, 0x1c, 0x00, 0x12,
    0x8c, 0x14, 0x00, 0x34, 0xef, 0x03, 0x15, 0xaa,
    0xf0, 0x03, 0x19, 0xaa
};

STATIC CONST UINT8 mGptMask1[] = {
    1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 1, 1, 1, 1,
    0, 0, 0, 0, 1, 1, 1, 1,
    1, 1, 1, 1
};

STATIC BOOLEAN mArmdeckMmioDone = FALSE;
STATIC UINTN   mArmdeckSdhciSites = 0;
STATIC UINTN   mArmdeckSdhciPatched = 0;

STATIC BOOLEAN
ArmdeckMaskedMatch (
  IN CONST UINT8 *Data,
  IN CONST UINT8 *Pat,
  IN CONST UINT8 *Mask,
  IN UINTN        Len
  )
{
  UINTN Index;

  for (Index = 0; Index < Len; Index++) {
    if ((Mask[Index] != 0) && (Data[Index] != Pat[Index])) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC EFI_STATUS
ArmdeckUnprotectPage (
  IN EFI_PHYSICAL_ADDRESS Addr
  )
{
  EFI_STATUS                       Status;
  EFI_PHYSICAL_ADDRESS             Page;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Gcd;
  EFI_CPU_ARCH_PROTOCOL           *Cpu;

  if (gDS == NULL) {
    return EFI_UNSUPPORTED;
  }

  Page = Addr & ~0xFFFULL;
  Status = gDS->GetMemorySpaceDescriptor (Page, &Gcd);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((EFI_D_INFO, "FixSdccForceSdhc: GCD attrs before = 0x%lx\n",
          Gcd.Attributes));
  Status = gDS->SetMemorySpaceAttributes (
                  Page,
                  EFI_PAGE_SIZE,
                  Gcd.Attributes & ~EFI_MEMORY_RO
                  );
  Cpu = NULL;
  gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&Cpu);
  if ((Cpu != NULL) && (Cpu->SetMemoryAttributes != NULL)) {
    Cpu->SetMemoryAttributes (Cpu, Page, EFI_PAGE_SIZE, EFI_MEMORY_WB);
  }

  Status = gDS->GetMemorySpaceDescriptor (Page, &Gcd);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((EFI_D_INFO, "FixSdccForceSdhc: GCD attrs after  = 0x%lx\n",
          Gcd.Attributes));
  if ((Gcd.Attributes & EFI_MEMORY_RO) != 0) {
    return EFI_ACCESS_DENIED;
  }

  return EFI_SUCCESS;
}

STATIC BOOLEAN
ArmdeckPatchU32 (
  IN VOID   *Where,
  IN UINT32  Expected,
  IN UINT32  NewValue
  )
{
  UINT32 *Word;

  Word = (UINT32 *)Where;
  if (*Word != Expected) {
    return FALSE;
  }

  if (EFI_ERROR (ArmdeckUnprotectPage ((EFI_PHYSICAL_ADDRESS)(UINTN)Word))) {
    return FALSE;
  }

  *Word = NewValue;
  WriteBackInvalidateDataCacheRange (Word, sizeof (UINT32));
  return *Word == NewValue;
}

STATIC VOID
EFIAPI
ArmdeckEmptyNotify (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
}

STATIC VOID
ArmdeckSignalFixSdcc (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_EVENT  Event;

  Event = NULL;
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  ArmdeckEmptyNotify,
                  NULL,
                  &gArmdeckFixSdccEventGuid,
                  &Event
                  );
  if (EFI_ERROR (Status) || (Event == NULL)) {
    return;
  }

  gBS->SignalEvent (Event);
  gBS->CloseEvent (Event);
}

STATIC BOOLEAN
ArmdeckMemTypeIsCode (
  IN UINT32 Type
  )
{
  if (Type >= 6) {
    return FALSE;
  }

  return ((1U << (Type & 0x1f)) & 0x2aU) != 0;
}

STATIC VOID
ArmdeckFixSdccForceSdhc (
  VOID
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  DescSize;
  UINT32                 DescVer;
  EFI_MEMORY_DESCRIPTOR *Map;
  EFI_MEMORY_DESCRIPTOR *Desc;
  UINTN                  Index;
  UINTN                  Count;
  UINT8                 *Start;
  UINT8                 *End;
  UINT8                 *Cursor;
  UINTN                  Sites;
  VOID                  *Hits[16];
  UINTN                  Hit;

  MapSize = 0;
  Map = NULL;
  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return;
  }

  MapSize += 8 * DescSize;
  Map = AllocateZeroPool (MapSize);
  if (Map == NULL) {
    return;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return;
  }

  Sites = 0;
  Count = MapSize / DescSize;
  for (Index = 0; Index < Count; Index++) {
    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescSize);
    if (!ArmdeckMemTypeIsCode (Desc->Type) || (Desc->NumberOfPages == 0)) {
      continue;
    }

    Start = (UINT8 *)(UINTN)Desc->PhysicalStart;
    End = Start + EFI_PAGES_TO_SIZE (Desc->NumberOfPages);
    if (End < Start + ARMDECK_SDHCI_WIN) {
      continue;
    }

    for (Cursor = Start; Cursor + ARMDECK_SDHCI_WIN <= End; Cursor++) {
      if (*Cursor != 0x15) {
        continue;
      }

      if (!ArmdeckMaskedMatch (Cursor, mSdhciPat, mSdhciMask,
                               ARMDECK_SDHCI_WIN)) {
        continue;
      }

      if (Sites < 16) {
        Hits[Sites] = Cursor + 4;
      }

      Sites++;
    }
  }

  FreePool (Map);
  mArmdeckSdhciSites = Sites;
  mArmdeckSdhciPatched = 0;
  Hit = (Sites > 16) ? 16 : Sites;
  for (Index = 0; Index < Hit; Index++) {
    if (ArmdeckPatchU32 (Hits[Index], ARMDECK_SDHCI_OLD, ARMDECK_SDHCI_NEW)) {
      mArmdeckSdhciPatched++;
    }
  }

  if (mArmdeckSdhciPatched != 0) {
    ArmdeckSignalFixSdcc ();
  }
}

STATIC BOOLEAN
ArmdeckImageHasNeedle (
  IN CONST UINT8 *Image,
  IN UINTN        ImageSize,
  IN CONST UINT8 *From,
  IN CONST UINT8 *To
  )
{
  CONST UINT8 *Lo;
  CONST UINT8 *Hi;
  CONST UINT8 *Cursor;

  Lo = From;
  Hi = To;
  if (Lo < Image) {
    Lo = Image;
  }

  if (Hi > Image + ImageSize) {
    Hi = Image + ImageSize;
  }

  if (Hi < Lo + ARMDECK_PMBR_NEEDLE_LEN) {
    return FALSE;
  }

  for (Cursor = Lo; Cursor + ARMDECK_PMBR_NEEDLE_LEN <= Hi; Cursor++) {
    if (*Cursor != 'P') {
      continue;
    }

    if (CompareMem (Cursor, ARMDECK_PMBR_NEEDLE, ARMDECK_PMBR_NEEDLE_LEN) == 0) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC VOID
ArmdeckGptClobberOne (
  IN CONST UINT8 *Image,
  IN UINTN        ImageSize,
  IN CONST UINT8 *Pat,
  IN CONST UINT8 *Mask,
  IN UINTN        PatLen,
  IN UINTN        PatchOff,
  IN UINT32       Expected,
  IN UINT32       NewValue,
  IN OUT UINTN   *Sites,
  IN OUT UINTN   *Patched
  )
{
  UINTN        Off;
  CONST UINT8 *Hit;
  CONST UINT8 *Lo;
  CONST UINT8 *Hi;

  if ((Image == NULL) || (ImageSize < PatLen) || (PatchOff + 4 > PatLen)) {
    return;
  }

  if (!ArmdeckImageHasNeedle (Image, ImageSize, Image, Image + ImageSize)) {
    return;
  }

  for (Off = 0; Off + PatLen <= ImageSize; Off++) {
    if (Image[Off] != Pat[0]) {
      continue;
    }

    if (!ArmdeckMaskedMatch (Image + Off, Pat, Mask, PatLen)) {
      continue;
    }

    Hit = Image + Off;
    Lo = (Hit > Image + ARMDECK_SCAN_PAD) ? Hit - ARMDECK_SCAN_PAD : Image;
    Hi = Hit + ARMDECK_SCAN_PAD;
    if (!ArmdeckImageHasNeedle (Image, ImageSize, Lo, Hi)) {
      continue;
    }

    (*Sites)++;
    if (ArmdeckPatchU32 ((VOID *)(Hit + PatchOff), Expected, NewValue)) {
      (*Patched)++;
    }
  }
}

STATIC VOID
ArmdeckGptClobberFix (
  VOID
  )
{
  EFI_STATUS                 Status;
  EFI_HANDLE                *Handles;
  UINTN                      Count;
  UINTN                      Index;
  EFI_LOADED_IMAGE_PROTOCOL *Loaded;
  UINTN                      Sites0;
  UINTN                      Patched0;
  UINTN                      Sites1;
  UINTN                      Patched1;

  if (!ArmdeckBoardGptClobber ()) {
    return;
  }

  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid,
                                    NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return;
  }

  Sites0 = 0;
  Patched0 = 0;
  Sites1 = 0;
  Patched1 = 0;
  for (Index = 0; Index < Count; Index++) {
    Loaded = NULL;
    Status = gBS->HandleProtocol (Handles[Index],
                                  &gEfiLoadedImageProtocolGuid,
                                  (VOID **)&Loaded);
    if (EFI_ERROR (Status) || (Loaded == NULL) ||
        (Loaded->ImageBase == NULL) || (Loaded->ImageSize == 0)) {
      continue;
    }

    ArmdeckGptClobberOne (
      Loaded->ImageBase,
      (UINTN)Loaded->ImageSize,
      mGptPat0,
      mGptMask0,
      sizeof (mGptPat0),
      0x0c,
      0x14000006u,
      0x14000001u,
      &Sites0,
      &Patched0
      );
    ArmdeckGptClobberOne (
      Loaded->ImageBase,
      (UINTN)Loaded->ImageSize,
      mGptPat1,
      mGptMask1,
      sizeof (mGptPat1),
      0x0c,
      0x54000a61u,
      0x54000341u,
      &Sites1,
      &Patched1
      );
  }

  FreePool (Handles);
  DEBUG ((EFI_D_ERROR, "GptClobberFix: %a sites=%u patched=%u\n",
          "pmbr-gate", (UINT32)Sites0, (UINT32)Patched0));
  DEBUG ((EFI_D_ERROR, "GptClobberFix: %a sites=%u patched=%u\n",
          "pmbr-gate", (UINT32)Sites1, (UINT32)Patched1));
}

STATIC UINTN
ArmdeckCountSdPresent (
  VOID
  )
{
  EFI_STATUS            Status;
  EFI_HANDLE           *Handles;
  UINTN                 Count;
  UINTN                 Index;
  UINTN                 Found;
  EFI_BLOCK_IO_PROTOCOL *BlkIo;

  Handles = NULL;
  Count = 0;
  Found = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid,
                                    NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return 0;
  }

  for (Index = 0; Index < Count; Index++) {
    BlkIo = NULL;
    Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid,
                                  (VOID **)&BlkIo);
    if (EFI_ERROR (Status) || (BlkIo == NULL) || (BlkIo->Media == NULL)) {
      continue;
    }

    if (BlkIo->Media->MediaPresent && BlkIo->Media->RemovableMedia &&
        !BlkIo->Media->LogicalPartition) {
      Found++;
    }
  }

  FreePool (Handles);
  return Found;
}

STATIC UINT32
ArmdeckSm4450PatchSlot (
  IN UINT8  *Base,
  IN UINTN   Off,
  IN UINT32  OldVal,
  IN UINT32  NewVal,
  IN UINT32  OkBit,
  IN UINT32  WriteFailBit,
  IN UINT32  NeitherBit
  )
{
  UINT32 *Word;

  Word = (UINT32 *)(Base + Off);
  if (*Word == NewVal) {
    return OkBit;
  }

  if (*Word == OldVal) {
    if (ArmdeckPatchU32 (Word, OldVal, NewVal)) {
      return OkBit;
    }

    return WriteFailBit;
  }

  return NeitherBit;
}

STATIC BOOLEAN
ArmdeckSm4450SdccLayout (
  IN UINT8 *Base,
  IN UINTN  Size
  )
{
  UINT32  E_lfanew;
  UINT32  SizeOfImage;
  UINT32 *Layout;

  if ((Base == NULL) || (Size < ARMDECK_SM4450_SDCC_SIZE)) {
    return FALSE;
  }

  if ((Base[0] != 'M') || (Base[1] != 'Z')) {
    return FALSE;
  }

  E_lfanew = *(UINT32 *)(Base + 0x3C);
  if ((E_lfanew + 0x54) > Size) {
    return FALSE;
  }

  if (CompareMem (Base + E_lfanew, "PE\0\0", 4) != 0) {
    return FALSE;
  }

  SizeOfImage = *(UINT32 *)(Base + E_lfanew + 0x50);
  if (SizeOfImage != ARMDECK_SM4450_SDCC_SIZE) {
    return FALSE;
  }

  Layout = (UINT32 *)(Base + ARMDECK_SM4450_LAYOUT_OFF);
  if ((Layout[0] != ARMDECK_SM4450_LAYOUT0) ||
      (Layout[1] != ARMDECK_SM4450_LAYOUT1)) {
    DEBUG ((EFI_D_ERROR,
            "SM4450: slot layout %x/%x unexpected, skipping\n",
            Layout[0], Layout[1]));
    return FALSE;
  }

  return TRUE;
}

STATIC BOOLEAN
ArmdeckSm4450TryPatch (
  IN UINT8 *Base,
  IN UINTN  Size
  )
{
  UINT32 Mask;

  if (!ArmdeckSm4450SdccLayout (Base, Size)) {
    return FALSE;
  }

  Mask = 0;
  Mask |= ArmdeckSm4450PatchSlot (
            Base,
            ARMDECK_SM4450_SLOT0_OFF,
            ARMDECK_SM4450_SLOT0_OLD,
            ARMDECK_SM4450_SLOT0_NEW,
            0x1,
            0x10,
            0x100
            );
  Mask |= ArmdeckSm4450PatchSlot (
            Base,
            ARMDECK_SM4450_SLOT1_OFF,
            ARMDECK_SM4450_SLOT1_OLD,
            ARMDECK_SM4450_SLOT1_NEW,
            0x2,
            0x20,
            0x200
            );
  DEBUG ((EFI_D_ERROR,
          "SM4450: img=0x%lx patched=0x%x (3 = both)\n",
          (UINT64)(UINTN)Base, Mask));
  DEBUG ((EFI_D_ERROR, "SM4450: img=0x%lx patched=0x%x (want 0x3)\n",
          (UINT64)(UINTN)Base, Mask));
  return TRUE;
}

STATIC BOOLEAN
ArmdeckSm4450ScanLoaded (
  VOID
  )
{
  EFI_STATUS                 Status;
  EFI_HANDLE                *Handles;
  UINTN                      Count;
  UINTN                      Index;
  EFI_LOADED_IMAGE_PROTOCOL *Loaded;
  BOOLEAN                    Hit;

  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid,
                                    NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return FALSE;
  }

  Hit = FALSE;
  for (Index = 0; Index < Count; Index++) {
    Loaded = NULL;
    Status = gBS->HandleProtocol (Handles[Index],
                                  &gEfiLoadedImageProtocolGuid,
                                  (VOID **)&Loaded);
    if (EFI_ERROR (Status) || (Loaded == NULL) ||
        (Loaded->ImageBase == NULL)) {
      continue;
    }

    if (ArmdeckSm4450TryPatch ((UINT8 *)Loaded->ImageBase,
                               (UINTN)Loaded->ImageSize)) {
      Hit = TRUE;
      break;
    }
  }

  FreePool (Handles);
  return Hit;
}

STATIC BOOLEAN
ArmdeckSm4450ScanMap (
  VOID
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  DescSize;
  UINT32                 DescVer;
  EFI_MEMORY_DESCRIPTOR *Map;
  EFI_MEMORY_DESCRIPTOR *Desc;
  UINTN                  Index;
  UINTN                  Count;
  UINT8                 *Start;
  UINTN                  Bytes;
  UINTN                  Off;
  BOOLEAN                Hit;

  MapSize = 0;
  Map = NULL;
  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return FALSE;
  }

  MapSize += 8 * DescSize;
  Map = AllocateZeroPool (MapSize);
  if (Map == NULL) {
    return FALSE;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return FALSE;
  }

  Hit = FALSE;
  Count = MapSize / DescSize;
  for (Index = 0; Index < Count; Index++) {
    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * DescSize);
    if (!ArmdeckMemTypeIsCode (Desc->Type) || (Desc->NumberOfPages == 0)) {
      continue;
    }

    Start = (UINT8 *)(UINTN)Desc->PhysicalStart;
    Bytes = (UINTN)Desc->NumberOfPages * EFI_PAGE_SIZE;
    if (Bytes < ARMDECK_SM4450_SDCC_SIZE) {
      continue;
    }

    for (Off = 0; Off + ARMDECK_SM4450_SDCC_SIZE <= Bytes; Off += EFI_PAGE_SIZE) {
      if (ArmdeckSm4450TryPatch (Start + Off, ARMDECK_SM4450_SDCC_SIZE)) {
        Hit = TRUE;
        break;
      }
    }

    if (Hit) {
      break;
    }
  }

  FreePool (Map);
  return Hit;
}

STATIC VOID
ArmdeckSm4450SdccFix (
  VOID
  )
{
  if (!ArmdeckBoardSm4450Sdcc ()) {
    return;
  }

  if (ArmdeckSm4450ScanLoaded () || ArmdeckSm4450ScanMap ()) {
    return;
  }

  DEBUG ((EFI_D_ERROR, "SM4450: SdccDxe image not found\n"));
}

VOID
ArmdeckMmioFixes (
  VOID
  )
{
  if (mArmdeckMmioDone) {
    return;
  }

  mArmdeckMmioDone = TRUE;
  ArmdeckFixSdccForceSdhc ();
  ArmdeckGptClobberFix ();
  ArmdeckSm4450SdccFix ();
  DEBUG ((EFI_D_ERROR, "SdccUhs: sites=%u patched=%u SDpresent=%u\n",
          (UINT32)mArmdeckSdhciSites, (UINT32)mArmdeckSdhciPatched,
          (UINT32)ArmdeckCountSdPresent ()));
}
