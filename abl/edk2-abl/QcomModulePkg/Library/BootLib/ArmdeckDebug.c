/** @file
  Armdeck generic ABL debug backend.

  Registered commands are reachable from fastboot:
    fastboot oem armdeck-dbg <cmd> [args...]

  Design goals:
    - generic (system info, memory/MMIO, GPIO, UEFI vars, partitions, logs,
      gamepad snapshot and more), not tied to one subsystem;
    - extensible: add a handler to mDebugCmds[] and nothing else changes;
    - safe line output: callers can route lines to fastboot INFO, serial, etc.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include "AutoGen.h"
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PrintLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/Board.h>
#include <Library/DeviceInfo.h>
#include <Library/ArmdeckDebug.h>
#include <Library/ArmdeckDebugRing.h>
#include <Library/ArmdeckGamepad.h>
#include <Library/ArmdeckBootEntries.h>
#include <Library/ArmdeckInfo.h>
#include <Library/ArmdeckModel.h>
#include <Library/ArmdeckPcie.h>
#include <Library/ArmdeckLog.h>
#include <Library/PartitionTableUpdate.h>
#include <Protocol/BlockIo.h>
#include <libfdt.h>

#define DBG_TLMM_BASE       0x0F100000UL
#define DBG_TLMM_STRIDE     0x1000U
#define DBG_TLMM_IO_OFF     0x4U
#define DBG_TLMM_MUX_MASK   (0xFU << 2)
#define DBG_TLMM_OE         BIT9
#define DBG_TLMM_OUT        BIT1
#define DBG_TLMM_PULL_MASK  0x3U
#define DBG_TLMM_DRV_MASK   (0x7U << 6)

#define DBG_MAX_RD_COUNT    64U
#define DBG_MAX_RB_LEN      128U
#define DBG_MAX_WB_LEN      64U

STATIC CONST EFI_GUID mDbgDefaultVarGuid = {
  0x882f8c2b, 0x9646, 0x435f,
  { 0x8d, 0xe5, 0xf2, 0x08, 0xff, 0x80, 0xc1, 0xbd }
};

typedef struct {
  CONST CHAR8 *Name;
  UINT32       Addr;
} DBG_REG;

STATIC CONST DBG_REG mDbgRegs[] = {
  { "tlmm83",      0x0F153000 },
  { "tlmm85",      0x0F155000 },
  { "tlmm30",      0x0F11E000 },
  { "tlmm31",      0x0F11F000 },
  { "tlmm83_io",   0x0F153004 },
  { "tlmm85_io",   0x0F155004 },
  { "tlmm30_io",   0x0F11E004 },
  { "tlmm31_io",   0x0F11F004 },
  { "geni_base",   0x0089C000 },
  { "geni_status", 0x0089C040 },
  { "geni_fwrev",  0x0089C068 },
  { "geni_mcmd",   0x0089C600 },
  { "geni_mirq",   0x0089C610 },
  { "geni_sirq",   0x0089C640 },
  { "geni_txstat", 0x0089C800 },
  { "geni_rxstat", 0x0089C804 },
  { "geni_hw0",    0x0089CE24 },
  { "geni_hw1",    0x0089CE28 },
  { "geni_irqen",  0x0089CE1C },
  { "qup2_hw",     0x008C0004 },
  { "gcc_vote",    0x00152010 },
  { "gcc_rcg",     0x002E8B8 },
};

typedef BOOLEAN (*DBG_HANDLER) (IN OUT CONST CHAR8 **Cursor,
                                IN ARMDECK_DEBUG_OUT Out);

typedef struct {
  CONST CHAR8 *Name;
  CONST CHAR8 *Help;
  DBG_HANDLER  Handler;
} DBG_CMD;

STATIC VOID
DbgOut (
  IN ARMDECK_DEBUG_OUT  Out,
  IN CONST CHAR8       *Fmt,
  ...
  )
{
  CHAR8   Line[256];
  VA_LIST Marker;

  if ((Out == NULL) || (Fmt == NULL)) {
    return;
  }
  VA_START (Marker, Fmt);
  AsciiVSPrint (Line, sizeof (Line), Fmt, Marker);
  VA_END (Marker);
  Out (Line);
}

STATIC BOOLEAN
DbgNextToken (
  IN OUT CONST CHAR8  **Cursor,
  OUT    CHAR8         *Tok,
  IN     UINTN          Size
  )
{
  CONST CHAR8 *P;
  UINTN        n = 0;

  if ((Cursor == NULL) || (*Cursor == NULL) || (Tok == NULL) || (Size == 0)) {
    return FALSE;
  }
  P = *Cursor;
  while (*P == ' ') {
    P++;
  }
  if (*P == '\0') {
    *Cursor = P;
    Tok[0] = '\0';
    return FALSE;
  }
  while ((*P != '\0') && (*P != ' ')) {
    if ((n + 1) < Size) {
      Tok[n++] = *P;
    }
    P++;
  }
  Tok[n] = '\0';
  *Cursor = P;
  return TRUE;
}

STATIC INTN
DbgHexDigit (
  IN CHAR8  C
  )
{
  if ((C >= '0') && (C <= '9')) {
    return (INTN)(C - '0');
  }
  if ((C >= 'a') && (C <= 'f')) {
    return (INTN)(C - 'a' + 10);
  }
  if ((C >= 'A') && (C <= 'F')) {
    return (INTN)(C - 'A' + 10);
  }
  return -1;
}

STATIC BOOLEAN
DbgParseHex (
  IN  CONST CHAR8  *S,
  OUT UINT32       *Out
  )
{
  UINT64 V = 0;
  UINTN  Digits = 0;
  INTN   D;

  if ((S == NULL) || (Out == NULL)) {
    return FALSE;
  }
  if ((S[0] == '0') && ((S[1] == 'x') || (S[1] == 'X'))) {
    S += 2;
  }
  if (*S == '\0') {
    return FALSE;
  }
  while (*S != '\0') {
    D = DbgHexDigit (*S);
    if (D < 0) {
      return FALSE;
    }
    V = (V << 4) | (UINT64)D;
    Digits++;
    if (Digits > 8) {
      return FALSE;
    }
    S++;
  }
  *Out = (UINT32)V;
  return TRUE;
}

STATIC BOOLEAN
DbgParseDec (
  IN  CONST CHAR8  *S,
  OUT UINT32       *Out
  )
{
  UINT64 V = 0;

  if ((S == NULL) || (Out == NULL) || (*S == '\0')) {
    return FALSE;
  }
  if ((S[0] == '0') && ((S[1] == 'x') || (S[1] == 'X'))) {
    return DbgParseHex (S, Out);
  }
  while (*S != '\0') {
    if ((*S < '0') || (*S > '9')) {
      return FALSE;
    }
    V = V * 10 + (UINT64)(*S - '0');
    if (V > 0xFFFFFFFFULL) {
      return FALSE;
    }
    S++;
  }
  *Out = (UINT32)V;
  return TRUE;
}

STATIC BOOLEAN
DbgResolveAddr (
  IN  CONST CHAR8  *Tok,
  OUT UINT32       *Addr
  )
{
  UINTN i;

  if (DbgParseHex (Tok, Addr)) {
    return TRUE;
  }
  for (i = 0; i < ARRAY_SIZE (mDbgRegs); i++) {
    if (AsciiStrCmp (Tok, mDbgRegs[i].Name) == 0) {
      *Addr = mDbgRegs[i].Addr;
      return TRUE;
    }
  }
  return FALSE;
}

STATIC BOOLEAN
DbgContains (
  IN CONST CHAR8  *Haystack,
  IN CONST CHAR8  *Needle
  )
{
  UINTN NeedleLen;

  if ((Needle == NULL) || (*Needle == '\0')) {
    return TRUE;
  }
  NeedleLen = AsciiStrLen (Needle);
  while ((Haystack != NULL) && (*Haystack != '\0')) {
    if (AsciiStrnCmp (Haystack, Needle, NeedleLen) == 0) {
      return TRUE;
    }
    Haystack++;
  }
  return FALSE;
}

STATIC VOID
DbgEmitChunked (
  IN ARMDECK_DEBUG_OUT  Out,
  IN CONST CHAR8       *Text,
  IN UINTN              Len
  )
{
  CHAR8 Chunk[56];
  UINTN Pos = 0;

  if ((Out == NULL) || (Text == NULL)) {
    return;
  }
  while (Pos < Len) {
    UINTN n = Len - Pos;
    if (n > sizeof (Chunk) - 1) {
      n = sizeof (Chunk) - 1;
    }
    CopyMem (Chunk, Text + Pos, n);
    Chunk[n] = '\0';
    Out (Chunk);
    Pos += n;
  }
}

STATIC VOID
DbgDumpBytes (
  IN ARMDECK_DEBUG_OUT  Out,
  IN CONST UINT8       *Buf,
  IN UINTN              Len,
  IN UINTN              MaxLen
  )
{
  CHAR8  Line[64];
  UINTN  Off;
  UINTN  j;
  UINTN  n;
  BOOLEAN Ascii;

  if (Len > MaxLen) {
    Len = MaxLen;
  }
  for (Off = 0; Off < Len; Off += 8) {
    n = AsciiSPrint (Line, sizeof (Line), "%04x:", (UINT32)Off);
    Ascii = TRUE;
    for (j = 0; (j < 8) && ((Off + j) < Len); j++) {
      n += AsciiSPrint (Line + n, sizeof (Line) - n, " %02x",
                        (UINT32)Buf[Off + j]);
      if ((Buf[Off + j] < 0x20) || (Buf[Off + j] > 0x7E)) {
        Ascii = FALSE;
      }
    }
    if (Ascii) {
      n += AsciiSPrint (Line + n, sizeof (Line) - n, "  ");
      for (j = 0; (j < 8) && ((Off + j) < Len); j++) {
        if ((n + 2) < sizeof (Line)) {
          Line[n++] = (CHAR8)Buf[Off + j];
        }
      }
      Line[n] = '\0';
    }
    Out (Line);
  }
}

/* ---------------- handlers: memory / registers ---------------------------- */

STATIC BOOLEAN
DbgCmdRd (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Tok[64];
  UINT32 Addr;
  UINT32 Count = 1;
  UINT32 i;

  if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
      !DbgResolveAddr (Tok, &Addr)) {
    DbgOut (Out, "error: rd <addr|name> bad address");
    return FALSE;
  }
  if (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    if (!DbgParseDec (Tok, &Count)) {
      DbgOut (Out, "error: rd bad count");
      return FALSE;
    }
  }
  if (Count == 0) {
    Count = 1;
  }
  if (Count > DBG_MAX_RD_COUNT) {
    DbgOut (Out, "error: rd count max %u", DBG_MAX_RD_COUNT);
    return FALSE;
  }
  for (i = 0; i < Count; i++) {
    UINT32 A = Addr + i * 4;
    DbgOut (Out, "0x%08x = 0x%08x", A, MmioRead32 (A));
  }
  return TRUE;
}

STATIC BOOLEAN
DbgCmdWriteCommon (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out,
  IN UINT32             Mode
  )
{
  CHAR8  Tok[64];
  UINT32 Addr;
  UINT32 Value;
  UINT32 Old;
  UINT32 New;

  if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
      !DbgResolveAddr (Tok, &Addr)) {
    DbgOut (Out, "error: bad address");
    return FALSE;
  }
  if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
      !DbgParseHex (Tok, &Value)) {
    DbgOut (Out, "error: bad value (hex)");
    return FALSE;
  }
  Old = MmioRead32 (Addr);
  if (Mode == 0) {
    New = Value;
  } else if (Mode == 1) {
    New = Old | Value;
  } else {
    New = Old & ~Value;
  }
  MmioWrite32 (Addr, New);
  New = MmioRead32 (Addr);
  DbgOut (Out, "0x%08x: %08x -> %08x", Addr, Old, New);
  return TRUE;
}

STATIC BOOLEAN
DbgCmdWr (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  return DbgCmdWriteCommon (Cursor, Out, 0);
}

STATIC BOOLEAN
DbgCmdSet (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  return DbgCmdWriteCommon (Cursor, Out, 1);
}

STATIC BOOLEAN
DbgCmdClr (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  return DbgCmdWriteCommon (Cursor, Out, 2);
}

STATIC BOOLEAN
DbgCmdRb (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Tok[64];
  CHAR8  Line[64];
  UINT32 Addr;
  UINT32 Len = 16;
  UINT32 Off;
  UINT32 j;
  UINTN  n;

  if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
      !DbgResolveAddr (Tok, &Addr)) {
    DbgOut (Out, "error: rb <addr|name> bad address");
    return FALSE;
  }
  if (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    if (!DbgParseDec (Tok, &Len)) {
      DbgOut (Out, "error: rb bad len");
      return FALSE;
    }
  }
  if (Len == 0) {
    Len = 16;
  }
  if (Len > DBG_MAX_RB_LEN) {
    DbgOut (Out, "error: rb len max %u", DBG_MAX_RB_LEN);
    return FALSE;
  }
  for (Off = 0; Off < Len; Off += 8) {
    n = AsciiSPrint (Line, sizeof (Line), "%08x:", Addr + Off);
    for (j = 0; (j < 8) && ((Off + j) < Len); j++) {
      n += AsciiSPrint (Line + n, sizeof (Line) - n, " %02x",
                        (UINT32)MmioRead8 (Addr + Off + j));
    }
    Out (Line);
  }
  return TRUE;
}

STATIC BOOLEAN
DbgCmdWb (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Tok[64];
  UINT32 Addr;
  UINT32 Len;
  UINT32 i;

  if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
      !DbgResolveAddr (Tok, &Addr)) {
    DbgOut (Out, "error: wb <addr|name> bad address");
    return FALSE;
  }
  if (!DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    DbgOut (Out, "error: wb missing hex data");
    return FALSE;
  }
  Len = (UINT32)AsciiStrLen (Tok);
  if ((Len == 0) || ((Len & 1) != 0) || (Len > DBG_MAX_WB_LEN)) {
    DbgOut (Out, "error: wb hex length 2..%u", DBG_MAX_WB_LEN);
    return FALSE;
  }
  for (i = 0; i < Len; i += 2) {
    INTN Hi = DbgHexDigit (Tok[i]);
    INTN Lo = DbgHexDigit (Tok[i + 1]);
    if ((Hi < 0) || (Lo < 0)) {
      DbgOut (Out, "error: wb bad hex");
      return FALSE;
    }
    MmioWrite8 (Addr + (i / 2), (UINT8)((Hi << 4) | Lo));
  }
  DbgOut (Out, "wb %u bytes @ 0x%08x", Len / 2, Addr);
  return TRUE;
}

STATIC BOOLEAN
DbgCmdRegs (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  UINTN i;

  (VOID)Cursor;
  for (i = 0; i < ARRAY_SIZE (mDbgRegs); i++) {
    DbgOut (Out, "%a=0x%08x", mDbgRegs[i].Name,
            MmioRead32 (mDbgRegs[i].Addr));
  }
  return TRUE;
}

/* ---------------- handler: system info / memory map ----------------------- */

STATIC BOOLEAN
DbgCmdInfo (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Hw[64] = { 0 };
  CHAR8  Soc[64] = { 0 };
  CHAR8  ChipStr[64] = { 0 };
  CHAR8  Root[32] = { 0 };
  CHAR8  Serial[64] = { 0 };
  CHAR8  Msg[160] = { 0 };
  UINT64 Ddr = 0;
  UINT32 Step = 0;
  UINT64 Value = 0;
  UINT32 ChipId;

  (VOID)Cursor;
  ChipId = BoardPlatformRawChipId ();
  BoardHwPlatformName (Hw, sizeof (Hw));
  BoardSocMarketingName (Soc, sizeof (Soc));
  BoardChipIdString (ChipStr, sizeof (ChipStr));
  GetRootDeviceType (Root, sizeof (Root));
  (VOID)BoardSerialNum (Serial, sizeof (Serial));
  (VOID)GetDdrSize (&Ddr);
  DbgOut (Out, "chip=%x name=%a", ChipId, ChipStr);
  DbgOut (Out, "platform=%a", Hw);
  DbgOut (Out, "soc=%a", Soc);
  DbgOut (Out, "ddr=%uMB", (UINT32)(Ddr >> 20));
  DbgOut (Out, "root=%a", Root);
  DbgOut (Out, "serial=%a", Serial);
  DbgOut (Out, "abl=%a", ArmdeckInfoBuildTag ());

  ArmdeckLogGetStatus (&Step, &Value, Msg, sizeof (Msg));
  DbgOut (Out, "last_step=%u %a", Step, ArmdeckStepName (Step));
  DbgOut (Out, "last_value=0x%Lx", Value);
  if (Msg[0] != '\0') {
    CHAR8 Buf[170];
    UINTN n = AsciiSPrint (Buf, sizeof (Buf), "last_msg=%a", Msg);
    DbgEmitChunked (Out, Buf, n);
  }
  return TRUE;
}

STATIC CONST CHAR8 *
DbgMemTypeName (
  IN UINT32  Type
  )
{
  switch (Type) {
    case EfiReservedMemoryType:      return "Reserved";
    case EfiLoaderCode:              return "LoaderCode";
    case EfiLoaderData:              return "LoaderData";
    case EfiBootServicesCode:        return "BootCode";
    case EfiBootServicesData:        return "BootData";
    case EfiRuntimeServicesCode:     return "RtCode";
    case EfiRuntimeServicesData:     return "RtData";
    case EfiConventionalMemory:      return "Conv";
    case EfiUnusableMemory:          return "Unusable";
    case EfiACPIReclaimMemory:       return "ACPIReclaim";
    case EfiACPIMemoryNVS:           return "ACPINVS";
    case EfiMemoryMappedIO:          return "MMIO";
    case EfiMemoryMappedIOPortSpace: return "MMIOPort";
    case EfiPalCode:                 return "PalCode";
    case EfiPersistentMemory:        return "Persistent";
    default:                         return "?";
  }
}

STATIC BOOLEAN
DbgCmdMemmap (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Tok[64];
  UINT32 Max = 96;
  UINTN  MapSize = 0;
  UINTN  MapKey = 0;
  UINTN  DescSize = 0;
  UINT32 DescVer = 0;
  EFI_MEMORY_DESCRIPTOR *Map = NULL;
  EFI_STATUS Status;
  UINTN  Count;
  UINTN  i;
  UINTN  Shown = 0;

  if (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    if (!DbgParseDec (Tok, &Max)) {
      DbgOut (Out, "error: memmap bad count");
      return FALSE;
    }
  }
  if (Max == 0) {
    Max = 1;
  }
  Status = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL || (DescSize == 0)) {
    DbgOut (Out, "error: GetMemoryMap size failed (%x)", Status);
    return FALSE;
  }
  MapSize += 8 * DescSize;
  Map = AllocatePool (MapSize);
  if (Map == NULL) {
    DbgOut (Out, "error: out of memory");
    return FALSE;
  }
  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    DbgOut (Out, "error: GetMemoryMap failed (%x)", Status);
    return FALSE;
  }
  Count = MapSize / DescSize;
  DbgOut (Out, "memmap entries=%u desc=%u", (UINT32)Count, (UINT32)DescSize);
  for (i = 0; (i < Count) && (Shown < Max); i++) {
    EFI_MEMORY_DESCRIPTOR *D =
        (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + i * DescSize);
    DbgOut (Out, "#%u t=%u/%a %Lx+%Lx",
            (UINT32)i, D->Type, DbgMemTypeName (D->Type),
            D->PhysicalStart, D->NumberOfPages * 4096ULL);
    Shown++;
  }
  FreePool (Map);
  return TRUE;
}

/* ---------------- handler: GPIO ------------------------------------------- */

STATIC BOOLEAN
DbgGpioAddr (
  IN  CONST CHAR8  *Tok,
  OUT UINT32       *Pin,
  OUT UINTN        *Ctl
  )
{
  UINT32 P;
  if (!DbgParseDec (Tok, &P) || (P > 255)) {
    return FALSE;
  }
  *Pin = P;
  *Ctl = DBG_TLMM_BASE + (UINTN)P * DBG_TLMM_STRIDE;
  return TRUE;
}

STATIC BOOLEAN
DbgCmdGpio (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Tok[64];
  CHAR8  Sub[16];
  UINT32 Pin;
  UINTN  Ctl;
  UINT32 V;
  UINT32 Io;
  UINT32 Val;

  if (!DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    DbgOut (Out, "gpio <pin> | set <pin> <0|1> | in <pin> | mux <pin> <f> | pull <pin> <0..3> | drv <pin> <0..7>");
    return TRUE;
  }
  AsciiStrnCpyS (Sub, sizeof (Sub), Tok, AsciiStrLen (Tok));
  if (DbgGpioAddr (Sub, &Pin, &Ctl)) {
    V = MmioRead32 (Ctl);
    Io = MmioRead32 (Ctl + DBG_TLMM_IO_OFF);
    DbgOut (Out, "gpio%u ctl=0x%x io=0x%x", Pin, V, Io);
    DbgOut (Out, "mux=%u oe=%u out=%u pull=%u drv=%u",
            (V >> 2) & 0xF, (V & DBG_TLMM_OE) ? 1U : 0U,
            (Io & DBG_TLMM_OUT) ? 1U : 0U, V & 0x3, (V >> 6) & 0x7);
    return TRUE;
  }
  if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
      !DbgGpioAddr (Tok, &Pin, &Ctl)) {
    DbgOut (Out, "error: gpio bad pin");
    return FALSE;
  }
  if (AsciiStrCmp (Sub, "in") == 0) {
    V = MmioRead32 (Ctl) & ~DBG_TLMM_OE;
    MmioWrite32 (Ctl, V);
    Io = MmioRead32 (Ctl + DBG_TLMM_IO_OFF);
    DbgOut (Out, "gpio%u input ctl=0x%x io=0x%x", Pin, MmioRead32 (Ctl), Io);
    return TRUE;
  }
  if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
      !DbgParseDec (Tok, &Val)) {
    DbgOut (Out, "error: gpio missing/bad value");
    return FALSE;
  }
  if (AsciiStrCmp (Sub, "set") == 0) {
    Io = MmioRead32 (Ctl + DBG_TLMM_IO_OFF);
    if (Val != 0) {
      Io |= DBG_TLMM_OUT;
    } else {
      Io &= ~DBG_TLMM_OUT;
    }
    MmioWrite32 (Ctl + DBG_TLMM_IO_OFF, Io);
    V = MmioRead32 (Ctl) | DBG_TLMM_OE;
    MmioWrite32 (Ctl, V);
  } else if (AsciiStrCmp (Sub, "mux") == 0) {
    V = MmioRead32 (Ctl);
    V = (V & ~DBG_TLMM_MUX_MASK) | ((Val & 0xF) << 2);
    MmioWrite32 (Ctl, V);
  } else if (AsciiStrCmp (Sub, "pull") == 0) {
    V = MmioRead32 (Ctl);
    V = (V & ~DBG_TLMM_PULL_MASK) | (Val & 0x3);
    MmioWrite32 (Ctl, V);
  } else if (AsciiStrCmp (Sub, "drv") == 0) {
    V = MmioRead32 (Ctl);
    V = (V & ~DBG_TLMM_DRV_MASK) | ((Val & 0x7) << 6);
    MmioWrite32 (Ctl, V);
  } else {
    DbgOut (Out, "error: gpio unknown subcommand %a", Sub);
    return FALSE;
  }
  DbgOut (Out, "gpio%u ctl=0x%x io=0x%x", Pin, MmioRead32 (Ctl),
          MmioRead32 (Ctl + DBG_TLMM_IO_OFF));
  return TRUE;
}

/* ---------------- handler: partitions ------------------------------------- */

STATIC BOOLEAN
DbgCmdPart (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Filter[64];
  BOOLEAN HasFilter = FALSE;
  UINT32 Count = 0;
  UINT32 i;
  UINT32 Shown = 0;

  if (DbgNextToken (Cursor, Filter, sizeof (Filter))) {
    HasFilter = TRUE;
  }
  GetPartitionCount (&Count);
  DbgOut (Out, "partitions=%u", Count);
  for (i = 0; i < Count; i++) {
    CHAR8 Name[40] = { 0 };
    EFI_PARTITION_ENTRY *E = &PtnEntries[i].PartEntry;
    if (E->PartitionName[0] == L'\0') {
      continue;
    }
    UnicodeStrToAsciiStr (E->PartitionName, Name);
    if (HasFilter && !DbgContains (Name, Filter)) {
      continue;
    }
    DbgOut (Out, "#%u lun=%u name=%a", i, PtnEntries[i].lun, Name);
    DbgOut (Out, "  lba=%Lx..%Lx", E->StartingLBA, E->EndingLBA);
    Shown++;
  }
  DbgOut (Out, "shown=%u", Shown);
  return TRUE;
}

/* ---------------- handler: UEFI variables --------------------------------- */

STATIC VOID
DbgGuidToStr (
  IN  EFI_GUID  *G,
  OUT CHAR8     *Out,
  IN  UINTN      Size
  )
{
  AsciiSPrint (Out, Size, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
               G->Data1, G->Data2, G->Data3,
               G->Data4[0], G->Data4[1], G->Data4[2], G->Data4[3],
               G->Data4[4], G->Data4[5], G->Data4[6], G->Data4[7]);
}

STATIC BOOLEAN
DbgParseGuid (
  IN  CONST CHAR8  *S,
  OUT EFI_GUID     *G
  )
{
  UINT32 Part[11];
  UINT32 V;
  UINTN  i;
  UINTN  Idx = 0;
  INTN   D;

  if ((S == NULL) || (G == NULL) || (AsciiStrLen (S) < 36)) {
    return FALSE;
  }
  ZeroMem (Part, sizeof (Part));
  for (i = 0; i < 36; i++) {
    if ((i == 8) || (i == 13) || (i == 18) || (i == 23)) {
      if (S[i] != '-') {
        return FALSE;
      }
      continue;
    }
    D = DbgHexDigit (S[i]);
    if (D < 0) {
      return FALSE;
    }
    if (Idx >= ARRAY_SIZE (Part)) {
      return FALSE;
    }
    Part[Idx] = (Part[Idx] << 4) | (UINT32)D;
    if ((i == 7) || (i == 12) || (i == 17) || (i == 19) || (i == 21) ||
        (i == 25) || (i == 27) || (i == 29) || (i == 31) || (i == 33) ||
        (i == 35)) {
      Idx++;
    }
  }
  if (Idx != 11) {
    return FALSE;
  }
  V = Part[0];
  G->Data1 = V;
  G->Data2 = (UINT16)Part[1];
  G->Data3 = (UINT16)Part[2];
  for (i = 0; i < 8; i++) {
    G->Data4[i] = (UINT8)Part[3 + i];
  }
  return TRUE;
}

STATIC BOOLEAN
DbgVarGuidArg (
  IN OUT CONST CHAR8  **Cursor,
  OUT    EFI_GUID      *Guid
  )
{
  CHAR8 Tok[64];

  if (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    return DbgParseGuid (Tok, Guid);
  }
  CopyMem (Guid, &mDbgDefaultVarGuid, sizeof (*Guid));
  return TRUE;
}

STATIC BOOLEAN
DbgCmdEfi (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8  Sub[16];
  CHAR8  Tok[256];
  CHAR8  GuidStr[40];
  CHAR16 NameU[128];
  EFI_GUID Guid;
  EFI_STATUS Status;

  if (!DbgNextToken (Cursor, Sub, sizeof (Sub))) {
    DbgOut (Out, "efi list [filter] | get <name> [guid] | set <name> <text> [guid] | del <name> [guid]");
    return TRUE;
  }
  if (AsciiStrCmp (Sub, "list") == 0) {
    BOOLEAN HasFilter = DbgNextToken (Cursor, Tok, sizeof (Tok));
    CHAR16 Name[256];
    CHAR8  NameAscii[256];
    UINTN  NameSize = sizeof (Name);
    UINTN  Shown = 0;
    ZeroMem (Name, sizeof (Name));
    Name[0] = 0;
    CopyMem (&Guid, &mDbgDefaultVarGuid, sizeof (Guid));
    while (Shown < 128) {
      UINTN DataSize = 0;
      NameSize = sizeof (Name);
      Status = gRT->GetNextVariableName (&NameSize, Name, &Guid);
      if (Status == EFI_NOT_FOUND) {
        break;
      }
      if (EFI_ERROR (Status)) {
        DbgOut (Out, "error: enumerate (%x)", Status);
        return FALSE;
      }
      UnicodeStrToAsciiStr (Name, NameAscii);
      if (!HasFilter || DbgContains (NameAscii, Tok)) {
        CHAR8 GuidText[40];
        DbgGuidToStr (&Guid, GuidText, sizeof (GuidText));
        DataSize = 0;
        Status = gRT->GetVariable (Name, &Guid, NULL, &DataSize, NULL);
        DbgOut (Out, "var=%a size=%u", NameAscii, (UINT32)DataSize);
        DbgOut (Out, "  guid=%a", GuidText);
        Shown++;
      }
    }
    DbgOut (Out, "vars=%u", (UINT32)Shown);
    return TRUE;
  }

  if (AsciiStrCmp (Sub, "get") == 0) {
    if (!DbgNextToken (Cursor, Tok, sizeof (Tok))) {
      DbgOut (Out, "error: efi get <name> [guid]");
      return FALSE;
    }
    AsciiStrToUnicodeStr (Tok, NameU);
    if (AsciiStrLen (Tok) >= 120) {
      DbgOut (Out, "error: name too long");
      return FALSE;
    }
    if (!DbgVarGuidArg (Cursor, &Guid)) {
      DbgOut (Out, "error: bad guid");
      return FALSE;
    }
    {
      UINTN Size = 0;
      UINT32 Attr = 0;
      VOID *Data;
      Status = gRT->GetVariable (NameU, &Guid, &Attr, &Size, NULL);
      if (Status != EFI_BUFFER_TOO_SMALL) {
        DbgOut (Out, "error: get \'%a\' (%x)", Tok, Status);
        return FALSE;
      }
      Data = AllocatePool (Size == 0 ? 1 : Size);
      if (Data == NULL) {
        DbgOut (Out, "error: oom");
        return FALSE;
      }
      Status = gRT->GetVariable (NameU, &Guid, &Attr, &Size, Data);
      if (EFI_ERROR (Status)) {
        FreePool (Data);
        DbgOut (Out, "error: get value (%x)", Status);
        return FALSE;
      }
      DbgGuidToStr (&Guid, GuidStr, sizeof (GuidStr));
      DbgOut (Out, "name=%a guid=%a size=%u attr=%x",
              Tok, GuidStr, (UINT32)Size, Attr);
      DbgDumpBytes (Out, (CONST UINT8 *)Data, Size, 128);
      FreePool (Data);
    }
    return TRUE;
  }

  if (AsciiStrCmp (Sub, "set") == 0) {
    CHAR8 Val[128];
    if (!DbgNextToken (Cursor, Tok, sizeof (Tok)) ||
        !DbgNextToken (Cursor, Val, sizeof (Val))) {
      DbgOut (Out, "error: efi set <name> <text> [guid]");
      return FALSE;
    }
    if (AsciiStrLen (Tok) >= 120) {
      DbgOut (Out, "error: name too long");
      return FALSE;
    }
    AsciiStrToUnicodeStr (Tok, NameU);
    if (!DbgVarGuidArg (Cursor, &Guid)) {
      DbgOut (Out, "error: bad guid");
      return FALSE;
    }
    Status = gRT->SetVariable (NameU, &Guid,
                               EFI_VARIABLE_BOOTSERVICE_ACCESS |
                               EFI_VARIABLE_RUNTIME_ACCESS,
                               AsciiStrLen (Val), Val);
    if (EFI_ERROR (Status)) {
      DbgOut (Out, "error: set (%x)", Status);
      return FALSE;
    }
    DbgOut (Out, "set name=%a bytes=%u", Tok, (UINT32)AsciiStrLen (Val));
    return TRUE;
  }

  if (AsciiStrCmp (Sub, "del") == 0) {
    if (!DbgNextToken (Cursor, Tok, sizeof (Tok))) {
      DbgOut (Out, "error: efi del <name> [guid]");
      return FALSE;
    }
    if (AsciiStrLen (Tok) >= 120) {
      DbgOut (Out, "error: name too long");
      return FALSE;
    }
    AsciiStrToUnicodeStr (Tok, NameU);
    if (!DbgVarGuidArg (Cursor, &Guid)) {
      DbgOut (Out, "error: bad guid");
      return FALSE;
    }
    Status = gRT->SetVariable (NameU, &Guid, 0, 0, NULL);
    if (EFI_ERROR (Status)) {
      DbgOut (Out, "error: del (%x)", Status);
      return FALSE;
    }
    DbgOut (Out, "deleted name=%a", Tok);
    return TRUE;
  }

  DbgOut (Out, "error: efi unknown subcommand %a", Sub);
  return FALSE;
}

/* ---------------- handler: boot log ring ---------------------------------- */

STATIC BOOLEAN
DbgCmdLog (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CONST CHAR8 *Buf = ArmdeckDebugRingBuffer ();
  UINTN Len = ArmdeckDebugRingLength ();
  CHAR8 Tok[64];
  UINT32 Lines = 40;
  CONST CHAR8 *Filter = NULL;
  UINTN Pos;
  UINTN LineStart;
  UINTN LineEnd;
  UINTN Total = 0;
  UINTN Index = 0;
  UINTN Skip;

  if (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    if (DbgParseDec (Tok, &Lines)) {
      if (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
        Filter = Tok;
      }
    } else {
      Filter = Tok;
    }
  }
  if (Lines == 0) {
    Lines = 40;
  }
  if (Lines > 200) {
    Lines = 200;
  }
  if ((Buf == NULL) || (Len == 0)) {
    DbgOut (Out, "log empty");
    return TRUE;
  }
  /* count logical lines */
  Pos = 0;
  while (Pos < Len) {
    LineEnd = Pos;
    while ((LineEnd < Len) && (Buf[LineEnd] != '\n')) {
      LineEnd++;
    }
    if (LineEnd > Pos) {
      Total++;
    }
    Pos = LineEnd + 1;
  }
  Skip = (Total > Lines) ? (Total - Lines) : 0;
  Pos = 0;
  while (Pos < Len) {
    CHAR8 LineBuf[240];
    UINTN n = 0;
    UINTN RawEnd = Pos;
    LineStart = Pos;
    while ((RawEnd < Len) && (Buf[RawEnd] != '\n')) {
      RawEnd++;
    }
    LineEnd = RawEnd;
    while ((LineEnd > LineStart) && (Buf[LineEnd - 1] == '\r')) {
      LineEnd--;
    }
    if (LineEnd > LineStart) {
      if (Index >= Skip) {
        while ((LineStart < LineEnd) && (n + 1 < sizeof (LineBuf))) {
          LineBuf[n++] = Buf[LineStart++];
        }
        LineBuf[n] = '\0';
        if (DbgContains (LineBuf, Filter)) {
          DbgEmitChunked (Out, LineBuf, n);
        }
      }
      Index++;
    }
    Pos = (RawEnd < Len) ? (RawEnd + 1) : Len;
  }
  return TRUE;
}

/* ---------------- handler: gamepad snapshot ------------------------------- */

STATIC BOOLEAN
DbgEmitGpField (
  IN CONST ARMDECK_GP_SNAPSHOT  *S,
  IN CONST CHAR8                *Field,
  IN ARMDECK_DEBUG_OUT           Out
  )
{
  if (AsciiStrCmp (Field, "chip") == 0) {
    DbgOut (Out, "chip=%x", S->ChipId);
  } else if (AsciiStrCmp (Field, "model") == 0) {
    DbgOut (Out, "model=%a", S->Model[0] ? S->Model : "(none)");
  } else if (AsciiStrCmp (Field, "family") == 0) {
    DbgOut (Out, "family=%u", S->Family);
  } else if (AsciiStrCmp (Field, "layout") == 0) {
    DbgOut (Out, "layout=%u", S->Nintendo);
  } else if (AsciiStrCmp (Field, "stage") == 0) {
    DbgOut (Out, "stage=%u", S->Stage);
  } else if (AsciiStrCmp (Field, "fw") == 0) {
    DbgOut (Out, "fw=%u", S->FwProto);
  } else if (AsciiStrCmp (Field, "geni") == 0) {
    DbgOut (Out, "geni=%u", S->UseGeni);
  } else if (AsciiStrCmp (Field, "ready") == 0) {
    DbgOut (Out, "ready=%u", S->Ready);
  } else if (AsciiStrCmp (Field, "keys") == 0) {
    DbgOut (Out, "keys=%04x", (UINT32)S->Keys);
  } else if ((AsciiStrCmp (Field, "edges") == 0) ||
             (AsciiStrCmp (Field, "pending") == 0)) {
    DbgOut (Out, "edges=%08x", S->PendingEdges);
  } else if (AsciiStrCmp (Field, "trig") == 0) {
    DbgOut (Out, "trigL=%u trigR=%u", S->TrigL, S->TrigR);
  } else if (AsciiStrCmp (Field, "axes") == 0) {
    DbgOut (Out, "axes=%d,%d,%d,%d",
            (INT32)S->Axes[0], (INT32)S->Axes[1],
            (INT32)S->Axes[2], (INT32)S->Axes[3]);
  } else if (AsciiStrCmp (Field, "frames") == 0) {
    DbgOut (Out, "ok=%u bad=%u", S->FramesOk, S->FramesBad);
  } else if (AsciiStrCmp (Field, "rx") == 0) {
    DbgOut (Out, "rx=%u", S->RxBytes);
  } else if (AsciiStrCmp (Field, "tx") == 0) {
    DbgOut (Out, "tx=%u", S->TxFrames);
  } else if (AsciiStrCmp (Field, "mcu") == 0) {
    DbgOut (Out, "mcu=%a", S->McuVer);
  } else if (AsciiStrCmp (Field, "last") == 0) {
    DbgOut (Out, "seq=%u cmd=%x len=%u",
            S->LastSeq, (UINT32)S->LastCmd, S->LastLen);
  } else {
    return FALSE;
  }
  return TRUE;
}

STATIC BOOLEAN
DbgCmdGp (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  ARMDECK_GP_SNAPSHOT Snap;
  CHAR8 Tok[64];
  BOOLEAN Any = FALSE;

  ArmdeckGamepadInit ();
  ArmdeckGamepadSnapshot (&Snap);
  while (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    Any = TRUE;
    if (AsciiStrCmp (Tok, "all") == 0) {
      DbgOut (Out, "chip=%x stage=%u fw=%u geni=%u ready=%u",
              Snap.ChipId, Snap.Stage, Snap.FwProto, Snap.UseGeni, Snap.Ready);
      DbgOut (Out, "keys=%04x edges=%08x",
              (UINT32)Snap.Keys, Snap.PendingEdges);
      DbgOut (Out, "trigL=%u trigR=%u", Snap.TrigL, Snap.TrigR);
      DbgOut (Out, "axes=%d,%d,%d,%d",
              (INT32)Snap.Axes[0], (INT32)Snap.Axes[1],
              (INT32)Snap.Axes[2], (INT32)Snap.Axes[3]);
      DbgOut (Out, "frames ok=%u bad=%u rx=%u tx=%u",
              Snap.FramesOk, Snap.FramesBad, Snap.RxBytes, Snap.TxFrames);
      if (Snap.McuVer[0] != '\0') {
        DbgOut (Out, "mcu=%a", Snap.McuVer);
      }
      DbgOut (Out, "last seq=%u cmd=%x len=%u",
              Snap.LastSeq, (UINT32)Snap.LastCmd, Snap.LastLen);
      continue;
    }
    if (!DbgEmitGpField (&Snap, Tok, Out)) {
      DbgOut (Out, "error: gp unknown field %a", Tok);
      return FALSE;
    }
  }
  if (!Any) {
    DbgOut (Out, "chip=%x stage=%u fw=%u geni=%u ready=%u",
            Snap.ChipId, Snap.Stage, Snap.FwProto, Snap.UseGeni, Snap.Ready);
    DbgOut (Out, "keys=%04x edges=%08x",
            (UINT32)Snap.Keys, Snap.PendingEdges);
    DbgOut (Out, "trigL=%u trigR=%u", Snap.TrigL, Snap.TrigR);
    DbgOut (Out, "axes=%d,%d,%d,%d",
            (INT32)Snap.Axes[0], (INT32)Snap.Axes[1],
            (INT32)Snap.Axes[2], (INT32)Snap.Axes[3]);
    DbgOut (Out, "frames ok=%u bad=%u rx=%u tx=%u",
            Snap.FramesOk, Snap.FramesBad, Snap.RxBytes, Snap.TxFrames);
    if (Snap.McuVer[0] != '\0') {
      DbgOut (Out, "mcu=%a", Snap.McuVer);
    }
    DbgOut (Out, "last seq=%u cmd=%x len=%u",
            Snap.LastSeq, (UINT32)Snap.LastCmd, Snap.LastLen);
  }
  return TRUE;
}

/* ---------------- handler: internal partition FDT model scan -------------- */

STATIC EFI_BLOCK_IO_PROTOCOL *
DbgFindPartBio (
  IN CONST CHAR16  *Name
  )
{
  UINT32 Lun;
  UINT32 j;

  for (Lun = 0; Lun < GetMaxLuns (); Lun++) {
    for (j = 0; (j < Ptable[Lun].MaxHandles) && (j < MAX_NUM_PARTITIONS); j++) {
      EFI_PARTITION_ENTRY *Pe = NULL;
      if (EFI_ERROR (gBS->HandleProtocol (Ptable[Lun].HandleInfoList[j].Handle,
                                          &gEfiPartitionRecordGuid,
                                          (VOID **)&Pe)) || (Pe == NULL)) {
        continue;
      }
      if (StrCmp ((CHAR16 *)Name, Pe->PartitionName) == 0) {
        return Ptable[Lun].HandleInfoList[j].BlkIo;
      }
    }
  }
  return NULL;
}

STATIC VOID
DbgScanPartFdt (
  IN CONST CHAR16       *PartName,
  IN CONST CHAR8        *PartAscii,
  IN ARMDECK_DEBUG_OUT   Out
  )
{
  EFI_BLOCK_IO_PROTOCOL *Bio = DbgFindPartBio (PartName);
  CONST UINTN Chunk = 4 * 1024 * 1024;
  CONST UINTN Overlap = 1024 * 1024;
  UINT8 *Buf = NULL;
  UINT64 Total;
  UINT64 Off = 0;
  UINTN Carried = 0;
  UINT32 FdtCount = 0;
  UINT32 ModelCount = 0;
  CHAR8 Models[32][52];
  UINT64 NextAllowed = 0;

  if ((Bio == NULL) || (Bio->Media == NULL) || (Bio->Media->BlockSize == 0)) {
    DbgOut (Out, "partfdt %a: not found", PartAscii);
    return;
  }
  Total = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
  Buf = AllocatePool (Chunk + Overlap);
  if (Buf == NULL) {
    DbgOut (Out, "partfdt %a: oom", PartAscii);
    return;
  }

  while (Off < Total) {
    UINTN ReadLen = (UINTN)((Total - Off > Chunk) ? Chunk : (Total - Off));
    UINTN ScanLen;
    UINTN i;
    UINT64 BaseOff = Off - Carried;

    if (EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId, Off / Bio->Media->BlockSize,
                                    ReadLen, Buf + Carried))) {
      break;
    }
    ScanLen = Carried + ReadLen;
    for (i = 0; (i + 40) <= ScanLen; i += 4) {
      UINT32 W;
      UINT32 TotalSizes;
      const char *M;
      int ML;
      UINT64 AbsOff;

      CopyMem (&W, Buf + i, 4);
      if (W != 0xEDFE0DD0U) {
        continue;
      }
      if (fdt_check_header ((VOID *)(Buf + i)) != 0) {
        continue;
      }
      AbsOff = BaseOff + i;
      if (AbsOff < NextAllowed) {
        continue;
      }
      TotalSizes = (UINT32)fdt_totalsize ((VOID *)(Buf + i));
      if ((TotalSizes < 40) || (i + TotalSizes > ScanLen)) {
        continue;
      }
      FdtCount++;
      NextAllowed = AbsOff + TotalSizes;
      M = fdt_getprop ((VOID *)(Buf + i), 0, "model", &ML);
      if ((M != NULL) && (ML > 0) && (ML < 200)) {
        CHAR8 Mbuf[52];
        UINTN n = 0;
        BOOLEAN Dup = FALSE;
        UINTN k;
        while ((n < (ML < 50 ? ML : 50)) && (n < sizeof (Mbuf) - 1) &&
               (M[n] != '\0')) {
          Mbuf[n] = M[n];
          n++;
        }
        Mbuf[n] = '\0';
        for (k = 0; k < ModelCount; k++) {
          if (AsciiStrCmp (Models[k], Mbuf) == 0) {
            Dup = TRUE;
            break;
          }
        }
        if (!Dup && (ModelCount < ARRAY_SIZE (Models))) {
          AsciiStrCpyS (Models[ModelCount], sizeof (Models[ModelCount]), Mbuf);
          ModelCount++;
          DbgOut (Out, "  model=%a", Mbuf);
        }
      }
    }
    if (ScanLen > Overlap) {
      CopyMem (Buf, Buf + ScanLen - Overlap, Overlap);
      Carried = Overlap;
    } else {
      Carried = ScanLen;
    }
    Off += ReadLen;
  }
  FreePool (Buf);
  DbgOut (Out, "part=%a size=%u fdt=%u models=%u",
          PartAscii, (UINT32)(Total >> 20), FdtCount, ModelCount);
}

STATIC BOOLEAN
DbgCmdPartFdt (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  static CONST CHAR16 *DefaultNames[] = {
    L"vendor_boot_a", L"init_boot_a", L"dtbo_a", L"boot_a"
  };
  CHAR8 Filter[64];
  BOOLEAN HasFilter = DbgNextToken (Cursor, Filter, sizeof (Filter));
  UINTN i;

  if (!HasFilter) {
    for (i = 0; i < ARRAY_SIZE (DefaultNames); i++) {
      CHAR8 Name[32];
      UnicodeStrToAsciiStr ((CHAR16 *)DefaultNames[i], Name);
      DbgScanPartFdt (DefaultNames[i], Name, Out);
    }
    return TRUE;
  }
  for (i = 0; i < MAX_NUM_PARTITIONS; i++) {
    CHAR8 Name[40];
    if (PtnEntries[i].PartEntry.PartitionName[0] == L'\0') {
      continue;
    }
    UnicodeStrToAsciiStr (PtnEntries[i].PartEntry.PartitionName, Name);
    if (!DbgContains (Name, Filter)) {
      continue;
    }
    DbgScanPartFdt (PtnEntries[i].PartEntry.PartitionName, Name, Out);
  }
  return TRUE;
}

STATIC BOOLEAN
DbgCmdPartStr (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8 PartA[40];
  CHAR8 Needle[48];
  BOOLEAN HasNeedle;
  EFI_BLOCK_IO_PROTOCOL *Bio = NULL;
  UINT8 *Buf;
  CONST UINTN Chunk = 1024 * 1024;
  UINT64 Total;
  UINT64 Off = 0;
  UINTN Carried = 0;
  CHAR8 Found[24][52];
  UINT32 FoundCount = 0;
  UINTN i;

  if (!DbgNextToken (Cursor, PartA, sizeof (PartA))) {
    DbgOut (Out, "usage: partstr <part> [needle]");
    return FALSE;
  }
  HasNeedle = DbgNextToken (Cursor, Needle, sizeof (Needle));
  for (i = 0; i < MAX_NUM_PARTITIONS; i++) {
    CHAR8 Name[40];
    if (PtnEntries[i].PartEntry.PartitionName[0] == L'\0') {
      continue;
    }
    UnicodeStrToAsciiStr (PtnEntries[i].PartEntry.PartitionName, Name);
    if (AsciiStrCmp (Name, PartA) == 0) {
      Bio = DbgFindPartBio (PtnEntries[i].PartEntry.PartitionName);
      break;
    }
  }
  if ((Bio == NULL) || (Bio->Media == NULL) || (Bio->Media->BlockSize == 0)) {
    DbgOut (Out, "partstr %a: not found", PartA);
    return FALSE;
  }
  Total = (Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
  Buf = AllocatePool (Chunk + 256);
  if (Buf == NULL) {
    DbgOut (Out, "partstr: oom");
    return FALSE;
  }
  while (Off < Total) {
    UINTN ReadLen = (UINTN)((Total - Off > Chunk) ? Chunk : (Total - Off));
    UINTN ScanLen;
    UINTN RunStart = 0;
    BOOLEAN InRun = FALSE;
    if (EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId,
                                    Off / Bio->Media->BlockSize, ReadLen,
                                    Buf + Carried))) {
      break;
    }
    ScanLen = Carried + ReadLen;
    for (i = 0; i <= ScanLen; i++) {
      BOOLEAN Printable = (i < ScanLen) && (Buf[i] >= 0x20) && (Buf[i] <= 0x7E);
      if (Printable) {
        if (!InRun) {
          RunStart = i;
          InRun = TRUE;
        }
      } else if (InRun) {
        UINTN RunLen = i - RunStart;
        InRun = FALSE;
        if (RunLen >= 4) {
          CHAR8 Line[64];
          UINTN n = 0;
          UINTN k;
          BOOLEAN Dup = FALSE;
          while ((n < RunLen) && (n < 51)) {
            Line[n] = (CHAR8)Buf[RunStart + n];
            n++;
          }
          Line[n] = '\0';
          if (!HasNeedle || DbgContains (Line, Needle)) {
            for (k = 0; k < FoundCount; k++) {
              if (AsciiStrCmp (Found[k], Line) == 0) {
                Dup = TRUE;
                break;
              }
            }
            if (!Dup && (FoundCount < ARRAY_SIZE (Found))) {
              AsciiStrCpyS (Found[FoundCount], sizeof (Found[FoundCount]), Line);
              FoundCount++;
              DbgOut (Out, "str=%a", Line);
            }
          }
        }
      }
    }
    if (ScanLen > 256) {
      CopyMem (Buf, Buf + ScanLen - 256, 256);
      Carried = 256;
    } else {
      Carried = ScanLen;
    }
    Off += ReadLen;
  }
  FreePool (Buf);
  DbgOut (Out, "part=%a strings=%u", PartA, FoundCount);
  return TRUE;
}

/* ---------------- handler: help ------------------------------------------- */

STATIC
BOOLEAN
DbgCmdHelp (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  );

STATIC BOOLEAN
DbgCmdPcie (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CONST CHAR8 *Sub = *Cursor;
  ARMDECK_PCIE_INFO Info;
  BOOLEAN DoInit = FALSE;
  while ((Sub != NULL) && (*Sub == ' ')) Sub++;
  if ((Sub == NULL) || (*Sub == '\0') || (AsciiStrnCmp (Sub, "status", 6) == 0)) {
    ArmdeckPcieGetInfo (&Info);
    DbgOut (Out, "pcie stage=%u chip=%x link=0x%x ltssm=%u phy=0x%x",
            Info.Stage, Info.Chip, Info.LinkStatus, Info.Ltssm, Info.PhyRaw);
    DbgOut (Out, "root=%04x:%04x dev=%04x:%04x class=0x%06x",
            Info.RootVid, Info.RootDid, Info.DevVid, Info.DevDid,
            Info.DevClass >> 8);
    return TRUE;
  }
  if (AsciiStrnCmp (Sub, "init", 4) == 0) {
    ArmdeckPcieSetMaxStep (0);
    DoInit = TRUE;
  }
  if (AsciiStrnCmp (Sub, "spmi", 4) == 0) {
    UINT32 Ver = ArmdeckPcieSpmiVersion ();
    CONST CHAR8 *P = Sub + 4;
    DbgOut (Out, "spmi_ver=0x%08x features0=0x%08x features1=0x%08x",
            Ver, MmioRead32 (0x0C400004UL), MmioRead32 (0x0C400008UL));
    while (*P == ' ') P++;
    if (AsciiStrnCmp (P, "rd", 2) == 0 || AsciiStrnCmp (P, "wr", 2) == 0) {
      BOOLEAN IsWr = (P[0] == 'w');
      UINT32 Sid = 0, Addr = 0, Val = 0;
      UINT8 Rv = 0;
      P += 2;
      while (*P == ' ') P++;
      while (*P >= '0' && *P <= '9') Sid = Sid * 10 + (UINT32)(*P++ - '0');
      while (*P == ' ') P++;
      if ((P[0] == '0') && ((P[1] == 'x') || (P[1] == 'X'))) P += 2;
      while ((*P >= '0' && *P <= '9') || (*P >= 'a' && *P <= 'f') || (*P >= 'A' && *P <= 'F')) {
        UINT32 C = (UINT32)*P++;
        UINT32 D = (C >= '0' && C <= '9') ? (C - '0') : ((C | 0x20) - 'a' + 10);
        Addr = (Addr << 4) | D;
      }
      if (IsWr) {
        while (*P == ' ') P++;
        if ((P[0] == '0') && ((P[1] == 'x') || (P[1] == 'X'))) P += 2;
        while ((*P >= '0' && *P <= '9') || (*P >= 'a' && *P <= 'f') || (*P >= 'A' && *P <= 'F')) {
          UINT32 C = (UINT32)*P++;
          UINT32 D = (C >= '0' && C <= '9') ? (C - '0') : ((C | 0x20) - 'a' + 10);
          Val = (Val << 4) | D;
        }
        DbgOut (Out, "spmi wr sid=%u addr=0x%x val=0x%x -> %a", Sid, Addr, Val,
                ArmdeckPcieSpmiWrite ((UINT8)Sid, (UINT16)Addr, (UINT8)Val) ? "ok" : "fail");
      } else {
        BOOLEAN Ok = ArmdeckPcieSpmiRead ((UINT8)Sid, (UINT16)Addr, &Rv);
        DbgOut (Out, "spmi rd sid=%u addr=0x%x -> %a 0x%02x", Sid, Addr,
                Ok ? "ok" : "fail", Rv);
      }
    }
    return TRUE;
  }
  if (AsciiStrnCmp (Sub, "cmd", 3) == 0) {
    CONST CHAR8 *P = Sub + 3;
    CHAR8 Name[12];
    UINTN n = 0;
    while (*P == ' ') P++;
    while ((*P != '\0') && (*P != ' ') && (n < sizeof (Name) - 1)) Name[n++] = *P++;
    Name[n] = '\0';
    DbgOut (Out, "cmd_db %a -> 0x%08x", Name, ArmdeckPcieCmdDbAddr (Name));
    return TRUE;
  }
  if (AsciiStrnCmp (Sub, "xbar", 4) == 0) {
    UINT32 Cap = ArmdeckPcieRenesasSetupXhci (0x40400000UL, 0x40400000UL, 0x10000UL);
    DbgOut (Out, "renesas bar cap=0x%x cmd=0x%x bar0=0x%x", Cap,
            MmioRead32 (0x40100004UL) & 0xFFFF, MmioRead32 (0x40100010UL));
    return TRUE;
  }
  if (AsciiStrnCmp (Sub, "usb", 3) == 0) {
    BOOLEAN Ok = ArmdeckPcieUsbStart ();
    ARMDECK_USB_INFO U;
    ArmdeckPcieUsbGetInfo (&U);
    DbgOut (Out, "usb start=%a cap=0x%x xhci=0x%x bus=0x%x devs=%u",
            Ok ? "ok" : "fail", U.CapLen, U.XhciStatus, U.BusStatus, U.Devices);
    DbgOut (Out, "ayaneo=%04x:%04x if=%u ep=0x%02x max=%u",
            U.AyaneoVid, U.AyaneoPid, U.Interface, U.IntEp, U.IntMax);
    return TRUE;
  }
  if (AsciiStrnCmp (Sub, "fw", 2) == 0) {
    BOOLEAN Ok = ArmdeckPcieRenesasLoadFw ();
    DbgOut (Out, "renesas fw -> %a dev=0x%08x", Ok ? "ok" : "fail",
            ArmdeckPcieRenesasStatus ());
    return TRUE;
  }
  if (AsciiStrnCmp (Sub, "rpmh", 4) == 0) {
    BOOLEAN Ok = ArmdeckPcieRpmhL3c ();
    DbgOut (Out, "rpmh l3c enable -> %a", Ok ? "ok" : "fail");
    return TRUE;
  }
  if (AsciiStrnCmp (Sub, "step", 4) == 0) {
    CONST CHAR8 *P = Sub + 4;
    UINT32 N = 0;
    while (*P == ' ') P++;
    while (*P >= '0' && *P <= '9') { N = N * 10 + (*P - '0'); P++; }
    ArmdeckPcieSetMaxStep (N);
    DoInit = TRUE;
  }
  if (DoInit) {
    (VOID)ArmdeckPcieInit ();
    ArmdeckPcieGetInfo (&Info);
    DbgOut (Out, "pcie stage=%u chip=%x link=0x%x ltssm=%u phy=0x%x",
            Info.Stage, Info.Chip, Info.LinkStatus, Info.Ltssm, Info.PhyRaw);
    DbgOut (Out, "root=%04x:%04x dev=%04x:%04x class=0x%06x",
            Info.RootVid, Info.RootDid, Info.DevVid, Info.DevDid,
            Info.DevClass >> 8);
    return TRUE;
  }
  DbgOut (Out, "usage: pcie [status|init]");
  return TRUE;
}

STATIC BOOLEAN
DbgCmdHwid (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8 Hw[32] = { 0 };
  CHAR8 Serial[64] = { 0 };
  BoardHwPlatformName (Hw, sizeof (Hw));
  (VOID)BoardSerialNum (Serial, sizeof (Serial));
  DbgOut (Out, "chip=%x hw=%a", BoardPlatformRawChipId (), Hw);
  DbgOut (Out, "platform=%u version=0x%x subtype=0x%x",
          (UINT32)BoardPlatformType (), BoardPlatformVersion (),
          BoardPlatformSubType ());
  DbgOut (Out, "oemvar=0x%x target=0x%x",
          BoardOEMVariantId (), BoardTargetId ());
  DbgOut (Out, "package=0x%x fusion=%u",
          BoardPlatformPackageId (), BoardPlatformFusion () ? 1U : 0U);
  DbgOut (Out, "serial=%a", Serial);
  return TRUE;
}

STATIC BOOLEAN
DbgCmdModel (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8 Buf[64];
  CHAR8 Sub[16];
  ArmdeckModelGetSelectedNv (Buf, sizeof (Buf));
  DbgOut (Out, "nv=%a", Buf[0] ? Buf : "(none)");
  if (ArmdeckModelDetectInternal (Buf, sizeof (Buf))) {
    DbgOut (Out, "auto=%a", Buf);
  } else {
    DbgOut (Out, "auto=(none)");
  }
  if (DbgNextToken (Cursor, Sub, sizeof (Sub))) {
    if (AsciiStrCmp (Sub, "clear") == 0) {
      ArmdeckModelClearSelected ();
      ArmdeckGamepadReload ();
      DbgOut (Out, "cleared");
    } else if (AsciiStrCmp (Sub, "ensure") == 0) {
      Buf[0] = '\0';
      ArmdeckModelGetSelected (Buf, sizeof (Buf));
      DbgOut (Out, "selected=%a", Buf[0] ? Buf : "(none)");
    } else if (AsciiStrCmp (Sub, "set") == 0) {
      CONST CHAR8 *P = *Cursor;
      UINTN n = 0;
      while ((P != NULL) && (*P == ' ')) P++;
      while ((P != NULL) && (*P != '\0') && (n < sizeof (Buf) - 1)) {
        Buf[n++] = *P++;
      }
      while ((n > 0) && (Buf[n - 1] == ' ')) n--;
      Buf[n] = '\0';
      if (n != 0) {
        ArmdeckModelSetSelected (Buf);
        ArmdeckGamepadReload ();
        DbgOut (Out, "saved=%a", Buf);
      }
    }
  }
  return TRUE;
}

STATIC BOOLEAN
DbgCmdGpWatch (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CONST CHAR8 *P = *Cursor;
  UINT32 Ticks = 300, i;
  ARMDECK_GP_SNAPSHOT Snap;
  UINT16 PrevKeys;
  UINT32 Edges;

  while ((P != NULL) && (*P == ' ')) P++;
  if ((P != NULL) && (*P >= '0') && (*P <= '9')) {
    Ticks = 0;
    while ((*P >= '0') && (*P <= '9')) {
      Ticks = Ticks * 10 + (UINT32)(*P - '0');
      P++;
    }
  }
  if (Ticks == 0) Ticks = 300;
  if (Ticks > 1000) Ticks = 1000;

  ArmdeckGamepadInit ();
  ArmdeckGamepadSnapshot (&Snap);
  DbgOut (Out, "gpwatch stage=%u fam=%u ready=%u ticks=%u",
          Snap.Stage, Snap.Family, Snap.Ready, Ticks);
  PrevKeys = Snap.Keys;
  for (i = 0; i < Ticks; i++) {
    ArmdeckGamepadService ();
    Edges = ArmdeckGamepadPoll ();
    ArmdeckGamepadSnapshot (&Snap);
    if ((Edges != 0) || (Snap.Keys != PrevKeys)) {
      DbgOut (Out, "t=%u keys=%04x edge=%08x fr=%u",
              i, (UINT32)Snap.Keys, Edges, Snap.FramesOk);
      DbgOut (Out, "trig=%u,%u ax=%d,%d,%d,%d",
              Snap.TrigL, Snap.TrigR,
              (INT32)Snap.Axes[0], (INT32)Snap.Axes[1],
              (INT32)Snap.Axes[2], (INT32)Snap.Axes[3]);
      PrevKeys = Snap.Keys;
    }
    gBS->Stall (10000);
  }
  ArmdeckGamepadSnapshot (&Snap);
  DbgOut (Out, "gpwatch end keys=%04x fr=%u rx=%u",
          (UINT32)Snap.Keys, Snap.FramesOk, Snap.RxBytes);
  return TRUE;
}


STATIC BOOLEAN
DbgCmdBootOpt (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8 Buf[8192];
  CHAR8 *P;
  CHAR8 *E;

  (VOID)Cursor;
  ArmdeckBootOptionsDebugDump (Buf, sizeof (Buf));
  P = Buf;
  while ((P != NULL) && (*P != '\0')) {
    CHAR8 *Next;

    E = P;
    while ((*E != '\0') && (*E != '\n')) E++;
    Next = (*E == '\n') ? (E + 1) : E;
    *E = '\0';
    DbgOut (Out, "%a", P);
    P = Next;
  }
  return TRUE;
}

STATIC CONST DBG_CMD mDebugCmds[] = {
  { "help",   "help [cmd]", DbgCmdHelp },
  { "info",   "system / board / boot info", DbgCmdInfo },
  { "rd",     "rd <addr|name> [count]  read 32-bit regs", DbgCmdRd },
  { "wr",     "wr <addr|name> <hex>  write 32-bit", DbgCmdWr },
  { "set",    "set <addr|name> <hex>  set bits RMW", DbgCmdSet },
  { "clr",    "clr <addr|name> <hex>  clear bits RMW", DbgCmdClr },
  { "rb",     "rb <addr|name> [len]  read bytes", DbgCmdRb },
  { "wb",     "wb <addr|name> <hexbytes>", DbgCmdWb },
  { "regs",   "dump named debug registers", DbgCmdRegs },
  { "gpio",   "gpio <pin> | set/in/mux/pull/drv ...", DbgCmdGpio },
  { "memmap", "memmap [max]  UEFI memory map", DbgCmdMemmap },
  { "part",   "part [filter]  partition table", DbgCmdPart },
  { "efi",    "efi list|get|set|del ...", DbgCmdEfi },
  { "log",    "log [lines] [filter]  boot debug ring", DbgCmdLog },
  { "gp",     "gp [field ...]  gamepad snapshot", DbgCmdGp },
  { "gpwatch","gpwatch [ticks]  poll gamepad and log key changes", DbgCmdGpWatch },
  { "partfdt","partfdt [part]  scan internal FDT models", DbgCmdPartFdt },
  { "partstr","partstr <part> [needle]  scan ASCII strings", DbgCmdPartStr },
  { "model",  "model [get|clear|ensure]", DbgCmdModel },
  { "hwid",   "hwid  hardware platform identifiers", DbgCmdHwid },
  { "pcie",   "pcie [status|init]  PCIe1 Renesas probe", DbgCmdPcie },
  { "bootopt","bootopt  dump boot option volumes/entries", DbgCmdBootOpt },
};

STATIC BOOLEAN
DbgCmdHelp (
  IN OUT CONST CHAR8  **Cursor,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CHAR8 Tok[64];
  UINTN i;

  if (DbgNextToken (Cursor, Tok, sizeof (Tok))) {
    for (i = 0; i < ARRAY_SIZE (mDebugCmds); i++) {
      if (AsciiStrCmp (Tok, mDebugCmds[i].Name) == 0) {
        DbgOut (Out, "%a: %a", mDebugCmds[i].Name, mDebugCmds[i].Help);
        return TRUE;
      }
    }
    DbgOut (Out, "error: unknown command %a", Tok);
    return FALSE;
  }
  for (i = 0; i < ARRAY_SIZE (mDebugCmds); i++) {
    DbgOut (Out, "%a: %a", mDebugCmds[i].Name, mDebugCmds[i].Help);
  }
  return TRUE;
}

BOOLEAN
ArmdeckDebugExec (
  IN CONST CHAR8       *CommandLine,
  IN ARMDECK_DEBUG_OUT  Out
  )
{
  CONST CHAR8 *P = CommandLine;
  CHAR8        Cmd[24];
  UINTN        i;

  if (Out == NULL) {
    return FALSE;
  }
  if (!DbgNextToken (&P, Cmd, sizeof (Cmd))) {
    return DbgCmdHelp (&P, Out);
  }
  for (i = 0; i < ARRAY_SIZE (mDebugCmds); i++) {
    if (AsciiStrCmp (Cmd, mDebugCmds[i].Name) == 0) {
      return mDebugCmds[i].Handler (&P, Out);
    }
  }
  DbgOut (Out, "error: unknown command %a (try help)", Cmd);
  return FALSE;
}
