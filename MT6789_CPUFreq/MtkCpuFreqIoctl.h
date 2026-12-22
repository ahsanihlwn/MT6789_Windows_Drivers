/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MTK_CPUFREQ_IOCTL_H
#define MTK_CPUFREQ_IOCTL_H

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif

#define MTK_CPUFREQ_DEVICE_NAME   L"\\Device\\MtkCpuFreq"
#define MTK_CPUFREQ_DOS_NAME      L"\\DosDevices\\MtkCpuFreq"
#define MTK_CPUFREQ_USER_PATH     L"\\\\.\\MtkCpuFreq"

#define MTK_CPUFREQ_IOCTL_VERSION 1U
#define MTK_CPUFREQ_MAX_ROWS      32U

#define IOCTL_MTK_CPUFREQ_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x930, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_MTK_CPUFREQ_SET_MODE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x931, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

typedef enum _MTK_CPUFREQ_MODE {
    MtkCpuFreqModeAuto = 0,
    MtkCpuFreqModeManual = 1
} MTK_CPUFREQ_MODE;

typedef struct _MTK_CPUFREQ_CLUSTER_STATE {
    ULONG Enable;
    ULONG Status;
    ULONG LutCount;
    ULONG CurrentRow;
    ULONG TargetRow;
    ULONG OriginalRow;
    ULONG OriginalEnable;
    ULONG MinMhz;
    ULONG MaxMhz;
    ULONG RequestedMhz;
    ULONG MeasuredPllMhz;
    ULONG Divider;
    ULONG MaxCoreBusyPct;
    ULONG AvgClusterBusyPct;
    ULONG Upshifts;
    ULONG Downshifts;
    ULONG VerifyFaults;
    ULONG Reserved;
    ULONG LutWords[MTK_CPUFREQ_MAX_ROWS];
} MTK_CPUFREQ_CLUSTER_STATE;

typedef struct _MTK_CPUFREQ_STATUS {
    ULONG Size;
    ULONG Version;
    ULONG ActiveCpuCount;
    ULONG Mode;
    ULONG PollCount;
    LONG  ThermalMilliC;
    ULONG ThermalValid;
    ULONG ThermalCapA76Mhz;
    MTK_CPUFREQ_CLUSTER_STATE Cluster[2]; /* 0 = Cortex-A55 (CPU 0..5), 1 = Cortex-A76 (CPU 6..7) */
} MTK_CPUFREQ_STATUS;

typedef struct _MTK_CPUFREQ_SET_MODE {
    ULONG Size;
    ULONG Version;
    ULONG Mode;      /* MTK_CPUFREQ_MODE */
    ULONG A55Mhz;    /* Used in Manual mode (0 = keep current) */
    ULONG A76Mhz;    /* Used in Manual mode (0 = keep current) */
} MTK_CPUFREQ_SET_MODE;

#endif
