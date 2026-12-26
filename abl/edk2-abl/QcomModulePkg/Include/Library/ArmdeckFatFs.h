/**
  FatFs 接入层：把 ABL 枚举到的 FAT 分区绑定成 FatFs 逻辑盘，并提供整文件
  读取和日志追加写。

  写能力只用于启动日志（ARMDECK.LOG）；其它调用方只应使用读取接口。

  Copyright (c) 2026. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef _ARMDECK_FATFS_H_
#define _ARMDECK_FATFS_H_

#include <Uefi.h>
#include <Protocol/BlockIo.h>

/* 「启动选项」使用的逻辑盘数量（0..7）；8 保留给 SD 日志写入，避免和
 * 正在扫描的卷共用同一个 FATFS 对象；9 给「浏览分区文件」的自研 FAT 挂载
 * （见 ARMDECK_FATFS_ESP_DRIVE），避免和上面两类互相顶掉。 */
#define ARMDECK_FATFS_DRIVES      8
#define ARMDECK_FATFS_LOG_DRIVE   8
#define ARMDECK_FATFS_ESP_DRIVE   9
#define ARMDECK_FATFS_SLOTS       10

/**
  绑定一个逻辑盘并立即挂载。同一 Drive 重复绑定会先卸载旧盘。

  @param[in] Drive  FatFs 逻辑盘号，0 .. ARMDECK_FATFS_DRIVES-1。
  @param[in] Bio    该分区起始处的 BlockIo（卷内 LBA 从 0 起）。

  @retval EFI_SUCCESS  挂载成功。
  @retval EFI_NOT_FOUND  分区没有可用的 FAT/exFAT 文件系统。
  @retval EFI_INVALID_PARAMETER  参数非法。
**/
EFI_STATUS
ArmdeckFatFsMount (
  IN UINT8                  Drive,
  IN EFI_BLOCK_IO_PROTOCOL  *Bio
  );

/**
  在整盘 BlockIo 上挂载从 BaseLba（512 字节扇区）开始的分区。日志写入 SD 时
  只有整盘 handle 和分区 LBA，用这个入口。
**/
EFI_STATUS
ArmdeckFatFsMountAt (
  IN UINT8                  Drive,
  IN EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN UINT32                 BaseLba
  );

/** 卸载逻辑盘，失败（没有挂载）也安全。 **/
VOID
ArmdeckFatFsUnmount (
  IN UINT8  Drive
  );

/**
  读取整个文件到新分配的缓冲。路径是卷内路径，不带盘号，例如 "\\boot\\Image"。
  成功时调用方负责 FreePool(*Buffer)。

  @retval EFI_SUCCESS        文件已读完。
  @retval EFI_NOT_FOUND      路径不存在或不是文件。
  @retval EFI_OUT_OF_RESOURCES  内存不足。
  @retval EFI_DEVICE_ERROR   读失败。
**/
EFI_STATUS
ArmdeckFatFsReadFile (
  IN  UINT8         Drive,
  IN  CONST CHAR8   *Path,
  OUT VOID          **Buffer,
  OUT UINTN         *Size
  );

/**
  同 ArmdeckFatFsReadFile，但读进调用方缓冲。BufSize 不够时返回
  EFI_BUFFER_TOO_SMALL，并通过 *Size 返回文件大小。
**/
EFI_STATUS
ArmdeckFatFsReadFileTo (
  IN  UINT8         Drive,
  IN  CONST CHAR8   *Path,
  OUT VOID          *Buffer,
  IN  UINTN         BufSize,
  OUT UINTN         *Size
  );

/**
  把一段文本追加到指定盘的 \\ARMDECK.LOG。每次写完立即 f_sync 并关闭，保证
  交接内核/EFI 前落盘。
**/
EFI_STATUS
ArmdeckFatFsAppendLog (
  IN UINT8         Drive,
  IN CONST CHAR8   *Text,
  IN UINTN         Len
  );

/** 覆盖写一个文件（日志快照用）。**/
EFI_STATUS
ArmdeckFatFsWriteFile (
  IN UINT8         Drive,
  IN CONST CHAR8   *Path,
  IN CONST VOID    *Buffer,
  IN UINTN         Len
  );

/** 是否已经挂载。 **/
BOOLEAN
ArmdeckFatFsIsMounted (
  IN UINT8  Drive
  );

#endif /* _ARMDECK_FATFS_H_ */
