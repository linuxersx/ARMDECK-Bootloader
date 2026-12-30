/** @file
  Armdeck generic ABL debug backend (fastboot OEM command bridge).

  Extensible command table used by fastboot `oem armdeck-dbg <cmd> [args]`.
  Each handler prints key=value lines through the supplied output callback.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef __ARMDECK_DEBUG_H__
#define __ARMDECK_DEBUG_H__

#include <Uefi.h>

typedef
VOID
(*ARMDECK_DEBUG_OUT) (
  IN CONST CHAR8  *Line
  );

/**
  Execute one debug command line (after the fastboot command prefix).

  @param[in] CommandLine  Command and arguments, e.g. "rd 0x89c068 4".
  @param[in] Out          Line output callback (adds INFO routing / newline).
  @retval TRUE            Command recognized and executed successfully.
  @retval FALSE           Unknown command or invalid arguments.
**/
BOOLEAN
ArmdeckDebugExec (
  IN CONST CHAR8       *CommandLine,
  IN ARMDECK_DEBUG_OUT  Out
  );

#endif /* __ARMDECK_DEBUG_H__ */
