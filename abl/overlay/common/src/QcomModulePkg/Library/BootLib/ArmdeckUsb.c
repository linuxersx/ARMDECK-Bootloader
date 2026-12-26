/** @file
  USB host + VBUS for BootCFW (FUN_0004a33c / 4bd6c / 4b790 / 4b910 / 4bba4).

  Fastboot gadget (InitUsbControllerGuid) is a different path.
  QSCRATCH: SM8750/SM8550/SM8650 skip. SM6115 applies HS/SS
  vbus-valid at QSCRATCH and forcehost+softreset, then starts the
  in-ABL Xhci/UsbBus stack (ARMDECK_EMBED_USB_DXE, product sm6115).
  SM8250 is XBL native without that skip log. SM4450 does not bring
  up USB host.
  DCTL only if XBL supplies a base; SM6115 may use 0xa600000.

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include "ArmdeckInternal.h"

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/QcomPilGlink.h>
#include <Protocol/QcomUsbConfig.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/Usb2HostController.h>
#include <Protocol/UsbIo.h>
#include <libfdt.h>

#ifdef ARMDECK_EMBED_USB_DXE
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#endif

#define ARMDECK_DWC3_DCTL_OFFSET   0xC704
#define ARMDECK_DWC3_DCTL_RUN_STOP 0x80000000u
#define ARMDECK_USB_POLL_MS        6000
#define ARMDECK_USB_STEP_MS        100
#define ARMDECK_SLTL_ATTR          EFI_VARIABLE_BOOTSERVICE_ACCESS
#define ARMDECK_SM6115_USB_FALLBACK 0x0A600000u
#define ARMDECK_QSCRATCH_OFF       0xF8800u
#define ARMDECK_QSCRATCH_HS        0x10u
#define ARMDECK_QSCRATCH_SS        0x30u
#define ARMDECK_QSCRATCH_VBUS      0x10100000u
#define ARMDECK_DWC3_GCTL          0xC110u
#define ARMDECK_DWC3_GSBUSCFG1     0xC00Cu
#define ARMDECK_DWC3_GRXTHRCFG     0xC0C4u
#define ARMDECK_DWC3_GCTL_PRTCAP   0x3000u
#define ARMDECK_DWC3_GCTL_HOST     0x1000u
#define ARMDECK_DWC3_GCTL_CSFTRST  0x800u
#define ARMDECK_FDT_USB_COMPAT     "snps,dwc3"
#define ARMDECK_XHCI_OP_OFF        0x10000u
#define ARMDECK_XHCI_OP_SIZE       0x10000u

STATIC BOOLEAN     mArmdeckUsbHostUp = FALSE;
STATIC BOOLEAN     mArmdeckAdspUp = FALSE;
STATIC BOOLEAN     mArmdeckUsbDtWanted = FALSE;
STATIC VOID       *mArmdeckUsbConfig = NULL;
STATIC EFI_EVENT   mArmdeckUsbEbsEvent = NULL;
STATIC ARMDECK_PIL_SHUTDOWN mArmdeckPilShutdown = NULL;
STATIC UINT32      mArmdeckBootReason = 0;


BOOLEAN
ArmdeckBootSourceIsUsb (
  IN ARMDECK_ABL_BOOT_SOURCE Source
  )
{
  return Source == ArmdeckSourceUsb;
}

VOID
ArmdeckUsbSetDtPatch (
  IN BOOLEAN Enable
  )
{
  mArmdeckUsbDtWanted = Enable && ArmdeckBoardUsbPatchDt ();
}

VOID
ArmdeckUsbPatchLoadedFdt (
  IN OUT VOID *Fdt
  )
{
  INT32 Node;
  INT32 Ret;
  UINTN Patched;

  if (!mArmdeckUsbDtWanted || (Fdt == NULL) || (fdt_check_header (Fdt) != 0)) {
    return;
  }

  Patched = 0;
  Node = fdt_node_offset_by_compatible (Fdt, -1, ARMDECK_FDT_USB_COMPAT);
  if (Node < 0) {
    DEBUG ((EFI_D_ERROR,
            "UsbBoot DT: no dwc3 node - host-mode patch skipped\n"));
    return;
  }

  while (Node >= 0) {
    Ret = fdt_setprop_string (Fdt, Node, "dr_mode", "host");
    DEBUG ((EFI_D_ERROR, "UsbBoot DT: set dwc3 dr_mode=host : %d\n", Ret));
    if (Ret == 0) {
      Patched++;
    }

    Node = fdt_node_offset_by_compatible (Fdt, Node, ARMDECK_FDT_USB_COMPAT);
  }

  (VOID)Patched;
}

STATIC
VOID
ArmdeckUsbQscratchApply (
  IN UINTN XhciBase
  )
{
  UINTN  Qs;
  UINT32 Hs;
  UINT32 Ss;
  UINT32 HsNew;
  UINT32 SsNew;

  Qs = XhciBase + ARMDECK_QSCRATCH_OFF;
  Hs = MmioRead32 (Qs + ARMDECK_QSCRATCH_HS);
  Ss = MmioRead32 (Qs + ARMDECK_QSCRATCH_SS);
  HsNew = Hs | ARMDECK_QSCRATCH_VBUS;
  SsNew = Ss | ARMDECK_QSCRATCH_VBUS;
  MmioWrite32 (Qs + ARMDECK_QSCRATCH_HS, HsNew);
  MmioWrite32 (Qs + ARMDECK_QSCRATCH_SS, SsNew);
  DEBUG ((EFI_D_ERROR, "  QSCRATCH valid : HS 0x%08x->0x%08x  SS 0x%08x->0x%08x\n",
          Hs, MmioRead32 (Qs + ARMDECK_QSCRATCH_HS),
          Ss, MmioRead32 (Qs + ARMDECK_QSCRATCH_SS)));
}

STATIC
VOID
ArmdeckUsbForceHost (
  IN UINTN XhciBase
  )
{
  UINT32 Gctl;
  UINT32 GctlNew;
  UINT32 Grx;
  UINT32 Gsbus;

  Gctl = MmioRead32 (XhciBase + ARMDECK_DWC3_GCTL);
  GctlNew = (Gctl & ~ARMDECK_DWC3_GCTL_PRTCAP) | ARMDECK_DWC3_GCTL_HOST;
  GctlNew |= ARMDECK_DWC3_GCTL_CSFTRST;
  MmioWrite32 (XhciBase + ARMDECK_DWC3_GCTL, GctlNew);
  MicroSecondDelay (1000);
  GctlNew &= ~ARMDECK_DWC3_GCTL_CSFTRST;
  MmioWrite32 (XhciBase + ARMDECK_DWC3_GCTL, GctlNew);
  Grx = MmioRead32 (XhciBase + ARMDECK_DWC3_GRXTHRCFG);
  Gsbus = MmioRead32 (XhciBase + ARMDECK_DWC3_GSBUSCFG1);
  DEBUG ((EFI_D_ERROR,
          "  forcehost+softreset: GCTL 0x%08x->0x%08x GRXTHR=0x%08x GSBUSCFG1=0x%08x\n",
          Gctl, MmioRead32 (XhciBase + ARMDECK_DWC3_GCTL), Grx, Gsbus));
}

#ifdef ARMDECK_EMBED_USB_DXE
EFI_STATUS
EFIAPI
NonDiscoverablePciDeviceDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  );

EFI_STATUS
EFIAPI
XhcDriverEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  );

EFI_STATUS
EFIAPI
UsbBusDriverEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  );

EFI_STATUS
EFIAPI
USBMassStorageEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  );

STATIC EFI_HANDLE mArmdeckNdXhci = NULL;
STATIC BOOLEAN    mArmdeckUsbDxeBound = FALSE;

STATIC UINTN
ArmdeckUsbXhciWindow (
  IN UINTN Dwc3Base
  )
{
  UINT8 Cap;

  Cap = MmioRead8 (Dwc3Base + ARMDECK_XHCI_OP_OFF);
  if ((Cap >= 0x20) && (Cap < 0x80)) {
    return Dwc3Base + ARMDECK_XHCI_OP_OFF;
  }

  Cap = MmioRead8 (Dwc3Base);
  if ((Cap >= 0x20) && (Cap < 0x80)) {
    return Dwc3Base;
  }

  return Dwc3Base + ARMDECK_XHCI_OP_OFF;
}

STATIC VOID
ArmdeckUsbEmbedHostStack (
  IN UINTN XhciBase
  )
{
  EFI_STATUS Status;
  UINTN      Window;

  if (XhciBase == 0) {
    DEBUG ((EFI_D_ERROR, "  embed USB DXE: no DWC3 base, skipped\n"));
    return;
  }

  if (!mArmdeckUsbDxeBound) {
    Status = NonDiscoverablePciDeviceDxeEntryPoint (gImageHandle, gST);
    DEBUG ((EFI_D_ERROR, "  NonDiscoverablePciDeviceDxe: %r\n", Status));
    Status = XhcDriverEntryPoint (gImageHandle, gST);
    DEBUG ((EFI_D_ERROR, "  XhciDxe: %r\n", Status));
    Status = UsbBusDriverEntryPoint (gImageHandle, gST);
    DEBUG ((EFI_D_ERROR, "  UsbBusDxe: %r\n", Status));
    Status = USBMassStorageEntryPoint (gImageHandle, gST);
    DEBUG ((EFI_D_ERROR, "  UsbMassStorageDxe: %r\n", Status));
    mArmdeckUsbDxeBound = TRUE;
  } else {
    DEBUG ((EFI_D_ERROR, "  USB DXE bindings already installed\n"));
  }

  if (mArmdeckNdXhci == NULL) {
    Window = ArmdeckUsbXhciWindow (XhciBase);
    DEBUG ((EFI_D_ERROR,
            "  XHCI MMIO window 0x%lx size 0x%lx (DWC3 0x%lx)\n",
            (UINT64)Window, (UINT64)ARMDECK_XHCI_OP_SIZE,
            (UINT64)XhciBase));
    Status = RegisterNonDiscoverableMmioDevice (
               NonDiscoverableDeviceTypeXhci,
               NonDiscoverableDeviceDmaTypeNonCoherent,
               NULL,
               &mArmdeckNdXhci,
               1,
               Window,
               ARMDECK_XHCI_OP_SIZE
               );
    DEBUG ((EFI_D_ERROR, "Register Nondiscoverable MmioDevice: %r\n", Status));
  } else {
    DEBUG ((EFI_D_ERROR,
            "NonDiscoverable XHCI device already registered - reusing\n"));
  }

  ArmdeckConnectControllers ();
}
#endif

STATIC
BOOLEAN
ArmdeckUsbHostWanted (
  IN BOOLEAN Force
  )
{
  ARMDECK_ABL_SETTINGS Settings;
  BOOLEAN          UsbInvolving;
  BOOLEAN          AltVolSpecial;

  if (!ArmdeckBoardUsbBootAllowed ()) {
    return FALSE;
  }

  if (Force) {
    return TRUE;
  }

  ArmdeckLoadSettings (&Settings);
  UsbInvolving = ArmdeckBootSourceIsUsb (Settings.BootSource);
  /* FUN_0003ddd4: AltVolumeUp and (BootReason & ~4) == 1. */
  AltVolSpecial = Settings.AltVolumeUp &&
                  ((mArmdeckBootReason & ~0x4u) == 1);
  return UsbInvolving || AltVolSpecial;
}

STATIC
VOID *
ArmdeckUsbCfgSlot (
  IN VOID  *UsbConfig,
  IN UINTN  Uint32Index
  )
{
  return *(VOID **)((UINT8 *)UsbConfig + Uint32Index * sizeof (UINT32));
}

STATIC
EFI_STATUS
ArmdeckSetSltUnlock (
  IN VOID     *UsbConfig,
  IN BOOLEAN   Enable
  )
{
  EFI_STATUS Status;
  UINT8      Value;
  UINT32     Revision;

  if (!Enable) {
    Status = gRT->SetVariable (L"EnableSLTLoopback", &gQcomTokenSpaceGuid,
                               0, 0, NULL);
    DEBUG ((EFI_D_ERROR,
            "  Enable SLTL deleted (restore dual role/fastboot core): %r\n",
            Status));
    return Status;
  }

  Revision = (UsbConfig != NULL) ? *(UINT32 *)UsbConfig : 0;
  if ((UsbConfig == NULL) || (Revision < ARMDECK_USB_CFG_COMPILED_REV)) {
    DEBUG ((EFI_D_ERROR,
            "  Enable SLTL unlock: skipped (UsbConfig rev 0x%x < 0x%x - no XBL reader)\n",
            Revision, ARMDECK_USB_CFG_COMPILED_REV));
    return EFI_UNSUPPORTED;
  }

  Value = 1;
  Status = gRT->SetVariable (L"EnableSLTLoopback", &gQcomTokenSpaceGuid,
                             ARMDECK_SLTL_ATTR, sizeof (Value), &Value);
  DEBUG ((EFI_D_ERROR,
          "  Enable SLTL=1 (volatile host attach unlock, no reboot): %r\n",
          Status));
  return Status;
}

STATIC
UINTN
ArmdeckCountProtocol (
  IN EFI_GUID *Guid
  )
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles;
  UINTN      Count;

  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, Guid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return 0;
  }

  FreePool (Handles);
  return Count;
}

STATIC
UINTN
ArmdeckCountUsbFs (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles;
  UINTN      Count;
  UINTN      Index;
  UINTN      UsbFs;

  Handles = NULL;
  Count = 0;
  UsbFs = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol,
                                    &gEfiSimpleFileSystemProtocolGuid,
                                    NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return 0;
  }

  for (Index = 0; Index < Count; Index++) {
    if (ArmdeckHandleIsUsb (Handles[Index])) {
      UsbFs++;
    }
  }

  FreePool (Handles);
  return UsbFs;
}

STATIC
VOID
ArmdeckClearDwc3Run (
  IN UINTN XhciBase
  )
{
  UINT32 Dctl;

  Dctl = MmioRead32 (XhciBase + ARMDECK_DWC3_DCTL_OFFSET);
  DEBUG ((EFI_D_ERROR, "  DCTL=0x%08x RUN_STOP=%u %a\n", Dctl,
          (Dctl & ARMDECK_DWC3_DCTL_RUN_STOP) ? 1 : 0,
          (Dctl & ARMDECK_DWC3_DCTL_RUN_STOP) ? "- clearing" : "(already 0)"));
  if ((Dctl & ARMDECK_DWC3_DCTL_RUN_STOP) == 0) {
    return;
  }

  MmioWrite32 (XhciBase + ARMDECK_DWC3_DCTL_OFFSET,
               Dctl & ~ARMDECK_DWC3_DCTL_RUN_STOP);
  MicroSecondDelay (1000);
  DEBUG ((EFI_D_ERROR, "  DCTL after clear = 0x%08x\n",
          MmioRead32 (XhciBase + ARMDECK_DWC3_DCTL_OFFSET)));
}

STATIC
VOID
ArmdeckPollUsbEnumerate (
  IN UINTN XhciBase
  )
{
  UINTN   ElapsedMs;
  UINTN   Usb2Hc;
  UINTN   UsbIo;
  UINTN   Blk;
  UINTN   Fs;
  UINTN   UsbFs;
  UINT32  Portsc1;
  UINT32  Portsc2;

  for (ElapsedMs = 0; ElapsedMs <= ARMDECK_USB_POLL_MS;
       ElapsedMs += ARMDECK_USB_STEP_MS) {
    if (ElapsedMs != 0) {
      MicroSecondDelay (ARMDECK_USB_STEP_MS * 1000);
    }

    if ((ElapsedMs % 500) == 0) {
      ArmdeckConnectControllers ();
    }

    Usb2Hc = ArmdeckCountProtocol (&gEfiUsb2HcProtocolGuid);
    UsbIo = ArmdeckCountProtocol (&gEfiUsbIoProtocolGuid);
    Blk = ArmdeckCountProtocol (&gEfiBlockIoProtocolGuid);
    Fs = ArmdeckCountProtocol (&gEfiSimpleFileSystemProtocolGuid);
    UsbFs = ArmdeckCountUsbFs ();
    Portsc1 = 0;
    Portsc2 = 0;
    if (XhciBase != 0) {
      Portsc1 = MmioRead32 (XhciBase + 0x420);
      Portsc2 = MmioRead32 (XhciBase + 0x430);
    }

    if ((ElapsedMs % 500) == 0) {
      DEBUG ((EFI_D_ERROR,
              "  t=%5ums Usb2Hc=%u PORTSC1=0x%08x PORTSC2=0x%08x UsbIo=%u Blk=%u Fs=%u\n",
              (UINT32)ElapsedMs, (UINT32)Usb2Hc, Portsc1, Portsc2,
              (UINT32)UsbIo, (UINT32)Blk, (UINT32)Fs));
    }

    if (UsbFs != 0) {
      DEBUG ((EFI_D_ERROR,
              "  USB filesystem present at %ums (SimpleFS %u, base %u) - proceeding\n",
              (UINT32)ElapsedMs, (UINT32)Fs, (UINT32)UsbFs));
      return;
    }
  }

  UsbIo = ArmdeckCountProtocol (&gEfiUsbIoProtocolGuid);
  Blk = ArmdeckCountProtocol (&gEfiBlockIoProtocolGuid);
  Fs = ArmdeckCountProtocol (&gEfiSimpleFileSystemProtocolGuid);
  DEBUG ((EFI_D_ERROR,
          "  no USB filesystem after %ums: UsbIo=%u Blk=%u Fs=%u - proceeding anyway\n",
          ARMDECK_USB_POLL_MS, (UINT32)UsbIo, (UINT32)Blk, (UINT32)Fs));
}

STATIC
BOOLEAN
ArmdeckBoardVbusEnable (
  VOID
  )
{
  EFI_STATUS              Status;
  UINT64                 *Pil;
  UINT64                 *Glink;
  UINT64                  Rev;
  ARMDECK_PIL_LOAD_IMAGE  Load;
  ARMDECK_GLINK_FN0       OpenCh;
  ARMDECK_GLINK_PMIC_OPEN PmicOpen;
  CHAR8                   PmicStatus;

  if (mArmdeckAdspUp) {
    return TRUE;
  }

  DEBUG ((EFI_D_ERROR, "  VBUS enable:\n"));
  Pil = NULL;
  Status = gBS->LocateProtocol (&gQcomPilProtocolGuid, NULL, (VOID **)&Pil);
  DEBUG ((EFI_D_ERROR, "  [adsp] PIL LocateProtocol: %r\n", Status));
  if (EFI_ERROR (Status) || (Pil == NULL) || (Pil[1] == 0)) {
    DEBUG ((EFI_D_ERROR, "  [adsp] PIL not usable - cannot load ADSP\n"));
    return FALSE;
  }

  DEBUG ((EFI_D_ERROR, "  [adsp] PIL Revision 0x%lx\n", Pil[0]));
  DEBUG ((EFI_D_ERROR, "  [adsp] loading ADSP...\n"));
  Load = (ARMDECK_PIL_LOAD_IMAGE)(UINTN)Pil[1];
  Status = Load (L"FULL_ADSP");
  DEBUG ((EFI_D_ERROR, "  [adsp] ADSP image: %r\n", Status));
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "  [adsp] ADSP load FAILED\n"));
    return FALSE;
  }

  DEBUG ((EFI_D_ERROR, "  [adsp] *** ADSP LOADED ***\n"));
  mArmdeckAdspUp = TRUE;

  /* EBS 回调里要用 PIL shutdown，但那时不能再调 LocateProtocol（boot service）。
   * 在这里（boot services 还在）先把函数指针取好缓存。 */
  if ((Pil[0] >= ARMDECK_PIL_V2) && (Pil[4] != 0)) {
    mArmdeckPilShutdown = (ARMDECK_PIL_SHUTDOWN)(UINTN)Pil[4];
  }

  Glink = NULL;
  Status = gBS->LocateProtocol (&gQcomGlinkProtocolGuid, NULL, (VOID **)&Glink);
  if (EFI_ERROR (Status) || (Glink == NULL)) {
    DEBUG ((EFI_D_ERROR, "  [glink] Locate Protocol: %r\n", Status));
    return TRUE;
  }

  Rev = Glink[0];
  OpenCh = NULL;
  PmicOpen = NULL;
  if (Rev >= ARMDECK_GLINK_REV_V7) {
    OpenCh = (ARMDECK_GLINK_FN0)(UINTN)Glink[8];
    PmicOpen = (ARMDECK_GLINK_PMIC_OPEN)(UINTN)Glink[9];
    DEBUG ((EFI_D_ERROR, "  [glink] rev 0x%lx (%a layout)\n", Rev,
            "USBC inserted"));
  } else if (Rev == ARMDECK_GLINK_REV_V1) {
    OpenCh = (ARMDECK_GLINK_FN0)(UINTN)Glink[6];
    PmicOpen = (ARMDECK_GLINK_PMIC_OPEN)(UINTN)Glink[7];
    DEBUG ((EFI_D_ERROR, "  [glink] rev 0x%lx (%a layout)\n", Rev,
            "USBC inserted"));
  } else {
    DEBUG ((EFI_D_ERROR,
            "  [glink] rev 0x%lx: table layout unknown - skipped\n", Rev));
    return TRUE;
  }

  if (OpenCh != NULL) {
    OpenCh ();
  }

  PmicStatus = 0;
  if (PmicOpen != NULL) {
    PmicOpen (&PmicStatus);
    DEBUG ((EFI_D_ERROR, "  [glink] IsPMICChannelOpen=%d %a\n", PmicStatus,
            PmicStatus ? "(ADSP up, VBUS path live)" : "(channel not open)"));
  }

  return TRUE;
}

STATIC
VOID
ArmdeckAdspShutdown (
  VOID
  )
{
  EFI_STATUS Status;

  if (!mArmdeckAdspUp) {
    return;
  }
  mArmdeckAdspUp = FALSE; /* 只做一次 */

  /* 不调用任何 boot service（不 LocateProtocol / 不分配内存），只用 bring-up 时
   * 缓存的函数指针做 MMIO/SCM 级操作 —— 满足 EBS 回调的约束。 */
  if (mArmdeckPilShutdown == NULL) {
    DEBUG ((EFI_D_ERROR, "  [adsp] no cached PIL shutdown - skipping\n"));
    return;
  }
  DEBUG ((EFI_D_ERROR,
          "  [adsp] shutting down ADSP (subsys %d) for OS handoff...\n", 1));
  Status = mArmdeckPilShutdown (1);
  DEBUG ((EFI_D_ERROR, "  [adsp] Shutdown (ADSP): %r\n", Status));
}

STATIC
VOID
EFIAPI
ArmdeckUsbExitBootServices (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  DEBUG ((EFI_D_ERROR, "USB: releasing VBUS before shutdown\n"));
  ArmdeckAdspShutdown ();
}

STATIC
VOID
ArmdeckRegisterUsbEbs (
  VOID
  )
{
  EFI_STATUS Status;

  if (mArmdeckUsbEbsEvent != NULL) {
    DEBUG ((EFI_D_ERROR, "  VBUS release at ExitBootServices: registered\n"));
    return;
  }

  Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_CALLBACK,
                             ArmdeckUsbExitBootServices, NULL,
                             &mArmdeckUsbEbsEvent);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "  VBUS release at ExitBootServices: CreateEvent FAILED\n"));
    mArmdeckUsbEbsEvent = NULL;
    return;
  }

  DEBUG ((EFI_D_ERROR, "  VBUS release at ExitBootServices: registered\n"));
}

VOID
ArmdeckAblUsbHostTeardown (
  VOID
  )
{
  ARMDECK_USB_CFG_FN3 Stop;
  ARMDECK_USB_CFG_FN3 Revert;

  DEBUG ((EFI_D_ERROR,
          "\n==== USB HOST TEARDOWN (boot failed - no OS to clean up) ====\n"));
  /* FUN_0004b790: 4bd6c(0) is a no-op (does not unload ADSP). */
  if (mArmdeckUsbConfig != NULL) {
    ArmdeckSetSltUnlock (mArmdeckUsbConfig, FALSE);
    Stop = (ARMDECK_USB_CFG_FN3)ArmdeckUsbCfgSlot (
             mArmdeckUsbConfig, ARMDECK_USB_CFG_PRE_CONFIG);
    if (Stop != NULL) {
      DEBUG ((EFI_D_ERROR, "  Stop Controller (host) : %r\n",
              Stop (mArmdeckUsbConfig, 0, 1)));
    }

    Revert = (ARMDECK_USB_CFG_FN3)ArmdeckUsbCfgSlot (
               mArmdeckUsbConfig, ARMDECK_USB_CFG_START_CONTROLLER);
    if (Revert != NULL) {
      DEBUG ((EFI_D_ERROR, "  revert->device(SS)   : %r\n",
              Revert (mArmdeckUsbConfig, 0, 4)));
    }
  }

  mArmdeckUsbHostUp = FALSE;
  DEBUG ((EFI_D_ERROR, "==== END USB HOST TEARDOWN ====\n\n"));
}

VOID
ArmdeckAblUsbHostBringUp (
  IN BOOLEAN Force
  )
{
  EFI_STATUS                    Status;
  VOID                          *UsbConfig;
  UINT32                        Revision;
  UINT32                        HostCore;
  UINTN                         XhciBase;
  ARMDECK_USB_FN_GET_HOST_CORE GetHostCore;
  ARMDECK_USB_FN_GET_CORE_BASE GetCoreBase;
  ARMDECK_USB_CFG_FN3           ConfigUsb;
  ARMDECK_USB_CFG_FN3           StartController;
  ARMDECK_USB_CFG_FN3           PreConfig;
  ARMDECK_USB_CFG_FN2           EnableVbus;
  ARMDECK_USB_FN_GET_VBUS      GetVbus;
  UINT32                        Vbus;
  UINTN                         Usb2Hc;
  EFI_STATUS                    VbusStatus;
  BOOLEAN                       UsbInvolving;
  ARMDECK_ABL_SETTINGS              Settings;

  if (mArmdeckUsbHostUp) {
    DEBUG ((EFI_D_ERROR,
            "  USB host already up - skipping re-bring-up\n"));
    return;
  }

  if (!ArmdeckUsbHostWanted (Force)) {
    if (!ArmdeckBoardUsbBootAllowed ()) {
      DEBUG ((EFI_D_ERROR,
              "USB boot disabled on this SoC (SM4450)\n"));
    }

    ArmdeckConnectStorage ();
    return;
  }

  ArmdeckLoadSettings (&Settings);
  UsbInvolving = ArmdeckBootSourceIsUsb (Settings.BootSource);

  if (Force) {
    DEBUG ((EFI_D_ERROR,
            "\n==== USB HOST BRING-UP (forced: model-select needs USB) ====\n"));
  } else {
    DEBUG ((EFI_D_ERROR,
            "\n==== USB HOST BRING-UP (menu: USB boot enabled) ====\n"));
  }

  UsbConfig = NULL;
  Status = gBS->LocateProtocol (&gQcomUsbConfigProtocolGuid, NULL, &UsbConfig);
  if (EFI_ERROR (Status) || (UsbConfig == NULL)) {
    DEBUG ((EFI_D_ERROR, "  Usb Config LocateProtocol %r - abort\n", Status));
    ArmdeckConnectStorage ();
    DEBUG ((EFI_D_ERROR, "==== END USB HOST BRING-UP ====\n\n"));
    return;
  }

  mArmdeckUsbConfig = UsbConfig;
  Revision = *(UINT32 *)UsbConfig;
  DEBUG ((EFI_D_ERROR, "  Usb Config Revision   : 0x%x (compiled 0x%x)\n",
          Revision, ARMDECK_USB_CFG_COMPILED_REV));

  HostCore = 8;
  XhciBase = 0;
  GetHostCore = (ARMDECK_USB_FN_GET_HOST_CORE)ArmdeckUsbCfgSlot (
                  UsbConfig, ARMDECK_USB_CFG_GET_HOST_CORE);
  GetCoreBase = (ARMDECK_USB_FN_GET_CORE_BASE)ArmdeckUsbCfgSlot (
                  UsbConfig, ARMDECK_USB_CFG_GET_CORE_BASE);
  if (GetHostCore != NULL) {
    GetHostCore (UsbConfig, 1, 0, &HostCore);
  }

  if ((GetCoreBase != NULL) && (HostCore < 8)) {
    GetCoreBase (UsbConfig, HostCore, &XhciBase);
  }

  if ((XhciBase == 0) && ArmdeckBoardQscratchApply ()) {
    XhciBase = ARMDECK_SM6115_USB_FALLBACK;
  }

  DEBUG ((EFI_D_ERROR, "  hostCore=%d  xhciBase=0x%lx  window=0x%lx\n",
          HostCore, XhciBase, (UINT64)0));

  DEBUG ((EFI_D_ERROR,
          "  VBUS enable (board VBUS source, before host init):\n"));
  ArmdeckBoardVbusEnable ();
  MicroSecondDelay (200000);
  ArmdeckRegisterUsbEbs ();

  PreConfig = (ARMDECK_USB_CFG_FN3)ArmdeckUsbCfgSlot (
                UsbConfig, ARMDECK_USB_CFG_PRE_CONFIG);
  if (PreConfig != NULL) {
    PreConfig (UsbConfig, 0, 0x10);
  }

  if (XhciBase != 0) {
    ArmdeckClearDwc3Run (XhciBase);
  }

  ConfigUsb = (ARMDECK_USB_CFG_FN3)ArmdeckUsbCfgSlot (
                UsbConfig, ARMDECK_USB_CFG_CONFIG_USB);
  if (ConfigUsb != NULL) {
    Status = ConfigUsb (UsbConfig, ARMDECK_USB_CFG_HOST_XHCI, 0);
    DEBUG ((EFI_D_ERROR, "  Config Usb (hostXhci)  : %r\n", Status));
  }

  StartController = (ARMDECK_USB_CFG_FN3)ArmdeckUsbCfgSlot (
                      UsbConfig, ARMDECK_USB_CFG_START_CONTROLLER);
  if (StartController == NULL) {
    DEBUG ((EFI_D_ERROR, "  StartController: NULL - abort\n"));
    ArmdeckConnectStorage ();
    DEBUG ((EFI_D_ERROR, "==== END USB HOST BRING-UP ====\n\n"));
    return;
  }

  if (UsbInvolving) {
    ArmdeckSetSltUnlock (UsbConfig, TRUE);
  }

  Status = StartController (UsbConfig, 0, 1);
  if (UsbInvolving) {
    ArmdeckSetSltUnlock (UsbConfig, FALSE);
  }
  DEBUG ((EFI_D_ERROR, "  Start Controller (host): %r\n", Status));
  if (ArmdeckBoardQscratchApply ()) {
    if (XhciBase != 0) {
      ArmdeckUsbForceHost (XhciBase);
      ArmdeckUsbQscratchApply (XhciBase);
    }
  } else {
    DEBUG ((EFI_D_ERROR,
            "  XBL native host stack: skipping forcehost/soft reset\n"));
    if (ArmdeckBoardQscratchSkipLog ()) {
      DEBUG ((EFI_D_ERROR, "  QSCRATCH vbus valid override: SKIPPED\n"));
    }
  }

  EnableVbus = (ARMDECK_USB_CFG_FN2)ArmdeckUsbCfgSlot (
                 UsbConfig, ARMDECK_USB_CFG_ENABLE_VBUS);
  if ((Revision < ARMDECK_USB_CFG_COMPILED_REV) || (EnableVbus == NULL)) {
    DEBUG ((EFI_D_ERROR,
            "  UsbEnableVbus        : skipped (VBUS layout mismatch or NULL)\n"));
    DEBUG ((EFI_D_ERROR,
            "  VBUS via UsbConfig unavailable -> board VBUS source:\n"));
    ArmdeckBoardVbusEnable ();
  } else {
    Status = EnableVbus (UsbConfig, 0);
    DEBUG ((EFI_D_ERROR, "  UsbEnableVbus : %r\n", Status));
    GetVbus = (ARMDECK_USB_FN_GET_VBUS)ArmdeckUsbCfgSlot (
                UsbConfig, ARMDECK_USB_CFG_GET_VBUS_STATUS);
    if (GetVbus != NULL) {
      Vbus = 0xFFFFFFFF;
      VbusStatus = GetVbus (UsbConfig, 0, &Vbus);
      DEBUG ((EFI_D_ERROR, "  GetUsbVbusStatus(0)  : %r  vbus=%u \n",
              VbusStatus, Vbus));
    }

    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR,
              "  VBUS via UsbConfig unavailable -> board VBUS source:\n"));
      ArmdeckBoardVbusEnable ();
    }
  }

  if (ArmdeckBoardQscratchApply ()) {
    DEBUG ((EFI_D_ERROR, "  role+VBUS done, loading drivers...\n"));
#ifdef ARMDECK_EMBED_USB_DXE
    ArmdeckUsbEmbedHostStack (XhciBase);
#endif
  } else {
    DEBUG ((EFI_D_ERROR, "  role+VBUS done XBL native\n"));
  }

  Usb2Hc = ArmdeckCountProtocol (&gEfiUsb2HcProtocolGuid);
  DEBUG ((EFI_D_ERROR, "  Usb2Hc handles now   : %u\n", (UINT32)Usb2Hc));

  ArmdeckConnectStorage ();
  ArmdeckPollUsbEnumerate (XhciBase);

  DEBUG ((EFI_D_ERROR,
          "  LEAVING USB host+VBUS UP for BootCFW (USB boot)\n"));
  mArmdeckUsbHostUp = TRUE;
  DEBUG ((EFI_D_ERROR, "==== END USB HOST BRING-UP ====\n\n"));
}
