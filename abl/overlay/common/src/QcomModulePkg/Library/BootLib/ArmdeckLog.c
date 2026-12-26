/*
 * ARMDECK boot progress log. See Include/Library/ArmdeckLog.h.
 *
 * Everything here is best effort. Logging must never be the reason a boot
 * fails, so every operation checks for a usable pointer first and ignores
 * errors.
 *
 * Not derived from Qualcomm sources; see abl/README.md.
 */

#include <Uefi.h>
#include "AutoGen.h"
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/BlockIo.h>
#include <Library/ArmdeckSd.h>
#include <Library/ArmdeckDebugRing.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckFat.h>

/* 1 = logging enabled. Persisted so the choice survives a reboot. */
#define ARMDECK_LOG_CFG_VAR  L"ArmdeckLogCfg"
/* UINT64: low 32 bits = step, high 32 bits = status payload. */
#define ARMDECK_LOG_MARK_VAR L"ArmdeckMark"
/* Last formatted line, so it can be read back from the menu after a crash. */
#define ARMDECK_LOG_MSG_VAR  L"ArmdeckLastLog"
/* 1 = also write the in-RAM log to a file on the SD card. Persisted. */
#define ARMDECK_SDLOG_CFG_VAR L"ArmdeckSdLogCfg"
/* Multi-line kernel hand-off dump, shown on the System Info page. */

#define ARMDECK_LOG_LINE_MAX 240

STATIC BOOLEAN mLogEnabled = FALSE;
STATIC BOOLEAN mLogKnown = FALSE;
/* v305: 默认关闭 —— 写 SD 卡要拉起 SD 控制器并同步写 FAT，会拖慢每次开机，
 * 用户按需在设置页打开。设置页的值存在 misc（UEFI 变量重启后读不到），由
 * ArmdeckMenuLoadPersistedSettings() 调用 ArmdeckLogSetSdEnabled() 应用。 */
STATIC BOOLEAN mSdLogEnabled = FALSE;
STATIC BOOLEAN mSdLogKnown = FALSE;
/* Cleared right before ExitBootServices(): ConOut is not safe after that. */
STATIC BOOLEAN mConsoleUsable = TRUE;
/* Set while booting the kernel: writing NV variables right before
 * ExitBootServices() leaves UFS traffic in flight and makes the firmware
 * hang inside the call. Only the on-screen copy stays alive then.
 */
STATIC BOOLEAN mNvSilent = FALSE;
/* While mNvSilent is set the newest mark and line are kept in RAM instead of
 * being written; ArmdeckLogFlushNv() persists them afterwards. */
STATIC UINT64  mPendingMark = 0;
STATIC BOOLEAN mHasPendingMark = FALSE;
STATIC CHAR8   mPendingMsg[ARMDECK_LOG_LINE_MAX];
STATIC BOOLEAN mHasPendingMsg = FALSE;

/* v187: the full in-RAM log copy moved into BaseDebugLibSerialPort
 * (ArmdeckDebugRing.h) so it captures every DEBUG() line, not only the ones
 * that pass through ArmdeckLog(). ArmdeckLog() still reaches that buffer via
 * its own DEBUG() mirror inside ArmdeckLog(). */

STATIC CONST CHAR8 *mStepNames[ARMDECK_STEP_MAX] = {
    "none",
    "menu returned",
    "CFW attempt",
    "ESP attempt",
    "load image enter",
    "load image ok",
    "load image FAILED",
    "BootLinux enter",
    "cmdline done",
    "shutdown enter",
    "shutdown done (kernel next)",
    "gave up -> fastboot",
    "recovery path",
    "EBS retry loop",
    "EBS enter",
    "EBS flash done",
};

CONST CHAR8 *
ArmdeckStepName (IN UINT32 Step)
{
  if (Step >= ARMDECK_STEP_MAX) {
    return "?";
  }
  return mStepNames[Step];
}

VOID
ArmdeckLogEnsureInit (
  VOID
  )
{
  if (mLogKnown) {
    return;
  }
  mLogKnown = TRUE;

  /* Default is on until the persisted setting is applied.
   *
   * v51 deliberately ignored the persisted switch: with it off a failed boot
   * produced no console line at all, so the menu kept showing the milestone of
   * some much older attempt. v300 restores a real, reachable off-switch — but
   * the UEFI variable store does not survive a warm reset, so the value now
   * lives in the misc partition and is applied by
   * ArmdeckMenuLoadPersistedSettings() (right after UFS is up, before the menu
   * and before the auto-boot decision). Once applied, every later line and the
   * SD ring stay silent. Only lines printed before that early point still show. */
  mLogEnabled = TRUE;
  /* v194: keep the SD ring in sync from the very first line. */
  ArmdeckDebugRingSetEnabled (TRUE);
}

BOOLEAN
ArmdeckLogIsEnabled (
  VOID
  )
{
  ArmdeckLogEnsureInit ();
  return mLogEnabled;
}

VOID
ArmdeckLogSetEnabled (
  IN BOOLEAN Enabled
  )
{
  EFI_STATUS Status;
  UINT32     Value;

  mLogEnabled = Enabled;
  mLogKnown = TRUE;

  /* v381: 「调试日志」控制**控制台输出**；ring 采集 = 调试日志 ∨ SD日志，
   * 这样「日志写到SD卡」单独开着也能采集。 */
  ArmdeckDebugOutputSetEnabled (Enabled);
  ArmdeckDebugRingSetEnabled (Enabled || ArmdeckLogSdEnabled ());

  if (gRT == NULL) {
    return;
  }

#if ARMDECK_STRIP_MENU_IO
  return;
#endif

  Value = Enabled ? 1 : 0;
  Status = gRT->SetVariable (
      ARMDECK_LOG_CFG_VAR, &gQcomTokenSpaceGuid,
      EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
          EFI_VARIABLE_RUNTIME_ACCESS,
      sizeof (Value), &Value);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "ARMDECK: cannot persist boot log setting: %r\n",
            Status));
  }
}

/* v305: "write the log to the SD card" switch. The authoritative copy lives in
 * the misc partition (see ArmdeckMenuLoadPersistedSettings); this one is only a
 * best-effort NV mirror, which is why the value must survive being absent.
 * Defaults to off. */
STATIC VOID
ArmdeckSdLogEnsureInit (
  VOID
  )
{
  EFI_STATUS Status;
  UINT32     Value = 0;
  UINTN      Size = sizeof (Value);

  if (mSdLogKnown) {
    return;
  }
  mSdLogKnown = TRUE;

  if (gRT == NULL) {
    return;
  }

  Status = gRT->GetVariable (ARMDECK_SDLOG_CFG_VAR, &gQcomTokenSpaceGuid,
                             NULL, &Size, &Value);
  if (!EFI_ERROR (Status) && (Size == sizeof (Value))) {
    mSdLogEnabled = (Value != 0);
  }
}

BOOLEAN
ArmdeckLogSdEnabled (
  VOID
  )
{
  ArmdeckSdLogEnsureInit ();
  return mSdLogEnabled;
}

VOID
ArmdeckLogSetSdEnabled (
  IN BOOLEAN Enabled
  )
{
  EFI_STATUS Status;
  UINT32     Value;

  mSdLogEnabled = Enabled;
  mSdLogKnown = TRUE;

  /* v381: SD 开关也启用 ring 采集（= 调试日志 ∨ SD日志），与调试日志解耦。 */
  ArmdeckDebugRingSetEnabled (ArmdeckLogIsEnabled () || Enabled);

  if (gRT == NULL) {
    return;
  }

  Value = Enabled ? 1 : 0;
  Status = gRT->SetVariable (
      ARMDECK_SDLOG_CFG_VAR, &gQcomTokenSpaceGuid,
      EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
          EFI_VARIABLE_RUNTIME_ACCESS,
      sizeof (Value), &Value);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "ARMDECK: cannot persist SD log setting: %r\n",
            Status));
  }
}

VOID
ArmdeckLogMark (
  IN UINT32 Step,
  IN UINT64 Value
  )
{
  EFI_STATUS Status;
  UINT64     Mark;

  /* v51: the panel copy comes first and is never gated by the log switch, so a
   * boot that dies before its NV write still leaves the last milestone on the
   * screen for the next attempt to read off the panel. */
  if (mConsoleUsable) {
    ArmdeckLog ("[ABL] step %u: %a (0x%Lx)\n", Step, ArmdeckStepName (Step),
                Value);
  }

  /* ConOut is not safe once boot services are about to go away. Drop it after
   * the message above so the last visible line is the hand-off. */
  if (Step == ARMDECK_STEP_SHUTDOWN_ENTER) {
    mConsoleUsable = FALSE;
  }

  if (!ArmdeckLogIsEnabled () || (gRT == NULL)) {
    return;
  }

  if (!mNvSilent && !ARMDECK_STRIP_MENU_IO) {
    Mark = ((UINT64)Value << 32) | (UINT64)Step;
    Status = gRT->SetVariable (
        ARMDECK_LOG_MARK_VAR, &gQcomTokenSpaceGuid,
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
            EFI_VARIABLE_RUNTIME_ACCESS,
        sizeof (Mark), &Mark);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_WARN, "ARMDECK: cannot persist boot mark: %r\n", Status));
    }
  } else {
    mPendingMark = ((UINT64)Value << 32) | (UINT64)Step;
    mHasPendingMark = TRUE;
  }
}

/**
 * 把控制台留在屏幕上等待按键，用于 boot log 的收尾。

 * 菜单是 GOP 自绘的，一旦返回菜单就会重绘并盖掉 ConOut 上的 [ABL] 日志，
 * 所以加载 EFI 结束（不论成败）后先停在这里，让整段日志可读。轮询而非
 * WaitForEvent：本平台的 ConIn 可能不可用，不能用会阻塞的等待。

 * @param[in] Reason 收尾提示，例如 "esp: done"。
 * @param[in] MsTimeoutMs 最长等待毫秒数，0 表示不限。
 */
VOID
ArmdeckLog (
  IN CONST CHAR8 *Format,
  ...
  )
{
  CHAR8    Line[ARMDECK_LOG_LINE_MAX];
  CHAR16   Wide[ARMDECK_LOG_LINE_MAX];
  VA_LIST  Marker;
  UINTN    Len;

  /* v381: 「采集」与「控制台输出」分离。
   *  - ring 采集（尾部 DEBUG -> ArmdeckDebugRing）只要 ring 启用就做，这样
   *    「日志写到SD卡」单独开着也能拿到完整日志；
   *  - 面板镜像与 NV 副本只在「调试日志」开关打开时做。
   * 两者都关才直接返回。*/
  if (!ArmdeckLogIsEnabled () && !ArmdeckDebugRingEnabled ()) {
    return;
  }

  VA_START (Marker, Format);
  AsciiVSPrint (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);

  if (ArmdeckLogIsEnabled ()) {
    /* v51: mirror to the panel, so the boot is watchable live. This is the only
     * forensic channel that does not depend on the variable store being
     * writable. */
    if (mConsoleUsable && (gST != NULL) && (gST->ConOut != NULL)) {
      AsciiStrToUnicodeStrS (Line, Wide, ARMDECK_LOG_LINE_MAX);
      gST->ConOut->OutputString (gST->ConOut, Wide);
    }

    /* Remember the line so the menu can show it after a crash. */
    if ((gRT != NULL) && !mNvSilent && !ARMDECK_STRIP_MENU_IO) {
      Len = AsciiStrLen (Line);
      if (Len >= ARMDECK_LOG_LINE_MAX) {
        Len = ARMDECK_LOG_LINE_MAX - 1;
      }
      AsciiStrToUnicodeStrS (Line, Wide, ARMDECK_LOG_LINE_MAX);
      gRT->SetVariable (
          ARMDECK_LOG_MSG_VAR, &gQcomTokenSpaceGuid,
          EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
              EFI_VARIABLE_RUNTIME_ACCESS,
          (Len + 1) * sizeof (CHAR16), Wide);
    } else if (gRT != NULL) {
      AsciiStrCpyS (mPendingMsg, sizeof (mPendingMsg), Line);
      mHasPendingMsg = TRUE;
    }
  }

  /* ring 采集：只要 ring 启用就喂（DebugLib 内部按 mDebugRingEnabled 收录）。 */
  DEBUG ((EFI_D_INFO, "%a", Line));
}

VOID
ArmdeckLogNvSilent (
  IN BOOLEAN Silent
  )
{
  mNvSilent = Silent;
}

VOID
ArmdeckLogFlushNv (
  VOID
  )
{
  EFI_STATUS Status;
  CHAR16     Wide[ARMDECK_LOG_LINE_MAX];

  if (gRT == NULL) {
    return;
  }

  /* v49: deliberately NOT gated by ARMDECK_STRIP_MENU_IO. With the strip on,
   * ArmdeckLogMark()/ArmdeckLog() only fill mPendingMark/mPendingMsg, so this
   * is the one place a boot milestone ever reaches the store. It runs from
   * BootLinux() right before ExitBootServices(), where the UFS is idle. */
  if (mHasPendingMark) {
    Status = gRT->SetVariable (
        ARMDECK_LOG_MARK_VAR, &gQcomTokenSpaceGuid,
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
            EFI_VARIABLE_RUNTIME_ACCESS,
        sizeof (mPendingMark), &mPendingMark);
    if (!EFI_ERROR (Status)) {
      mHasPendingMark = FALSE;
    } else {
      DEBUG ((EFI_D_WARN, "ARMDECK: cannot flush boot mark: %r\n", Status));
    }
  }

  if (mHasPendingMsg) {
    AsciiStrToUnicodeStrS (mPendingMsg, Wide, ARMDECK_LOG_LINE_MAX);
    Status = gRT->SetVariable (
        ARMDECK_LOG_MSG_VAR, &gQcomTokenSpaceGuid,
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
            EFI_VARIABLE_RUNTIME_ACCESS,
        (AsciiStrLen (mPendingMsg) + 1) * sizeof (CHAR16), Wide);
    if (!EFI_ERROR (Status)) {
      mHasPendingMsg = FALSE;
    } else {
      DEBUG ((EFI_D_WARN, "ARMDECK: cannot flush boot line: %r\n", Status));
    }
  }
}

VOID
ArmdeckLogGetStatus (
  OUT UINT32 *Step,
  OUT UINT64 *Value,
  OUT CHAR8  *Message,
  IN  UINTN   MessageSize
  )
{
  EFI_STATUS Status;
  UINT64     Mark = 0;
  UINTN      Size = sizeof (Mark);
  CHAR16     Wide[ARMDECK_LOG_LINE_MAX];
  UINTN      WideSize = sizeof (Wide);

  if (Step != NULL) {
    *Step = ARMDECK_STEP_NONE;
  }
  if (Value != NULL) {
    *Value = 0;
  }
  if ((Message != NULL) && (MessageSize > 0)) {
    Message[0] = '\0';
  }

  if (gRT == NULL) {
    return;
  }

#if ARMDECK_STRIP_MENU_IO
  return;
#endif

  Status = gRT->GetVariable (ARMDECK_LOG_MARK_VAR, &gQcomTokenSpaceGuid, NULL,
                             &Size, &Mark);
  if (!EFI_ERROR (Status) && (Size == sizeof (Mark))) {
    if (Step != NULL) {
      *Step = (UINT32)(Mark & 0xFFFFFFFFu);
    }
    if (Value != NULL) {
      *Value = Mark >> 32;
    }
  }

  if ((Message != NULL) && (MessageSize > 0)) {
    ZeroMem (Wide, sizeof (Wide));
    Status = gRT->GetVariable (ARMDECK_LOG_MSG_VAR, &gQcomTokenSpaceGuid, NULL,
                               &WideSize, Wide);
    if (!EFI_ERROR (Status) && (Wide[0] != L'\0')) {
      UnicodeStrToAsciiStrS (Wide, Message, MessageSize);
    }
  }
}

/*
 * v184: mirror the RAM log to "ABLLOG.TXT" on the microSD card.
 *
 * The Android boot path never brings the SD controller up, so this performs the
 * RPMh rail power-up and ArmdeckSdBringUp() itself. It then walks every
 * SimpleFileSystem volume and picks the one whose DevicePath is an SD card (the
 * same classification the menu uses, with RemovableMedia as a fallback), and
 * rewrites the file with the current log. Every step is best effort: no card, an
 * unwritable volume or a read-only firmware FAT driver simply ends the dump.
 *
 * Runs before ExitBootServices(); the firmware FAT write is synchronous, so the
 * card is idle again by the time this returns.
 */
STATIC VOID
ArmdeckLogWriteSdNow (
  VOID
  )
{
  EFI_STATUS          Status;
  ARMDECK_FAT_VOLUME  Vol;
  UINT32              Written;
  UINT32              Power;
  UINTN               RingLen;
  CONST CHAR8         *RingBuf;

  RingLen = ArmdeckDebugRingLength ();
  RingBuf = ArmdeckDebugRingBuffer ();

  if ((RingLen == 0) || (RingBuf == NULL) || (gBS == NULL)) {
    return;
  }

  /* b365: 日志永远写到 SD —— 如果此前浏览 U 盘把 FAT 的 BlockIo 切到 U 盘，
   * 这里先切回 SD，别把 ABLLOG.TXT 写到 U 盘上。 */
  ArmdeckSdSetBlockIo (NULL);

  /* Bring up the SD stack: RPMh rails first, then the patched firmware driver.
   * When the menu already powered and bound the card, skip the cmd_db walk
   * (which reads the UFS partition table) and just reuse the saved handle. */
  /* RPMh 供电在 SM8750 上写 RSC 寄存器会黑屏，这里不再调用；卡上电量与
   * 固件驱动状态由 ArmdeckSdBringUp 负责。 */
  Power = 0;
  (VOID)ArmdeckSdBringUp ();

  /* v225: write through our own FAT instead of the firmware SimpleFileSystem
   * writer. The firmware FAT write driver is broken on this platform (it cannot
   * even read a subdirectory) and was observed to corrupt the card's FAT volume
   * -- the ESP stopped mounting on the host afterwards. ArmdeckFatWriteFile goes
   * straight through ArmdeckSdWriteBlocks, the same path the reader uses. */
  /* b48: 写到卡上**每一个** FAT 分区（不止探测到的第一个）—— 插到电脑上时
   * 无论哪个分区能被挂载，都能找到 ABLLOG.TXT。逐个用自研 FAT 试挂载。 */
  if (mSdXblBlockIo == NULL) {
    DEBUG ((EFI_D_WARN, "ArmdeckLogDumpToSd: no SD block io (p=0x%x)\n",
            Power));
    return;
  }

  {
    UINT32  Lbas[16];
    UINT32  LbaCount;
    UINT32  Li;

    LbaCount = ArmdeckSdCollectPartLbas (mSdXblBlockIo, Lbas,
                                         ARRAY_SIZE (Lbas));
    for (Li = 0; Li < LbaCount; Li++) {
      if (EFI_ERROR (ArmdeckFatMount (0, Lbas[Li], &Vol))) {
        continue;
      }
      Written = 0;
      Status  = ArmdeckFatWriteFile (0, &Vol, "ABLLOG.TXT", RingBuf,
                                     (UINT32)RingLen, &Written);
      DEBUG ((EFI_D_INFO,
              "ArmdeckLogDumpToSd(fat): lba=%u %u/%u bytes, %r (p=0x%x)\n",
              Lbas[Li], Written, (UINT32)RingLen, Status, Power));
    }

    /* 没有分区表（裸 FAT 卡）时退回探测到的单个 FAT LBA。 */
    if ((LbaCount == 0) && (mSdXblFatLba != 0) &&
        !EFI_ERROR (ArmdeckFatMount (0, mSdXblFatLba, &Vol))) {
      Written = 0;
      Status  = ArmdeckFatWriteFile (0, &Vol, "ABLLOG.TXT", RingBuf,
                                     (UINT32)RingLen, &Written);
      DEBUG ((EFI_D_INFO,
              "ArmdeckLogDumpToSd(fat): raw lba=%u %u/%u bytes, %r\n",
              mSdXblFatLba, Written, (UINT32)RingLen, Status));
    }
  }
}

VOID
ArmdeckLogDumpToSd (
  VOID
  )
{
  /* v194: only run when the "log to SD card" switch is on. */
  if (!ArmdeckLogSdEnabled ()) {
    return;
  }

  ArmdeckLogWriteSdNow ();
}

