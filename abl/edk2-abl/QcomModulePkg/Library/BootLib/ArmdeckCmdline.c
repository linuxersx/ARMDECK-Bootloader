/** @file
  cmdline.txt + cmdline-append.txt from the CFW volume (FUN_00030cd0,
  8 KiB, strings u"cmdline.txt" / u"cmdline-append.txt").

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/SimpleFileSystem.h>

#define ARMDECK_CMDLINE_MAX  8192U

STATIC CHAR8 mArmdeckCmdlineTxt[ARMDECK_CMDLINE_MAX];
STATIC CHAR8 mArmdeckCmdlineAppend[ARMDECK_CMDLINE_MAX];
STATIC BOOLEAN mArmdeckCmdlineLoaded = FALSE;




STATIC BOOLEAN
ArmdeckIsAndroidToken (
  IN CONST CHAR8 *Tok
  )
{
  return (AsciiStrnCmp (Tok, "androidboot.", 12) == 0) ||
         (AsciiStrnCmp (Tok, "silent_boot.mode=", 17) == 0) ||
         (AsciiStrnCmp (Tok, "mem.drv.", 8) == 0) ||
         (AsciiStrnCmp (Tok, "display0=", 9) == 0);
}

VOID
ArmdeckStripAndroidCmdline (
  IN OUT CHAR8 **FinalCmdLine
  )
{
  CHAR8  *Src;
  CHAR8  *Dst;
  CHAR8  *Tok;
  CHAR8  *End;
  UINTN   Len;
  UINTN   Out;

  if (!gArmdeckLinuxBoot) {
    return;
  }
  if ((FinalCmdLine == NULL) || (*FinalCmdLine == NULL)) {
    return;
  }

  Src = *FinalCmdLine;
  Len = AsciiStrLen (Src);
  Dst = AllocateZeroPool (Len + 2);
  if (Dst == NULL) {
    return;
  }

  Out = 0;
  Tok = Src;
  while (*Tok != '\0') {
    while (*Tok == ' ') {
      Tok++;
    }
    if (*Tok == '\0') {
      break;
    }
    End = Tok;
    while ((*End != '\0') && (*End != ' ')) {
      End++;
    }

    if (!ArmdeckIsAndroidToken (Tok)) {
      if (Out > 0) {
        Dst[Out++] = ' ';
      }
      CopyMem (Dst + Out, Tok, (UINTN)(End - Tok));
      Out += (UINTN)(End - Tok);
    }

    Tok = End;
  }
  Dst[Out] = '\0';

  FreePool (Src);
  *FinalCmdLine = Dst;
}
