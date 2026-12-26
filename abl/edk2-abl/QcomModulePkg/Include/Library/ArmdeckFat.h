/** @file
  microSD 卡用的最小 FAT32 读取器。

  卡通过 ArmdeckSdReadBlocks() 读取，它走固件自带 SD 驱动安装的 BlockIo
  handle。这里只实现加载器所需的那么点 FAT：解析 BPB、遍历一条目录链、拷出
  文件。全部按 8.3 处理，这也是 EFI 系统分区和启动 FAT 卷在加载器所询问的
  路径上唯一会用到的形式。

  Copyright (c) 2026, AYANEO. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#ifndef ARMDECK_FAT_H
#define ARMDECK_FAT_H

#define ARMDECK_FAT_NAME_MAX  13

/* 本读取器能处理的最大簇。64 扇区即 32 KB 簇，已远超任何启动 FAT 卷的用量。 */
#define ARMDECK_FAT_CLUSTER_SECTORS_MAX  64

typedef struct {
  UINT32    PartitionLba;        /* 卷起始的绝对 LBA */
  UINT32    FatStartLba;         /* 第一个 FAT 的绝对 LBA */
  UINT32    DataStartLba;        /* 簇 2 的绝对 LBA */
  UINT32    BytesPerSector;
  UINT32    SectorsPerCluster;
  UINT32    ReservedSectors;
  UINT32    NumFats;
  UINT32    FatSizeSectors;
  UINT32    RootCluster;         /* FAT32: 根目录簇；FAT16: 0（固定根目录区） */
  UINT32    TotalSectors;
  UINT32    ClusterCount;
  UINT32    FatBits;             /* 16 或 32 */
  UINT32    RootDirLba;          /* FAT16 固定根目录区起始 LBA（FAT32 为 0） */
  UINT32    RootDirSectors;      /* FAT16 固定根目录区扇区数（FAT32 为 0） */
} ARMDECK_FAT_VOLUME;

/* 长文件名（LFN）最长 255 个 UTF-16 字符；转成单字节 ASCII 后上限按下取 256。 */
#define ARMDECK_FAT_LFN_MAX  256

typedef struct {
  CHAR8      Name[ARMDECK_FAT_NAME_MAX];    /* 8.3 短名（Lookup 用，始终有效） */
  CHAR8      LongName[ARMDECK_FAT_LFN_MAX]; /* 长名（显示用），无 LFN 时为空串 */
  UINT32     Size;
  UINT32     FirstCluster;
  BOOLEAN    IsDirectory;
} ARMDECK_FAT_ENTRY;

/* 最近一次 ArmdeckFatMount() 的结果：成功为 0，否则为放弃的步骤；mFatEntries
 * 为首次根目录扫描遍历到的目录项数。 */
extern UINT32  mFatFail;
extern UINT32  mFatEntries;
extern CHAR8   mFatFirst[ARMDECK_FAT_NAME_MAX];

/**
 * 读取某个卷的 FAT32 引导扇区并推算其几何参数。

 * @param[in]  Rca           未使用；见 ArmdeckSdReadBlocks()。
 * @param[in]  PartitionLba  FAT 分区的起始扇区，来自 MBR。
 * @param[out] Volume        成功时被填充。

 * @retval EFI_SUCCESS       卷已解析且可用。
 * @retval EFI_UNSUPPORTED   不是 FAT32 卷（或几何参数无法使用）。
 * @retval EFI_DEVICE_ERROR  读取失败；见 mSdBlkFail。
 */
EFI_STATUS
ArmdeckFatMount (
  IN  UINT32              Rca,
  IN  UINT32              PartitionLba,
  OUT ARMDECK_FAT_VOLUME  *Volume
  );

/**
 * 在目录中查找一个 8.3 名称。

 * @param[in]  Rca         未使用；见 ArmdeckSdReadBlocks()。
 * @param[in]  Volume      已挂载的卷。
 * @param[in]  DirCluster  存放目录的簇，通常是 Volume->RootCluster 或某个子目录
 *                         的 FirstCluster。
 * @param[in]  Name83      大写的 8.3 名称，如 "EFI" 或 "BOOTAA64.EFI"。
 * @param[out] Entry       找到名称时被填充。

 * @retval EFI_SUCCESS    名称在目录中，Entry 对其作了描述。
 * @retval EFI_NOT_FOUND  目录链已结束仍未匹配。
 * @retval EFI_DEVICE_ERROR  读取失败；见 mSdBlkFail。
 */
EFI_STATUS
ArmdeckFatLookup (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  UINT32                    DirCluster,
  IN  CONST CHAR8               *Name83,
  OUT ARMDECK_FAT_ENTRY         *Entry
  );

/**
 * 把文件从已挂载的卷拷贝到调用方内存。

 * @param[in]  Rca         未使用；见 ArmdeckSdReadBlocks()。
 * @param[in]  Volume      已挂载的卷。
 * @param[in]  Entry       由 ArmdeckFatLookup() 找到的文件，不是目录。
 * @param[in]  BufferSize  Buffer 的字节大小。
 * @param[out] Buffer      被填入 min(Entry->Size, BufferSize) 字节。
 * @param[out] BytesRead   实际拷贝的字节数。

 * @retval EFI_SUCCESS        文件（或能放下的那部分）已读入。
 * @retval EFI_BUFFER_TOO_SMALL  BufferSize < Entry->Size。
 * @retval EFI_DEVICE_ERROR   读取失败；见 mSdBlkFail。
 */
EFI_STATUS
ArmdeckFatReadFile (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  CONST ARMDECK_FAT_ENTRY   *Entry,
  IN  UINT32                    BufferSize,
  OUT VOID                      *Buffer,
  OUT UINT32                    *BytesRead
  );

/**
 * 把内存中的数据写成一个文件（覆盖同名文件）。

 * 这是自研 FAT 的写路径：直接经 ArmdeckSdWriteBlocks() 落盘，不碰固件的
 * SimpleFileSystem 写驱动（后者在固件里连读子目录都是坏的，实测还会把 FAT
 * 卷写坏）。只在根目录下建 8.3 文件，够写启动日志用。

 * @param[in]  Rca          未使用；见 ArmdeckSdReadBlocks()。
 * @param[in]  Volume       已挂载的卷。
 * @param[in]  Name83       大写的 8.3 名称，如 "ABLLOG.TXT"。
 * @param[in]  Data         要写入的字节。
 * @param[in]  Size         字节数；0 时建一个空文件。
 * @param[out] BytesWritten 可选；实际写入的字节数。

 * @retval EFI_SUCCESS           文件已写入（同名文件被覆盖）。
 * @retval EFI_OUT_OF_RESOURCES  卷上剩余空间不足。
 * @retval EFI_DEVICE_ERROR      读写失败；见 mSdBlkFail。
 */
EFI_STATUS
ArmdeckFatWriteFile (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  CONST CHAR8               *Name83,
  IN  CONST VOID                *Data,
  IN  UINT32                    Size,
  OUT UINT32                    *BytesWritten OPTIONAL
  );

/**
 * 遍历一条目录链中的每一个目录项。

 * 每个有效项调用一次回调（长文件名、已删除项和卷标会像 ArmdeckFatLookup() 那样
 * 被跳过），并传入一个完整填充的 ARMDECK_FAT_ENTRY。回调返回 TRUE 会提前结束
 * 遍历。

 * @param[in]  Rca         未使用；见 ArmdeckSdReadBlocks()。
 * @param[in]  Volume      已挂载的卷。
 * @param[in]  DirCluster  存放目录的簇。
 * @param[in]  Callback    每个目录项调用一次；返回 TRUE 结束遍历。
 * @param[in]  Context     回传给回调的不透明指针。

 * @retval EFI_SUCCESS       整个目录（或回调所要的那部分）已遍历完。
 * @retval EFI_DEVICE_ERROR  读取失败；见 mSdBlkFail。
 */
typedef
BOOLEAN
(*ARMDECK_FAT_ENUM_CB) (
  IN CONST ARMDECK_FAT_ENTRY  *Entry,
  IN VOID                     *Context
  );

EFI_STATUS
ArmdeckFatEnumDir (
  IN  UINT32                    Rca,
  IN  CONST ARMDECK_FAT_VOLUME  *Volume,
  IN  UINT32                    DirCluster,
  IN  ARMDECK_FAT_ENUM_CB       Callback,
  IN  VOID                      *Context
  );

#endif
