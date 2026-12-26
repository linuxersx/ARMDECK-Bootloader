/** @file
  EFI persistence (AltVolumeUp + Armdeck settings).

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Guid/GlobalVariable.h>
#include <Library/ArmdeckModel.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#define ARMDECK_VAR_ATTR \
  (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | \
   EFI_VARIABLE_NON_VOLATILE)

STATIC EFI_STATUS
ArmdeckGetU8 (
  IN  EFI_GUID *Guid,
  IN  CHAR16   *Name,
  OUT UINT8    *Value,
  IN  UINT8     Default
  )
{
  EFI_STATUS Status;
  UINTN      Size;
  UINT8      Data;

  Size = sizeof (Data);
  Status = gRT->GetVariable (Name, Guid, NULL, &Size, &Data);
  if (EFI_ERROR (Status) || (Size != sizeof (Data))) {
    *Value = Default;
    return EFI_NOT_FOUND;
  }

  *Value = Data;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ArmdeckSetU8 (
  IN EFI_GUID *Guid,
  IN CHAR16   *Name,
  IN UINT8     Value
  )
{
  return gRT->SetVariable (Name, Guid, ARMDECK_VAR_ATTR, sizeof (Value),
                           &Value);
}

STATIC EFI_STATUS
ArmdeckWriteAblVersion (
  VOID
  )
{
  CHAR8 Ver[16];

  ZeroMem (Ver, sizeof (Ver));
  AsciiStrCpyS (Ver, sizeof (Ver), ARMDECK_VERSION_STRING);
  return gRT->SetVariable (L"ArmdeckVer", &gEfiGlobalVariableGuid,
                           ARMDECK_VAR_ATTR, AsciiStrSize (Ver), Ver);
}

STATIC BOOLEAN
ArmdeckVersionMatches (
  VOID
  )
{
  EFI_STATUS Status;
  UINTN      Size;
  CHAR8      Buf[16];

  ZeroMem (Buf, sizeof (Buf));
  Size = sizeof (Buf) - 1;
  Status = gRT->GetVariable (L"ArmdeckVer", &gEfiGlobalVariableGuid, NULL,
                             &Size, Buf);
  if (EFI_ERROR (Status) || (Buf[0] == '\0')) {
    return FALSE;
  }

  Buf[sizeof (Buf) - 1] = '\0';
  return AsciiStrCmp (Buf, ARMDECK_VERSION_STRING) == 0;
}

EFI_STATUS
ArmdeckLoadSettings (
  OUT ARMDECK_ABL_SETTINGS *Settings
  )
{
  UINT8 Value;

  ZeroMem (Settings, sizeof (*Settings));
  Settings->BootMode = ArmdeckBootModeAndroid;
  Settings->AblMode = ArmdeckAblVerbose;
  Settings->AltVolumeUp = FALSE;
  /* FUN_0003de68: missing or >3 → 1 (Auto). */
  Settings->BootSource = ArmdeckSourceAuto;
  Settings->OffmodeCharging = FALSE;

  if (!ArmdeckVersionMatches ()) {
    DEBUG ((EFI_D_ERROR,
            "ABL version does not match, setting defaults...\n"));
    ArmdeckSaveSettings (Settings);
    return EFI_SUCCESS;
  }

  if (!EFI_ERROR (ArmdeckGetU8 (&gEfiGlobalVariableGuid, L"BootMode",
                                &Value, (UINT8)ArmdeckBootModeAndroid))) {
    Settings->BootMode = (Value == (UINT8)ArmdeckBootModeLinux) ?
                           ArmdeckBootModeLinux : ArmdeckBootModeAndroid;
  } else if (!EFI_ERROR (ArmdeckGetU8 (&gArmdeckVariableGuid, L"ArmdeckBootMode",
                                      &Value, (UINT8)ArmdeckBootModeAndroid))) {
    Settings->BootMode = (Value == (UINT8)ArmdeckBootModeLinux) ?
                           ArmdeckBootModeLinux : ArmdeckBootModeAndroid;
  }

  /* 36d24/3dcd4: ABL Silent/Verbose = DevMode Global NV. */
  if (!EFI_ERROR (ArmdeckGetU8 (&gEfiGlobalVariableGuid, L"DevMode",
                                &Value, 0))) {
    Settings->AblMode = (Value != 0) ? ArmdeckAblVerbose : ArmdeckAblSilent;
  } else if (!EFI_ERROR (ArmdeckGetU8 (&gArmdeckVariableGuid, L"ArmdeckAblMode",
                                      &Value, (UINT8)ArmdeckAblVerbose))) {
    Settings->AblMode = (Value == (UINT8)ArmdeckAblSilent) ?
                          ArmdeckAblSilent : ArmdeckAblVerbose;
  }

  if (!EFI_ERROR (ArmdeckGetU8 (&gEfiGlobalVariableGuid, L"AltVolumeUp",
                                &Value, 0))) {
    Settings->AltVolumeUp = (Value != 0);
  }

  if (!EFI_ERROR (ArmdeckGetU8 (&gEfiGlobalVariableGuid, L"BootSourceMode",
                                &Value, (UINT8)ArmdeckSourceAuto))) {
    if (Value <= (UINT8)ArmdeckSourceSd) {
      Settings->BootSource = (ARMDECK_ABL_BOOT_SOURCE)Value;
    }
  } else if (!EFI_ERROR (ArmdeckGetU8 (&gArmdeckVariableGuid, L"ArmdeckBootSource",
                                      &Value, (UINT8)ArmdeckSourceAuto))) {
    if (Value <= (UINT8)ArmdeckSourceSd) {
      Settings->BootSource = (ARMDECK_ABL_BOOT_SOURCE)Value;
    }
  }

  ArmdeckBoardClampBootSource (&Settings->BootSource);

  if (!EFI_ERROR (ArmdeckGetU8 (&gArmdeckVariableGuid, L"ArmdeckOffmodeCharging",
                                &Value, 0))) {
    Settings->OffmodeCharging = (Value != 0);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
ArmdeckSaveSettings (
  IN CONST ARMDECK_ABL_SETTINGS *Settings
  )
{
  EFI_STATUS Status;
  EFI_STATUS FirstError = EFI_SUCCESS;
  UINT8      Value;

  Value = (UINT8)Settings->BootMode;
  Status = ArmdeckSetU8 (&gEfiGlobalVariableGuid, L"BootMode", Value);
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  Status = ArmdeckSetU8 (&gArmdeckVariableGuid, L"ArmdeckBootMode", Value);
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  Value = (UINT8)Settings->AblMode;
  Status = ArmdeckSetU8 (&gArmdeckVariableGuid, L"ArmdeckAblMode", Value);
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  /* 3dcd4: Silent=0 Verbose=1 in DevMode. */
  Status = ArmdeckSetU8 (&gEfiGlobalVariableGuid, L"DevMode",
                         (UINT8)((Settings->AblMode == ArmdeckAblVerbose) ?
                                   1 : 0));
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  Value = Settings->AltVolumeUp ? 1 : 0;
  Status = ArmdeckSetU8 (&gEfiGlobalVariableGuid, L"AltVolumeUp", Value);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error %a alternative volume up: %r\n",
            "SetVariable", Status));
    if (!EFI_ERROR (FirstError)) {
      FirstError = Status;
    }
  }

  Value = (UINT8)Settings->BootSource;
  Status = ArmdeckSetU8 (&gEfiGlobalVariableGuid, L"BootSourceMode", Value);
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  Status = ArmdeckSetU8 (&gArmdeckVariableGuid, L"ArmdeckBootSource", Value);
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  Value = Settings->OffmodeCharging ? 1 : 0;
  Status = ArmdeckSetU8 (&gArmdeckVariableGuid, L"ArmdeckOffmodeCharging",
                         Value);
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  Status = ArmdeckWriteAblVersion ();
  if (EFI_ERROR (Status) && !EFI_ERROR (FirstError)) {
    FirstError = Status;
  }

  return FirstError;
}


EFI_STATUS
ArmdeckGetModelSelection (
  OUT CHAR8 *Buf,
  IN  UINTN  BufSize
  )
{
  EFI_STATUS Status;
  UINTN      Size;

  if ((Buf == NULL) || (BufSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Buf, BufSize);

  /* 优先用主菜单「选择机型」写入的 NV ArmdeckModel；
   * 没有才回退 Armdeck 自己的 ModelSelection。 */
  ArmdeckModelGetSelected (Buf, BufSize);
  if (Buf[0] != '\0') {
    Buf[BufSize - 1] = '\0';
    return EFI_SUCCESS;
  }

  Size = BufSize - 1;
  Status = gRT->GetVariable (L"ModelSelection", &gEfiGlobalVariableGuid, NULL,
                             &Size, Buf);
  if (EFI_ERROR (Status)) {
    Size = BufSize - 1;
    Status = gRT->GetVariable (L"ModelSelection", &gArmdeckVariableGuid, NULL,
                               &Size, Buf);
  }

  if (EFI_ERROR (Status) || (Buf[0] == '\0')) {
    Buf[0] = '\0';
    return EFI_NOT_FOUND;
  }

  Buf[BufSize - 1] = '\0';
  return EFI_SUCCESS;
}

EFI_STATUS
ArmdeckGetGrubSelection (
  OUT CHAR16 *Buf,
  IN  UINTN   BufSize
  )
{
  EFI_STATUS Status;
  UINTN      Size;

  if ((Buf == NULL) || (BufSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Buf, BufSize * sizeof (CHAR16));
  Size = BufSize * sizeof (CHAR16);
  Status = gRT->GetVariable (L"GrubSelection", &gArmdeckVariableGuid, NULL,
                             &Size, Buf);
  if (EFI_ERROR (Status) || (Buf[0] == L'\0')) {
    Buf[0] = L'\0';
    return EFI_NOT_FOUND;
  }

  Buf[BufSize - 1] = L'\0';
  return EFI_SUCCESS;
}


