#ifndef ARMDECK_PCIE_H_
#define ARMDECK_PCIE_H_
#include <Uefi.h>
typedef struct {
  UINT32 Stage;
  UINT32 Chip;
  UINT32 LinkStatus;
  UINT32 RootVid;
  UINT32 RootDid;
  UINT32 DevVid;
  UINT32 DevDid;
  UINT32 DevClass;
  UINT32 Ltssm;
  UINT32 PhyRaw;
} ARMDECK_PCIE_INFO;
BOOLEAN ArmdeckPcieInit (VOID);
VOID ArmdeckPcieSetMaxStep (IN UINT32 Step);
UINT32 ArmdeckPcieSpmiVersion (VOID);
UINT32 ArmdeckPcieCmdDbAddr (IN CONST CHAR8 *Name);
BOOLEAN ArmdeckPcieRpmhL3c (VOID);
BOOLEAN ArmdeckPcieRenesasLoadFw (VOID);
UINT32 ArmdeckPcieRenesasStatus (VOID);
BOOLEAN ArmdeckPcieSpmiRead (IN UINT8 Sid, IN UINT16 Addr, OUT UINT8 *Val);
BOOLEAN ArmdeckPcieSpmiWrite (IN UINT8 Sid, IN UINT16 Addr, IN UINT8 Val);
VOID ArmdeckPcieGetInfo (OUT ARMDECK_PCIE_INFO *Info);

VOID ArmdeckPcieAtuSetupMem (IN UINT32 CpuAddr, IN UINT32 PciAddr, IN UINT32 Size);
UINT32 ArmdeckPcieRenesasSetupXhci (IN UINT32 BarCpu, IN UINT32 BarPci, IN UINT32 Size);
typedef struct {
  UINT32 Started;
  UINT32 XhciStatus;
  UINT32 BusStatus;
  UINT32 CapLen;
  UINT32 Devices;
  UINT32 AyaneoVid;
  UINT32 AyaneoPid;
  UINT32 Interface;
  UINT32 IntEp;
  UINT32 IntMax;
} ARMDECK_USB_INFO;
BOOLEAN ArmdeckPcieUsbStart (VOID);
BOOLEAN ArmdeckPcieUsbStep (IN UINT32 MaxStep);
VOID ArmdeckPcieUsbGetInfo (OUT ARMDECK_USB_INFO *Info);
BOOLEAN ArmdeckPcieUsbPollReport (OUT UINT8 *Report, IN OUT UINTN *Length, IN UINTN TimeoutMs);

#endif
