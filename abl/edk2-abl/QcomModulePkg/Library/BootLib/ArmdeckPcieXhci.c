/** @file
  Minimal PCI I/O provider for the AYANEO internal Renesas uPD720201 xHCI,
  plus xHCI/UsbBus bring-up and AYANEO Controller discovery.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Pi/PiDxeCis.h>
#include <IndustryStandard/Usb.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DriverBinding.h>
#include <Protocol/PciIo.h>
#include <Protocol/UsbIo.h>
#include <Library/ArmdeckPcie.h>

#define RENESAS_BAR_CPU   0x40400000UL
#define RENESAS_BAR_PCI   0x40400000UL
#define RENESAS_BAR_SIZE  0x00010000UL
#define PCI_CFG_BASE      0x40100000UL

extern EFI_STATUS EFIAPI XhcDriverEntryPoint (IN EFI_HANDLE, IN EFI_SYSTEM_TABLE *);
extern EFI_STATUS EFIAPI UsbBusDriverEntryPoint (IN EFI_HANDLE, IN EFI_SYSTEM_TABLE *);
extern EFI_DRIVER_BINDING_PROTOCOL gXhciDriverBinding;
extern EFI_DRIVER_BINDING_PROTOCOL mUsbBusDriverBinding;
extern EFI_STATUS EFIAPI XhcDriverBindingStart (IN EFI_DRIVER_BINDING_PROTOCOL *, IN EFI_HANDLE, IN EFI_DEVICE_PATH_PROTOCOL *);
extern EFI_STATUS EFIAPI UsbBusControllerDriverStart (IN EFI_DRIVER_BINDING_PROTOCOL *, IN EFI_HANDLE, IN EFI_DEVICE_PATH_PROTOCOL *);

STATIC EFI_PCI_IO_PROTOCOL  mRenesasPciIo;
STATIC UINT64               mPciAttr;
STATIC EFI_HANDLE           mRenesasHandle;
STATIC BOOLEAN              mDriversInstalled;
STATIC BOOLEAN              mXhciInstalled;
STATIC BOOLEAN              mUsbBusInstalled;
STATIC BOOLEAN              mUsbStarted;
STATIC BOOLEAN              mPciIoInstalled;
STATIC ARMDECK_USB_INFO     mUsbInfo;
STATIC EFI_USB_IO_PROTOCOL  *mHidIo;
STATIC UINT8                mHidIntEp;
STATIC UINT32               mHidMax;

typedef struct {
  LIST_ENTRY  Link;
  VOID        *Host;
  UINTN       Length;
  UINT32      Op;
  BOOLEAN     IsAlloc;
} PCIE_DMA_MAP;

STATIC LIST_ENTRY mDmaList = { &mDmaList, &mDmaList };

STATIC EFI_STATUS
EFIAPI
RenesasMemRead (
  IN EFI_PCI_IO_PROTOCOL        *This,
  IN EFI_PCI_IO_PROTOCOL_WIDTH  Width,
  IN UINT8                      BarIndex,
  IN UINT64                     Offset,
  IN UINTN                      Count,
  IN OUT VOID                   *Buffer
  )
{
  UINT8 *Dst = Buffer;
  UINTN i, sz;
  UINT64 Addr;
  if ((BarIndex != 0) || (Buffer == NULL)) return EFI_UNSUPPORTED;
  if (Offset + Count * 1 > RENESAS_BAR_SIZE && Width > EfiPciIoWidthUint64) return EFI_UNSUPPORTED;
  switch (Width) { case EfiPciIoWidthUint8: sz=1; break; case EfiPciIoWidthUint16: sz=2; break; case EfiPciIoWidthUint32: sz=4; break; case EfiPciIoWidthUint64: sz=8; break; default: return EFI_UNSUPPORTED; }
  if (Offset + Count * sz > RENESAS_BAR_SIZE) return EFI_UNSUPPORTED;
  Addr = RENESAS_BAR_CPU + Offset;
  for (i = 0; i < Count; i++) {
    if (sz == 1) Dst[i] = MmioRead8 (Addr + i);
    else if (sz == 2) ((UINT16 *)Buffer)[i] = MmioRead16 (Addr + i * 2);
    else if (sz == 4) ((UINT32 *)Buffer)[i] = MmioRead32 (Addr + i * 4);
    else { UINT64 v; UINT32 lo = MmioRead32 (Addr + i * 8); UINT32 hi = MmioRead32 (Addr + i * 8 + 4); v = (UINT64)lo | ((UINT64)hi << 32); ((UINT64 *)Buffer)[i] = v; }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasMemWrite (
  IN EFI_PCI_IO_PROTOCOL        *This,
  IN EFI_PCI_IO_PROTOCOL_WIDTH  Width,
  IN UINT8                      BarIndex,
  IN UINT64                     Offset,
  IN UINTN                      Count,
  IN OUT VOID                   *Buffer
  )
{
  UINTN i, sz;
  UINT64 Addr;
  if ((BarIndex != 0) || (Buffer == NULL)) return EFI_UNSUPPORTED;
  switch (Width) { case EfiPciIoWidthUint8: sz=1; break; case EfiPciIoWidthUint16: sz=2; break; case EfiPciIoWidthUint32: sz=4; break; case EfiPciIoWidthUint64: sz=8; break; default: return EFI_UNSUPPORTED; }
  if (Offset + Count * sz > RENESAS_BAR_SIZE) return EFI_UNSUPPORTED;
  Addr = RENESAS_BAR_CPU + Offset;
  for (i = 0; i < Count; i++) {
    if (sz == 1) MmioWrite8 (Addr + i, ((UINT8 *)Buffer)[i]);
    else if (sz == 2) MmioWrite16 (Addr + i * 2, ((UINT16 *)Buffer)[i]);
    else if (sz == 4) MmioWrite32 (Addr + i * 4, ((UINT32 *)Buffer)[i]);
    else { UINT64 v = ((UINT64 *)Buffer)[i]; MmioWrite32 (Addr + i * 8, (UINT32)v); MmioWrite32 (Addr + i * 8 + 4, (UINT32)(v >> 32)); }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasIoRead (IN EFI_PCI_IO_PROTOCOL *This, IN EFI_PCI_IO_PROTOCOL_WIDTH Width, IN UINT8 BarIndex, IN UINT64 Offset, IN UINTN Count, IN OUT VOID *Buffer)
{ return EFI_UNSUPPORTED; }

STATIC EFI_STATUS
EFIAPI
RenesasIoWrite (IN EFI_PCI_IO_PROTOCOL *This, IN EFI_PCI_IO_PROTOCOL_WIDTH Width, IN UINT8 BarIndex, IN UINT64 Offset, IN UINTN Count, IN OUT VOID *Buffer)
{ return EFI_UNSUPPORTED; }

STATIC EFI_STATUS
EFIAPI
RenesasCfgRead (
  IN EFI_PCI_IO_PROTOCOL        *This,
  IN EFI_PCI_IO_PROTOCOL_WIDTH  Width,
  IN UINT32                     Offset,
  IN UINTN                      Count,
  IN OUT VOID                   *Buffer
  )
{
  UINTN i, sz;
  if (Buffer == NULL) return EFI_INVALID_PARAMETER;
  switch (Width) { case EfiPciIoWidthUint8: sz=1; break; case EfiPciIoWidthUint16: sz=2; break; case EfiPciIoWidthUint32: sz=4; break; case EfiPciIoWidthUint64: sz=8; break; default: return EFI_UNSUPPORTED; }
  if (Offset + Count * sz > 0x1000) return EFI_UNSUPPORTED;
  for (i = 0; i < Count; i++) {
    UINT64 A = PCI_CFG_BASE + Offset + i * sz;
    if (sz == 1) ((UINT8 *)Buffer)[i] = MmioRead8 (A);
    else if (sz == 2) ((UINT16 *)Buffer)[i] = MmioRead16 (A);
    else if (sz == 4) ((UINT32 *)Buffer)[i] = MmioRead32 (A);
    else { UINT64 v = MmioRead32 (A) | ((UINT64)MmioRead32 (A + 4) << 32); ((UINT64 *)Buffer)[i] = v; }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasCfgWrite (
  IN EFI_PCI_IO_PROTOCOL        *This,
  IN EFI_PCI_IO_PROTOCOL_WIDTH  Width,
  IN UINT32                     Offset,
  IN UINTN                      Count,
  IN OUT VOID                   *Buffer
  )
{
  UINTN i, sz;
  if (Buffer == NULL) return EFI_INVALID_PARAMETER;
  switch (Width) { case EfiPciIoWidthUint8: sz=1; break; case EfiPciIoWidthUint16: sz=2; break; case EfiPciIoWidthUint32: sz=4; break; case EfiPciIoWidthUint64: sz=8; break; default: return EFI_UNSUPPORTED; }
  if (Offset + Count * sz > 0x1000) return EFI_UNSUPPORTED;
  for (i = 0; i < Count; i++) {
    UINT64 A = PCI_CFG_BASE + Offset + i * sz;
    if (sz == 1) MmioWrite8 (A, ((UINT8 *)Buffer)[i]);
    else if (sz == 2) MmioWrite16 (A, ((UINT16 *)Buffer)[i]);
    else if (sz == 4) MmioWrite32 (A, ((UINT32 *)Buffer)[i]);
    else { UINT64 v = ((UINT64 *)Buffer)[i]; MmioWrite32 (A, (UINT32)v); MmioWrite32 (A + 4, (UINT32)(v >> 32)); }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasPollMem (IN EFI_PCI_IO_PROTOCOL *This, IN EFI_PCI_IO_PROTOCOL_WIDTH Width, IN UINT8 BarIndex, IN UINT64 Offset, IN UINT64 Mask, IN UINT64 Value, IN UINT64 Delay, OUT UINT64 *Result)
{ return EFI_UNSUPPORTED; }
STATIC EFI_STATUS
EFIAPI
RenesasPollIo (IN EFI_PCI_IO_PROTOCOL *This, IN EFI_PCI_IO_PROTOCOL_WIDTH Width, IN UINT8 BarIndex, IN UINT64 Offset, IN UINT64 Mask, IN UINT64 Value, IN UINT64 Delay, OUT UINT64 *Result)
{ return EFI_UNSUPPORTED; }

STATIC EFI_STATUS
EFIAPI
RenesasCopyMem (IN EFI_PCI_IO_PROTOCOL *This, IN EFI_PCI_IO_PROTOCOL_WIDTH Width, IN UINT8 DestBarIndex, IN UINT64 DestOffset, IN UINT8 SrcBarIndex, IN UINT64 SrcOffset, IN UINTN Count)
{ return EFI_UNSUPPORTED; }

STATIC EFI_STATUS
EFIAPI
RenesasMap (
  IN EFI_PCI_IO_PROTOCOL                *This,
  IN EFI_PCI_IO_PROTOCOL_OPERATION      Operation,
  IN VOID                               *HostAddress,
  IN OUT UINTN                          *NumberOfBytes,
  OUT EFI_PHYSICAL_ADDRESS              *DeviceAddress,
  OUT VOID                              **Mapping
  )
{
  PCIE_DMA_MAP *Rec;
  if ((HostAddress == NULL) || (NumberOfBytes == NULL) || (DeviceAddress == NULL) || (Mapping == NULL)) return EFI_INVALID_PARAMETER;
  *DeviceAddress = (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress;
  if (Operation == EfiPciIoOperationBusMasterRead) WriteBackDataCacheRange (HostAddress, *NumberOfBytes);
  else if (Operation == EfiPciIoOperationBusMasterWrite) InvalidateDataCacheRange (HostAddress, *NumberOfBytes);
  else { WriteBackDataCacheRange (HostAddress, *NumberOfBytes); InvalidateDataCacheRange (HostAddress, *NumberOfBytes); }
  Rec = AllocatePool (sizeof (*Rec));
  if (Rec == NULL) { *Mapping = HostAddress; return EFI_SUCCESS; }
  Rec->Host = HostAddress; Rec->Length = *NumberOfBytes; Rec->Op = (UINT32)Operation; Rec->IsAlloc = FALSE;
  InsertTailList (&mDmaList, &Rec->Link);
  *Mapping = Rec;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasUnmap (IN EFI_PCI_IO_PROTOCOL *This, IN VOID *Mapping)
{
  PCIE_DMA_MAP *Rec = (PCIE_DMA_MAP *)Mapping;
  if ((Rec != NULL) && !Rec->IsAlloc) {
    if (Rec->Op == (UINT32)EfiPciIoOperationBusMasterWrite) InvalidateDataCacheRange (Rec->Host, Rec->Length);
    else if (Rec->Op == (UINT32)EfiPciIoOperationBusMasterRead) WriteBackDataCacheRange (Rec->Host, Rec->Length);
    else { WriteBackDataCacheRange (Rec->Host, Rec->Length); InvalidateDataCacheRange (Rec->Host, Rec->Length); }
    RemoveEntryList (&Rec->Link);
    FreePool (Rec);
  }
  return EFI_SUCCESS;
}

STATIC VOID
RenesasMarkUncached (UINTN Addr, UINTN Size)
{
  /* Map DMA common buffers as Normal Non-Cacheable (EFI_MEMORY_WC). Do not
   * use EFI_MEMORY_UC: Device memory faults on DC ZVA used by ZeroMem. */
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Gcd;
  if (gDS == NULL) return;
  if (!EFI_ERROR (gDS->GetMemorySpaceDescriptor ((EFI_PHYSICAL_ADDRESS)Addr, &Gcd))) {
    UINT64 Attrs = (Gcd.Attributes & ~((UINT64)(EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB | EFI_MEMORY_UCE))) | EFI_MEMORY_WC;
    (VOID)gDS->SetMemorySpaceAttributes ((EFI_PHYSICAL_ADDRESS)Addr, Size, Attrs);
  }
}

STATIC EFI_STATUS
EFIAPI
RenesasAllocateBuffer (
  IN EFI_PCI_IO_PROTOCOL  *This,
  IN EFI_ALLOCATE_TYPE    Type,
  IN EFI_MEMORY_TYPE      MemoryType,
  IN UINTN                Pages,
  OUT VOID                **HostAddress,
  IN UINT64               Attributes
  )
{
  EFI_PHYSICAL_ADDRESS Addr = 0xFFFFFFFFULL;
  EFI_STATUS Status;
  if (HostAddress == NULL) return EFI_INVALID_PARAMETER;
  Status = gBS->AllocatePages (AllocateMaxAddress, MemoryType, Pages, &Addr);
  if (EFI_ERROR (Status)) return Status;
  *HostAddress = (VOID *)(UINTN)Addr;
  RenesasMarkUncached ((UINTN)Addr, EFI_PAGES_TO_SIZE (Pages));
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasFreeBuffer (IN EFI_PCI_IO_PROTOCOL *This, IN UINTN Pages, IN VOID *HostAddress)
{
  if (HostAddress == NULL) return EFI_INVALID_PARAMETER;
  return gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress, Pages);
}

STATIC EFI_STATUS
EFIAPI
RenesasFlush (IN EFI_PCI_IO_PROTOCOL *This)
{
  LIST_ENTRY *Link;
  for (Link = mDmaList.ForwardLink; Link != &mDmaList; Link = Link->ForwardLink) {
    PCIE_DMA_MAP *Rec = (PCIE_DMA_MAP *)Link;
    WriteBackDataCacheRange (Rec->Host, Rec->Length);
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasGetLocation (IN EFI_PCI_IO_PROTOCOL *This, OUT UINTN *SegmentNumber, OUT UINTN *BusNumber, OUT UINTN *DeviceNumber, OUT UINTN *FunctionNumber)
{
  if ((SegmentNumber == NULL) || (BusNumber == NULL) || (DeviceNumber == NULL) || (FunctionNumber == NULL)) return EFI_INVALID_PARAMETER;
  *SegmentNumber = 0; *BusNumber = 1; *DeviceNumber = 0; *FunctionNumber = 0;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasAttributes (
  IN EFI_PCI_IO_PROTOCOL                       *This,
  IN EFI_PCI_IO_PROTOCOL_ATTRIBUTE_OPERATION   Operation,
  IN UINT64                                    Attributes,
  OUT UINT64                                   *Result OPTIONAL
  )
{
  switch (Operation) {
    case EfiPciIoAttributeOperationGet:
      if (Result) *Result = mPciAttr;
      return EFI_SUCCESS;
    case EfiPciIoAttributeOperationSupported:
      if (Result) *Result = EFI_PCI_DEVICE_ENABLE;
      return EFI_SUCCESS;
    case EfiPciIoAttributeOperationEnable:
      mPciAttr |= Attributes;
      return EFI_SUCCESS;
    case EfiPciIoAttributeOperationDisable:
      mPciAttr &= ~Attributes;
      return EFI_SUCCESS;
    case EfiPciIoAttributeOperationSet:
      mPciAttr = Attributes;
      return EFI_SUCCESS;
    default:
      return EFI_UNSUPPORTED;
  }
}

STATIC EFI_STATUS
EFIAPI
RenesasGetBarAttributes (IN EFI_PCI_IO_PROTOCOL *This, IN UINT8 BarIndex, OUT UINT64 *Supports, OUT VOID **Resources)
{
  if (BarIndex != 0) return EFI_UNSUPPORTED;
  if (Supports) *Supports = 0;
  if (Resources) *Resources = NULL;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
EFIAPI
RenesasSetBarAttributes (IN EFI_PCI_IO_PROTOCOL *This, IN UINT64 Attributes, IN UINT8 BarIndex, IN OUT UINT64 *Offset, IN OUT UINT64 *Length)
{ return EFI_SUCCESS; }

STATIC CONST UINT8 mEndDevPath[4] = { 0x7F, 0xFF, 0x04, 0x00 };

STATIC VOID
PcieUsbScan (
  VOID
  )
{
  EFI_HANDLE *Handles = NULL;
  UINTN Count = 0, i;
  {
    UINT32 SaveCap = mUsbInfo.CapLen;
    UINT32 SaveXhci = mUsbInfo.XhciStatus;
    UINT32 SaveBus = mUsbInfo.BusStatus;
    ZeroMem (&mUsbInfo, sizeof (mUsbInfo));
    mUsbInfo.CapLen = SaveCap;
    mUsbInfo.XhciStatus = SaveXhci;
    mUsbInfo.BusStatus = SaveBus;
  }
  mHidIo = NULL;
  mHidIntEp = 0;
  mHidMax = 0;
  mUsbInfo.Started = mUsbStarted ? 1U : 0U;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles)) || (Handles == NULL)) {
    return;
  }
  mUsbInfo.Devices = (UINT32)Count;
  for (i = 0; i < Count; i++) {
    EFI_USB_IO_PROTOCOL *Io = NULL;
    USB_DEVICE_DESCRIPTOR Dev;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiUsbIoProtocolGuid, (VOID **)&Io)) || (Io == NULL)) continue;
    ZeroMem (&Dev, sizeof (Dev));
    if (EFI_ERROR (Io->UsbGetDeviceDescriptor (Io, &Dev))) continue;
    if (((Dev.IdVendor == 0x4001) && (Dev.IdProduct == 0x0428)) ||
        ((Dev.IdVendor == 0x045E) && (Dev.IdProduct == 0x028E))) {
      USB_INTERFACE_DESCRIPTOR If;
      UINT32 IntEp = 0, IntMax = 0;
      UINTN ep;
      mUsbInfo.AyaneoVid = Dev.IdVendor;
      mUsbInfo.AyaneoPid = Dev.IdProduct;
      ZeroMem (&If, sizeof (If));
      if (!EFI_ERROR (Io->UsbGetInterfaceDescriptor (Io, &If))) {
        mUsbInfo.Interface = If.InterfaceNumber;
      }
      for (ep = 0; ep < 8; ep++) {
        USB_ENDPOINT_DESCRIPTOR Ep;
        ZeroMem (&Ep, sizeof (Ep));
        if (EFI_ERROR (Io->UsbGetEndpointDescriptor (Io, (UINT8)ep, &Ep))) break;
        if (((Ep.Attributes & 0x03) == 0x03) && (Ep.EndpointAddress & 0x80)) {
          IntEp = Ep.EndpointAddress;
          IntMax = Ep.MaxPacketSize & 0x7FF;
          break;
        }
      }
      mUsbInfo.IntEp = IntEp;
      mUsbInfo.IntMax = IntMax;
      if (IntEp != 0) {
        mHidIo = Io;
        mHidIntEp = (UINT8)IntEp;
        mHidMax = IntMax;
      }
    }
  }
  if (Handles != NULL) FreePool (Handles);
}

BOOLEAN
ArmdeckPcieUsbStart (
  VOID
  )
{
  return ArmdeckPcieUsbStep (6);
}

BOOLEAN
ArmdeckPcieUsbStep (
  IN UINT32 MaxStep
  )
{
  EFI_STATUS Status;
  UINT32 CapLen;
  if (mUsbStarted) {
    PcieUsbScan ();
    return (mUsbInfo.Started != 0);
  }
  if (!mPciIoInstalled) {
    if (!ArmdeckPcieRenesasLoadFw ()) {
      mUsbInfo.XhciStatus = 0xFFFFFFFFU;
      return FALSE;
    }
    CapLen = ArmdeckPcieRenesasSetupXhci (RENESAS_BAR_CPU, RENESAS_BAR_PCI, RENESAS_BAR_SIZE);
    mUsbInfo.CapLen = CapLen;
    if ((CapLen < 0x20) || (CapLen > 0x80)) {
      mUsbInfo.XhciStatus = CapLen;
      return FALSE;
    }
    ZeroMem (&mRenesasPciIo, sizeof (mRenesasPciIo));
    mRenesasPciIo.PollMem = RenesasPollMem;
    mRenesasPciIo.PollIo = RenesasPollIo;
    mRenesasPciIo.Mem.Read = RenesasMemRead;
    mRenesasPciIo.Mem.Write = RenesasMemWrite;
    mRenesasPciIo.Io.Read = RenesasIoRead;
    mRenesasPciIo.Io.Write = RenesasIoWrite;
    mRenesasPciIo.Pci.Read = RenesasCfgRead;
    mRenesasPciIo.Pci.Write = RenesasCfgWrite;
    mRenesasPciIo.CopyMem = RenesasCopyMem;
    mRenesasPciIo.Map = RenesasMap;
    mRenesasPciIo.Unmap = RenesasUnmap;
    mRenesasPciIo.AllocateBuffer = RenesasAllocateBuffer;
    mRenesasPciIo.FreeBuffer = RenesasFreeBuffer;
    mRenesasPciIo.Flush = RenesasFlush;
    mRenesasPciIo.GetLocation = RenesasGetLocation;
    mRenesasPciIo.Attributes = RenesasAttributes;
    mRenesasPciIo.GetBarAttributes = RenesasGetBarAttributes;
    mRenesasPciIo.SetBarAttributes = RenesasSetBarAttributes;
    mPciAttr = EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER;

    mRenesasHandle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &mRenesasHandle,
                    &gEfiPciIoProtocolGuid, &mRenesasPciIo,
                    &gEfiDevicePathProtocolGuid, (VOID *)mEndDevPath,
                    NULL);
    if (EFI_ERROR (Status)) {
      mUsbInfo.XhciStatus = (UINT32)Status;
      return FALSE;
    }
    mPciIoInstalled = TRUE;
  }
  if (MaxStep <= 1) return TRUE;
  if (!mXhciInstalled) {
    Status = XhcDriverEntryPoint (gImageHandle, gST);
    if (EFI_ERROR (Status)) mUsbInfo.XhciStatus = (UINT32)Status;
    mXhciInstalled = TRUE;
  }
  if (MaxStep <= 2) return TRUE;
  if (!mUsbBusInstalled) {
    /* Pass NULL image handle so EfiLibInstallDriverBinding allocates a fresh
     * driver binding handle instead of colliding with XhciDxe's binding on
     * gImageHandle (which would ASSERT/hang). */
    Status = UsbBusDriverEntryPoint (NULL, gST);
    if (EFI_ERROR (Status)) mUsbInfo.BusStatus = (UINT32)Status;
    mUsbBusInstalled = TRUE;
  }
  if (MaxStep <= 3) return TRUE;
  Status = XhcDriverBindingStart (&gXhciDriverBinding, mRenesasHandle, NULL);
  mUsbInfo.XhciStatus = (UINT32)Status;
  if (EFI_ERROR (Status)) return FALSE;
  if (MaxStep <= 4) return TRUE;
  Status = UsbBusControllerDriverStart (&mUsbBusDriverBinding, mRenesasHandle, NULL);
  mUsbInfo.BusStatus = (UINT32)Status;
  if (EFI_ERROR (Status)) return FALSE;
  if (MaxStep <= 5) return TRUE;
  gBS->Stall (100 * 1000);
  gBS->RestoreTPL (TPL_APPLICATION);
  gBS->Stall (100 * 1000);
  mUsbStarted = TRUE;
  PcieUsbScan ();
  mUsbInfo.Started = 1;
  return TRUE;
}

VOID
ArmdeckPcieUsbGetInfo (
  OUT ARMDECK_USB_INFO *Info
  )
{
  if (Info == NULL) return;
  CopyMem (Info, &mUsbInfo, sizeof (*Info));
  Info->Started = mUsbStarted ? 1U : 0U;
}


BOOLEAN
ArmdeckPcieUsbPollReport (
  OUT UINT8   *Report,
  IN OUT UINTN *Length,
  IN UINTN    TimeoutMs
  )
{
  EFI_STATUS Status;
  UINT32 TxStatus = 0;
  UINTN Len;
  if ((mHidIo == NULL) || (mHidIntEp == 0) || (Report == NULL) || (Length == NULL) || (*Length == 0)) {
    return FALSE;
  }
  Len = *Length;
  if ((mHidMax != 0) && (Len > mHidMax)) Len = mHidMax;
  if (Len > 64) Len = 64;
  Status = mHidIo->UsbSyncInterruptTransfer (mHidIo, mHidIntEp, Report, &Len, TimeoutMs, &TxStatus);
  *Length = Len;
  return (!EFI_ERROR (Status)) && (TxStatus == 0) && (Len > 0);
}
