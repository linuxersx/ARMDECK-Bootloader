/** @file
  ARMDECK USB host bring-up —— 完全照 v318（实测能扫到 U 盘的那版）的序列。

  v318 的屏幕日志（纯 XBL，不嵌任何驱动）：

    usb: UsbConfig rev=0x10005
    usb: hostCore=5 xhciBase=0xA600000
    usb: PIL locate -> Success / PIL rev=... loading ADSP... / ADSP image -> Success
    usb: glink rev=0x10007 / pmic channel open=1        ← board VBUS 在 preconfig 之前
    usb: preconfig -> Success
    usb: SLTL=1 -> Success
    usb: ConfigUsb(host) -> Success                     ← SLTL 包的是 ConfigUsb
    usb: SLTL delete -> Success
    usb: StartController -> Success
    usb: UsbEnableVbus -> Success
    usb: vbus state=Unsupported vbus=4294967295
    usb: EBS shutdown hook -> Success
    usb: fs appeared after 1600 ms (10 -> 12)           ← 总 FS 数 +2 = 枚举成功
    usb: teardown (revert to device) / stop controller / revert device(ss) / ADSP shutdown

  与之前我们版本的关键差异：
    1. board VBUS（ADSP+glink）在 preconfig **之前**（host init 前）；
    2. SLTL 包裹的是 ConfigUsb（不是 StartController）；
    3. 纯 XBL，不嵌 UsbBus/XhciDxe/MassStorage/NonDiscoverable；
    4. 枚举判据是**总 SimpleFileSystem 数增加**（不是 USB 的 FS 数）。

  SPDX-License-Identifier: BSD-3-Clause-Clear
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/LinuxLoaderLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/Usb2HostController.h>
#include <Protocol/UsbIo.h>
#include <Protocol/BlockIo.h>

#include <Library/ArmdeckLog.h>
#include <Library/ArmdeckUsbHost.h>


/* ============ b68: 只内嵌 UsbBusDxe + UsbMassStorageDxe ============
 * XBL 已有 XhciDxe（Usb2Hc=1），但没有 UsbBusDxe/UsbMassStorageDxe，所以永远
 * 不会有 UsbIo/BlockIo/FS。这里只把这两个驱动入口编进来跑，绑到 XBL 的
 * XhciDxe 上（跳过会崩的 NonDiscoverablePciDeviceDxe / XhciDxe 内嵌）。 */
#ifdef ARMDECK_EMBED_USB_DXE
extern EFI_STATUS EFIAPI UsbBusDriverEntryPoint (IN EFI_HANDLE, IN EFI_SYSTEM_TABLE *);
extern EFI_STATUS EFIAPI USBMassStorageEntryPoint (IN EFI_HANDLE, IN EFI_SYSTEM_TABLE *);

STATIC BOOLEAN mArmdeckUsbBusBound = FALSE;
STATIC BOOLEAN mArmdeckUsbMassEnable = FALSE;

STATIC VOID
ArmdeckUsbEmbedBusStack (VOID)
{
  EFI_STATUS Status;
  if (!mArmdeckUsbBusBound) {
    ArmdeckLog ("[ABL] usb: calling UsbBusDxe...\n");
    Status = UsbBusDriverEntryPoint (gImageHandle, gST);
    ArmdeckLog ("[ABL] usb: UsbBusDxe -> %r\n", Status);
    /* b69: 暂缓 UsbMassStorageDxe（会崩）—— 先看 UsbBusDxe 能否枚举出 UsbIo。 */
    if (mArmdeckUsbMassEnable) {
      ArmdeckLog ("[ABL] usb: calling UsbMassStorageDxe...\n");
      Status = USBMassStorageEntryPoint (gImageHandle, gST);
      ArmdeckLog ("[ABL] usb: UsbMassStorageDxe -> %r\n", Status);
    }
    mArmdeckUsbBusBound = TRUE;
  }
  {
    /* b70: 主动 Start XBL 的 Usb2Hc 实例（可能它没被启动，端口不扫描）。 */
    EFI_HANDLE *H = NULL; UINTN C = 0, i;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
                        &gEfiUsb2HcProtocolGuid, NULL, &C, &H)) && (H != NULL)) {
      for (i = 0; i < C; i++) {
        EFI_USB2_HC_PROTOCOL *Hc = NULL;
        if (!EFI_ERROR (gBS->HandleProtocol (H[i], &gEfiUsb2HcProtocolGuid,
                                             (VOID **)&Hc)) && (Hc != NULL)) {
          EFI_STATUS St;
          UINT8 PortNum = 0, MaxSpeed = 0, Is64 = 0, pp;
          ArmdeckLog ("[ABL] usb: ConnectController(Usb2Hc[%u])...\n", (UINT32)i);
          St = gBS->ConnectController (H[i], NULL, NULL, TRUE);
          ArmdeckLog ("[ABL] usb: Usb2Hc[%u] connect -> %r\n", (UINT32)i, St);
          if (!EFI_ERROR (Hc->GetCapability (Hc, &MaxSpeed, &PortNum, &Is64))) {
            ArmdeckLog ("[ABL] usb: cap speed=%u ports=%u 64=%u\n",
                        MaxSpeed, PortNum, Is64);
            for (pp = 0; pp < PortNum; pp++) {
              EFI_USB_PORT_STATUS PS;
              if (!EFI_ERROR (Hc->GetRootHubPortStatus (Hc, pp, &PS))) {
                ArmdeckLog ("[ABL] usb: RHport%u st=0x%04x chg=0x%04x\n",
                            pp + 1, PS.PortStatus, PS.PortChangeStatus);
                if ((PS.PortStatus & 1) && !(PS.PortStatus & 2)) {
                  (VOID)Hc->SetRootHubPortFeature (Hc, pp, EfiUsbPortReset);
                  ArmdeckLog ("[ABL] usb: RHport%u reset issued\n", pp + 1);
                }
              }
            }
          }
        }
      }
      gBS->FreePool (H);
    }
  }
  gBS->ConnectController (NULL, NULL, NULL, TRUE);
}
#endif

/* ---------------------------------------------------------------- GUIDs --- */

STATIC EFI_GUID mUsbConfigGuid = {
  0xE722B03F, 0xB250, 0x42CE,
  { 0x8E, 0xBD, 0x5B, 0xD5, 0x18, 0x12, 0xD0, 0x37 }
};
STATIC EFI_GUID mPilGuid = {
  0x1F4F1DA3, 0x4D8D, 0x4894,
  { 0xBA, 0x2A, 0x13, 0xD3, 0x20, 0x7F, 0x97, 0x39 }
};
STATIC EFI_GUID mGlinkGuid = {
  0x7429EB07, 0xF2E3, 0x4A6B,
  { 0xAA, 0x96, 0xC9, 0x09, 0xCD, 0x95, 0x6E, 0xF7 }
};

/* ------------------------------------------------------------- constants --- */

#define USB_CFG_GET_CORE_BASE       2
#define USB_CFG_CONFIG_USB          4
#define USB_CFG_GET_HOST_CORE       0x0E
#define USB_CFG_START_CONTROLLER    0x14
#define USB_CFG_PRE_CONFIG          0x16
#define USB_CFG_GET_VBUS_STATUS     0x26
#define USB_CFG_ENABLE_VBUS         0x28
#define USB_CFG_COMPILED_REV        0x00010005
#define USB_CFG_HOST_XHCI           1

/* DWC3 Device Control（相对 XHCI/控制器基址），bit31 = RUN_STOP。 */
#define USB_DWC3_DCTL               0xC704

#define PIL_REV_V2                  0x00010002ULL
#define GLINK_REV_V1                0x00010001ULL
#define GLINK_REV_V7                0x00010007ULL

#define USB_POLL_MS                 6000
#define USB_STEP_MS                 100

/* ---------------------------------------------------------------- types --- */

typedef EFI_STATUS (EFIAPI *USB_FN2) (VOID *, UINTN);
typedef EFI_STATUS (EFIAPI *USB_FN3) (VOID *, UINTN, UINTN);
typedef EFI_STATUS (EFIAPI *USB_GET_CORE_BASE) (VOID *, UINTN, UINTN *);
typedef EFI_STATUS (EFIAPI *USB_GET_HOST_CORE) (VOID *, UINTN, UINTN,
                                                UINT32 *);
typedef EFI_STATUS (EFIAPI *USB_GET_VBUS) (VOID *, UINTN, UINT32 *);
typedef EFI_STATUS (EFIAPI *PIL_LOAD_IMAGE) (CHAR16 *);
typedef EFI_STATUS (EFIAPI *PIL_SHUTDOWN) (UINTN);
typedef VOID       (EFIAPI *GLINK_FN0) (VOID);
typedef EFI_STATUS (EFIAPI *GLINK_PMIC_OPEN) (CHAR8 *);

STATIC BOOLEAN    mUsbAdspUp = FALSE;

STATIC UINTN ArmdeckUsbCfgSlot (IN VOID *Base, IN UINT32 Index);
STATIC VOID ArmdeckUsbSetSltl (IN VOID *Usb, IN BOOLEAN Enable);

/* b73: USB host 用完后必须拆掉（Stop + revert to device），否则 fastboot(device)
 * 起不来/崩。照 Armdeck 的 ArmdeckUsbHostTeardown。 */
VOID
ArmdeckUsbHostTeardown (VOID)
{
  VOID          *Usb = NULL;
  USB_FN3        Stop;
  USB_FN3        Revert;

  if (EFI_ERROR (gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Usb)) ||
      (Usb == NULL)) {
    return;
  }
  (VOID)ArmdeckUsbSetSltl (Usb, FALSE);
  Stop = (USB_FN3)ArmdeckUsbCfgSlot (Usb, USB_CFG_PRE_CONFIG);
  if (Stop != NULL) {
    ArmdeckLog ("[ABL] usb: teardown stop -> %r\n", Stop (Usb, 0, 1));
  }
  Revert = (USB_FN3)ArmdeckUsbCfgSlot (Usb, USB_CFG_START_CONTROLLER);
  if (Revert != NULL) {
    ArmdeckLog ("[ABL] usb: teardown revert->device -> %r\n", Revert (Usb, 0, 4));
  }
}
STATIC EFI_EVENT  mUsbEbsEvent = NULL;

/* --------------------------------------------------------------- helpers --- */

STATIC UINTN
ArmdeckUsbCfgSlot (
  IN VOID    *Base,
  IN UINT32   Index
  )
{
  return *(UINTN *)((UINT8 *)Base + Index * sizeof (UINT32));
}

STATIC UINTN
ArmdeckUsbCountProto (IN EFI_GUID *Guid)
{
  EFI_HANDLE *H = NULL; UINTN C = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Guid, NULL, &C, &H))) return 0;
  if (H) gBS->FreePool (H);
  return C;
}

/* 总 SimpleFileSystem 卷数（v318 就是看这个数从 10 变 12）。 */
STATIC UINT32
ArmdeckUsbCountFs (VOID)
{
  EFI_STATUS  Status;
  EFI_HANDLE *Handles = NULL;
  UINTN       Count = 0;

  Status = gBS->LocateHandleBuffer (
      ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    gBS->FreePool (Handles);
    return (UINT32)Count;
  }
  return 0;
}

/* ------------------------------------------------ board VBUS (ADSP+glink) --- */

STATIC BOOLEAN
ArmdeckUsbBoardVbus (VOID)
{
  EFI_STATUS       Status;
  UINT64          *Pil = NULL;
  UINT64          *Glink = NULL;
  UINT64           Rev;
  PIL_LOAD_IMAGE   Load;
  GLINK_FN0        OpenCh;
  GLINK_PMIC_OPEN  PmicOpen;
  CHAR8            PmicStatus = 0;

  if (mUsbAdspUp) {
    return TRUE;
  }

  Status = gBS->LocateProtocol (&mPilGuid, NULL, (VOID **)&Pil);
  ArmdeckLog ("[ABL] usb: PIL locate -> %r\n", Status);
  if (EFI_ERROR (Status) || (Pil == NULL) || (Pil[1] == 0)) {
    return FALSE;
  }

  ArmdeckLog ("[ABL] usb: PIL rev=0x%Lx loading ADSP...\n", Pil[0]);
  Load = (PIL_LOAD_IMAGE)(UINTN)Pil[1];
  Status = Load (L"FULL_ADSP");
  ArmdeckLog ("[ABL] usb: ADSP image -> %r\n", Status);
  if (EFI_ERROR (Status)) {
    return FALSE;
  }
  mUsbAdspUp = TRUE;

  Status = gBS->LocateProtocol (&mGlinkGuid, NULL, (VOID **)&Glink);
  if (EFI_ERROR (Status) || (Glink == NULL)) {
    return TRUE;
  }

  Rev = Glink[0];
  if (Rev >= GLINK_REV_V7) {
    OpenCh   = (GLINK_FN0)(UINTN)Glink[8];
    PmicOpen = (GLINK_PMIC_OPEN)(UINTN)Glink[9];
    ArmdeckLog ("[ABL] usb: glink rev=0x%Lx\n", Rev);
  } else if (Rev == GLINK_REV_V1) {
    OpenCh   = (GLINK_FN0)(UINTN)Glink[6];
    PmicOpen = (GLINK_PMIC_OPEN)(UINTN)Glink[7];
    ArmdeckLog ("[ABL] usb: glink rev=0x%Lx\n", Rev);
  } else {
    ArmdeckLog ("[ABL] usb: glink rev=0x%Lx unknown layout\n", Rev);
    return TRUE;
  }

  if (OpenCh != NULL) {
    OpenCh ();
  }
  if (PmicOpen != NULL) {
    PmicOpen (&PmicStatus);
  }
  ArmdeckLog ("[ABL] usb: pmic channel open=%u\n", PmicStatus);
  return TRUE;
}

VOID
ArmdeckUsbAdspShutdown (VOID)
{
  EFI_STATUS     Status;
  UINT64        *Pil = NULL;
  PIL_SHUTDOWN   Shutdown;

  if (!mUsbAdspUp) {
    return;
  }
  mUsbAdspUp = FALSE;
  Status = gBS->LocateProtocol (&mPilGuid, NULL, (VOID **)&Pil);
  if (EFI_ERROR (Status) || (Pil == NULL) || (Pil[0] < PIL_REV_V2) ||
      (Pil[4] == 0)) {
    return;
  }
  Shutdown = (PIL_SHUTDOWN)(UINTN)Pil[4];
  ArmdeckLog ("[ABL] usb: shutting down ADSP for OS handoff...\n");
  ArmdeckLog ("[ABL] usb: ADSP shutdown -> %r\n", Shutdown (1));
}

/* 强制关 ADSP：不检查 mUsbAdspUp。我们可能没主动 Load ADSP，但 XBL / 菜单
 * fastboot 栈会把 ADSP 留着；内核 remoteproc 会重新 PAS 载 adsp.mbn，ADSP 若仍
 * 以"已加载"状态存在就会卡死 —— 所以交接前必须关（v117 去掉这个动作后连桌面都
 * 进不去，v119 回退）。 */
VOID
ArmdeckUsbAdspShutdownForce (VOID)
{
  EFI_STATUS     Status;
  UINT64        *Pil = NULL;
  PIL_SHUTDOWN   Shutdown;

  mUsbAdspUp = FALSE;
  Status = gBS->LocateProtocol (&mPilGuid, NULL, (VOID **)&Pil);
  if (EFI_ERROR (Status) || (Pil == NULL) || (Pil[0] < PIL_REV_V2) ||
      (Pil[4] == 0)) {
    ArmdeckLog ("[ABL] usb: force ADSP shutdown: no PIL (%r)\n", Status);
    return;
  }
  Shutdown = (PIL_SHUTDOWN)(UINTN)Pil[4];
  ArmdeckLog ("[ABL] usb: force ADSP shutdown -> %r\n", Shutdown (1));
}

/* 交接前释放 VBUS（官方在 ExitBootServices 里做）。我们的 VBUS 源是 ADSP/PMIC，
 * 主体已由 ArmdeckUsbAdspShutdown()（PIL shutdown）释放，这里再清 SLTL 就绪标志。 */
STATIC VOID
ArmdeckUsbVbusRelease (VOID)
{
  EFI_STATUS  Status;
  VOID       *Usb = NULL;

  Status = gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Usb);
  if (EFI_ERROR (Status) || (Usb == NULL)) {
    return;
  }
  ArmdeckUsbSetSltl (Usb, FALSE);
  ArmdeckLog ("[ABL] usb: VBUS released for OS handoff\n");
}

STATIC VOID
EFIAPI
ArmdeckUsbEbsNotify (
  IN EFI_EVENT  Event,
  IN VOID      *Context
  )
{
  ArmdeckUsbAdspShutdown ();
  ArmdeckUsbVbusRelease ();
}

STATIC VOID
ArmdeckUsbRegisterEbs (VOID)
{
  EFI_STATUS  Status;

  if (mUsbEbsEvent != NULL) {
    return;
  }
  Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_CALLBACK,
                             ArmdeckUsbEbsNotify, NULL, &mUsbEbsEvent);
  if (!EFI_ERROR (Status)) {
    ArmdeckLog ("[ABL] usb: EBS shutdown hook -> Success\n");
  } else {
    mUsbEbsEvent = NULL;
  }
}

/* ---------------------------------------------------------------- SLTL --- */

STATIC VOID
ArmdeckUsbSetSltl (
  IN VOID     *Usb,
  IN BOOLEAN   Enable
  )
{
  EFI_STATUS  Status;
  UINT32      Revision;
  UINT8       Value;

  if (!Enable) {
    Status = gRT->SetVariable (L"EnableSLTLoopback", &gQcomTokenSpaceGuid, 0, 0,
                               NULL);
    ArmdeckLog ("[ABL] usb: SLTL delete -> %r\n", Status);
    return;
  }

  Revision = (Usb != NULL) ? *(UINT32 *)Usb : 0;
  if ((Usb == NULL) || (Revision < USB_CFG_COMPILED_REV)) {
    ArmdeckLog ("[ABL] usb: SLTL skipped (rev 0x%x)\n", Revision);
    return;
  }
  Value = 1;
  Status = gRT->SetVariable (L"EnableSLTLoopback", &gQcomTokenSpaceGuid,
                             EFI_VARIABLE_BOOTSERVICE_ACCESS, sizeof (Value),
                             &Value);
  ArmdeckLog ("[ABL] usb: SLTL=1 -> %r\n", Status);
}

/* 官方 ROCKNIX 同款：把 DWC3 DCTL 的 RUN_STOP(bit31) 清掉
 * （MmioAnd32(DCTL, 0x7FFFFFFF)），让控制器真正停下 device 模式，再切 host。
 * XhciBase=0 时跳过。 */
STATIC VOID
ArmdeckUsbClearDwc3Run (IN UINTN XhciBase)
{
  UINT32 Dctl;

  if (XhciBase == 0) {
    return;
  }
  Dctl = MmioRead32 (XhciBase + USB_DWC3_DCTL);
  if ((Dctl & 0x80000000U) != 0) {
    MmioAnd32 (XhciBase + USB_DWC3_DCTL, 0x7FFFFFFFU);
    ArmdeckLog ("[ABL] usb: DCTL=0x%08x RUN_STOP cleared\n", Dctl);
  } else {
    ArmdeckLog ("[ABL] usb: DCTL=0x%08x RUN_STOP already 0\n", Dctl);
  }
}

/* 导出给 CFW 用：自己 locate UsbConfig 取 XhciBase，再清 DCTL RUN_STOP。 */
VOID
ArmdeckUsbClearDwc3RunNow (VOID)
{
  EFI_STATUS         Status;
  VOID              *Usb = NULL;
  UINT32             HostCore = 8;
  UINTN              XhciBase = 0;
  USB_GET_HOST_CORE  GetHostCore;
  USB_GET_CORE_BASE  GetCoreBase;

  Status = gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Usb);
  if (EFI_ERROR (Status) || (Usb == NULL)) {
    return;
  }
  GetHostCore = (USB_GET_HOST_CORE)ArmdeckUsbCfgSlot (Usb,
                                                      USB_CFG_GET_HOST_CORE);
  GetCoreBase = (USB_GET_CORE_BASE)ArmdeckUsbCfgSlot (Usb,
                                                      USB_CFG_GET_CORE_BASE);
  if (GetHostCore != NULL) {
    GetHostCore (Usb, 1, 0, &HostCore);
  }
  if ((GetCoreBase != NULL) && (HostCore < 8)) {
    GetCoreBase (Usb, HostCore, &XhciBase);
  }
  ArmdeckUsbClearDwc3Run (XhciBase);
}

/* -------------------------------------------------------------- 入口 --- */

/* 「控制器切 host + 枚举轮询，不加载 ADSP/VBUS」：把 DWC3 从菜单 fastboot 栈留下
 * 的 device 模式重新配成 host，并 ConnectController 让 XHCI 驱动绑定（内核要这个
 * 状态才进 LOGO）。**不加载 ADSP、不开 VBUS**（`ArmdeckUsbBoardVbus()` 会让没插
 * 数据线时卡死）；ADSP 的关闭改由交接前的 `ArmdeckUsbAdspShutdownForce()` 做。
 * 返回 TRUE 表示已调用 UsbConfig。 */
BOOLEAN
ArmdeckUsbControllerReset (VOID)
{
  EFI_STATUS  Status;
  VOID       *Usb = NULL;
  USB_FN3     PreConfig;
  USB_FN3     ConfigUsb;
  USB_FN3     StartController;

  Status = gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Usb);
  if (EFI_ERROR (Status) || (Usb == NULL)) {
    ArmdeckLog ("[ABL] usb: reset: no UsbConfig (%r)\n", Status);
    return FALSE;
  }

  PreConfig = (USB_FN3)ArmdeckUsbCfgSlot (Usb, USB_CFG_PRE_CONFIG);
  if (PreConfig != NULL) {
    ArmdeckLog ("[ABL] usb: reset preconfig -> %r\n", PreConfig (Usb, 0, 0x10));
  }

  ArmdeckUsbSetSltl (Usb, TRUE);
  ConfigUsb = (USB_FN3)ArmdeckUsbCfgSlot (Usb, USB_CFG_CONFIG_USB);
  if (ConfigUsb != NULL) {
    ArmdeckLog ("[ABL] usb: reset ConfigUsb(host) -> %r\n",
                ConfigUsb (Usb, USB_CFG_HOST_XHCI, 0));
  }
  ArmdeckUsbSetSltl (Usb, FALSE);

  StartController = (USB_FN3)ArmdeckUsbCfgSlot (Usb, USB_CFG_START_CONTROLLER);
  if (StartController != NULL) {
    ArmdeckLog ("[ABL] usb: reset StartController -> %r\n",
                StartController (Usb, 0, 1));
  }

  /* 枚举轮询：反复 ConnectController 让 XBL 的 XHCI 驱动绑定到控制器。内核要的是
   * "控制器被驱动绑定后"的状态（b177 有这步才进 LOGO，b179 去掉就进不去）。
   * 不加载 ADSP/VBUS；这里是照 b177 的轮询（等 U 盘卷数增加，没有 U 盘则跑满）。 */
  {
    UINT32  Try;
    UINT32  Before = ArmdeckUsbCountFs ();

    for (Try = 0; Try < (USB_POLL_MS / USB_STEP_MS); Try++) {
      if (ArmdeckUsbCountFs () > Before) {
        ArmdeckLog ("[ABL] usb: reset enumerate fs up after %u ms\n",
                    Try * USB_STEP_MS);
        break;
      }
      gBS->ConnectController (NULL, NULL, NULL, TRUE);
      gBS->Stall (USB_STEP_MS * 1000);
    }
  }

  ArmdeckLog ("[ABL] usb: controller reset (enum/adsp-off) done\n");
  return TRUE;
}

BOOLEAN
ArmdeckUsbHostBringUp (VOID)
{
  EFI_STATUS         Status;
  VOID              *Usb = NULL;
  UINT32             Revision;
  UINT32             HostCore;
  UINTN              XhciBase;
  UINTN              Fn;
  USB_GET_HOST_CORE  GetHostCore;
  USB_GET_CORE_BASE  GetCoreBase;
  USB_FN3            ConfigUsb;
  USB_FN3            StartController;
  USB_FN3            PreConfig;
  USB_FN2            EnableVbus;
  USB_GET_VBUS       GetVbus;
  UINT32             Vbus;
  UINT32             Try;
  UINT32             Before;
  UINT32             After;

  Status = gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Usb);
  if (EFI_ERROR (Status) || (Usb == NULL)) {
    ArmdeckLog ("[ABL] usb: no UsbConfig protocol (%r)\n", Status);
    return FALSE;
  }
  Revision = *(UINT32 *)Usb;
  ArmdeckLog ("[ABL] usb: UsbConfig rev=0x%x\n", Revision);

  HostCore = 8;
  XhciBase = 0;
  GetHostCore = (USB_GET_HOST_CORE)ArmdeckUsbCfgSlot (Usb,
                                                     USB_CFG_GET_HOST_CORE);
  GetCoreBase = (USB_GET_CORE_BASE)ArmdeckUsbCfgSlot (Usb,
                                                      USB_CFG_GET_CORE_BASE);
  if (GetHostCore != NULL) {
    GetHostCore (Usb, 1, 0, &HostCore);
  }
  if ((GetCoreBase != NULL) && (HostCore < 8)) {
    GetCoreBase (Usb, HostCore, &XhciBase);
  }
  ArmdeckLog ("[ABL] usb: hostCore=%u xhciBase=0x%Lx\n", HostCore,
              (UINT64)XhciBase);

  /* v318 顺序：board VBUS（ADSP+glink）在 preconfig 之前，host init 之前。 */
  ArmdeckUsbBoardVbus ();
  MicroSecondDelay (200 * 1000);

  /* PreConfig(0, 0x10) */
  PreConfig = (USB_FN3)ArmdeckUsbCfgSlot (Usb, USB_CFG_PRE_CONFIG);
  if (PreConfig != NULL) {
    ArmdeckLog ("[ABL] usb: preconfig -> %r\n", PreConfig (Usb, 0, 0x10));
  }

  /* 官方 ROCKNIX 同款：切 host 之前先把 DWC3 DCTL 的 RUN_STOP(bit31) 清掉，
   * 让控制器真正停下 device 模式，再 ConfigUsb(host)。 */
  ArmdeckUsbClearDwc3Run (XhciBase);

  /* v318 顺序：SLTL=1 → ConfigUsb(host) → SLTL delete → StartController */
  ArmdeckUsbSetSltl (Usb, TRUE);
  ConfigUsb = (USB_FN3)ArmdeckUsbCfgSlot (Usb, USB_CFG_CONFIG_USB);
  if (ConfigUsb != NULL) {
    ArmdeckLog ("[ABL] usb: ConfigUsb(host) -> %r\n",
                ConfigUsb (Usb, USB_CFG_HOST_XHCI, 0));
  }
  ArmdeckUsbSetSltl (Usb, FALSE);

  StartController = (USB_FN3)ArmdeckUsbCfgSlot (Usb,
                                                USB_CFG_START_CONTROLLER);
  if (StartController != NULL) {
    ArmdeckLog ("[ABL] usb: StartController -> %r\n",
                StartController (Usb, 0, 1));
  }

  /* UsbEnableVbus(0) + GetUsbVbusStatus */
  EnableVbus = (USB_FN2)ArmdeckUsbCfgSlot (Usb, USB_CFG_ENABLE_VBUS);
  if ((Revision >= USB_CFG_COMPILED_REV) && (EnableVbus != NULL)) {
    ArmdeckLog ("[ABL] usb: UsbEnableVbus -> %r\n", EnableVbus (Usb, 0));
    GetVbus = (USB_GET_VBUS)ArmdeckUsbCfgSlot (Usb,
                                               USB_CFG_GET_VBUS_STATUS);
    if (GetVbus != NULL) {
      Vbus = 0xFFFFFFFF;
      ArmdeckLog ("[ABL] usb: vbus state=%r vbus=%u\n",
                  GetVbus (Usb, 0, &Vbus), Vbus);
    }
  }

#ifdef ARMDECK_EMBED_USB_DXE
  ArmdeckUsbEmbedBusStack ();
#endif

  ArmdeckUsbRegisterEbs ();

  /* v318 判据：总 SimpleFileSystem 数增加（10 -> 12）就是 U 盘枚举出来了。 */
  Before = ArmdeckUsbCountFs ();
  if (XhciBase != 0) {
    UINTN Cap = XhciBase + 0x10000;
    UINT8 Caplen = MmioRead8 (Cap);
    UINTN Op = Cap + Caplen;
    ArmdeckLog ("[ABL] usb: CAPLEN=0x%02x HCIV=0x%04x HCSP1=0x%08x HCSP2=0x%08x\n",
                Caplen, MmioRead16 (Cap + 2), MmioRead32 (Cap + 4),
                MmioRead32 (Cap + 8));
    ArmdeckLog ("[ABL] usb: DWC3 GCTL=0x%08x GUSB2PHY0=0x%08x GUSB2PHY1=0x%08x GUSB3PIPE=0x%08x DSTS=0x%08x\n",
                MmioRead32 (XhciBase + 0xC110), MmioRead32 (XhciBase + 0xC200),
                MmioRead32 (XhciBase + 0xC204), MmioRead32 (XhciBase + 0xC2C0),
                MmioRead32 (XhciBase + 0xC708));
    {
      UINT32 MaxP = MmioRead32 (Cap + 4) & 0xFF; UINT32 pi;
      if (MaxP == 0 || MaxP > 32) MaxP = 8;
      for (pi = 0; pi < MaxP; pi++) { UINT32 PS = MmioRead32 (Op + 0x400 + pi*0x10); if (PS) ArmdeckLog ("[ABL] usb: PORT%u=0x%08x CCS=%u PED=%u PP=%u SPD=%u\n", pi+1, PS, PS&1, (PS>>1)&1, (PS>>9)&1, (PS>>10)&0xF); }
    }
  }
  ArmdeckLog ("[ABL] usbproto t=0 Usb2Hc=%u UsbIo=%u Blk=%u Fs=%u\n",
              (UINT32)ArmdeckUsbCountProto (&gEfiUsb2HcProtocolGuid),
              (UINT32)ArmdeckUsbCountProto (&gEfiUsbIoProtocolGuid),
              (UINT32)ArmdeckUsbCountProto (&gEfiBlockIoProtocolGuid), (UINT32)Before);
  for (Try = 0; Try < (USB_POLL_MS / USB_STEP_MS); Try++) {
    After = ArmdeckUsbCountFs ();
    if (After > Before) {
      ArmdeckLog ("[ABL] usb: fs appeared after %u ms (%u -> %u)\n",
                  Try * USB_STEP_MS, Before, After);
      return TRUE;
    }
    gBS->ConnectController (NULL, NULL, NULL, TRUE);
    if ((Try % 5) == 0) {
      ArmdeckLog ("[ABL] usbproto t=%u Usb2Hc=%u UsbIo=%u Blk=%u Fs=%u P1=0x%08x\n",
                  Try * USB_STEP_MS,
                  (UINT32)ArmdeckUsbCountProto (&gEfiUsb2HcProtocolGuid),
                  (UINT32)ArmdeckUsbCountProto (&gEfiUsbIoProtocolGuid),
                  (UINT32)ArmdeckUsbCountProto (&gEfiBlockIoProtocolGuid),
                  (UINT32)After,
                  (XhciBase != 0) ? MmioRead32 (XhciBase + 0x420) : 0);
    }
    gBS->Stall (USB_STEP_MS * 1000);
  }

  ArmdeckLog ("[ABL] usb: no new fs after %u ms (fs=%u)\n", USB_POLL_MS, After);
  return TRUE;
}
