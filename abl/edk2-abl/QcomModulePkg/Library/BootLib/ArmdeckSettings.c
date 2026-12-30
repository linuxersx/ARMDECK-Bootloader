/**
  ARMDECK 设置页与菜单设置持久化（见 ArmdeckSettings.h）。

  实现要点：
  - 持久化：UEFI 变量（NV，权威来源）+ misc 分区倒数第二块（兜底）。这个
    ABL 的变量存储要等 ExitBootServices 才落盘，而"重启"是 warm reset，读
    不到刚写的值，只有 misc 里的副本可靠。
  - 设置页所有选项统一 COMMON_FACTOR（30px CJK 字体），与主菜单选项同高；
    英文文本（含动态标签）以不可见 U+200B 前缀强制走 CJK 渲染路径，避免
    掉回 EFI 原生 sysfont 小字。

  Copyright (c) 2026. All rights reserved.
**/
#include <Uefi.h>
#include <Library/ArmdeckUiRender.h>

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckSettings.h>
#include <Library/ArmdeckModel.h>
#include <Library/ArmdeckBootEntries.h>
#include <Library/BootESP.h>
#include <Library/PartitionTableUpdate.h>
#include <Guid/GlobalVariable.h>

#define ARMDECK_MENU_VAR_NAME L"ArmdeckMenuCfg"
/* 加字段后换新 magic。b483 在 blob 末尾追加 Model[]，magic 换成 MSE3；
 * 读到旧 MSE2 副本时仍然采用它的 Settings（只是没有机型），避免升级后把
 * 用户已经选好的语言/自动启动重置掉。 */
#define ARMDECK_CFG_MAGIC    0x3345534DU /* 'MSE3'：含 Model[] */
#define ARMDECK_CFG_MAGIC_V2 0x3245534DU /* 'MSE2'：旧副本，无 Model[] */
#define ARMDECK_CFG_MODEL_LEN 64

/* misc 倒数第几块（0 = 最后一块，留给 ESP 选定；菜单设置用倒数第二块）。 */
#define ARMDECK_CFG_BLOCK_FROM_END 1

/* 不可见 U+200B（UTF-8 E2 80 8B）：加在英文文本前强制走 CJK 字体路径
 * （ArmdeckMsgHasNonAscii 判定），渲染时被 IGNORE_IF_NO_GLYPH 跳过。 */
#define ARMDECK_NON_ASCII_MARK "\xE2\x80\x8B"

typedef struct {
  /* 自动启动来源：0 = ABL菜单（停在菜单等按键），1 = Android，
   * 2 = 上次启动（持久化的引导项）。默认 1。 */
  UINT32 AutoBootSource;
  /* 开机长按音量加时直接启动的来源（Recovery 只在这一项里可选）：
   * 0 = Recovery（默认），1 = ESP，2 = Android。 */
  UINT32 HoldVolUpSource;
  UINT32 DebugLog; /* 1 = 面板日志开 */
  UINT32 SdLog;    /* 1 = 写 SD 卡日志开 */
  UINT32 Language; /* 0 = 中文，1 = English */
} ARMDECK_MENU_SETTINGS;

typedef struct {
  UINT32                Magic;
  ARMDECK_MENU_SETTINGS Settings;
  /* b483: 机型持久化兜底。部分 XBL 的变量服务只把 SetVariable() 留在内存里，
   * 重启后就没有了 —— 表现是每次开机都要重选机型。misc 是块设备，写得进去
   * 就一定读得回来，所以和设置共用这一块。 */
  CHAR8                 Model[ARMDECK_CFG_MODEL_LEN];
} ARMDECK_CFG_BLOB;

STATIC ARMDECK_MENU_SETTINGS mArmdeckSettings = { 1, 0, 0, 0, 0 };
STATIC ARMDECK_BOOT_SOURCE   mArmdeckOneShotSource = ARMDECK_BOOT_SOURCE_ANDROID;
/* 设置页当前/最近高亮项：切开关刷新、从还原确认页返回时保留。 */
STATIC UINT32               mArmdeckSettingsSel;
STATIC BOOLEAN               mArmdeckSettingsLoaded = FALSE;
STATIC BOOLEAN               mArmdeckPersistLoaded = FALSE;
STATIC BOOLEAN               mArmdeckLangFromNv = FALSE;
STATIC EFI_GUID              mArmdeckSettingsGuid = QCOM_TOKEN_SPACE_GUID;

/**
  读写 misc 分区倒数第 BlockFromEnd 块（页对齐缓冲，避免 UFS WriteBlocks
  拒绝栈缓冲）。BootESP 也要往 misc 里存"上次选定的 EFI"，共用这一份。
**/
BOOLEAN
ArmdeckSettingsMiscBlockIo (IN BOOLEAN Write, IN UINT32 BlockFromEnd,
                            IN OUT VOID *Buf, IN UINTN Size)
{
  EFI_STATUS        Status;
  PartiSelectFilter Filter;
  HandleInfo        Info[2];
  UINT32            MaxHandles = ARRAY_SIZE (Info);
  EFI_BLOCK_IO_PROTOCOL *Bio;
  EFI_PHYSICAL_ADDRESS  Page = 0;
  UINT64                Block;

  Filter.RootDeviceType = NULL;
  Filter.PartitionType  = NULL;
  Filter.VolumeName     = NULL;
  Filter.PartitionLabel = (CHAR16 *)L"misc";

  Status = GetBlkIOHandles (BLK_IO_SEL_PARTITIONED_GPT |
                                BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                                BLK_IO_SEL_MATCH_PARTITION_LABEL,
                            &Filter, Info, &MaxHandles);
  if (EFI_ERROR (Status) || (MaxHandles == 0)) {
    DEBUG ((EFI_D_WARN, "ARMDECK: misc handle -> %r\n", Status));
    return FALSE;
  }

  Bio = Info[0].BlkIo;
  if ((Bio == NULL) || (Bio->Media == NULL) ||
      (Bio->Media->BlockSize == 0) || (Bio->Media->LastBlock == 0) ||
      (Size > Bio->Media->BlockSize) ||
      (BlockFromEnd >= (UINT32)Bio->Media->LastBlock)) {
    return FALSE;
  }
  Block = (UINT64)(Bio->Media->LastBlock - 1 - BlockFromEnd);

  if (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, 1, &Page) !=
      EFI_SUCCESS) {
    return FALSE;
  }
  ZeroMem ((VOID *)(UINTN)Page, 4096);

  if (Write) {
    EFI_STATUS Ws;

    if (Bio->Media->ReadOnly) {
      gBS->FreePages (Page, 1);
      return FALSE;
    }
    CopyMem ((VOID *)(UINTN)Page, Buf, Size);
    /* WriteBlockToPartition 的 Offset 是块号，不是字节偏移。 */
    Ws = WriteBlockToPartition (Bio, Info[0].Handle, Block,
                                (UINT64)Bio->Media->BlockSize,
                                (VOID *)(UINTN)Page);
    gBS->FreePages (Page, 1);
    return !EFI_ERROR (Ws);
  } else {
    EFI_STATUS Rs;

    Rs = Bio->ReadBlocks (Bio, Bio->Media->MediaId, (EFI_LBA)Block,
                          Bio->Media->BlockSize, (VOID *)(UINTN)Page);
    if (!EFI_ERROR (Rs)) {
      CopyMem (Buf, (VOID *)(UINTN)Page, Size);
    }
    gBS->FreePages (Page, 1);
    return !EFI_ERROR (Rs);
  }
}

/**
  b504: 清 misc 开头的 QMMI/FFBM 标记。Android 的 bootloader_message.command
  在前 32 字节，GetFfbmCommand() 读到 "qmmi"/"ffbm-" 就会给内核加
  androidboot.mode=qmmi。这里只清 command 字段，其余 BCB 数据保留。
**/
BOOLEAN
ArmdeckMiscClearQmmi (VOID)
{
  EFI_STATUS            Status;
  PartiSelectFilter     Filter;
  HandleInfo            Info[2];
  UINT32                MaxHandles = ARRAY_SIZE (Info);
  EFI_BLOCK_IO_PROTOCOL *Bio;
  EFI_PHYSICAL_ADDRESS  Page = 0;
  BOOLEAN               Cleared = FALSE;

  Filter.RootDeviceType = NULL;
  Filter.PartitionType  = NULL;
  Filter.VolumeName     = NULL;
  Filter.PartitionLabel = (CHAR16 *)L"misc";

  Status = GetBlkIOHandles (BLK_IO_SEL_PARTITIONED_GPT |
                                BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                                BLK_IO_SEL_MATCH_PARTITION_LABEL,
                            &Filter, Info, &MaxHandles);
  if (EFI_ERROR (Status) || (MaxHandles == 0)) {
    return FALSE;
  }
  Bio = Info[0].BlkIo;
  if ((Bio == NULL) || (Bio->Media == NULL) || Bio->Media->ReadOnly ||
      (Bio->Media->BlockSize < 64)) {
    return FALSE;
  }
  if (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, 1, &Page) !=
      EFI_SUCCESS) {
    return FALSE;
  }

  Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, 0,
                            Bio->Media->BlockSize, (VOID *)(UINTN)Page);
  if (!EFI_ERROR (Status)) {
    CHAR8 *Cmd = (CHAR8 *)(UINTN)Page;

    if ((AsciiStrnCmp (Cmd, "qmmi", 4) == 0) ||
        (AsciiStrnCmp (Cmd, "ffbm-", 5) == 0)) {
      ZeroMem (Cmd, 32);
      Status = WriteBlockToPartition (Bio, Info[0].Handle, 0,
                                      (UINT64)Bio->Media->BlockSize,
                                      (VOID *)(UINTN)Page);
      Cleared = !EFI_ERROR (Status);
    }
  }
  gBS->FreePages (Page, 1);
  return Cleared;
}

STATIC VOID
ArmdeckMenuLoadSettings (VOID);

/**
  读回 misc 里的配置块。只有 magic 是 MSE3/MSE2 才算有记录；MSE2 副本没有
  Model[] 字段，读出来后按空串处理（其余字段照常可用）。
**/
STATIC BOOLEAN
ArmdeckCfgReadBlob (OUT ARMDECK_CFG_BLOB *Blob)
{
  if (Blob == NULL) {
    return FALSE;
  }
  ZeroMem (Blob, sizeof (*Blob));
  if (!ArmdeckSettingsMiscBlockIo (FALSE, ARMDECK_CFG_BLOCK_FROM_END, Blob,
                                   sizeof (*Blob))) {
    return FALSE;
  }
  if ((Blob->Magic != ARMDECK_CFG_MAGIC) &&
      (Blob->Magic != ARMDECK_CFG_MAGIC_V2)) {
    ZeroMem (Blob, sizeof (*Blob));
    return FALSE;
  }
  /* 旧副本（MSE2）里这块是设置结构后面的垃圾字节，强制截断。 */
  if (Blob->Magic == ARMDECK_CFG_MAGIC_V2) {
    ZeroMem (Blob->Model, sizeof (Blob->Model));
  }
  Blob->Model[ARMDECK_CFG_MODEL_LEN - 1] = '\0';
  return TRUE;
}

STATIC VOID
ArmdeckMenuSaveSettings (VOID)
{
  EFI_STATUS      Status;
  ARMDECK_CFG_BLOB CfgBlob;

  /* 保存前把两个日志开关的当前状态同步进设置结构。 */
  mArmdeckSettings.DebugLog = ArmdeckLogIsEnabled () ? 1 : 0;
  mArmdeckSettings.SdLog    = ArmdeckLogSdEnabled () ? 1 : 0;

  /* NV 优先（权威来源） */
  Status = gRT->SetVariable (
      ARMDECK_MENU_VAR_NAME, &mArmdeckSettingsGuid,
      EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
          EFI_VARIABLE_RUNTIME_ACCESS,
      sizeof (mArmdeckSettings), &mArmdeckSettings);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "ARMDECK: nv set settings -> %r\n", Status));
  }

  /* misc 分区倒数第二块兜底（重启后立即可见）。先读回旧块保留 Model：
   * 用户在设置页改语言/自动启动时不能把机型兜底副本擦掉。 */
  if (!ArmdeckCfgReadBlob (&CfgBlob)) {
    ZeroMem (&CfgBlob, sizeof (CfgBlob));
    /* 没有旧块：退一步用内存里的当前机型，避免第一次保存设置就丢掉机型。 */
    ArmdeckModelGetSelected (CfgBlob.Model, sizeof (CfgBlob.Model));
  }
  CfgBlob.Magic    = ARMDECK_CFG_MAGIC;
  CfgBlob.Settings = mArmdeckSettings;
  if (!ArmdeckSettingsMiscBlockIo (TRUE, ARMDECK_CFG_BLOCK_FROM_END, &CfgBlob,
                                   sizeof (CfgBlob))) {
    DEBUG ((EFI_D_WARN, "ARMDECK: misc set settings failed\n"));
  }
}

STATIC VOID
ArmdeckMenuLoadSettings (VOID)
{
  EFI_STATUS Status;
  UINTN      Size;
  ARMDECK_CFG_BLOB CfgBlob;

  if (mArmdeckSettingsLoaded) {
    return;
  }
  mArmdeckSettingsLoaded = TRUE;

  /* NV 读到就用（Language 以 NV 为权威，misc 只在 NV 缺失时兜底）。 */
  Size = sizeof (mArmdeckSettings);
  Status = gRT->GetVariable (ARMDECK_MENU_VAR_NAME, &mArmdeckSettingsGuid,
                             NULL, &Size, &mArmdeckSettings);
  if (!EFI_ERROR (Status) && (Size >= sizeof (mArmdeckSettings))) {
    /* NV 里有记录：字段按原值采用。AutoBootSource == 0 是用户**显式**选的
     * ABL，必须保留；只有越界（没写过 / 记录损坏）才落回 Android(1)。 */
    if (mArmdeckSettings.AutoBootSource <= ARMDECK_BOOT_SOURCE_MAX) {
      /* 有效（0 = 显式 ABL，也算有效）。 */
    } else {
      mArmdeckSettings.AutoBootSource = 1;
    }
    if (mArmdeckSettings.HoldVolUpSource >= ARMDECK_HOLDVOLUP_COUNT) {
      mArmdeckSettings.HoldVolUpSource = 0;
    }
    if (mArmdeckSettings.DebugLog > 1) {
      mArmdeckSettings.DebugLog = 0;
    }
    if (mArmdeckSettings.SdLog > 1) {
      mArmdeckSettings.SdLog = 0;
    }
    if (mArmdeckSettings.Language <= 1) {
      mArmdeckLangFromNv = TRUE;
    }

    /* v5: 迁移 v2 旧占位副本。v2 时代只有语言字段有意义，AutoBoot/
     * HoldVolUp/日志全是占位 0（导致"自动启动=ABL"、不按键就进菜单）。
     * 读到这种全 0 占位副本时按用户要求把默认自动启动改为 Android，
     * 保留语言。 */
    if ((mArmdeckSettings.AutoBootSource == 0) &&
        (mArmdeckSettings.HoldVolUpSource == 0) &&
        (mArmdeckSettings.DebugLog == 0) && (mArmdeckSettings.SdLog == 0)) {
      mArmdeckSettings.AutoBootSource = 1;
    }
    return;
  }

  /* misc 兜底：只有 magic 匹配才认为"有记录"——此时字段按原值采用（含
   * AutoBootSource == 0 的显式 ABL，必须保留）；读不到 / magic 不匹配 =
   * 没有记录，保持上面的静态默认（自动启动 Android = 1）。
   * b483: ArmdeckCfgReadBlob() 同时接受 MSE2（旧副本），升级后设置不丢。 */
  if (ArmdeckCfgReadBlob (&CfgBlob)) {
    if (CfgBlob.Settings.AutoBootSource <= ARMDECK_BOOT_SOURCE_MAX) {
      mArmdeckSettings.AutoBootSource = CfgBlob.Settings.AutoBootSource;
    } else {
      mArmdeckSettings.AutoBootSource = 1;
    }
    if (CfgBlob.Settings.HoldVolUpSource < ARMDECK_HOLDVOLUP_COUNT) {
      mArmdeckSettings.HoldVolUpSource = CfgBlob.Settings.HoldVolUpSource;
    }
    if (CfgBlob.Settings.DebugLog <= 1) {
      mArmdeckSettings.DebugLog = CfgBlob.Settings.DebugLog;
    }
    if (CfgBlob.Settings.SdLog <= 1) {
      mArmdeckSettings.SdLog = CfgBlob.Settings.SdLog;
    }
    if (CfgBlob.Settings.Language <= 1) {
      mArmdeckSettings.Language = CfgBlob.Settings.Language;
    }
  }
}

/**
  b483: 把选中的机型写进 misc 配置块（兜底副本）。NV 变量在部分 XBL 上不落盘，
  这里是重启后唯一可靠的来源。保留块里已有的设置字段（没有旧块时用当前内存值，
  也就是刚 LoadSettings 出来的结果）。

  @retval TRUE  misc 写入成功。
**/
BOOLEAN
ArmdeckSettingsSaveModel (
  IN CONST CHAR8  *Model
  )
{
  ARMDECK_CFG_BLOB CfgBlob;
  UINTN            Len;

  if (Model == NULL) {
    return FALSE;
  }

  if (!ArmdeckCfgReadBlob (&CfgBlob)) {
    /* 没写过配置块：用内存里的设置（LoadSettings 幂等，必要时从 NV 补）。 */
    ArmdeckMenuLoadSettings ();
    ZeroMem (&CfgBlob, sizeof (CfgBlob));
    CfgBlob.Settings = mArmdeckSettings;
  }

  Len = AsciiStrLen (Model);
  if (Len >= ARMDECK_CFG_MODEL_LEN) {
    Len = ARMDECK_CFG_MODEL_LEN - 1;
  }
  ZeroMem (CfgBlob.Model, sizeof (CfgBlob.Model));
  CopyMem (CfgBlob.Model, Model, Len);
  CfgBlob.Magic = ARMDECK_CFG_MAGIC;

  return ArmdeckSettingsMiscBlockIo (TRUE, ARMDECK_CFG_BLOCK_FROM_END, &CfgBlob,
                                     sizeof (CfgBlob));
}

/**
  b483: 从 misc 配置块读回机型兜底副本。NV 读不到时才用。

  @retval TRUE  块里有非空机型，已按 Size（含结尾 NUL）截断拷进 Buf。
**/
BOOLEAN
ArmdeckSettingsLoadModel (
  OUT CHAR8  *Buf,
  IN  UINTN   Size
  )
{
  ARMDECK_CFG_BLOB CfgBlob;
  UINTN            Len;

  if ((Buf == NULL) || (Size == 0)) {
    return FALSE;
  }
  Buf[0] = '\0';

  if (!ArmdeckCfgReadBlob (&CfgBlob) || (CfgBlob.Model[0] == '\0')) {
    return FALSE;
  }

  Len = AsciiStrLen (CfgBlob.Model);
  if (Len >= Size) {
    Len = Size - 1;
  }
  CopyMem (Buf, CfgBlob.Model, Len);
  Buf[Len] = '\0';
  return TRUE;
}

/* ---- 冲突规避（前向声明，实现在"切换逻辑"一节） ---- */

STATIC BOOLEAN
ArmdeckHoldConflicts (
  IN UINT32 HoldCode,
  IN UINT32 AutoBootCode
  );

STATIC UINT32
ArmdeckNextHoldVolUp (
  IN UINT32 HoldCode,
  IN UINT32 AutoBootCode
  );

/**
  从 misc 分区读回菜单设置（进程内幂等），覆盖内存值并应用日志开关。
  只在 UFS/块设备就绪之后调用。magic 不匹配或读取失败时保持现有值。
**/
VOID
ArmdeckMenuLoadPersistedSettings (VOID)
{
  ARMDECK_CFG_BLOB CfgBlob;

  if (mArmdeckPersistLoaded) {
    return;
  }
  mArmdeckPersistLoaded = TRUE;

  ArmdeckMenuLoadSettings ();

  ZeroMem (&CfgBlob, sizeof (CfgBlob));
  if (!ArmdeckSettingsMiscBlockIo (FALSE, ARMDECK_CFG_BLOCK_FROM_END, &CfgBlob,
                                   sizeof (CfgBlob)) ||
      (CfgBlob.Magic != ARMDECK_CFG_MAGIC)) {
    /* 首次启动 —— misc 里还没有配置（或读失败）。写入当前默认值，让后续
     * 每次开机都有确定的值。 */
    ArmdeckMenuSaveSettings ();
    return;
  }

  /* magic 匹配 = 有记录：AutoBootSource 按原值采用（0 = 显式 ABL，保留）。
   * 记录无效时**不动**内存值 —— 那是上面 NV 解析出来的（可能是显式 ABL），
   * 不能被顶回 Android。 */
  if (CfgBlob.Settings.AutoBootSource <= ARMDECK_BOOT_SOURCE_MAX) {
    mArmdeckSettings.AutoBootSource = CfgBlob.Settings.AutoBootSource;
  }
  if (CfgBlob.Settings.HoldVolUpSource < ARMDECK_HOLDVOLUP_COUNT) {
    mArmdeckSettings.HoldVolUpSource = CfgBlob.Settings.HoldVolUpSource;
  }

  /* v300: 日志开关最后应用 —— 放在上面那行之后，否则关掉日志时这行就没了。 */
  if (CfgBlob.Settings.DebugLog <= 1) {
    mArmdeckSettings.DebugLog = CfgBlob.Settings.DebugLog;
    ArmdeckLogSetEnabled (CfgBlob.Settings.DebugLog != 0);
  }
  if (CfgBlob.Settings.SdLog <= 1) {
    mArmdeckSettings.SdLog = CfgBlob.Settings.SdLog;
    ArmdeckLogSetSdEnabled (CfgBlob.Settings.SdLog != 0);
  }

  /* Language 以 NV 为权威，misc 只在 NV 缺失时兜底。 */
  if ((!mArmdeckLangFromNv) && (CfgBlob.Settings.Language <= 1)) {
    mArmdeckSettings.Language = CfgBlob.Settings.Language;
  }

  /* v5: 迁移 v2 旧占位副本（同上：全 0 占位 → 默认自动启动 Android）。 */
  if ((mArmdeckSettings.AutoBootSource == 0) &&
      (mArmdeckSettings.HoldVolUpSource == 0) &&
      (mArmdeckSettings.DebugLog == 0) && (mArmdeckSettings.SdLog == 0)) {
    mArmdeckSettings.AutoBootSource = 1;
  }

  /* 长按音量加若和自动启动撞了同一个来源，挪到下一个可用项并落盘。 */
  if (ArmdeckHoldConflicts (mArmdeckSettings.HoldVolUpSource,
                            mArmdeckSettings.AutoBootSource)) {
    mArmdeckSettings.HoldVolUpSource =
        ArmdeckNextHoldVolUp (mArmdeckSettings.HoldVolUpSource,
                              mArmdeckSettings.AutoBootSource);
    ArmdeckMenuSaveSettings ();
  }
}

/* ---- 设置页标签。英文以不可见 U+200B 前缀强制走 CJK 字体路径。 ---- */

STATIC CHAR8 *mArmdeckDebugLogLabelsZh[2] = {
    "> 调试日志：已禁用",
    "> 调试日志：已启用",
};
STATIC CHAR8 *mArmdeckDebugLogLabelsEn[2] = {
    ARMDECK_NON_ASCII_MARK "> Debug log: off",
    ARMDECK_NON_ASCII_MARK "> Debug log: on",
};

STATIC CHAR8 *mArmdeckSdLogLabelsZh[2] = {
    "> 日志写到SD卡 (SD上FAT32分区)：关",
    "> 日志写到SD卡 (SD上FAT32分区)：开",
};
STATIC CHAR8 *mArmdeckSdLogLabelsEn[2] = {
    ARMDECK_NON_ASCII_MARK "> Log to SD card (FAT32 on SD): off",
    ARMDECK_NON_ASCII_MARK "> Log to SD card (FAT32 on SD): on",
};

/* 长按音量加：Recovery / ESP / Android。 */
STATIC CHAR8 *mArmdeckHoldVolUpLabelsZh[ARMDECK_HOLDVOLUP_COUNT] = {
    "> 长按音量加：Recovery",
    "> 长按音量加：ESP",
    "> 长按音量加：Android",
};
STATIC CHAR8 *mArmdeckHoldVolUpLabelsEn[ARMDECK_HOLDVOLUP_COUNT] = {
    ARMDECK_NON_ASCII_MARK "> Hold Vol+: Recovery",
    ARMDECK_NON_ASCII_MARK "> Hold Vol+: ESP",
    ARMDECK_NON_ASCII_MARK "> Hold Vol+: Android",
};

/* 长按音量加选项 -> 引导来源。索引 0 用 ARMDECK_BOOT_SOURCE_MAX 表示
 * "不进任何 boot source"（等价于原厂的 Recovery 路径）。 */
STATIC CONST ARMDECK_BOOT_SOURCE
    mArmdeckHoldVolUpSources[ARMDECK_HOLDVOLUP_COUNT] = {
        ARMDECK_BOOT_SOURCE_MAX, /* Recovery */
        ARMDECK_BOOT_SOURCE_ESP,
        ARMDECK_BOOT_SOURCE_ANDROID,
};

/* 设置页。下标：0=标题 1=分隔线 2=切换槽位 3=调试日志 4=SD卡日志
 * 5=自动启动 6=长按音量加 7=还原ABL为默认状态 8=返回 —— ArmdeckMenuShowSettingsScreen()
 * 按这些下标刷新动态标签。标题与选项统一 COMMON_FACTOR（30px）。 */
STATIC MENU_MSG_INFO mArmdeckSettingsMenuZh[] = {
    {{"ARMDECK 设置"},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{""},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{"> 切换启动槽位：_a"},
     COMMON_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_SLOT},
    {{"> 调试日志：已启用"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_DEBUGLOG},
    {{"> 日志写到SD卡 (SD上FAT32分区)：开"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_SDLOG},
    {{"> 长按音量加：关闭"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_HOLDVOLUP},
    {{"> 清除QMMI标记"},
     COMMON_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_CLEAR_QMMI},
    {{"> 还原ABL为默认状态"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_RESET_DEFAULTS},
    {{"> 返回"},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_BACK},
};

STATIC MENU_MSG_INFO mArmdeckSettingsMenuEn[] = {
    {{ARMDECK_NON_ASCII_MARK "ARMDECK Settings"},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{""},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{ARMDECK_NON_ASCII_MARK "> Switch boot slot: _a"},
     COMMON_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_SLOT},
    {{ARMDECK_NON_ASCII_MARK "> Debug log: on"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_DEBUGLOG},
    {{ARMDECK_NON_ASCII_MARK "> Log to SD card (FAT32 on SD): on"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_SDLOG},
    {{ARMDECK_NON_ASCII_MARK "> Hold Vol+: Recovery"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_TOGGLE_HOLDVOLUP},
    {{ARMDECK_NON_ASCII_MARK "> Clear QMMI flag"},
     COMMON_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_CLEAR_QMMI},
    {{ARMDECK_NON_ASCII_MARK "> Restore ABL defaults"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_RESET_DEFAULTS},
    {{ARMDECK_NON_ASCII_MARK "> Back"},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_BACK},
};

/* "切换启动槽位"的动态标签缓冲（显示当前 active slot 的 _a/_b）。 */
STATIC CHAR8 mArmdeckSlotLabel[48];

/* b409: 设置页每项一句说明（顺序 = 列表选项顺序：槽位/内存日志/SD 日志/
 * 自动启动/长按音量加/还原默认/返回）。 */
STATIC CONST CHAR8 *mArmdeckSettingsDescZh[] = {
    "切换 Android 的启动槽（_a / _b）。",
    "打开/关闭内存里的调试日志。",
    "把调试日志写到 SD 卡的 FAT32 分区。",
    "开机长按音量加时进入 Recovery / ESP / Android。",
    "清除 misc 里的 QMMI/FFBM 工厂标记（androidboot.mode=qmmi）。",
    "清除 ABL 的 NV 与 misc 设置，恢复默认状态。",
    "回到主菜单。",
};

STATIC CONST CHAR8 *mArmdeckSettingsDescEn[] = {
    "Switch the Android boot slot (_a / _b).",
    "Enable or disable the in-memory debug log.",
    "Write the debug log to the SD card FAT32 partition.",
    "Action when Vol+ is held at power-on: Recovery / ESP / Android.",
    "Clear the QMMI/FFBM factory flag in misc (androidboot.mode=qmmi).",
    "Clear ABL NV and misc settings and restore defaults.",
    "Back to the main menu.",
};

/* ---- 绘制 ---- */

EFI_STATUS
ArmdeckMenuShowSettingsScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  UINT32 PrevType = OptionMenuInfo->Info.MenuType;
  UINT32 KeepSel  = 0;

  ArmdeckMenuLoadSettings ();
  /* 进设置页前先把 misc 里的副本读回来（幂等），保证显示的是真实值。 */
  ArmdeckMenuLoadPersistedSettings ();
  if (PrevType == DISPLAY_MENU_ARMDECK_SETTINGS) {
    KeepSel = OptionMenuInfo->Info.OptionIndex;
  } else if (PrevType == DISPLAY_MENU_ARMDECK_RESET) {
    KeepSel = mArmdeckSettingsSel;
  }
  mArmdeckSettingsSel = KeepSel;
  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));

  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_SETTINGS;

  {
    MENU_MSG_INFO *Menu =
        ArmdeckMenuLangIsEnglish () ? mArmdeckSettingsMenuEn
                                    : mArmdeckSettingsMenuZh;
    BOOLEAN English = ArmdeckMenuLangIsEnglish ();

    /* "切换启动槽位"标签：显示当前 active slot。 */
    {
      Slot CurSlot = GetCurrentSlotSuffix ();

      AsciiSPrint (mArmdeckSlotLabel, sizeof (mArmdeckSlotLabel),
                   English ? ARMDECK_NON_ASCII_MARK "> Switch boot slot: %a"
                           : "> 切换启动槽位：%a",
                   ((CurSlot.Suffix[0] == L'_') && (CurSlot.Suffix[1] == L'b'))
                       ? "b"
                       : "a");
      SetMenuMsgInfo (&Menu[2], mArmdeckSlotLabel,
                      COMMON_FACTOR, BGR_YELLOW, BGR_BLACK, OPTION_ITEM, 0,
                      ARMDECK_TOGGLE_SLOT);
    }

    SetMenuMsgInfo (&Menu[3],
                    (English ? mArmdeckDebugLogLabelsEn
                             : mArmdeckDebugLogLabelsZh)[ArmdeckLogIsEnabled ()
                                                             ? 1
                                                             : 0],
                    COMMON_FACTOR, BGR_GREEN, BGR_BLACK, OPTION_ITEM, 0,
                    ARMDECK_TOGGLE_DEBUGLOG);

    SetMenuMsgInfo (&Menu[4],
                    (English ? mArmdeckSdLogLabelsEn
                             : mArmdeckSdLogLabelsZh)[ArmdeckLogSdEnabled ()
                                                          ? 1
                                                          : 0],
                    COMMON_FACTOR, BGR_GREEN, BGR_BLACK, OPTION_ITEM, 0,
                    ARMDECK_TOGGLE_SDLOG);

    SetMenuMsgInfo (
        &Menu[5],
        (English ? mArmdeckHoldVolUpLabelsEn
                 : mArmdeckHoldVolUpLabelsZh)[mArmdeckSettings.HoldVolUpSource %
                                              ARMDECK_HOLDVOLUP_COUNT],
        COMMON_FACTOR, BGR_GREEN, BGR_BLACK, OPTION_ITEM, 0,
        ARMDECK_TOGGLE_HOLDVOLUP);

    {
      ARMDECK_UI_MENU Cfg;
      CHAR8           Title[128];

      ArmdeckUiTextClean (Menu[0].Msg, Title, sizeof (Title), FALSE, TRUE);
      ZeroMem (&Cfg, sizeof (Cfg));
      Cfg.Title       = Title;
      Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
      Cfg.Footer      = English ? "VOL  Select    POWER  Confirm"
                                : "音量键 选择    电源键 确认";
      Cfg.PageDesc    = English
                            ? "Auto boot, logs, language and factory reset; "
                              "VOL selects, POWER confirms."
                            : "自动启动、日志、语言、还原默认等设置；"
                              "音量键选择，电源键确认。";
      Cfg.Descs       = English ? mArmdeckSettingsDescEn
                                : mArmdeckSettingsDescZh;
      Cfg.DescCount   = ARRAY_SIZE (mArmdeckSettingsDescZh);
      Cfg.DescHeading = English ? "Info" : "说明";
      Cfg.Selection   = KeepSel;
      (VOID)ArmdeckUiMenuShow (OptionMenuInfo, Menu,
                               ARRAY_SIZE (mArmdeckSettingsMenuZh), &Cfg);
      mArmdeckSettingsSel = OptionMenuInfo->Info.OptionIndex;
    }
  }

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_SETTINGS;
  OptionMenuInfo->Info.TimeoutTime = 0;

  return EFI_SUCCESS;
}

/* ---- 「还原ABL为默认状态」 ---- */

/* 二次确认页（照 ArmdeckUninstallMenu.c 的样式；取消项复用现有
 * ARMDECK_SETTINGS 动作，直接回设置页）。 */
STATIC MENU_MSG_INFO mArmdeckResetMenuZh[] = {
    {{"还原ABL为默认状态"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"将清零 ABL 写入 misc 的设置块与 ESP 选定块，并删除 ABL 自己的 NV 变量；"
      "自动启动/长按音量加/日志/语言恢复出厂默认（自动启动=Android）。"},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"仅重置 ABL 设置，不影响你的系统与数据。"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"____________________"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{"> 确认还原"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_RESET_CONFIRM},
    {{"> 取消"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_SETTINGS},
};

STATIC MENU_MSG_INFO mArmdeckResetMenuEn[] = {
    {{ARMDECK_NON_ASCII_MARK "Restore ABL defaults"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{ARMDECK_NON_ASCII_MARK
      "ABL's misc config and ESP selection blocks will be zeroed and ABL's own "
      "NV variables deleted; auto boot / hold Vol+ / logs / language revert to "
      "defaults (auto boot = Android)."},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{ARMDECK_NON_ASCII_MARK
      "Only ABL settings are reset; your system and data are untouched."},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"____________________"},
     COMMON_FACTOR,
     BGR_SILVER,
     BGR_BLACK,
     LINEATION,
     0,
     NOACTION},
    {{ARMDECK_NON_ASCII_MARK "> Restore"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_RESET_CONFIRM},
    {{ARMDECK_NON_ASCII_MARK "> Cancel"},
     COMMON_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ARMDECK_SETTINGS},
};

/* b409: 还原确认页每项说明（确认 / 取消）。 */
STATIC CONST CHAR8 *mArmdeckResetDescZh[] = {
    "清零 ABL 设置与 NV 变量，恢复出厂默认。",
    "不还原，回设置页。",
};

STATIC CONST CHAR8 *mArmdeckResetDescEn[] = {
    "Clear ABL settings/NV and restore factory defaults.",
    "Do not reset; back to Settings.",
};

VOID
ArmdeckMenuShowResetScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  MENU_MSG_INFO *Menu;
  BOOLEAN        English = ArmdeckMenuLangIsEnglish ();
  CHAR8          Title[128];
  ARMDECK_UI_MENU Cfg;

  if (OptionMenuInfo->Info.MenuType == DISPLAY_MENU_ARMDECK_SETTINGS) {
    mArmdeckSettingsSel = OptionMenuInfo->Info.OptionIndex;
  }
  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_ARMDECK_RESET;

  Menu = English ? mArmdeckResetMenuEn : mArmdeckResetMenuZh;
  ArmdeckUiTextClean (Menu[0].Msg, Title, sizeof (Title), FALSE, TRUE);

  ZeroMem (&Cfg, sizeof (Cfg));
  Cfg.Title       = Title;
  Cfg.TitlePx     = ARMDECK_UI_PX_TITLE;
  Cfg.Footer      = English ? "VOL  Select    POWER  Confirm"
                            : "音量键 选择    电源键 确认";
  Cfg.PageDesc    = English
                        ? "Clears ABL settings/NV and restores defaults; "
                          "VOL selects, POWER confirms."
                        : "清零 ABL 设置与 NV 并恢复默认；音量键选择，电源键确认。";
  Cfg.Descs       = English ? mArmdeckResetDescEn : mArmdeckResetDescZh;
  Cfg.DescCount   = ARRAY_SIZE (mArmdeckResetDescZh);
  Cfg.DescHeading = English ? "Info" : "说明";
  (VOID)ArmdeckUiMenuShow (OptionMenuInfo, Menu,
                           ARRAY_SIZE (mArmdeckResetMenuZh), &Cfg);

  OptionMenuInfo->Info.MenuType    = DISPLAY_MENU_ARMDECK_RESET;
  OptionMenuInfo->Info.TimeoutTime = 0;
}

/* 删除一个 ABL 自己写的 NV 变量：DataSize = 0 即删除（属性传 0）。只删 ABL
 * 写的，不碰 XBL / 系统的变量。 */
STATIC VOID
ArmdeckDeleteOwnNvVariable (IN EFI_GUID *Guid, IN CHAR16 *Name)
{
  EFI_STATUS Status;

  Status = gRT->SetVariable (Name, Guid, 0, 0, NULL);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
    DEBUG ((EFI_D_WARN, "ARMDECK: delete NV %s -> %r\n", Name, Status));
  }
}

/**
  还原 ABL 为出厂默认：
  1) 清零 ABL 写进 misc 的所有块（设置块 + ESP 选定块）；
  2) 删除 ABL 自己写的 NV 变量（设置 / ESP 选定 / 日志开关 / GOP 旋转 / 机型）；
  3) 内存态恢复静态默认（自动启动 = Android）。
  只在块设备/UFS 就绪之后、应用上下文里调用（设置页里满足条件）。
**/
VOID
ArmdeckMenuResetToDefaults (VOID)
{
  UINT8 Zero[16];

  /* 3) 内存态恢复静态默认 {1,0,0,0,0}：自动启动 Android、长按音量加
   *    Recovery、日志关、语言中文。 */
  mArmdeckSettings.AutoBootSource = 1;
  mArmdeckSettings.HoldVolUpSource = 0;
  mArmdeckSettings.DebugLog        = 0;
  mArmdeckSettings.SdLog           = 0;
  mArmdeckSettings.Language        = 0;
  mArmdeckOneShotSource            = ARMDECK_BOOT_SOURCE_ANDROID;

  /* 日志开关同步关掉，让设置页立刻反映默认值。（这些 setter 会写一份 NV
   * 镜像，随后被下面的删除清掉。） */
  ArmdeckLogSetSdEnabled (FALSE);
  ArmdeckLogSetEnabled (FALSE);

  /* 1) 清 misc 设置块（倒数第二块）—— 写 0 长度即可，辅助函数先把页缓冲
   *    清零再拷贝 Size 字节。 */
  ZeroMem (Zero, sizeof (Zero));
  if (!ArmdeckSettingsMiscBlockIo (TRUE, ARMDECK_CFG_BLOCK_FROM_END, Zero,
                                   sizeof (Zero))) {
    DEBUG ((EFI_D_WARN, "ARMDECK: reset cfg misc failed\n"));
  }

  /* ESP 选定块（misc 最后一块）+ 内存缓存 + NV 一并清除。 */
  BootEspResetSelection ();

  /* b504: 顺带清掉 misc 开头的 QMMI/FFBM 标记（工厂 MMI cookie）。 */
  (VOID)ArmdeckMiscClearQmmi ();

  /* 2) 删除 ABL 自己的 NV 变量（全部挂在 QCOM_TOKEN_SPACE_GUID 下）。 */
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckMenuCfg");
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckEspSel");
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckLogCfg");
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckSdLogCfg");
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckMark");
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckLastLog");
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckGopRotCw");
  ArmdeckDeleteOwnNvVariable (&mArmdeckSettingsGuid, L"ArmdeckModel");
  /* 再用写入机型 NV 时的同一 GUID 删一遍，并清内存选中态：即使将来两个
   * GUID 漂移也不会漏删（当前 QCOM_TOKEN_SPACE_GUID == mModelGuid）。 */
  ArmdeckModelClearSelected ();

  /* b504: 清掉「启动选项」记住的"上次启动"条目（主菜单会显示它的名字）。 */
  ArmdeckBootEntriesClearLast ();

  /* b504: 清掉引导来源/模式这两个设置层留下的持久化记录，避免还原后
   * 仍按旧选择（Linux / ESP / 上次启动）去引导。 */
  ArmdeckDeleteOwnNvVariable (&gEfiGlobalVariableGuid, L"BootMode");
  ArmdeckDeleteOwnNvVariable (&gEfiGlobalVariableGuid, L"BootSourceMode");
  ArmdeckDeleteOwnNvVariable (&gArmdeckVariableGuid, L"ArmdeckBootMode");
  ArmdeckDeleteOwnNvVariable (&gArmdeckVariableGuid, L"ArmdeckBootSource");
  ArmdeckDeleteOwnNvVariable (&gArmdeckVariableGuid, L"ModelSelection");
  ArmdeckDeleteOwnNvVariable (&gArmdeckVariableGuid, L"GrubSelection");

  DEBUG ((EFI_D_INFO, "ARMDECK: settings restored to defaults\n"));
}

/* ---- 切换逻辑 ---- */

/* "长按音量加"和"自动启动"不能指向同一个来源（否则两个设置冲突）。
 * 自动启动没有 Recovery，所以只有 Android / ESP 会撞。返回 TRUE 表示撞了。 */
STATIC BOOLEAN
ArmdeckHoldConflicts (
  IN UINT32 HoldCode,
  IN UINT32 AutoBootCode
  )
{
  if ((HoldCode >= ARMDECK_HOLDVOLUP_COUNT) || (AutoBootCode == 0) ||
      (AutoBootCode > ARMDECK_BOOT_SOURCE_MAX)) {
    return FALSE;
  }

  return mArmdeckHoldVolUpSources[HoldCode] ==
         (ARMDECK_BOOT_SOURCE)(AutoBootCode - 1);
}

/* 从 HoldCode 往后找第一个不与自动启动冲突的选项。 */
STATIC UINT32
ArmdeckNextHoldVolUp (IN UINT32 HoldCode, IN UINT32 AutoBootCode)
{
  UINT32 i;

  for (i = 1; i <= ARMDECK_HOLDVOLUP_COUNT; i++) {
    UINT32 Next = (HoldCode + i) % ARMDECK_HOLDVOLUP_COUNT;

    if (!ArmdeckHoldConflicts (Next, AutoBootCode)) {
      return Next;
    }
  }

  return HoldCode;
}

VOID
ArmdeckMenuCycleDebugLog (VOID)
{
  ArmdeckLogSetEnabled (!ArmdeckLogIsEnabled ());
  /* 立刻持久化，否则重启后开关会被默认值顶掉。 */
  ArmdeckMenuSaveSettings ();
}

VOID
ArmdeckMenuCycleSdLog (VOID)
{
  ArmdeckLogSetSdEnabled (!ArmdeckLogSdEnabled ());
  ArmdeckMenuSaveSettings ();
}

/* 自动启动来源：ABL -> Android -> ESP -> ABL。切完保证"长按音量加"不撞。 */
VOID
ArmdeckMenuCycleAutoBoot (VOID)
{
  /* 显示顺序：Android -> ABL菜单 -> 上次启动。持久化编号保持旧语义
   * （0=菜单，1=Android，2=上次启动），旧设备升级后 "2" 从 ESP 变成上次启动。 */
  STATIC CONST UINT32 Order[3] = { 1, 0, 2 };
  UINT32 i;
  UINT32 Next;

  ArmdeckMenuLoadSettings ();
  Next = Order[0];
  for (i = 0; i < ARRAY_SIZE (Order); i++) {
    if (Order[i] == mArmdeckSettings.AutoBootSource) {
      Next = Order[(i + 1) % ARRAY_SIZE (Order)];
      break;
    }
  }
  mArmdeckSettings.AutoBootSource = Next;

  if (ArmdeckHoldConflicts (mArmdeckSettings.HoldVolUpSource,
                            mArmdeckSettings.AutoBootSource)) {
    mArmdeckSettings.HoldVolUpSource =
        ArmdeckNextHoldVolUp (mArmdeckSettings.HoldVolUpSource,
                              mArmdeckSettings.AutoBootSource);
  }
  ArmdeckMenuSaveSettings ();
}

/* 长按音量加来源：在 Recovery / ESP / Android 间循环，跳过被"自动启动"
 * 占用的来源。 */
VOID
ArmdeckMenuCycleHoldVolUp (VOID)
{
  ArmdeckMenuLoadSettings ();
  mArmdeckSettings.HoldVolUpSource = ArmdeckNextHoldVolUp (
      mArmdeckSettings.HoldVolUpSource, mArmdeckSettings.AutoBootSource);
  ArmdeckMenuSaveSettings ();
}

/* 切换 Android 系统槽（active slot）：读当前槽、切到另一个；SetActiveSlot()
 * 会同步 GPT 属性（清 UNBOOTABLE、重置 retry、拉满优先级）并配对 UFS boot
 * LUN。只切换、不重启，改动下次启动生效。
 * 注意：这是 Android 系统槽（boot_a/boot_b），与 ABL 自己的 abl_a/abl_b
 * 无关；效果等价于 `fastboot set_active <另一个槽>`。 */
VOID
ArmdeckMenuToggleActiveSlot (VOID)
{
  Slot       Current = GetCurrentSlotSuffix ();
  Slot       Target;
  EFI_STATUS Status;

  if ((Current.Suffix[0] == L'_' && Current.Suffix[1] == L'a') ||
      (Current.Suffix[0] == L'a')) {
    StrCpyS (Target.Suffix, MAX_SLOT_SUFFIX_SZ, L"_b");
  } else {
    StrCpyS (Target.Suffix, MAX_SLOT_SUFFIX_SZ, L"_a");
  }

  Status = SetActiveSlot (&Target, TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ARMDECK: switch active slot to %s failed: %r\n",
            Target.Suffix, Status));
    return;
  }
}

/* ---- 引导来源查询 / one-shot ---- */

ARMDECK_BOOT_SOURCE
ArmdeckMenuGetBootSource (VOID)
{
  ArmdeckMenuLoadSettings ();
  return mArmdeckOneShotSource;
}

VOID
ArmdeckMenuSetOneShotBootSource (ARMDECK_BOOT_SOURCE Source)
{
  if (Source < ARMDECK_BOOT_SOURCE_MAX) {
    mArmdeckOneShotSource = Source;
  }
}

ARMDECK_BOOT_SOURCE
ArmdeckMenuGetAutoBootSource (VOID)
{
  ArmdeckMenuLoadSettings ();
  if (mArmdeckSettings.AutoBootSource == 0) {
    return ARMDECK_BOOT_SOURCE_MAX;
  }

  return (ARMDECK_BOOT_SOURCE)(mArmdeckSettings.AutoBootSource - 1);
}

CONST CHAR8 *
ArmdeckMenuAutoBootLabel (VOID)
{
  STATIC CHAR8 LastLabel[128];

  ArmdeckMenuLoadSettings ();
  switch (mArmdeckSettings.AutoBootSource) {
  case 0:
    return ArmdeckMenuLangIsEnglish () ? "ABL menu" : "ABL菜单";
  case 1:
    return "Android";
  case 2:
    /* 有「上次启动」记录时直接显示条目名，不再只显示“上次启动”。 */
    if (ArmdeckBootEntriesLastName (LastLabel, sizeof (LastLabel))) {
      return LastLabel;
    }
    return ArmdeckMenuLangIsEnglish () ? "Last boot" : "上次启动";
  default:
    return "?";
  }
}

ARMDECK_BOOT_SOURCE
ArmdeckMenuGetHoldVolUpSource (VOID)
{
  ArmdeckMenuLoadSettings ();
  if (mArmdeckSettings.HoldVolUpSource >= ARMDECK_HOLDVOLUP_COUNT) {
    return ARMDECK_BOOT_SOURCE_MAX;
  }

  return mArmdeckHoldVolUpSources[mArmdeckSettings.HoldVolUpSource];
}

/* ---- 语言 ---- */

BOOLEAN
ArmdeckMenuLangIsEnglish (VOID)
{
  ArmdeckMenuLoadSettings ();
  return mArmdeckSettings.Language != 0;
}

VOID
ArmdeckMenuCycleLanguage (VOID)
{
  ArmdeckMenuLoadSettings ();
  mArmdeckSettings.Language = mArmdeckSettings.Language ? 0 : 1;
  ArmdeckMenuSaveSettings ();
  DEBUG ((EFI_D_INFO, "ARMDECK: language -> %s\n",
          mArmdeckSettings.Language ? "English" : "中文"));
}

