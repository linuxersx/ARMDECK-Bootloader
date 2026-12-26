#ifndef ARMDECK_DEBUG_RING_H_
#define ARMDECK_DEBUG_RING_H_

#include <Uefi.h>

/*
 * In-RAM copy of every DEBUG() line, kept by BaseDebugLibSerialPort.
 *
 * The panel only ever shows the ArmdeckLog() lines, and the UEFI variable only
 * keeps the newest one. This buffer captures the full DEBUG() stream instead
 * (INFO/WARN/ERROR, as allowed by PcdFixedDebugPrintErrorLevel), so the whole
 * boot log can be mirrored to the microSD card before the kernel hand-off.
 *
 * The producer lives in DebugLib; ArmdeckLogDumpToSd() consumes it.
 */

CONST CHAR8 *
ArmdeckDebugRingBuffer (
  VOID
  );

UINTN
ArmdeckDebugRingLength (
  VOID
  );

BOOLEAN
ArmdeckDebugRingFull (
  VOID
  );

/*
 * Enable/disable capture. The debug-log switch in the boot menu drives this so
 * that turning logging off stops the SD log filling up too. Defaults to
 * enabled.
 */
VOID
ArmdeckDebugRingSetEnabled (
  IN BOOLEAN Enabled
  );

BOOLEAN
ArmdeckDebugRingEnabled (
  VOID
  );

/*
 * v381: 调试输出的**控制台**开关（独立于 ring 采集）。「调试日志」开关驱动它；
 * 关闭时只压掉 INFO/VERBOSE 的 DEBUG 输出，ERROR 始终保留。
 */
VOID
ArmdeckDebugOutputSetEnabled (
  IN BOOLEAN Enabled
  );

BOOLEAN
ArmdeckDebugOutputEnabled (
  VOID
  );

/*
 * 图形日志钩子：每条通过的 DEBUG 输出都会调用它（参数是 ErrorLevel 和原始
 * 文本）。由 BootLib 的图形启动日志注册；DebugLib 不依赖 BootLib。
 * 传 NULL 注销。
 */
typedef
VOID
(*ARMDECK_DEBUG_CONSOLE_HOOK) (
  IN UINTN         ErrorLevel,
  IN CONST CHAR8  *Text
  );

VOID
ArmdeckDebugSetConsoleHook (
  IN ARMDECK_DEBUG_CONSOLE_HOOK  Hook
  );

#endif /* ARMDECK_DEBUG_RING_H_ */
