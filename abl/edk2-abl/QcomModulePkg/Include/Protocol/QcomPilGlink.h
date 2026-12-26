/** @file
  XBL PIL and Glink (FUN_0004bd6c / 4bba4). GUIDs from the SM8750 PE.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#ifndef QCOM_PIL_GLINK_H_
#define QCOM_PIL_GLINK_H_

#include <Uefi.h>

#define QCOM_PIL_PROTOCOL_GUID \
  { 0x1f4f1da3, 0x4d8d, 0x4894, \
    { 0xba, 0x2a, 0x13, 0xd3, 0x20, 0x7f, 0x97, 0x39 } }

#define QCOM_GLINK_PROTOCOL_GUID \
  { 0x7429eb07, 0xf2e3, 0x4a6b, \
    { 0xaa, 0x96, 0xc9, 0x09, 0xcd, 0x95, 0x6e, 0xf7 } }

extern EFI_GUID gQcomPilProtocolGuid;
extern EFI_GUID gQcomGlinkProtocolGuid;

#define ARMDECK_PIL_V2           0x00010002ULL
#define ARMDECK_GLINK_REV_V1     0x00010001ULL
#define ARMDECK_GLINK_REV_V7     0x00010007ULL

typedef
EFI_STATUS
(EFIAPI *ARMDECK_PIL_LOAD_IMAGE) (
  IN CHAR16 *ImageName
  );

typedef
EFI_STATUS
(EFIAPI *ARMDECK_PIL_SHUTDOWN) (
  IN UINTN Subsys
  );

typedef
VOID
(EFIAPI *ARMDECK_GLINK_FN0) (
  VOID
  );

typedef
EFI_STATUS
(EFIAPI *ARMDECK_GLINK_PMIC_OPEN) (
  OUT CHAR8 *Status
  );

#endif
