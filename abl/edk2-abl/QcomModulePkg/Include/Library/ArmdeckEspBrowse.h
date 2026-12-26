/**
  ESP 浏览器：主菜单「浏览 ESP」进入。列出"可引导"的 FAT 分区——SD 卡与内置
  储存**同一套判据**：分区根目录有 \EFI 文件夹，或有名字符合"文件过滤"的文件
  （.EFI 后缀 或 内核镜像名）。可下钻目录、选定 .EFI / 内核镜像启动；选中的
  卷与路径由 BootESP 持久化，「启动 ESP」菜单项下次直接用它。

  目录内：文件夹全部列出；文件只列 .EFI 与内核镜像名（与分区判定共用同一个
  "文件过滤"，即 ArmdeckEspNameIsEfi()）。

  Copyright (c) 2026. All rights reserved.
**/

#ifndef _ARMDECKESP_BROWSE_H_
#define _ARMDECKESP_BROWSE_H_

#include <Uefi.h>
#include <Library/DrawUI.h>

/* 打开浏览器：扫描含 \EFI 的卷并绘制初始视图（卷列表）。主菜单
 * ARMDECK_ESP_BROWSE 进入时调用。 */
EFI_STATUS
ArmdeckMenuShowEspFileScreen (OPTION_MENU_INFO *OptionMenuInfo);

/* 浏览器按键处理：ARMDECK_ESP_DIR / ARMDECK_ESP_UP / ARMDECK_ESP_FILE /
 * ARMDECK_ESP_VOLSEL 都转到这里。运行在 MenuKeysHandler 内部，只重绘页面，
 * 绝不重绘按键事件。 */
EFI_STATUS
ArmdeckMenuEspAction (OPTION_MENU_INFO *OptionMenuInfo);

/* 浏览 ESP 条目滚动（Delta = -1 上 / +1 下）。 */
VOID
ArmdeckEspScroll (OPTION_MENU_INFO *OptionMenuInfo, IN INTN Delta);

/* b415: 滚动请求的应用上下文消费（只重画列表窗口/滚动条）。 */
VOID
ArmdeckEspServiceRepaint (VOID);

/**
 * 浏览 ESP 页的长按动作：长按音量上 = 返回主菜单，长按音量下 = 重选分区。
 * 短按（滚动）由 MenuKeysDetection 的 MenuKeysHandler 直接调 ArmdeckEspScroll()。
 */
VOID
ArmdeckEspLongPress (OPTION_MENU_INFO *OptionMenuInfo, IN INTN Delta);

/* 文件名是否像内核镜像（KERNEL/zImage/Image/vmlinuz/initrd…）。用于「启动 ESP」
 * 按文件类型自动选择 bootcfw 或 EFI 链式加载。 */
BOOLEAN
ArmdeckEspNameIsKernel (
  IN CONST CHAR8  *Name
  );

/* 文件名是否"可列出/可引导"：.EFI 后缀，或内核镜像名（见 NameIsKernel）。
 * 「浏览 ESP」的**文件显示过滤**与**分区是否可引导**判定共用这一个函数——
 * 只有这一套"文件过滤"，别另造。 */
BOOLEAN
ArmdeckEspNameIsEfi (
  IN CONST CHAR8  *Name
  );

/* 引导一个已读入内存的文件（.EFI 链式加载）：浏览 ESP 与启动 ESP 共用。 */
EFI_STATUS
ArmdeckEspBootFile (
  IN EFI_HANDLE     FsHandle,
  IN CONST CHAR16  *FullPath,
  IN CONST CHAR8   *AsciiName,
  IN VOID          *Buffer,
  IN UINTN          Size
  );

#endif /* _ARMDECKESP_BROWSE_H_ */
