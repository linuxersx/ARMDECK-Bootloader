#ifndef __BOOTESP_H__
#define __BOOTESP_H__

#include <Uefi.h>
#include <Library/BaseLib.h>

EFI_STATUS
EFIAPI
BootESP (VOID);

/**
  记录 ESP 浏览器里选定的卷与文件路径（.EFI，后选覆盖先选）。之后 BootESP()
  会优先启动它；没有选定时仍按默认的 \EFI\BOOT\BOOTAA64.EFI 搜索。

  @param[in] Volume    SimpleFileSystem 卷句柄，NULL 表示清除选定。
  @param[in] Path      卷根目录起算的完整 UTF-16 路径（如 L"\\EFI\\BOOT\\BOOTAA64.EFI"）。
**/
VOID
BootEspSetSelection (IN EFI_HANDLE Volume, IN CONST CHAR16 *Path);

/** 清除选定，回到默认路径搜索。 **/
VOID
BootEspClearSelection (VOID);

/** 彻底清除"上次选定的 EFI"：内存缓存 + misc 记录 + NV 变量。用于设置页的
    「还原 ABL 为默认状态」；之后 BootEspGetSelection() 返回 FALSE、
    BootEspGetSelectionText() 显示 "NOT FOUND"。 **/
VOID
BootEspResetSelection (VOID);

/** 把当前选定再写一次（用在 StartImage 之前，把落盘时机压到最小）。 **/
VOID
BootEspCommitSelection (VOID);

/** 从持久化位置（misc / SD 文件 / NV）恢复上次选定，进程内只做一次。 **/
VOID
BootEspRestoreSelection (VOID);

/**
  Read or write one whole block inside the `misc` partition, counted from the
  end of the partition (BlockFromEnd 0 = last block, 1 = the one before it).

  Small blobs that must survive a reboot are stored here because the UEFI
  variable store in this ABL does not flush until ExitBootServices, which a
  plain warm reset never reaches. The tail of `misc` is used so Android's
  bootloader_message at the head stays untouched.

  @param[in]     Write         TRUE to write, FALSE to read.
  @param[in]     BlockFromEnd  0 = last block, 1 = the one before, ...
  @param[in,out] Buf           Data to write / buffer that receives the read.
  @param[in]     Size          Bytes to copy in/out (must be <= block size).

  @retval TRUE   The block was read or written successfully.
**/
BOOLEAN
BootEspMiscBlockIo (IN BOOLEAN Write, IN UINT32 BlockFromEnd, IN OUT VOID *Buf,
                    IN UINTN Size);


/**
  读回当前选定，供菜单显示。

  @param[out] Volume    SimpleFileSystem 卷句柄，没有选定时为 NULL。
  @param[out] Path      UTF-16 路径缓冲区。
  @param[in]  PathSize  Path 的字符数。

  @retval TRUE   存在有效选定。
**/
BOOLEAN
BootEspGetSelection (OUT EFI_HANDLE *Volume,
                     OUT CHAR16 *Path,
                     IN  UINTN PathSize);

/* b371: 概括选定为 "SD:EFI\BOOT" / "USB:EFI\BOOT" 之类的短标签（主菜单用）。 */
VOID
BootEspGetSelectionText (OUT CHAR8 *Out, IN UINTN Size);

#endif // __BOOTESP_H__