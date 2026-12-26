/** @file
  Specific relocation fixups for none Itanium architecture.

  Copyright (c) 2006 - 2018, Intel Corporation. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include "BasePeCoffLibInternals.h"
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>

/**
  Performs a PE32/PE32+ specific relocation fixup. On AArch64 images the only
  relocation type produced by the linker is DIR64, so that is all we need.

  ARMDECK: this tree's generic PeCoffLoaderEx.c used to be a stub that always
  returned RETURN_UNSUPPORTED. BasePeCoffLib.inf maps AARCH64 to this file, so
  any AArch64 image carrying a .reloc section (e.g. GRUB's BOOTAA64.EFI) failed
  LoadImage() with EFI_UNSUPPORTED. Restore the standard DIR64 handling.

  @param  Reloc       The pointer to the relocation record.
  @param  Fixup       The pointer to the address to fix up.
  @param  FixupData   The pointer to a buffer to log the fixups.
  @param  Adjust      The offset to adjust the fixup.

  @return Status code.

**/
RETURN_STATUS
PeCoffLoaderRelocateImageEx (
  IN UINT16      *Reloc,
  IN OUT CHAR8   *Fixup,
  IN OUT CHAR8   **FixupData,
  IN UINT64      Adjust
  )
{
  UINT64  *Fixup64;

  Fixup64 = (UINT64 *)Fixup;

  switch ((*Reloc) >> 12) {
  case EFI_IMAGE_REL_BASED_DIR64:
    WriteUnaligned64 (Fixup64, ReadUnaligned64 (Fixup64) + Adjust);
    if (*FixupData != NULL) {
      *FixupData = ALIGN_POINTER (*FixupData, sizeof (UINT64));
      CopyMem (*FixupData, Fixup64, sizeof (UINT64));
      *FixupData = *FixupData + sizeof (UINT64);
    }
    break;

  default:
    return RETURN_UNSUPPORTED;
  }

  return RETURN_SUCCESS;
}

/**
  Returns TRUE if the machine type of PE/COFF image is supported. Supported
  does not mean the image can be executed it means the PE/COFF loader supports
  loading and relocating of the image type. It's up to the caller to support
  the entry point.

  The IA32/X64 version PE/COFF loader/relocater both support IA32, X64 and EBC images.

  @param  Machine   The machine type from the PE Header.

  @return TRUE if this PE/COFF loader can load the image

**/
BOOLEAN
PeCoffLoaderImageFormatSupported (
  IN  UINT16  Machine
  )
{
  if ((Machine == IMAGE_FILE_MACHINE_I386) || (Machine == IMAGE_FILE_MACHINE_X64) ||
      (Machine == IMAGE_FILE_MACHINE_EBC) || (Machine == IMAGE_FILE_MACHINE_ARM64)) {
    return TRUE;
  }

  return FALSE;
}

/**
  Performs a PE32/PE32+ specific re-relocation fixup used to re-relocate the
  image into the EFI virtual space for runtime calls.

  @param  Reloc       The pointer to the relocation record.
  @param  Fixup       The pointer to the address to fix up.
  @param  FixupData   The pointer to a buffer to log the fixups.
  @param  Adjust      The offset to adjust the fixup.

  @return Status code.

**/
RETURN_STATUS
PeHotRelocateImageEx (
  IN UINT16      *Reloc,
  IN OUT CHAR8   *Fixup,
  IN OUT CHAR8   **FixupData,
  IN UINT64      Adjust
  )
{
  UINT64  *Fixup64;

  Fixup64 = (UINT64 *)Fixup;

  switch ((*Reloc) >> 12) {
  case EFI_IMAGE_REL_BASED_DIR64:
    *FixupData = ALIGN_POINTER (*FixupData, sizeof (UINT64));
    if (*(UINT64 *)(*FixupData) != ReadUnaligned64 (Fixup64)) {
      break;
    }
    WriteUnaligned64 (Fixup64, ReadUnaligned64 (Fixup64) + Adjust);
    *FixupData = *FixupData + sizeof (UINT64);
    break;

  default:
    DEBUG ((DEBUG_ERROR, "PeHotRelocateEx:unknown fixed type\n"));
    return RETURN_UNSUPPORTED;
  }

  return RETURN_SUCCESS;
}

