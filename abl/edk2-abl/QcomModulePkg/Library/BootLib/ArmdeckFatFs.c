/** @file
  FatFs 接入层：卷挂载、整文件读取、日志追加。

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/ArmdeckFatFs.h>

#include "FatFs/ff.h"

/* FatFs 的 diskio 层（diskio_abl.c）。 */
BOOLEAN
ArmdeckFatFsAttach (
  IN UINT8                  Drive,
  IN EFI_BLOCK_IO_PROTOCOL  *Bio
  );

VOID
ArmdeckFatFsDetach (
  IN UINT8  Drive
  );

BOOLEAN
ArmdeckFatFsAttachAt (
  IN UINT8                  Drive,
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN UINT32                 BaseLba
  );

STATIC FATFS    mFatFs[ARMDECK_FATFS_SLOTS];
STATIC BOOLEAN  mMounted[ARMDECK_FATFS_SLOTS];

STATIC VOID
ArmdeckFatFsDrivePath (
  IN  UINT8  Drive,
  OUT CHAR8  *Path,
  IN  UINTN  PathSize
  )
{
  AsciiSPrint (Path, PathSize, "%u:", (UINT32)Drive);
}

BOOLEAN
ArmdeckFatFsIsMounted (
  IN UINT8  Drive
  )
{
  return (Drive < ARMDECK_FATFS_SLOTS) && mMounted[Drive];
}

VOID
ArmdeckFatFsUnmount (
  IN UINT8  Drive
  )
{
  CHAR8  Path[8];

  if (Drive >= ARMDECK_FATFS_SLOTS) {
    return;
  }

  ArmdeckFatFsDrivePath (Drive, Path, sizeof (Path));
  (VOID)f_mount (NULL, Path, 0);
  ArmdeckFatFsDetach (Drive);
  mMounted[Drive] = FALSE;
}

EFI_STATUS
ArmdeckFatFsMount (
  IN UINT8                  Drive,
  IN EFI_BLOCK_IO_PROTOCOL  *Bio
  )
{
  return ArmdeckFatFsMountAt (Drive, Bio, 0);
}

EFI_STATUS
ArmdeckFatFsMountAt (
  IN UINT8                  Drive,
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN UINT32                 BaseLba
  )
{
  CHAR8   Path[8];
  FRESULT Fr;

  if ((Drive >= ARMDECK_FATFS_SLOTS) || (Bio == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ArmdeckFatFsUnmount (Drive);

  if (!ArmdeckFatFsAttachAt (Drive, Bio, BaseLba)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&mFatFs[Drive], sizeof (mFatFs[Drive]));
  ArmdeckFatFsDrivePath (Drive, Path, sizeof (Path));
  Fr = f_mount (&mFatFs[Drive], Path, 1);
  if (Fr != FR_OK) {
    DEBUG ((EFI_D_WARN, "ARMDECK: FatFs mount %a -> %u\n", Path, (UINT32)Fr));
    ArmdeckFatFsDetach (Drive);
    return EFI_NOT_FOUND;
  }

  mMounted[Drive] = TRUE;
  return EFI_SUCCESS;
}

EFI_STATUS
ArmdeckFatFsReadFileTo (
  IN  UINT8         Drive,
  IN  CONST CHAR8   *Path,
  OUT VOID          *Buffer,
  IN  UINTN         BufSize,
  OUT UINTN         *Size
  )
{
  FIL     File;
  FRESULT Fr;
  UINT    Read;
  CHAR8   Full[192];

  if ((Drive >= ARMDECK_FATFS_SLOTS) || (!mMounted[Drive]) ||
      (Path == NULL) || (Buffer == NULL) || (Size == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  AsciiSPrint (Full, sizeof (Full), "%u:%a", (UINT32)Drive, Path);

  Fr = f_open (&File, Full, FA_READ);
  if (Fr != FR_OK) {
    return EFI_NOT_FOUND;
  }

  if (f_size (&File) > BufSize) {
    *Size = (UINTN)f_size (&File);
    (VOID)f_close (&File);
    return EFI_BUFFER_TOO_SMALL;
  }

  Read = 0;
  Fr = f_read (&File, Buffer, (UINT)BufSize, &Read);
  (VOID)f_close (&File);
  if (Fr != FR_OK) {
    return EFI_DEVICE_ERROR;
  }

  *Size = (UINTN)Read;
  return EFI_SUCCESS;
}

EFI_STATUS
ArmdeckFatFsReadFile (
  IN  UINT8         Drive,
  IN  CONST CHAR8   *Path,
  OUT VOID          **Buffer,
  OUT UINTN         *Size
  )
{
  FIL      File;
  FRESULT  Fr;
  UINTN    FileSize;
  VOID     *Buf;
  UINT     Read;
  CHAR8    Full[192];

  if ((Drive >= ARMDECK_FATFS_SLOTS) || (!mMounted[Drive]) ||
      (Path == NULL) || (Buffer == NULL) || (Size == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Buffer = NULL;
  *Size   = 0;

  AsciiSPrint (Full, sizeof (Full), "%u:%a", (UINT32)Drive, Path);
  Fr = f_open (&File, Full, FA_READ);
  if (Fr != FR_OK) {
    return EFI_NOT_FOUND;
  }

  FileSize = (UINTN)f_size (&File);
  if ((FileSize == 0) || (FileSize > (256U * 1024U * 1024U))) {
    (VOID)f_close (&File);
    return EFI_NOT_FOUND;
  }

  Buf = AllocatePool (FileSize);
  if (Buf == NULL) {
    (VOID)f_close (&File);
    return EFI_OUT_OF_RESOURCES;
  }

  Read = 0;
  Fr = f_read (&File, Buf, (UINT)FileSize, &Read);
  (VOID)f_close (&File);
  if ((Fr != FR_OK) || (Read != FileSize)) {
    FreePool (Buf);
    return EFI_DEVICE_ERROR;
  }

  *Buffer = Buf;
  *Size   = FileSize;
  return EFI_SUCCESS;
}

EFI_STATUS
ArmdeckFatFsAppendLog (
  IN UINT8         Drive,
  IN CONST CHAR8   *Text,
  IN UINTN         Len
  )
{
  FIL      File;
  FRESULT  Fr;
  UINT     Written;
  CHAR8    Full[32];

  if ((Drive >= ARMDECK_FATFS_SLOTS) || (!mMounted[Drive]) ||
      (Text == NULL) || (Len == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  AsciiSPrint (Full, sizeof (Full), "%u:\\ARMDECK.LOG", (UINT32)Drive);
  Fr = f_open (&File, Full, FA_WRITE | FA_OPEN_ALWAYS);
  if (Fr != FR_OK) {
    return EFI_DEVICE_ERROR;
  }

  Fr = f_lseek (&File, f_size (&File));
  if (Fr == FR_OK) {
    Written = 0;
    Fr = f_write (&File, Text, (UINT)Len, &Written);
  }

  (VOID)f_sync (&File);
  (VOID)f_close (&File);
  return (Fr == FR_OK) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS
ArmdeckFatFsWriteFile (
  IN UINT8         Drive,
  IN CONST CHAR8   *Path,
  IN CONST VOID    *Buffer,
  IN UINTN         Len
  )
{
  FIL      File;
  FRESULT  Fr;
  UINT     Written;
  CHAR8    Full[192];

  if ((Drive >= ARMDECK_FATFS_SLOTS) || (!mMounted[Drive]) ||
      (Path == NULL) || (Buffer == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  AsciiSPrint (Full, sizeof (Full), "%u:%a", (UINT32)Drive, Path);
  Fr = f_open (&File, Full, FA_WRITE | FA_CREATE_ALWAYS);
  if (Fr != FR_OK) {
    return EFI_DEVICE_ERROR;
  }

  Written = 0;
  Fr = f_write (&File, Buffer, (UINT)Len, &Written);
  (VOID)f_sync (&File);
  (VOID)f_close (&File);
  return ((Fr == FR_OK) && (Written == Len)) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}
