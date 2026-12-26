/** @file
  FAT / SimpleFileSystem helpers for BootCFW.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UsbIo.h>
#include <Library/ArmdeckFat.h>
#include <Library/ArmdeckSd.h>

#define ARMDECK_USB_SETTLE_US  500000
#define ARMDECK_MAX_FILE       (96UL * 1024UL * 1024UL)
#define ARMDECK_FAT_SEG_NAME   256U

STATIC EFI_STATUS
ArmdeckReadHandleFat (
  IN  EFI_HANDLE     Handle,
  IN  CONST CHAR16  *Path,
  OUT VOID         **Buffer      OPTIONAL,
  OUT UINTN         *BufferSize
  );

STATIC BOOLEAN
ArmdeckDevicePathIsUsb (
  IN EFI_DEVICE_PATH_PROTOCOL *DevicePath
  )
{
  EFI_DEVICE_PATH_PROTOCOL *Node;

  for (Node = DevicePath; !IsDevicePathEnd (Node);
       Node = NextDevicePathNode (Node)) {
    if ((DevicePathType (Node) == MESSAGING_DEVICE_PATH) &&
        ((DevicePathSubType (Node) == MSG_USB_DP) ||
         (DevicePathSubType (Node) == MSG_USB_CLASS_DP) ||
         (DevicePathSubType (Node) == MSG_USB_WWID_DP))) {
      return TRUE;
    }
  }

  return FALSE;
}

BOOLEAN
ArmdeckHandleIsUsb (
  IN EFI_HANDLE Handle
  )
{
  EFI_STATUS               Status;
  EFI_DEVICE_PATH_PROTOCOL *DevicePath;
  EFI_USB_IO_PROTOCOL      *UsbIo;

  Status = gBS->HandleProtocol (Handle, &gEfiUsbIoProtocolGuid,
                                (VOID **)&UsbIo);
  if (!EFI_ERROR (Status)) {
    return TRUE;
  }

  Status = gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid,
                                (VOID **)&DevicePath);
  if (!EFI_ERROR (Status)) {
    return ArmdeckDevicePathIsUsb (DevicePath);
  }

  return FALSE;
}


VOID
ArmdeckConnectControllers (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles;
  UINTN      Count;
  UINTN      Index;

  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (AllHandles, NULL, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
  }

  FreePool (Handles);
}

VOID
ArmdeckConnectStorage (
  VOID
  )
{
  ArmdeckConnectControllers ();
  MicroSecondDelay (ARMDECK_USB_SETTLE_US);
}

STATIC EFI_STATUS
ArmdeckOpenRoot (
  IN  EFI_HANDLE             FsHandle,
  OUT EFI_FILE_PROTOCOL      **Root
  )
{
  EFI_STATUS                       Status;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;

  *Root = NULL;
  Status = gBS->HandleProtocol (FsHandle, &gEfiSimpleFileSystemProtocolGuid,
                                (VOID **)&Fs);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return Fs->OpenVolume (Fs, Root);
}


STATIC EFI_STATUS
ArmdeckReadPathSimple (
  IN  EFI_HANDLE    FsHandle,
  IN  CONST CHAR16 *Path,
  OUT VOID        **Buffer,
  OUT UINTN        *BufferSize
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL *Root;
  EFI_FILE_PROTOCOL *File;
  EFI_FILE_INFO     *Info;
  UINTN              InfoSize;
  UINTN              ReadSize;

  *Buffer = NULL;
  *BufferSize = 0;
  File = NULL;
  Info = NULL;
  Root = NULL;

  Status = ArmdeckOpenRoot (FsHandle, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    Root->Close (Root);
    return Status;
  }

  InfoSize = SIZE_OF_EFI_FILE_INFO + 512;
  Info = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (EFI_ERROR (Status) || (Info->FileSize == 0) ||
      (Info->FileSize > ARMDECK_MAX_FILE)) {
    if (!EFI_ERROR (Status) && (Info->FileSize > ARMDECK_MAX_FILE)) {
      DEBUG ((EFI_D_ERROR, "LoadImg: Image size: 0x%lx bytes (%u bytes)\n",
              Info->FileSize, (UINT32)Info->FileSize));
      DEBUG ((EFI_D_ERROR, "BootImg: Image size too large: 0x%lx\n",
              Info->FileSize));
      Status = EFI_BAD_BUFFER_SIZE;
    } else if (!EFI_ERROR (Status)) {
      Status = EFI_NOT_FOUND;
    }
    goto Done;
  }

  *Buffer = AllocateZeroPool ((UINTN)Info->FileSize);
  if (*Buffer == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  ReadSize = (UINTN)Info->FileSize;
  Status = File->Read (File, &ReadSize, *Buffer);
  if (EFI_ERROR (Status) || (ReadSize != (UINTN)Info->FileSize)) {
    FreePool (*Buffer);
    *Buffer = NULL;
    if (!EFI_ERROR (Status)) {
      Status = EFI_DEVICE_ERROR;
    }
    goto Done;
  }

  *BufferSize = ReadSize;
  Status = EFI_SUCCESS;

Done:
  if (Info != NULL) {
    FreePool (Info);
  }
  if (File != NULL) {
    File->Close (File);
  }
  if (Root != NULL) {
    Root->Close (Root);
  }
  return Status;
}

EFI_STATUS
ArmdeckReadPath (
  IN  EFI_HANDLE    FsHandle,
  IN  CONST CHAR16 *Path,
  OUT VOID        **Buffer,
  OUT UINTN        *BufferSize
  )
{
  EFI_STATUS Status;

  Status = ArmdeckReadPathSimple (FsHandle, Path, Buffer, BufferSize);
  if (!EFI_ERROR (Status)) {
    return Status;
  }

  Status = ArmdeckReadHandleFat (FsHandle, Path, Buffer, BufferSize);
  if (!EFI_ERROR (Status)) {
    if ((StrStr (Path, L".img") != NULL) ||
        (StrStr (Path, L"Image") != NULL) ||
        (StrStr (Path, L"KERNEL") != NULL)) {
      DEBUG ((EFI_D_ERROR,
              "LoadImg: no boot image via SimpleFS - trying raw FAT\n"));
    }

    DEBUG ((EFI_D_ERROR,
            "RawFAT: recovered %s (%u bytes) via raw BlockIo\n",
            Path, (UINT32)*BufferSize));
  } else if ((Status != EFI_NOT_FOUND) && (Status != EFI_UNSUPPORTED)) {
    DEBUG ((EFI_D_ERROR, "RawFAT: raw FAT failed: %r (size %u)\n",
            Status, (UINT32)*BufferSize));
  }

  return Status;
}



BOOLEAN
ArmdeckNameEndsWithDtb (
  IN CONST CHAR16 *Name
  )
{
  UINTN Index;
  UINTN Len;
  CONST CHAR16 *Suffix = L".dtb";

  if (Name == NULL) {
    return FALSE;
  }

  Len = StrLen (Name);
  if (Len < 4) {
    return FALSE;
  }

  for (Index = 0; Index < 4; Index++) {
    if (CharToUpper (Name[Len - 4 + Index]) != CharToUpper (Suffix[Index])) {
      return FALSE;
    }
  }

  return TRUE;
}

/* ---- FsHandle → BlockIo → 文件读取（薄壳，走自家 ArmdeckFat） ---- */

STATIC EFI_STATUS
ArmdeckFatLocateBlockIo (
  IN  EFI_HANDLE               Handle,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo
  )
{
  EFI_STATUS                Status;
  EFI_DEVICE_PATH_PROTOCOL *DevicePath;
  EFI_DEVICE_PATH_PROTOCOL *Remaining;
  EFI_HANDLE                BioHandle;

  *BlockIo = NULL;
  Status = gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid,
                                (VOID **)BlockIo);
  if (!EFI_ERROR (Status) && (*BlockIo != NULL) &&
      ((*BlockIo)->Media != NULL) && (*BlockIo)->Media->MediaPresent) {
    return EFI_SUCCESS;
  }

  Status = gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid,
                                (VOID **)&DevicePath);
  if (EFI_ERROR (Status) || (DevicePath == NULL)) {
    return EFI_NOT_FOUND;
  }

  Remaining = DevicePath;
  BioHandle = NULL;
  Status = gBS->LocateDevicePath (&gEfiBlockIoProtocolGuid, &Remaining,
                                  &BioHandle);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->HandleProtocol (BioHandle, &gEfiBlockIoProtocolGuid,
                                (VOID **)BlockIo);
  if (EFI_ERROR (Status) || (*BlockIo == NULL) ||
      ((*BlockIo)->Media == NULL) || !(*BlockIo)->Media->MediaPresent) {
    return EFI_NOT_FOUND;
  }

  return EFI_SUCCESS;
}

/* 复制一个 CHAR16 路径段为就地大写的 ASCII 名（保留 '.'），ArmdeckFatLookup 只认
 * 大写 8.3 名。 */
STATIC VOID
ArmdeckFatSegToAscii (
  IN  CONST CHAR16 *Seg,
  IN  UINTN         Len,
  OUT CHAR8        *Out,
  IN  UINTN         OutSize
  )
{
  UINTN Index;

  if (OutSize == 0) {
    return;
  }

  for (Index = 0; (Index < Len) && (Index + 1 < OutSize); Index++) {
    CHAR16 Ch;

    Ch = Seg[Index];
    if ((Ch >= L'a') && (Ch <= L'z')) {
      Ch = (CHAR16)(Ch - 0x20);
    }

    Out[Index] = (CHAR8)Ch;
  }

  Out[Index] = '\0';
}

STATIC EFI_STATUS
ArmdeckReadHandleFat (
  IN  EFI_HANDLE     Handle,
  IN  CONST CHAR16  *Path,
  OUT VOID         **Buffer      OPTIONAL,
  OUT UINTN         *BufferSize
  )
{
  EFI_STATUS             Status;
  EFI_BLOCK_IO_PROTOCOL *BlockIo;
  ARMDECK_FAT_VOLUME     Vol;
  ARMDECK_FAT_ENTRY      Ent;
  UINT32                 Cluster;
  CONST CHAR16          *P;
  CHAR8                  Name[ARMDECK_FAT_SEG_NAME];
  VOID                  *FileBuf;
  UINT32                 BytesRead;

  if ((Handle == NULL) || (Path == NULL) || (BufferSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (Buffer != NULL) {
    *Buffer = NULL;
  }

  *BufferSize = 0;

  Status = ArmdeckFatLocateBlockIo (Handle, &BlockIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ArmdeckSdSetBlockIo (BlockIo);
  Status = ArmdeckFatMount (0, 0, &Vol);
  if (EFI_ERROR (Status)) {
    ArmdeckSdSetBlockIo (NULL);
    return Status;
  }

  Cluster = Vol.RootCluster;
  P = Path;
  while (*P != L'\0') {
    UINTN   N;
    BOOLEAN Last;

    if (*P == L'\\') {
      P++;
      continue;
    }

    N = 0;
    while ((*P != L'\0') && (*P != L'\\') && (N + 1 < sizeof (Name))) {
      P++;
      N++;
    }

    ArmdeckFatSegToAscii (P - N, N, Name, sizeof (Name));
    if (N == 0) {
      continue;
    }

    Last = (*P == L'\0');

    Status = ArmdeckFatLookup (0, &Vol, Cluster, Name, &Ent);
    if (EFI_ERROR (Status)) {
      Status = EFI_NOT_FOUND;
      goto Out;
    }

    if (!Last) {
      if (!Ent.IsDirectory) {
        Status = EFI_NOT_FOUND;
        goto Out;
      }

      Cluster = Ent.FirstCluster;
      continue;
    }

    if (Ent.IsDirectory || (Ent.Size == 0) || (Ent.Size > ARMDECK_MAX_FILE)) {
      Status = EFI_NOT_FOUND;
      goto Out;
    }

    if (Buffer == NULL) {
      *BufferSize = Ent.Size;
      Status = EFI_SUCCESS;
      goto Out;
    }

    FileBuf = AllocatePool (Ent.Size);
    if (FileBuf == NULL) {
      Status = EFI_OUT_OF_RESOURCES;
      goto Out;
    }

    Status = ArmdeckFatReadFile (0, &Vol, &Ent, Ent.Size, FileBuf, &BytesRead);
    if (EFI_ERROR (Status) || (BytesRead == 0)) {
      FreePool (FileBuf);
      Status = EFI_LOAD_ERROR;
      goto Out;
    }

    *Buffer = FileBuf;
    *BufferSize = BytesRead;
    Status = EFI_SUCCESS;
    goto Out;
  }

  Status = EFI_NOT_FOUND;

Out:
  ArmdeckSdSetBlockIo (NULL);
  return Status;
}
