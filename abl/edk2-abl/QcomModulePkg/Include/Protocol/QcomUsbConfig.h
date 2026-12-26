/** @file
  XBL USB Config protocol (not in the public QcomModulePkg pin).

  GUID taken from the SM8750 ABL PE (RVA 0x8aa20). Vtable layout:
  UINT32 indices from FUN_0004a33c (local_88 is uint *).

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#ifndef QCOM_USB_CONFIG_H_
#define QCOM_USB_CONFIG_H_

#include <Uefi.h>

#define QCOM_USB_CONFIG_PROTOCOL_GUID \
  { 0xe722b03f, 0xb250, 0x42ce, \
    { 0x8e, 0xbd, 0x5b, 0xd5, 0x18, 0x12, 0xd0, 0x37 } }

extern EFI_GUID gQcomUsbConfigProtocolGuid;

/** Compiled revision compared against UsbEnableVbus. */
#define ARMDECK_USB_CFG_COMPILED_REV  0x00010005

/** ConfigUsb(..., 1, 0): XHCI host. */
#define ARMDECK_USB_CFG_HOST_XHCI  1

/*
 * Slots = UINT32 index from the start of the protocol.
 * AArch64 pointers: slot 2 → offset 8, slot 4 → 16, etc.
 */
#define ARMDECK_USB_CFG_GET_CORE_BASE     2
#define ARMDECK_USB_CFG_CONFIG_USB        4
#define ARMDECK_USB_CFG_GET_HOST_CORE     0x0E
#define ARMDECK_USB_CFG_START_CONTROLLER  0x14
#define ARMDECK_USB_CFG_PRE_CONFIG        0x16
#define ARMDECK_USB_CFG_GET_VBUS_STATUS   0x26
#define ARMDECK_USB_CFG_ENABLE_VBUS       0x28

typedef
EFI_STATUS
(EFIAPI *ARMDECK_USB_CFG_FN2) (
  IN VOID   *This,
  IN UINTN  Arg1
  );

typedef
EFI_STATUS
(EFIAPI *ARMDECK_USB_CFG_FN3) (
  IN VOID   *This,
  IN UINTN  Arg1,
  IN UINTN  Arg2
  );

typedef
EFI_STATUS
(EFIAPI *ARMDECK_USB_FN_GET_CORE_BASE) (
  IN  VOID    *This,
  IN  UINTN    Core,
  OUT UINTN   *Base
  );

typedef
EFI_STATUS
(EFIAPI *ARMDECK_USB_FN_GET_HOST_CORE) (
  IN     VOID    *This,
  IN     UINTN    Arg1,
  IN     UINTN    Arg2,
  IN OUT UINT32  *Core
  );

typedef
EFI_STATUS
(EFIAPI *ARMDECK_USB_FN_GET_VBUS) (
  IN  VOID    *This,
  IN  UINTN    Core,
  OUT UINT32  *Status
  );

#endif
