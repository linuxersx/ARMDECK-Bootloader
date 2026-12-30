#ifndef ARMDECK_SD_H_
#define ARMDECK_SD_H_

#include <Uefi.h>
#include <Protocol/BlockIo.h>

/* 最近一次 ArmdeckSdReadBlocks() 的结果：块读取在哪一步放弃、首个块是否带
 * MBR 签名、其前八个字节以及第一个 MBR 分区项。 */
extern UINT32  mSdBlkFail;
extern UINT32  mSdBlkSig;
extern UINT32  mSdBlkWord0;
extern UINT32  mSdBlkWord1;
extern UINT32  mSdBlkPart0Type;
extern UINT32  mSdBlkPart0Lba;
extern UINT32  mSdBlkTypes;

/**
 * 通过固件自带 SD 驱动安装的 BlockIo handle，从卡上读取一段 512 字节的块。
 * 必须先执行 ArmdeckSdBringUp()；没有它记住的 handle 就没有可读取的路径。

 * @param[in]  Rca     未使用。固件 handle 已经选好了卡，但保留该参数以免改动
 *                     FAT 读取方的调用点。
 * @param[in]  Lba     起始块地址，单位是 512 字节的块。
 * @param[in]  Count   要读取的块数，至少为 1。
 * @param[out] Buffer  Count * 512 字节，被块内容覆盖。

 * @retval EFI_SUCCESS       块已读入 Buffer；mSdBlkSig 为 MBR 签名，
 *                           mSdBlkPart0* 为第一个分区。
 * @retval EFI_NOT_READY     尚无卡的 handle；请先调用 ArmdeckSdBringUp()。
 * @retval EFI_DEVICE_ERROR  固件 BlockIo 读取失败；见 mSdBlkFail。
 */
EFI_STATUS
ArmdeckSdReadBlocks (
  IN  UINT32  Rca,
  IN  UINT32  Lba,
  IN  UINT32  Count,
  OUT UINT8   *Buffer
  );

/**
 * 通过固件自带 SD 驱动安装的 BlockIo handle，往卡上写一段 512 字节的块。

 * 自研 FAT 写（ArmdeckFatWriteFile）走这条路，而不是固件的 SimpleFileSystem
 * 写驱动 —— 后者在固件里连读子目录都是坏的，实测还会把 FAT 卷（ESP）写坏。

 * @param[in]  Rca     未使用；见 ArmdeckSdReadBlocks()。
 * @param[in]  Lba     起始块地址，单位是 512 字节的块。
 * @param[in]  Count   要写的块数，至少为 1。
 * @param[in]  Buffer  Count * 512 字节，被写入卡。

 * @retval EFI_SUCCESS          块已写入卡。
 * @retval EFI_NOT_READY        尚无卡的 handle；请先调用 ArmdeckSdBringUp()。
 * @retval EFI_WRITE_PROTECTED  卡被驱动标记为只读。
 * @retval EFI_DEVICE_ERROR     固件 BlockIo 写入失败。
 */
EFI_STATUS
ArmdeckSdWriteBlocks (
  IN UINT32       Rca,
  IN UINT32       Lba,
  IN UINT32       Count,
  IN CONST UINT8  *Buffer
  );

/**
 * ROCKNIX 的 FixSdccForceSdhc 补丁在固件 SD 驱动里找到并改写的位置。
 * Sites 是可执行内存中匹配的指令组数量，Patched 是成功改写的数量，
 * First 是第一个被改写字的地址（无匹配时为 0）。
 */
extern UINT32  mSdBringUpTries;
extern UINT32  mSdFixSites;
extern UINT32  mSdFixPatched;
extern UINT64  mSdFixFirst;
/* b483: 两套 ACMD41 特征码的命中次数、已扫描次数（上限 8），以及整盘枚举
 * 诊断（磁盘总数 / 其中 SD 个数 / 兜底候选容量）。 */
extern UINT32  mSdFixVarA;
extern UINT32  mSdFixVarB;
extern UINT32  mSdFixScans;
extern UINT32  mSdDiskTotal;
extern UINT32  mSdDiskSd;
extern UINT64  mSdFallbackBytes;
extern BOOLEAN mSdConfirmed;
extern UINT32  mSdPostFbConnects;
extern UINT32  mSdFixScanMb;
extern UINT32  mSdFixDataHits;
extern UINT32  mSdFixSdStrHits;
extern UINT32  mSdFixBlkStrHits;
extern UINT32  mSdFixAnchorHits;
extern UINT32  mSdFixAnchorOld;
extern UINT32  mSdFixCodeMb;
extern UINT32  mSdFixDataMb;
extern UINT32  mSdXblRawPatHits;
extern UINT32  mSdXblRawAncHits;
extern UINT64  mSdXblRawLba;
extern UINT32  mSdXblRawHandles;
extern UINT32  mSdXblRawMb;
extern UINT32  mSdPartHits;
extern UINT64  mSdPartFirst;
extern UINT32  mSdPartPat0;
extern UINT32  mSdPartPat1;
extern UINT32  mSdUhsStrHits;
extern UINT32  mSdImgCount;
extern UINT32  mSdPreHits;
extern UINT32  mSdPatByteHits;
extern UINT32  mSdImgSdStr;

/* BlockIo handle 背后根设备的分类，取自 DevicePath 而不是 XBL 的 RemovableMedia
 * 标记：后者的取值在机型之间并不一致，靠它区分 SD 卡与内置盘会误判。 */
#define ARMDECK_BLK_UNKNOWN  0
#define ARMDECK_BLK_SD       1
#define ARMDECK_BLK_EMMC     2
#define ARMDECK_BLK_UFS      3
#define ARMDECK_BLK_USB      4
#define ARMDECK_BLK_NVME     5
#define ARMDECK_BLK_SATA     6
#define ARMDECK_BLK_SCSI     7
#define ARMDECK_BLK_OTHER    8

/**
 * 把 ARMDECK_BLK_* 分类转成人可读的设备类型名（"SD"/"UFS"/"USB"...）。

 * @param[in]  Kind  ARMDECK_BLK_* 之一。

 * @return 静态字符串，长度不超过 4。
 **/
CONST CHAR8 *
ArmdeckSdKindName (
  IN UINT32  Kind
  );

/* 最近一次 ArmdeckScanBlockIo() 按 DevicePath 分类的结果，用于面板诊断。 */
extern UINT32  mSdDpSdTotal;
extern UINT32  mSdDpInTotal;
extern UINT32  mSdDpUnTotal;

/**
 * 判断 BlockIo handle 背后是哪种根设备。

 * @param[in]  Handle  BlockIo handle。

 * @return ARMDECK_BLK_* 之一。
 **/
UINT32
ArmdeckSdDeviceKind (
  IN EFI_HANDLE  Handle
  );

/**
 * 扫描整设备的裸块 handle，寻找 SD 修正的字节序列。
 * 它从存储而不是内存读取固件镜像（不会触发异常），用于回答该 pattern 在本机
 * XBL 中是否存在。count 是字节组完全匹配的位置数，AncHits 是周边操作码完好但
 * 立即数已被改过的数量，Lba 是首个完全匹配所在块。
 */
VOID
ArmdeckScanRawDisk (
  VOID
  );

/**
 * 遍历每一个已加载的驱动镜像，寻找 ROCKNIX 第二个修正所改写的 PartitionDxe
 * 名称标记。设置 mSdImgCount 为看到的镜像数，mSdPartHits/mSdPartFirst 为标记
 * 出现次数与首个地址，mSdPartPat0/mSdPartPat1 为两种固件分支变体之后各有多少
 * 个标记。
 */
VOID
ArmdeckScanLoadedImages (
  VOID
  );

/**
 * ROCKNIX LinuxLoader "FixSdccForceSdhc" 修正的移植。XBL 派发的 SD 驱动位于
 * pre-OS 固件而非本应用中，因此无法在这里重新编译；改为就地给它的识别例程打
 * 补丁，这才让驱动绑定该卡并安装 BlockIo handle。被改写的指令及原因见实现。
 */
VOID
ArmdeckSdFixSdhc (
  VOID
  );

/**
 * 固件自带 SD 驱动在卡就绪后安装的 BlockIo handle，以及在其上找到的 FAT 卷
 * 的 LBA。在 ArmdeckSdBringUp() 成功之前为 NULL/0。
 */
extern EFI_BLOCK_IO_PROTOCOL  *mSdXblBlockIo;
extern UINT64                 mSdXblBytes;
extern UINT32                 mSdXblFatLba;

/**
 * b365: 切换 FAT 操作当前使用的 BlockIo。传 NULL 恢复用 SD 的
 * mSdXblBlockIo；浏览 U 盘时传 U 盘分区的 BlockIo（分区内 LBA 从 0 起），
 * 让自研 FAT（ArmdeckFat*）也能读写 U 盘。
 */
VOID
ArmdeckSdSetBlockIo (
  IN EFI_BLOCK_IO_PROTOCOL  *BlockIo
  );

/**
 * b473: 在主循环之外的长操作（SD 唤醒重试、卷扫描、读大文件）里泵一次
 * fastboot USB 事件。子菜单的扫描跑在按键事件回调里，期间菜单主循环不转，
 * 不泵的话主机的 fastboot 命令会超时（能连上但 flash/getvar 卡住）。
 * fastboot 未启动时是 no-op。
 */
VOID
ArmdeckUsbService (
  VOID
  );

/**
 * 唤醒固件 SD 驱动、等待卡并记住它的 BlockIo handle。任何希望走固件路径的读取
 * 之前调用一次；此后的 ArmdeckSdReadBlocks() 调用都经由它保存的 handle，
 * 这正是 FAT 读取方能从卡上启动的原因。

 * @return  卡上 FAT 卷的 LBA；没有卡就绪时为 0。
 */
UINT32
ArmdeckSdBringUp (
  VOID
  );

/** SD 是否已经在本次启动中确认可用（已拿到真卡 handle）。 */
BOOLEAN
ArmdeckSdIsReady (
  VOID
  );

/** 清掉"本次启动无卡"缓存，让下一次 ArmdeckSdBringUp() 重新探测（菜单内插卡用）。 */
VOID
ArmdeckSdResetProbe (
  VOID
  );

/**
 * b48: 收集卡上所有分区的起始 LBA（GPT/MBR，不判断文件系统类型）。调用方逐个
 * 用 ArmdeckFatMount() 判断是不是 FAT —— 日志要写到卡上每个 FAT 分区。
 * 返回填入 Lbas 的个数。
 */
UINT32
ArmdeckSdCollectPartLbas (
  IN  EFI_BLOCK_IO_PROTOCOL  *Bio,
  OUT UINT32                 *Lbas,
  IN  UINT32                  Max
  );

/**
 * b470: 与 ArmdeckSdCollectPartLbas() 相同，但按介质的真实块大小解析 GPT/MBR
 * （UFS 常见 4Kn），并把分区起始/长度统一换算成 512 字节单位，供
 * ArmdeckFatFsMountAt() 直接挂载。FatFs 的 diskio 层本来就用 bounce 缓冲处理
 * 非 512 介质，因此这条路径不受 BlockSize 限制。
 */
typedef struct {
  UINT32  StartLba;   /* 分区起始，单位 512 字节 */
  UINT64  Sectors;    /* 分区长度，单位 512 字节 */
} ARMDECK_PART_INFO;

UINT32
ArmdeckCollectPartitions (
  IN  EFI_BLOCK_IO_PROTOCOL  *Bio,
  OUT ARMDECK_PART_INFO      *Parts,
  IN  UINT32                  Max
  );

/**
 * b479: 从引导扇区/根目录读卷标，支持 FAT12/16/32 与 exFAT。
 * exFAT 的卷标不在引导扇区里（0x60 是根目录簇号），必须进根目录找 0x83 项。
 *
 * @param[in]  Bio       分区（或整盘 + Lba512）BlockIo
 * @param[in]  Lba512    卷起始，单位 512 字节（分区 Bio 传 0）
 * @param[out] Label     卷标，ASCII；读不到时为空串
 * @param[in]  LabelSize Label 缓冲区大小
 * @param[out] FsType    可选：FAT32 / FAT16 / exFAT
 * @param[in]  FsTypeSize FsType 缓冲区大小
 */
VOID
ArmdeckReadVolumeLabel (
  IN  EFI_BLOCK_IO_PROTOCOL  *Bio,
  IN  UINT32                  Lba512,
  OUT CHAR8                  *Label,
  IN  UINTN                   LabelSize,
  OUT CHAR8                  *FsType,
  IN  UINTN                   FsTypeSize,
  OUT UINT32                 *Serial OPTIONAL
  );

#endif
