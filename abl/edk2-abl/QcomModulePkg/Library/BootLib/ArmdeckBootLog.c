/** @file
  「正在启动」卡片式日志页。样式对齐 LK 的加载提示页，不再使用全屏黑底
  文本控制台。

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/ArmdeckBootLog.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckDebugRing.h>
#include <Library/ArmdeckUiRender.h>

#define LOG_LINES        128
#define LOG_LINE_LEN     200
#define LOG_SEED_BYTES   8192
#define LOG_DRAW_MS      120
#define LOG_VIEW_MAX     8

STATIC CHAR8    mLine[LOG_LINES][LOG_LINE_LEN];
STATIC UINT32   mLineLevel[LOG_LINES];
STATIC UINT32   mLineNext;
STATIC UINT32   mLineCount;

STATIC CHAR8    mPartial[LOG_LINE_LEN];
STATIC UINT32   mPartialLen;
STATIC UINT32   mPartialLevel;

STATIC CHAR8    mEntryLabel[80];
STATIC CHAR8    mLoading[96];
STATIC CHAR8    mFailText[160];
STATIC BOOLEAN  mFailMode;
STATIC BOOLEAN  mShowLogs;
STATIC UINT32   mProgress;
STATIC BOOLEAN  mActive;
STATIC BOOLEAN  mInRedraw;

STATIC UINT32   mWidth;
STATIC UINT32   mHeight;
STATIC INT32    mCardX;
STATIC INT32    mCardY;
STATIC INT32    mCardW;
STATIC INT32    mCardH;
STATIC INT32    mLoadingY;
STATIC INT32    mProgressY;
STATIC INT32    mLogTop;
STATIC INT32    mLogPitch;
STATIC UINT32   mLogVisible;
STATIC UINT64   mLastDraw;

/* ---------------------------------------------------------------- state */

STATIC VOID
LogResetRing (
  VOID
  )
{
  mLineNext   = 0;
  mLineCount  = 0;
  mPartialLen = 0;
  mFailMode   = FALSE;
  mFailText[0] = '\0';
}

STATIC VOID
LogPushLine (
  IN CONST CHAR8  *Line,
  IN UINT32       Level
  )
{
  if (Line == NULL) {
    return;
  }

  AsciiStrnCpyS (mLine[mLineNext], LOG_LINE_LEN, Line, LOG_LINE_LEN - 1);
  mLineLevel[mLineNext] = Level;
  mLineNext = (mLineNext + 1) % LOG_LINES;
  if (mLineCount < LOG_LINES) {
    mLineCount++;
  }
}

STATIC VOID
LogFlushPartial (
  VOID
  )
{
  mPartial[mPartialLen] = '\0';
  LogPushLine (mPartial, mPartialLevel);
  mPartialLen = 0;
}

STATIC VOID
LogAppendText (
  IN UINT32       Level,
  IN CONST CHAR8  *Text
  )
{
  CONST CHAR8 *P;

  if (Text == NULL) {
    return;
  }

  mPartialLevel = Level;
  for (P = Text; *P != '\0'; P++) {
    CHAR8 Ch = *P;

    if (Ch == '\r') {
      continue;
    }
    if (Ch == '\n') {
      LogFlushPartial ();
      continue;
    }
    if ((Ch == '\t') || ((Ch < 0x20) || (Ch >= 0x7F))) {
      Ch = ' ';
    }
    if (mPartialLen + 1 >= LOG_LINE_LEN) {
      LogFlushPartial ();
    }
    mPartial[mPartialLen++] = Ch;
  }
}

/* --------------------------------------------------------------- layout */

STATIC VOID
LogRecalcLayout (
  VOID
  )
{
  mCardX = 40;
  mCardY = 150;
  mCardW = (INT32)mWidth - 80;
  mCardH = (INT32)mHeight - mCardY - 80;
  if (mCardW < 120) {
    mCardW = (INT32)mWidth - 40;
    mCardX = 20;
  }
  if (mCardH < 120) {
    mCardH = (INT32)mHeight - mCardY - 20;
  }

  mLoadingY  = mCardY + 22;
  mProgressY = mLoadingY + 30 + 12;
  mLogTop    = mProgressY + 14 + 14;
  mLogPitch  = 36;

  if (mCardH > (mLogTop - mCardY) + 40) {
    mLogVisible = (UINT32)((mCardY + mCardH - 20 - mLogTop) / mLogPitch);
  } else {
    mLogVisible = 0;
  }
  if (mLogVisible > LOG_VIEW_MAX) {
    mLogVisible = LOG_VIEW_MAX;
  }
}

/* --------------------------------------------------------------- paint */

STATIC UINT32
LogLineColor (
  IN UINT32  Level
  )
{
  if ((Level & DEBUG_ERROR) != 0) {
    return ARMDECK_UI_RED;
  }
  if ((Level & DEBUG_WARN) != 0) {
    return ARMDECK_UI_YELLOW;
  }
  return ARMDECK_UI_TEXT;
}

STATIC VOID
LogPaintOne (
  IN INT32        Y,
  IN CONST CHAR8  *Text,
  IN UINT32       Color
  )
{
  CHAR8  Clip[LOG_LINE_LEN + 4];

  if (Text == NULL) {
    return;
  }
  if (ArmdeckUiTextWidth (ARMDECK_UI_PX_BODY, Text) <=
      (UINT32)(mCardW - 48)) {
    ArmdeckUiClip (Text, ARMDECK_UI_PX_BODY, (UINT32)(mCardW - 48), Clip,
                   sizeof (Clip));
  } else {
    ArmdeckUiClip (Text, ARMDECK_UI_PX_BODY, (UINT32)(mCardW - 48), Clip,
                   sizeof (Clip));
  }
  ArmdeckUiText (mCardX + 24, Y, ARMDECK_UI_PX_BODY, Color, Clip);
}

STATIC VOID
LogDrawHeader (
  VOID
  )
{
  CONST CHAR8 *Label = (mEntryLabel[0] != '\0') ? mEntryLabel : "准备启动…";
  UINT32       TitleW;
  UINT32       LabelW;
  INT32        X;

  ArmdeckUiVGradient (0, 0, (INT32)mWidth, 128, ARMDECK_UI_HDR_TOP,
                      ARMDECK_UI_HDR_BOT, 8);

  /* Picker / Recovery 风格：居中标题 + 短强调下划线 + 居中条目名。 */
  TitleW = ArmdeckUiTextWidth (ARMDECK_UI_PX_TITLE, "正在启动");
  X = ((INT32)mWidth - (INT32)TitleW) / 2;
  if (X < 24) {
    X = 24;
  }
  ArmdeckUiText (X, 16, ARMDECK_UI_PX_TITLE, ARMDECK_UI_TEXT, "正在启动");

  ArmdeckUiRoundRect (((INT32)mWidth - 84) / 2, 62, 84, 5, 2,
                      ARMDECK_UI_ACCENT);

  LabelW = ArmdeckUiTextWidth (ARMDECK_UI_PX_BODY, Label);
  X = ((INT32)mWidth - (INT32)LabelW) / 2;
  if (X < 24) {
    X = 24;
  }
  ArmdeckUiText (X, 78, ARMDECK_UI_PX_BODY,
                 (mEntryLabel[0] != '\0') ? ARMDECK_UI_TEXT
                                           : ARMDECK_UI_MUTED,
                 Label);
}

STATIC VOID
LogDrawFooter (
  VOID
  )
{
  ArmdeckUiFillRect (0, (INT32)mHeight - 64, (INT32)mWidth, 64,
                     ARMDECK_UI_FTR);
  ArmdeckUiFillRect (0, (INT32)mHeight - 64, (INT32)mWidth, 1,
                     ARMDECK_UI_EDGE);
  ArmdeckUiText (24, (INT32)mHeight - 56, ARMDECK_UI_PX_BODY,
                 mFailMode ? ARMDECK_UI_RED : ARMDECK_UI_MUTED,
                 mFailMode ? "启动失败，3 秒后返回菜单"
                           : "电源键 强制重启");
  ArmdeckUiTextRight ((INT32)mWidth - 24, (INT32)mHeight - 56,
                      ARMDECK_UI_PX_BODY,
                      mShowLogs ? ARMDECK_UI_GREEN : ARMDECK_UI_MUTED,
                      mShowLogs ? "调试：开" : "调试：关");
}

STATIC VOID
LogDrawCard (
  VOID
  )
{
  ArmdeckUiCard (mCardX, mCardY, mCardW, mCardH);
  ArmdeckUiRoundRect (mCardX + 2, mCardY + 2, mCardW - 4, mCardH - 4,
                      (ARMDECK_UI_RADIUS > 2) ? (ARMDECK_UI_RADIUS - 2) : 0,
                      ARMDECK_UI_PANEL);
}

STATIC VOID
LogDrawChrome (
  VOID
  );

STATIC VOID
LogDrawProgress (
  VOID
  )
{
  INT32  X;
  INT32  W;
  INT32  Fill;

  if (!mActive) {
    return;
  }

  X = mCardX + 24;
  W = mCardW - 48;
  if (W <= 8) {
    return;
  }

  ArmdeckUiRoundRect (X, mProgressY, W, 14, 7, ARMDECK_UI_EDGE);

  Fill = (INT32)(((UINT64)W * mProgress) / 100);
  if (Fill >= 6) {
    ArmdeckUiRoundRect (X, mProgressY, Fill, 14, 7, ARMDECK_UI_ACCENT);
  }
}

STATIC VOID
LogDrawBody (
  VOID
  )
{
  UINT32 Count;
  UINT32 Start;
  UINT32 i;

  UINT32 W = 0;
  UINT32 H = 0;

  if (!mActive) {
    return;
  }

  /* 每次重画都重新读设置，避免页面在开关切换后仍沿用旧的 mShowLogs。 */
  mShowLogs = ArmdeckLogIsEnabled ();

  /* GopRotateDisable 等会改变实际方向；尺寸变了就按新分辨率重排整页。 */
  ArmdeckGetDisplayResolution (&W, &H);
  if ((W != 0) && (H != 0) && ((W != mWidth) || (H != mHeight))) {
    mWidth  = W;
    mHeight = H;
    LogRecalcLayout ();
    LogDrawChrome ();
  }

  mInRedraw = TRUE;

  /* 只清卡片内部，保留圆角/边框/标题栏/底栏。 */
  ArmdeckUiRoundRect (mCardX + 2, mCardY + 2, mCardW - 4, mCardH - 4,
                      (ARMDECK_UI_RADIUS > 2) ? (ARMDECK_UI_RADIUS - 2) : 0,
                      ARMDECK_UI_PANEL);

  ArmdeckUiText (mCardX + 24, mLoadingY, ARMDECK_UI_PX_BODY, ARMDECK_UI_CYAN,
                 (mLoading[0] != '\0') ? mLoading : "正在启动…");

  LogDrawProgress ();

  Count = 0;
  if (mShowLogs) {
    Count = (mLineCount < mLogVisible) ? mLineCount : mLogVisible;
    Start = (mLineNext + LOG_LINES - Count) % LOG_LINES;
    for (i = 0; i < Count; i++) {
      UINT32 Index = (Start + i) % LOG_LINES;
      LogPaintOne (mLogTop + (INT32)(i * mLogPitch), mLine[Index],
                   LogLineColor (mLineLevel[Index]));
    }
  } else {
    ArmdeckUiText (mCardX + 24, mLogTop, ARMDECK_UI_PX_BODY,
                   ARMDECK_UI_MUTED, "正在启动，请稍候...");
  }

  if (mFailMode && (mFailText[0] != '\0')) {
    CHAR8  Clip[sizeof (mFailText) + 4];
    INT32  FailY = mLogTop + (INT32)(Count * mLogPitch) + 4;

    ArmdeckUiClip (mFailText, ARMDECK_UI_PX_BODY, (UINT32)(mCardW - 48), Clip,
                   sizeof (Clip));
    ArmdeckUiText (mCardX + 24, FailY, ARMDECK_UI_PX_BODY, ARMDECK_UI_RED,
                   Clip);
  }

  mLastDraw = GetTimerCountms ();
  mInRedraw = FALSE;
}

STATIC VOID
LogDrawChrome (
  VOID
  )
{
  mInRedraw = TRUE;
  ArmdeckUiFillRect (0, 0, (INT32)mWidth, (INT32)mHeight, ARMDECK_UI_BG);
  LogDrawHeader ();
  LogDrawCard ();
  LogDrawFooter ();
  mInRedraw = FALSE;
}

/* --------------------------------------------------------------- hooks */

VOID
ArmdeckBootLogDebugHook (
  IN UINTN         ErrorLevel,
  IN CONST CHAR8  *Text
  )
{
  if ((!mActive) || (!mShowLogs) || (!ArmdeckLogIsEnabled ()) ||
      (Text == NULL) || mInRedraw) {
    return;
  }

  LogAppendText ((UINT32)ErrorLevel, Text);

  if (mLineCount == 0) {
    return;
  }
  if ((GetTimerCountms () - mLastDraw) >= LOG_DRAW_MS) {
    LogDrawBody ();
  }
}

STATIC VOID
LogSeedFromRing (
  VOID
  )
{
  CONST CHAR8  *Buf;
  UINTN         Len;
  UINTN         Start;
  UINTN         i;
  CHAR8         Line[LOG_LINE_LEN];
  UINTN         Used;
  BOOLEAN       SkipFirst;

  Buf = ArmdeckDebugRingBuffer ();
  Len = ArmdeckDebugRingLength ();
  if ((Buf == NULL) || (Len == 0)) {
    return;
  }

  Start = (Len > LOG_SEED_BYTES) ? (Len - LOG_SEED_BYTES) : 0;
  SkipFirst = (Start != 0);
  Used = 0;

  for (i = Start; i < Len; i++) {
    CHAR8 Ch = Buf[i];

    if (Ch == '\r') {
      continue;
    }
    if (Ch == '\n') {
      if (SkipFirst) {
        SkipFirst = FALSE;
        Used = 0;
        continue;
      }
      Line[Used] = '\0';
      LogPushLine (Line, 0);
      Used = 0;
      continue;
    }
    if (SkipFirst) {
      continue;
    }
    if ((Ch == '\t') || ((Ch < 0x20) || (Ch >= 0x7F))) {
      Ch = ' ';
    }
    if (Used + 1 < LOG_LINE_LEN) {
      Line[Used++] = Ch;
    }
  }

  if (!SkipFirst && (Used != 0)) {
    Line[Used] = '\0';
    LogPushLine (Line, 0);
  }
}

/* ---------------------------------------------------------------- API */

VOID
ArmdeckBootLogBegin (
  IN CONST CHAR8  *EntryLabel,
  IN CONST CHAR8  *LoadingText
  )
{
  UINT32 W = 0;
  UINT32 H = 0;

  ArmdeckGetDisplayResolution (&W, &H);
  if ((W == 0) || (H == 0)) {
    return;
  }

  if (LoadingText != NULL) {
    AsciiStrnCpyS (mLoading, sizeof (mLoading), LoadingText,
                   sizeof (mLoading) - 1);
  } else if (mLoading[0] == '\0') {
    AsciiStrCpyS (mLoading, sizeof (mLoading), "正在启动…");
  }
  if (EntryLabel != NULL) {
    AsciiStrnCpyS (mEntryLabel, sizeof (mEntryLabel), EntryLabel,
                   sizeof (mEntryLabel) - 1);
  } else {
    mEntryLabel[0] = '\0';
  }

  if (mActive) {
    /* 已经在日志页：只更新头栏与正文。 */
    mShowLogs = ArmdeckLogIsEnabled ();
    ArmdeckDebugSetConsoleHook (mShowLogs ? ArmdeckBootLogDebugHook : NULL);
    if ((W != mWidth) || (H != mHeight)) {
      mWidth  = W;
      mHeight = H;
      LogRecalcLayout ();
      LogDrawChrome ();
    } else {
      ArmdeckUiFillRect (0, 0, (INT32)mWidth, 128, ARMDECK_UI_BG);
      LogDrawHeader ();
    }
    LogDrawFooter ();
    LogDrawBody ();
    return;
  }

  mWidth  = W;
  mHeight = H;
  LogRecalcLayout ();
  if (mLogVisible == 0) {
    return;
  }

  mShowLogs = ArmdeckLogIsEnabled ();
  mProgress = 0;
  LogResetRing ();
  if (mShowLogs) {
    LogSeedFromRing ();
  }

  mActive   = TRUE;
  mInRedraw = FALSE;
  LogDrawChrome ();
  LogDrawBody ();
  ArmdeckDebugSetConsoleHook (mShowLogs ? ArmdeckBootLogDebugHook : NULL);
}

VOID
ArmdeckBootLogProgress (
  IN UINT32        Percent,
  IN CONST CHAR8  *Text
  )
{
  if (Percent > 100) {
    Percent = 100;
  }
  mProgress = Percent;

  if (Text != NULL) {
    AsciiStrnCpyS (mLoading, sizeof (mLoading), Text,
                   sizeof (mLoading) - 1);
  }

  if (mActive) {
    LogDrawBody ();
  }
}

VOID
ArmdeckBootLogFail (
  IN CONST CHAR8  *Reason
  )
{
  if (!mActive) {
    return;
  }

  mFailMode = TRUE;

  mFailText[0] = '\0';
  if (Reason != NULL) {
    UINTN  i;
    UINTN  n;

    n = AsciiStrLen (Reason);
    if (n >= sizeof (mFailText)) {
      n = sizeof (mFailText) - 1;
    }
    for (i = 0; i < n; i++) {
      CHAR8 Ch = Reason[i];
      if ((Ch == '\r') || (Ch == '\n')) {
        Ch = ' ';
      }
      mFailText[i] = Ch;
    }
    mFailText[n] = '\0';
  }

  LogDrawFooter ();
  LogDrawBody ();
}

VOID
ArmdeckBootLogDisable (
  VOID
  )
{
  if (!mActive) {
    return;
  }

  ArmdeckDebugSetConsoleHook (NULL);
  mActive     = FALSE;
  mPartialLen = 0;
  mFailMode   = FALSE;
  mShowLogs   = FALSE;
  mProgress   = 0;
  mFailText[0] = '\0';
  mEntryLabel[0] = '\0';
  mLoading[0]    = '\0';
}

BOOLEAN
ArmdeckBootLogActive (
  VOID
  )
{
  return mActive;
}
