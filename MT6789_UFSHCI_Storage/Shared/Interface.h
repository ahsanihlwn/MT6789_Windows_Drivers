/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_UFSHCI_RO_INTERFACE_H
#define MTK_UFSHCI_RO_INTERFACE_H
#define MTK_UFSHCI_RO_INFO_IOCTL CTL_CODE(FILE_DEVICE_UNKNOWN,0x840,METHOD_BUFFERED,FILE_READ_ACCESS)
#define MTK_UFSHCI_RO_READ_IOCTL CTL_CODE(FILE_DEVICE_UNKNOWN,0x841,METHOD_BUFFERED,FILE_READ_ACCESS)
typedef struct {ULONG Lba,Count;} MTK_UFSHCI_RO_READ;
typedef struct {
  ULONG Version,Bytes,Stage,Ready,BlockBytes,LastLba,LastStatus,LastOcs,LastScsi,LastSense;
  ULONGLONG Commands,Reads,CommonBus;
  ULONG Cap,Ver,Hcs,Hce,Doorbell;
  UCHAR Inquiry[36];
} MTK_UFSHCI_RO_INFO;
#endif
