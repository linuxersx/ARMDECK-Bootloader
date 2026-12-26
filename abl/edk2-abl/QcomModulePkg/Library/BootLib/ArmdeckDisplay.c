/** @file
  Display power ON when entering BootCFW and OFF on ExitBootServices.

  FUN_000477ac (InitializeDisplayPowerProtocol + callback
  EVT_SIGNAL_EXIT_BOOT_SERVICES). Reference build: splash deterministic
  display off. Does not reclaim the splash reservation (that is in Reclaim).

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/DebugLib.h>
#include <Library/DrawUI.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/EFIDisplayPwr.h>
#include <Protocol/HiiFont.h>

STATIC EFI_DISPLAY_POWER_PROTOCOL *mArmdeckDispPwr = NULL;
STATIC EFI_EVENT                   mArmdeckDispEbs = NULL;
STATIC BOOLEAN                     mArmdeckDispReady = FALSE;

STATIC VOID
EFIAPI
ArmdeckSignalGuidNotify (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  DEBUG ((EFI_D_INFO, "SignalGuidEventCallback: Signaled event\n"));
}

STATIC VOID
ArmdeckSignalOneGuid (
  IN EFI_GUID *Guid
  )
{
  EFI_STATUS Status;
  EFI_EVENT  Event;

  Event = NULL;
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  ArmdeckSignalGuidNotify,
                  NULL,
                  Guid,
                  &Event
                  );
  if (EFI_ERROR (Status) || (Event == NULL)) {
    DEBUG ((EFI_D_INFO,
            "SignalGuidEvent: CreateEventEx failed for %g: %r\n",
            Guid, Status));
    return;
  }

  gBS->SignalEvent (Event);
  gBS->CloseEvent (Event);
}

VOID
ArmdeckSignalBootCfwEvents (
  VOID
  )
{
  /* PE RVA 0x93e20 / 0x93e70 after display callback; 0x8a6c0 = FixSdcc. */
  ArmdeckSignalOneGuid (&gArmdeckBootCfwDisplayEventGuid);
  ArmdeckSignalOneGuid (&gArmdeckBootCfwReadyEventGuid);
  ArmdeckSignalOneGuid (&gArmdeckFixSdccEventGuid);
}

VOID
ArmdeckEnsureFonts (
  VOID
  )
{
  EFI_STATUS Status;
  VOID      *HiiFont;

  /*
   * DrawUI paints via EFI_HII_FONT_PROTOCOL (StringToImage / GetGlyph).
   * Factory UEFI FV already produces it (HiiDatabaseDxe). ABL only locates it.
   */
  HiiFont = NULL;
  Status = gBS->LocateProtocol (&gEfiHiiFontProtocolGuid, NULL, &HiiFont);
  if (!EFI_ERROR (Status) && (HiiFont != NULL)) {
    DEBUG ((EFI_D_INFO, "Fonts: HiiFont present\n"));
    return;
  }

  DEBUG ((EFI_D_ERROR,
          "Fonts: HiiFont missing; DrawUI cannot paint menu text: %r\n",
          Status));
}


STATIC VOID
EFIAPI
ArmdeckDisplayOffOnEbs (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  EFI_STATUS Status;

  (VOID)Event;
  (VOID)Context;
  if (mArmdeckDispPwr == NULL) {
    return;
  }

  Status = mArmdeckDispPwr->SetDisplayPowerState (
                              mArmdeckDispPwr,
                              EfiDisplayPowerStateOff
                              );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ERROR: Fail to turn display off,Status=%d\n",
            Status));
  }
}

VOID
ArmdeckDisplayPrepare (
  VOID
  )
{
  EFI_STATUS              Status;
  EFI_DISPLAY_POWER_STATE State;

  if (mArmdeckDispReady) {
    return;
  }

  mArmdeckDispReady = TRUE;
  ArmdeckEnsureFonts ();
  Status = gBS->LocateProtocol (
                  &gEfiDisplayPowerStateProtocolGuid,
                  NULL,
                  (VOID **)&mArmdeckDispPwr
                  );
  if (EFI_ERROR (Status) || (mArmdeckDispPwr == NULL)) {
    DEBUG ((EFI_D_INFO,
            "InitializeDisplayPowerProtocol: No display power protocol: %r\n",
            Status));
    mArmdeckDispPwr = NULL;
    return;
  }

  State = EfiDisplayPowerStateUnknown;
  Status = mArmdeckDispPwr->GetDisplayPowerState (mArmdeckDispPwr, &State);
  if (!EFI_ERROR (Status)) {
    DEBUG ((EFI_D_INFO,
            "InitializeDisplayPowerProtocol: Current state=%d\n",
            (UINT32)State));
  }

  Status = mArmdeckDispPwr->SetDisplayPowerState (
                              mArmdeckDispPwr,
                              EfiDisplayPowerStateOn
                              );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "InitializeDisplayPowerProtocol: Set On failed: %r\n",
            Status));
  }

  Status = gBS->CreateEvent (
                  EVT_SIGNAL_EXIT_BOOT_SERVICES,
                  TPL_CALLBACK,
                  ArmdeckDisplayOffOnEbs,
                  NULL,
                  &mArmdeckDispEbs
                  );
  if (EFI_ERROR (Status) || (mArmdeckDispEbs == NULL)) {
    DEBUG ((EFI_D_INFO,
            "RegisterExitBootServicesDisplayCallback: CreateEvent failed: %r\n",
            Status));
    return;
  }

  DEBUG ((EFI_D_INFO,
          "RegisterExitBootServicesDisplayCallback: registered\n"));
}
