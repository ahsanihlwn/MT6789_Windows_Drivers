/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Virtual HID Framework (VHF) transport for MtkDispPwm buttons.
 */
#include "DispButtonVhf.h"
#include "DispButtonHid.h"

static NTSTATUS SubmitReport(MTK_DISP_VHF *Vhf, UCHAR Report[2]) {
  HID_XFER_PACKET pkt;
  RtlZeroMemory(&pkt, sizeof(pkt));
  pkt.reportBuffer = Report;
  pkt.reportBufferLen = 2U;
  pkt.reportId = Report[0];
  return VhfReadReportSubmit(Vhf->Handle, &pkt);
}

NTSTATUS MtkDispVhfStart(MTK_DISP_VHF *Vhf, PDEVICE_OBJECT DeviceObject) {
  VHF_CONFIG cfg;
  NTSTATUS st;
  if (!Vhf || !DeviceObject || Vhf->Handle || Vhf->Started) {
    return STATUS_INVALID_PARAMETER;
  }

  VHF_CONFIG_INIT(&cfg,
                  DeviceObject,
                  (USHORT)MtkDispHidReportDescriptorSize,
                  (PUCHAR)MtkDispHidReportDescriptor);
  cfg.VendorID = 0x1301U;
  cfg.ProductID = 0x000BU;
  cfg.VersionNumber = 0x0100U;

  st = VhfCreate(&cfg, &Vhf->Handle);
  if (!NT_SUCCESS(st)) {
    Vhf->Handle = NULL;
    return st;
  }

  st = VhfStart(Vhf->Handle);
  if (!NT_SUCCESS(st)) {
    VhfDelete(Vhf->Handle, TRUE);
    Vhf->Handle = NULL;
    return st;
  }

  Vhf->LastVolumeMask = 0U;
  Vhf->LastSystemMask = 0U;
  Vhf->Started = TRUE;
  return STATUS_SUCCESS;
}

NTSTATUS MtkDispVhfSetVolume(MTK_DISP_VHF *Vhf, UCHAR Up, UCHAR Down) {
  UCHAR report[2];
  NTSTATUS st;
  if (!Vhf || !Vhf->Started || !MtkDispHidEncodeVolume(Up, Down, report)) {
    return STATUS_INVALID_PARAMETER;
  }
  if (report[1] == Vhf->LastVolumeMask) {
    return STATUS_SUCCESS;
  }
  st = SubmitReport(Vhf, report);
  if (NT_SUCCESS(st)) {
    Vhf->LastVolumeMask = report[1];
  }
  return st;
}

NTSTATUS MtkDispVhfPulseSystem(MTK_DISP_VHF *Vhf, UCHAR SystemMask) {
  UCHAR report[2];
  NTSTATUS st;
  if (!Vhf || !Vhf->Started || SystemMask == 0U) {
    return STATUS_INVALID_PARAMETER;
  }
  if (!MtkDispHidEncodeSystem(SystemMask, report)) {
    return STATUS_INVALID_PARAMETER;
  }
  st = SubmitReport(Vhf, report);
  if (!NT_SUCCESS(st)) {
    return st;
  }
  Vhf->LastSystemMask = SystemMask;

  MtkDispHidEncodeSystem(0U, report);
  st = SubmitReport(Vhf, report);
  if (NT_SUCCESS(st)) {
    Vhf->LastSystemMask = 0U;
  }
  return st;
}

VOID MtkDispVhfClose(MTK_DISP_VHF *Vhf) {
  if (!Vhf || !Vhf->Handle) return;
  if (Vhf->Started) {
    UCHAR report[2];
    (VOID)MtkDispVhfSetVolume(Vhf, 0U, 0U);
    if (Vhf->LastSystemMask != 0U) {
      MtkDispHidEncodeSystem(0U, report);
      (VOID)SubmitReport(Vhf, report);
      Vhf->LastSystemMask = 0U;
    }
  }
  VhfDelete(Vhf->Handle, TRUE);
  Vhf->Handle = NULL;
  Vhf->Started = FALSE;
  Vhf->LastVolumeMask = 0U;
  Vhf->LastSystemMask = 0U;
}
