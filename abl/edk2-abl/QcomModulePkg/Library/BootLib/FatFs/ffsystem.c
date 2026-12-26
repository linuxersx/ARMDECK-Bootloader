/** @file
  FatFs 的可选系统钩子：LFN=3 需要堆分配。

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/MemoryAllocationLib.h>

#include "ff.h"

void *
ff_memalloc (
  UINT  msize
  )
{
  if (msize == 0) {
    return NULL;
  }

  return AllocatePool ((UINTN)msize);
}

void
ff_memfree (
  void  *mblock
  )
{
  if (mblock != NULL) {
    FreePool (mblock);
  }
}
