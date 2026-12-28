/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntifs.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkwdf"
#include <wdf.h>

#include "MtkClockData.h"
#include "MtkLvtsThermal.h"
#include "MtkLvtsThermalIoctl.h"
#include "MtkCpuFreqIoctl.h"

#define MTK_CPUFREQ_POLL_INTERVAL_MS   50U
#define MTK_CPUFREQ_MAX_CPUS           16

/* GUID_CONSOLE_DISPLAY_STATE ({6fe69556-704a-47a0-8f24-c28d936fda47}):
 * 0 = Display OFF (blank / Modern Standby screen-off), 1 = ON, 2 = DIM.
 * Note: Do NOT register {02731015-4510-4526-99E6-E5A17EBD1AEA} as a "low-power
 * epoch" flag — per WDK wdm.h/ntpoapi.h that GUID is GUID_MONITOR_POWER_ON
 * (1 = Monitor ON, 0 = Monitor OFF), whose polarity is inverted! */
static const GUID gCpuFreqConsoleDisplayGuid = {
    0x6FE69556U, 0x704AU, 0x47A0U, { 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U }
};
#define MTK_CPUFREQ_A55_FIRST_CPU          0
#define MTK_CPUFREQ_A55_CPU_COUNT          6
#define MTK_CPUFREQ_A76_FIRST_CPU          6
#define MTK_CPUFREQ_A76_CPU_COUNT          2

#define MTK_CPUFREQ_READY_MASK     3U
#define MTK_CPUFREQ_ENABLE_POLLS   300U

#define MTK_CPUFREQ_DOMAIN0_PHYS           0x0011BC10ULL
#define MTK_CPUFREQ_DOMAIN1_PHYS           0x0011BD30ULL
#define MTK_CPUFREQ_DOMAIN_LEN             0x00000120U
#define MTK_CPUFREQ_ARMPLL_LL_PHYS         0x1000C20CULL
#define MTK_CPUFREQ_ARMPLL_BL_PHYS         0x1000C21CULL
#define MTK_CPUFREQ_ARMPLL_LEN             0x00000004U
#define MTK_CPUFREQ_MCUCFG_DIV_PHYS        0x0C52A3A0ULL
#define MTK_CPUFREQ_MCUCFG_DIV_LEN         0x00000008U

#define SystemProcessorPerformanceInformation 8U

typedef struct _MTK_CPUFREQ_SPPI {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
} MTK_CPUFREQ_SPPI;

NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(
    ULONG SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength,
    PULONG ReturnLength
);

typedef struct _CPU_CLUSTER_RUNTIME {
    PUCHAR Base;
    PUCHAR PllReg;
    PUCHAR DivReg;
    ULONG LutWords[MTK_CPUFREQ_MAX_ROWS];
    ULONG LutCount;
    ULONG MinMhz;
    ULONG MaxMhz;
    ULONG OriginalRow;
    ULONG OriginalEnable;
    ULONG CurrentRow;
    ULONG TargetRow;
    ULONG LowDemandTicks;
    ULONG MaxCoreBusyPct;
    ULONG AvgClusterBusyPct;
    ULONG Upshifts;
    ULONG Downshifts;
    ULONG VerifyFaults;
    BOOLEAN Active;
} CPU_CLUSTER_RUNTIME;

typedef struct _CPUFREQ_CONTEXT {
    WDFDEVICE Device;
    WDFTIMER Timer;
    WDFWORKITEM WorkItem;
    KSPIN_LOCK StateLock;
    FAST_MUTEX HwMutex;

    CPU_CLUSTER_RUNTIME Cluster[2];
    PUCHAR McucfgDivBase;
    BOOLEAN Running;
    ULONG ActiveCpuCount;
    ULONG PollCount;

    ULONG Mode;
    ULONG ManualA55Mhz;
    ULONG ManualA76Mhz;

    PVOID ConsoleCallbackHandle;
    volatile LONG DisplayOff;

    PCALLBACK_OBJECT ThermalCallback;
    LONG ThermalMilliC;
    BOOLEAN ThermalValid;
    ULONG ThermalCapA76Mhz;

    BOOLEAN HavePrevSppi;
    MTK_CPUFREQ_SPPI PrevSppi[MTK_CPUFREQ_MAX_CPUS];
} CPUFREQ_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CPUFREQ_CONTEXT, CpuFreqContext)

static EVT_WDF_DEVICE_PREPARE_HARDWARE PrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE ReleaseHardware;
static EVT_WDF_DEVICE_D0_ENTRY EnterD0;
static EVT_WDF_DEVICE_D0_EXIT ExitD0;
static EVT_WDF_TIMER OnTimer;
static EVT_WDF_WORKITEM OnGovernorWork;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL OnIoctl;
static EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
DRIVER_INITIALIZE DriverEntry;

static ULONG DecodeArmPllMhz(ULONG Con1)
{
    if (Con1 == 0xFFFFFFFFU) {
        return 0;
    }
    ULONG Pcw = Con1 & 0x003FFFFFU;
    ULONG Shift = 14U + ((Con1 >> 24) & 7U);
    if (Shift >= 31U) {
        return 0;
    }
    ULONGLONG Scale = 1ULL << Shift;
    ULONGLONG Hz = ((ULONGLONG)Pcw * 26000000ULL + (Scale >> 1)) / Scale;
    return (ULONG)((Hz + 500000ULL) / 1000000ULL);
}

static BOOLEAN DecodeLut(PUCHAR Base, CPU_CLUSTER_RUNTIME *Cl)
{
    ULONG PrevMhz = 0;
    Cl->LutCount = 0;
    Cl->MaxMhz = 0;
    Cl->MinMhz = 0;

    for (ULONG Row = 0; Row < MTK_CPUFREQ_MAX_ROWS; ++Row) {
        ULONG Word = READ_REGISTER_ULONG((volatile ULONG *)(Base + MTK_CPUFREQ_LUT_TABLE_OFFSET + Row * MTK_CPUFREQ_LUT_STRIDE));
        ULONG Mhz = Word & MTK_CPUFREQ_LUT_MHZ_MASK;
        if (Word == 0xFFFFFFFFU || Mhz == 0) {
            return FALSE;
        }
        if (Row == 0) {
            Cl->MaxMhz = Mhz;
        } else if (Mhz == PrevMhz) {
            break;
        } else if (Mhz > PrevMhz) {
            return FALSE;
        }
        Cl->LutWords[Row] = Word;
        Cl->MinMhz = Mhz;
        PrevMhz = Mhz;
        Cl->LutCount = Row + 1;
    }
    return Cl->LutCount >= 2;
}

static ULONG FindRowForMhz(const CPU_CLUSTER_RUNTIME *Cl, ULONG TargetMhz)
{
    if (Cl->LutCount == 0) {
        return 0;
    }
    /* LUT is sorted descending: Row 0 = highest MHz, Row LutCount-1 = lowest MHz.
     * Pick the lowest-frequency row that is still >= TargetMhz (or Row 0 if above max). */
    ULONG Best = Cl->LutCount - 1;
    for (ULONG Row = 0; Row < Cl->LutCount; ++Row) {
        ULONG Mhz = Cl->LutWords[Row] & MTK_CPUFREQ_LUT_MHZ_MASK;
        if (Mhz >= TargetMhz) {
            Best = Row;
        } else {
            break;
        }
    }
    return Best;
}

static BOOLEAN WriteClusterRowChecked(CPU_CLUSTER_RUNTIME *Cl, ULONG TargetRow)
{
    if (!Cl->Active || !Cl->Base || TargetRow >= Cl->LutCount) {
        return FALSE;
    }
    ULONG Status = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_STATUS_OFFSET));
    ULONG Enable = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET));
    if (Status == 0xFFFFFFFFU || Enable == 0xFFFFFFFFU ||
        (Status & MTK_CPUFREQ_READY_MASK) != MTK_CPUFREQ_READY_MASK ||
        (Enable & 1U) != 1U) {
        Cl->VerifyFaults++;
        return FALSE;
    }
    ULONG LiveWord = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_TABLE_OFFSET + TargetRow * MTK_CPUFREQ_LUT_STRIDE));
    if (LiveWord != Cl->LutWords[TargetRow]) {
        Cl->VerifyFaults++;
        return FALSE;
    }

    ULONG CurRow = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_PERFORMANCE_REQUEST_OFFSET));
    if (CurRow == TargetRow) {
        Cl->CurrentRow = TargetRow;
        Cl->TargetRow = TargetRow;
        return TRUE;
    }

    /* Safe stepped ramp when jumping UP so MT6366 Vproc buck always settles cleanly
     * without voltage droop under GPU/Modem/CPU burst load (max 3 rows per 1.5 ms step). */
    while (TargetRow < CurRow && (CurRow - TargetRow) > 3U) {
        ULONG NextRow = CurRow - 3U;
        if (READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_TABLE_OFFSET + NextRow * MTK_CPUFREQ_LUT_STRIDE)) != Cl->LutWords[NextRow]) {
            Cl->VerifyFaults++;
            return FALSE;
        }
        WRITE_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_PERFORMANCE_REQUEST_OFFSET), NextRow);
        KeStallExecutionProcessor(1500);
        CurRow = NextRow;
    }

    WRITE_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_PERFORMANCE_REQUEST_OFFSET), TargetRow);
    ULONG Readback = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_PERFORMANCE_REQUEST_OFFSET));
    if (Readback != TargetRow) {
        Cl->VerifyFaults++;
        return FALSE;
    }

    if (TargetRow < CurRow) {
        Cl->Upshifts++;
    } else if (TargetRow > CurRow) {
        Cl->Downshifts++;
    }
    Cl->CurrentRow = TargetRow;
    Cl->TargetRow = TargetRow;
    return TRUE;
}

static VOID PollThermal(CPUFREQ_CONTEXT *Ctx)
{
    if (!Ctx->ThermalCallback) {
        DECLARE_CONST_UNICODE_STRING(cbName, MTK_GPU_THERMAL_CALLBACK);
        OBJECT_ATTRIBUTES attrs;
        InitializeObjectAttributes(&attrs, (PUNICODE_STRING)&cbName,
                                   OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        PCALLBACK_OBJECT cb = NULL;
        if (NT_SUCCESS(ExCreateCallback(&cb, &attrs, FALSE, FALSE)) && cb) {
            Ctx->ThermalCallback = cb;
        }
    }

    if (Ctx->ThermalCallback) {
        MTK_GPU_THERMAL_TIMED_SAMPLE sample;
        RtlZeroMemory(&sample, sizeof(sample));
        sample.Sensor.Size = sizeof(sample);
        sample.Sensor.Version = 2;
        sample.Sensor.Status = MtkGpuThermalNotSampling;
        ExNotifyCallback(Ctx->ThermalCallback, &sample, NULL);
        if (sample.Sensor.Status == MtkGpuThermalValid && sample.SampleQpc != 0ULL) {
            LONG MaxMilliC = sample.Sensor.MilliC1 >= sample.Sensor.MilliC2
                                 ? sample.Sensor.MilliC1 : sample.Sensor.MilliC2;
            Ctx->ThermalMilliC = MaxMilliC;
            Ctx->ThermalValid = TRUE;
            if (MaxMilliC >= 85000) {
                Ctx->ThermalCapA76Mhz = 1200U;
            } else if (MaxMilliC >= 80000 || (Ctx->ThermalCapA76Mhz <= 1200U && MaxMilliC >= 78000)) {
                Ctx->ThermalCapA76Mhz = 1600U;
            } else if (MaxMilliC < 75000) {
                Ctx->ThermalCapA76Mhz = 2200U;
            }
            return;
        }
        /* Re-open callback on next poll if LVTS Thermal restarted and unlinked old object. */
        if (sample.SampleQpc == 0ULL && sample.Sensor.Status == MtkGpuThermalNotSampling) {
            ObDereferenceObject(Ctx->ThermalCallback);
            Ctx->ThermalCallback = NULL;
        }
    }

    Ctx->ThermalValid = FALSE;
    /* Conservative cap if thermal sensor callback is unavailable. */
    Ctx->ThermalCapA76Mhz = 1800U;
}

static VOID SampleCpuBusy(CPUFREQ_CONTEXT *Ctx)
{
    MTK_CPUFREQ_SPPI Cur[MTK_CPUFREQ_MAX_CPUS];
    ULONG RetLen = 0;
    NTSTATUS Status = ZwQuerySystemInformation(
        SystemProcessorPerformanceInformation, Cur, sizeof(Cur), &RetLen);
    if (!NT_SUCCESS(Status) || RetLen < sizeof(MTK_CPUFREQ_SPPI)) {
        return;
    }

    ULONG CpuCount = RetLen / sizeof(MTK_CPUFREQ_SPPI);
    if (CpuCount > MTK_CPUFREQ_MAX_CPUS) {
        CpuCount = MTK_CPUFREQ_MAX_CPUS;
    }
    Ctx->ActiveCpuCount = CpuCount;

    if (!Ctx->HavePrevSppi) {
        RtlCopyMemory(Ctx->PrevSppi, Cur, CpuCount * sizeof(MTK_CPUFREQ_SPPI));
        Ctx->HavePrevSppi = TRUE;
        return;
    }

    ULONG PerCpuBusy[MTK_CPUFREQ_MAX_CPUS];
    RtlZeroMemory(PerCpuBusy, sizeof(PerCpuBusy));

    for (ULONG i = 0; i < CpuCount; ++i) {
        LONGLONG dIdle = Cur[i].IdleTime.QuadPart - Ctx->PrevSppi[i].IdleTime.QuadPart;
        LONGLONG dKern = Cur[i].KernelTime.QuadPart - Ctx->PrevSppi[i].KernelTime.QuadPart;
        LONGLONG dUser = Cur[i].UserTime.QuadPart - Ctx->PrevSppi[i].UserTime.QuadPart;
        LONGLONG dTotal = dKern + dUser;
        if (dTotal > 0 && dIdle >= 0 && dTotal >= dIdle) {
            ULONGLONG Busy = (ULONGLONG)(dTotal - dIdle) * 100ULL / (ULONGLONG)dTotal;
            PerCpuBusy[i] = Busy > 100ULL ? 100U : (ULONG)Busy;
        } else {
            PerCpuBusy[i] = 0;
        }
    }
    RtlCopyMemory(Ctx->PrevSppi, Cur, CpuCount * sizeof(MTK_CPUFREQ_SPPI));

    /* Cluster 0: A55 (CPUs 0..5) */
    ULONG A55Max = 0, A55Sum = 0, A55N = 0;
    for (ULONG i = MTK_CPUFREQ_A55_FIRST_CPU; i < MTK_CPUFREQ_A55_FIRST_CPU + MTK_CPUFREQ_A55_CPU_COUNT && i < CpuCount; ++i) {
        if (PerCpuBusy[i] > A55Max) A55Max = PerCpuBusy[i];
        A55Sum += PerCpuBusy[i];
        A55N++;
    }
    Ctx->Cluster[0].MaxCoreBusyPct = A55Max;
    Ctx->Cluster[0].AvgClusterBusyPct = A55N ? (A55Sum / A55N) : 0;

    /* Cluster 1: A76 (CPUs 6..7) */
    ULONG A76Max = 0, A76Sum = 0, A76N = 0;
    for (ULONG i = MTK_CPUFREQ_A76_FIRST_CPU; i < MTK_CPUFREQ_A76_FIRST_CPU + MTK_CPUFREQ_A76_CPU_COUNT && i < CpuCount; ++i) {
        if (PerCpuBusy[i] > A76Max) A76Max = PerCpuBusy[i];
        A76Sum += PerCpuBusy[i];
        A76N++;
    }
    Ctx->Cluster[1].MaxCoreBusyPct = A76Max;
    Ctx->Cluster[1].AvgClusterBusyPct = A76N ? (A76Sum / A76N) : 0;
}

static VOID UpdateClusterAuto(CPU_CLUSTER_RUNTIME *Cl, ULONG DesiredMhz, ULONG HoldTicks)
{
    if (!Cl->Active) {
        return;
    }
    ULONG DesiredRow = FindRowForMhz(Cl, DesiredMhz);
    if (DesiredRow < Cl->CurrentRow) {
        /* Higher frequency: upshift immediately! */
        Cl->LowDemandTicks = 0;
        WriteClusterRowChecked(Cl, DesiredRow);
    } else if (DesiredRow > Cl->CurrentRow) {
        /* Lower frequency: require HoldTicks consecutive ticks before dropping. */
        Cl->LowDemandTicks++;
        if (Cl->LowDemandTicks >= HoldTicks) {
            Cl->LowDemandTicks = 0;
            WriteClusterRowChecked(Cl, DesiredRow);
        }
    } else {
        Cl->LowDemandTicks = 0;
    }
}

static NTSTATUS NTAPI OnPowerSettingCallback(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context
)
{
    CPUFREQ_CONTEXT *Ctx = (CPUFREQ_CONTEXT *)Context;
    if (!Ctx || !SettingGuid || !Value || ValueLength < sizeof(ULONG)) {
        return STATUS_SUCCESS;
    }
    ULONG Val = *(const ULONG *)Value;
    if (RtlEqualMemory(SettingGuid, &gCpuFreqConsoleDisplayGuid, sizeof(GUID))) {
        /* GUID_CONSOLE_DISPLAY_STATE: 0 = Display OFF, 1 = ON, 2 = DIM */
        LONG NewOff = (Val == 0U) ? 1 : 0;
        if (InterlockedExchange(&Ctx->DisplayOff, NewOff) != NewOff && Ctx->Running) {
            WdfWorkItemEnqueue(Ctx->WorkItem);
        }
    }
    return STATUS_SUCCESS;
}

static VOID OnGovernorWork(WDFWORKITEM WorkItem)
{
    WDFDEVICE Device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);

    ExAcquireFastMutex(&Ctx->HwMutex);
    if (!Ctx->Running) {
        ExReleaseFastMutex(&Ctx->HwMutex);
        return;
    }

    Ctx->PollCount++;
    LONG IsDispOff = InterlockedCompareExchange(&Ctx->DisplayOff, 0, 0);

    if (IsDispOff != 0) {
        /* Display OFF / Modern Standby screen-off: stop periodic 50 ms polling (0 Hz)
         * and drop immediately to safe mid-low floors (800 MHz A55 / 950 MHz A76).
         * Re-check DisplayOff before returning so a concurrent Display ON transition
         * can never leave the governor stalled with its timer stopped. */
        (VOID)WdfTimerStop(Ctx->Timer, FALSE);
        if (Ctx->Mode == MtkCpuFreqModeAuto) {
            UpdateClusterAuto(&Ctx->Cluster[1], 950U, 0U);
            UpdateClusterAuto(&Ctx->Cluster[0], 800U, 0U);
        }
        Ctx->HavePrevSppi = FALSE;
        if (Ctx->Running &&
            InterlockedCompareExchange(&Ctx->DisplayOff, 0, 0) == 0) {
            WdfTimerStart(Ctx->Timer, WDF_REL_TIMEOUT_IN_MS(MTK_CPUFREQ_POLL_INTERVAL_MS));
        }
        ExReleaseFastMutex(&Ctx->HwMutex);
        return;
    }

    /* Sample thermal every 4 ticks (~200 ms active) or on first tick. */
    if (Ctx->PollCount == 1U || (Ctx->PollCount % 4U) == 0U) {
        PollThermal(Ctx);
    }
    SampleCpuBusy(Ctx);

    if (Ctx->Mode == MtkCpuFreqModeAuto) {
        /* Display ON: restore proven smooth floors (1000 MHz A55 / 1200 MHz A76)
         * so Mali-G57 GPU & DWM never starve or stutter, with instant turbo to 2000/2200 MHz. */
        ULONG A76Busy = Ctx->Cluster[1].MaxCoreBusyPct;
        ULONG A76Target = 1200U;
        if (A76Busy >= 45U) {
            A76Target = 2200U;
        } else if (A76Busy >= 25U) {
            A76Target = 1900U;
        } else if (A76Busy >= 10U) {
            A76Target = 1600U;
        }
        if (A76Target > Ctx->ThermalCapA76Mhz) {
            A76Target = Ctx->ThermalCapA76Mhz;
        }
        UpdateClusterAuto(&Ctx->Cluster[1], A76Target, 6U);

        ULONG A55Busy = Ctx->Cluster[0].MaxCoreBusyPct;
        ULONG A55Target = 1000U;
        if (A55Busy >= 45U) {
            A55Target = 2000U;
        } else if (A55Busy >= 25U) {
            A55Target = 1700U;
        } else if (A55Busy >= 12U) {
            A55Target = 1400U;
        }
        UpdateClusterAuto(&Ctx->Cluster[0], A55Target, 8U);
    } else {
        /* Manual bounded mode (still thermally capped on A76!). */
        if (Ctx->ManualA76Mhz > 0 && Ctx->Cluster[1].Active) {
            ULONG Target = Ctx->ManualA76Mhz;
            if (Target > Ctx->ThermalCapA76Mhz) {
                Target = Ctx->ThermalCapA76Mhz;
            }
            WriteClusterRowChecked(&Ctx->Cluster[1], FindRowForMhz(&Ctx->Cluster[1], Target));
        }
        if (Ctx->ManualA55Mhz > 0 && Ctx->Cluster[0].Active) {
            WriteClusterRowChecked(&Ctx->Cluster[0], FindRowForMhz(&Ctx->Cluster[0], Ctx->ManualA55Mhz));
        }
    }

    if (Ctx->Running &&
        InterlockedCompareExchange(&Ctx->DisplayOff, 0, 0) == 0) {
        WdfTimerStart(Ctx->Timer, WDF_REL_TIMEOUT_IN_MS(MTK_CPUFREQ_POLL_INTERVAL_MS));
    }

    ExReleaseFastMutex(&Ctx->HwMutex);
}

static VOID OnTimer(WDFTIMER Timer)
{
    WDFDEVICE Device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);
    if (Ctx->Running) {
        WdfWorkItemEnqueue(Ctx->WorkItem);
    }
}

static BOOLEAN InitCluster(CPU_CLUSTER_RUNTIME *Cl, BOOLEAN AllowEnable)
{
    ULONG Status = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_STATUS_OFFSET));
    ULONG Enable = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET));

    if (Status == 0xFFFFFFFFU || Enable == 0xFFFFFFFFU) {
        return FALSE;
    }
    if (!DecodeLut(Cl->Base, Cl)) {
        return FALSE;
    }
    Cl->OriginalEnable = Enable;

    if ((Enable & 1U) == 0U && AllowEnable) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET), Enable | 1U);
        BOOLEAN Ready = FALSE;
        for (ULONG Poll = 0; Poll < MTK_CPUFREQ_ENABLE_POLLS; ++Poll) {
            ULONG S = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_STATUS_OFFSET));
            ULONG E = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET));
            if (S != 0xFFFFFFFFU && E != 0xFFFFFFFFU &&
                (S & MTK_CPUFREQ_READY_MASK) == MTK_CPUFREQ_READY_MASK &&
                (E & 1U) == 1U) {
                Ready = TRUE;
                break;
            }
            KeStallExecutionProcessor(1000);
        }
        if (!Ready) {
            WRITE_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET), Cl->OriginalEnable);
            return FALSE;
        }
    } else if ((Enable & 1U) != 1U || (Status & MTK_CPUFREQ_READY_MASK) != MTK_CPUFREQ_READY_MASK) {
        return FALSE;
    }

    ULONG Request = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_PERFORMANCE_REQUEST_OFFSET));
    if (Request >= Cl->LutCount) {
        ULONG TailWord = (Request < MTK_CPUFREQ_MAX_ROWS)
            ? READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_TABLE_OFFSET + Request * MTK_CPUFREQ_LUT_STRIDE))
            : 0xFFFFFFFFU;
        if (TailWord == Cl->LutWords[Cl->LutCount - 1]) {
            Request = Cl->LutCount - 1;
        } else {
            if ((Cl->OriginalEnable & 1U) == 0U) {
                WRITE_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET), Cl->OriginalEnable);
            }
            return FALSE;
        }
    }

    Cl->OriginalRow = Request;
    Cl->CurrentRow = Request;
    Cl->TargetRow = Request;
    Cl->Active = TRUE;
    return TRUE;
}

static VOID RestoreCluster(CPU_CLUSTER_RUNTIME *Cl)
{
    if (!Cl->Active || !Cl->Base) {
        return;
    }
    if (Cl->OriginalRow < Cl->LutCount) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_PERFORMANCE_REQUEST_OFFSET), Cl->OriginalRow);
        KeStallExecutionProcessor(2000);
        Cl->CurrentRow = Cl->OriginalRow;
        Cl->TargetRow = Cl->OriginalRow;
    }
    if ((Cl->OriginalEnable & 1U) == 0U) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET), Cl->OriginalEnable);
    }
    Cl->Active = FALSE;
}

static NTSTATUS PrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Raw);
    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);

    if (WdfCmResourceListGetCount(Translated) != 5) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    static const struct {
        ULONGLONG Start;
        ULONG Length;
    } Expected[5] = {
        { MTK_CPUFREQ_DOMAIN0_PHYS,    MTK_CPUFREQ_DOMAIN_LEN },
        { MTK_CPUFREQ_DOMAIN1_PHYS,    MTK_CPUFREQ_DOMAIN_LEN },
        { MTK_CPUFREQ_ARMPLL_LL_PHYS,  MTK_CPUFREQ_ARMPLL_LEN },
        { MTK_CPUFREQ_ARMPLL_BL_PHYS,  MTK_CPUFREQ_ARMPLL_LEN },
        { MTK_CPUFREQ_MCUCFG_DIV_PHYS, MTK_CPUFREQ_MCUCFG_DIV_LEN }
    };

    const CM_PARTIAL_RESOURCE_DESCRIPTOR *Desc[5];
    for (ULONG i = 0; i < 5; ++i) {
        Desc[i] = WdfCmResourceListGetDescriptor(Translated, i);
        if (!Desc[i] || Desc[i]->Type != CmResourceTypeMemory ||
            (ULONGLONG)Desc[i]->u.Memory.Start.QuadPart != Expected[i].Start ||
            Desc[i]->u.Memory.Length != Expected[i].Length) {
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }

    Ctx->Cluster[0].Base = MmMapIoSpaceEx(Desc[0]->u.Memory.Start, Expected[0].Length, PAGE_READWRITE | PAGE_NOCACHE);
    Ctx->Cluster[1].Base = MmMapIoSpaceEx(Desc[1]->u.Memory.Start, Expected[1].Length, PAGE_READWRITE | PAGE_NOCACHE);
    Ctx->Cluster[0].PllReg = MmMapIoSpaceEx(Desc[2]->u.Memory.Start, Expected[2].Length, PAGE_READONLY | PAGE_NOCACHE);
    Ctx->Cluster[1].PllReg = MmMapIoSpaceEx(Desc[3]->u.Memory.Start, Expected[3].Length, PAGE_READONLY | PAGE_NOCACHE);
    Ctx->McucfgDivBase = MmMapIoSpaceEx(Desc[4]->u.Memory.Start, Expected[4].Length, PAGE_READONLY | PAGE_NOCACHE);

    if (!Ctx->Cluster[0].Base || !Ctx->Cluster[1].Base ||
        !Ctx->Cluster[0].PllReg || !Ctx->Cluster[1].PllReg || !Ctx->McucfgDivBase) {
        ReleaseHardware(Device, Translated);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Ctx->Cluster[0].DivReg = Ctx->McucfgDivBase + 0;
    Ctx->Cluster[1].DivReg = Ctx->McucfgDivBase + 4;

    BOOLEAN Cl0Ok = InitCluster(&Ctx->Cluster[0], TRUE);
    BOOLEAN Cl1Ok = InitCluster(&Ctx->Cluster[1], TRUE);
    if (!Cl0Ok && !Cl1Ok) {
        ULONG St0 = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->Cluster[0].Base + MTK_CPUFREQ_LUT_STATUS_OFFSET));
        ULONG St1 = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->Cluster[1].Base + MTK_CPUFREQ_LUT_STATUS_OFFSET));
        if (St0 == 0xFFFFFFFFU && St1 == 0xFFFFFFFFU) {
            ReleaseHardware(Device, Translated);
            return STATUS_DEVICE_NOT_READY;
        }
        /* Keep strictly read-only telemetry active (Cluster[*].Active == FALSE:
         * zero hardware writes) so mtkcpustat exposes live En/St/Row/PLL/LUT. */
    }

    Ctx->Mode = MtkCpuFreqModeAuto;
    Ctx->ThermalCapA76Mhz = 1800U;
    return STATUS_SUCCESS;
}

static NTSTATUS ReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Translated);
    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);

    ExAcquireFastMutex(&Ctx->HwMutex);
    Ctx->Running = FALSE;
    RestoreCluster(&Ctx->Cluster[1]);
    RestoreCluster(&Ctx->Cluster[0]);
    if (Ctx->ThermalCallback) {
        ObDereferenceObject(Ctx->ThermalCallback);
        Ctx->ThermalCallback = NULL;
    }
    ExReleaseFastMutex(&Ctx->HwMutex);

    if (Ctx->Cluster[0].Base)   { MmUnmapIoSpace(Ctx->Cluster[0].Base, MTK_CPUFREQ_DOMAIN_LEN); Ctx->Cluster[0].Base = NULL; }
    if (Ctx->Cluster[1].Base)   { MmUnmapIoSpace(Ctx->Cluster[1].Base, MTK_CPUFREQ_DOMAIN_LEN); Ctx->Cluster[1].Base = NULL; }
    if (Ctx->Cluster[0].PllReg) { MmUnmapIoSpace(Ctx->Cluster[0].PllReg, MTK_CPUFREQ_ARMPLL_LEN); Ctx->Cluster[0].PllReg = NULL; }
    if (Ctx->Cluster[1].PllReg) { MmUnmapIoSpace(Ctx->Cluster[1].PllReg, MTK_CPUFREQ_ARMPLL_LEN); Ctx->Cluster[1].PllReg = NULL; }
    if (Ctx->McucfgDivBase)     { MmUnmapIoSpace(Ctx->McucfgDivBase, MTK_CPUFREQ_MCUCFG_DIV_LEN); Ctx->McucfgDivBase = NULL; }
    Ctx->Cluster[0].DivReg = NULL;
    Ctx->Cluster[1].DivReg = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS EnterD0(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    UNREFERENCED_PARAMETER(PreviousState);
    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);
    ExAcquireFastMutex(&Ctx->HwMutex);
    Ctx->HavePrevSppi = FALSE;
    InterlockedExchange(&Ctx->DisplayOff, 0);
    Ctx->Running = TRUE;
    ExReleaseFastMutex(&Ctx->HwMutex);

    if (!Ctx->ConsoleCallbackHandle) {
        (VOID)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
                                             &gCpuFreqConsoleDisplayGuid,
                                             OnPowerSettingCallback,
                                             Ctx,
                                             &Ctx->ConsoleCallbackHandle);
    }

    WdfTimerStart(Ctx->Timer, WDF_REL_TIMEOUT_IN_MS(MTK_CPUFREQ_POLL_INTERVAL_MS));
    return STATUS_SUCCESS;
}

static NTSTATUS ExitD0(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    UNREFERENCED_PARAMETER(TargetState);
    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);
    if (Ctx->ConsoleCallbackHandle) {
        (VOID)PoUnregisterPowerSettingCallback(Ctx->ConsoleCallbackHandle);
        Ctx->ConsoleCallbackHandle = NULL;
    }
    ExAcquireFastMutex(&Ctx->HwMutex);
    Ctx->Running = FALSE;
    ExReleaseFastMutex(&Ctx->HwMutex);
    WdfTimerStop(Ctx->Timer, TRUE);
    WdfWorkItemFlush(Ctx->WorkItem);

    ExAcquireFastMutex(&Ctx->HwMutex);
    if (TargetState == WdfPowerDeviceD3Final) {
        if (Ctx->Cluster[1].Active && Ctx->Cluster[1].OriginalRow < Ctx->Cluster[1].LutCount) {
            WriteClusterRowChecked(&Ctx->Cluster[1], Ctx->Cluster[1].OriginalRow);
        }
        if (Ctx->Cluster[0].Active && Ctx->Cluster[0].OriginalRow < Ctx->Cluster[0].LutCount) {
            WriteClusterRowChecked(&Ctx->Cluster[0], Ctx->Cluster[0].OriginalRow);
        }
    } else if (Ctx->Mode == MtkCpuFreqModeAuto) {
        /* Transient Modern Standby D3: stay on low floor instead of ramping UP to boot clock. */
        UpdateClusterAuto(&Ctx->Cluster[1], 950U, 0U);
        UpdateClusterAuto(&Ctx->Cluster[0], 800U, 0U);
    }
    ExReleaseFastMutex(&Ctx->HwMutex);
    return STATUS_SUCCESS;
}

static VOID FillClusterStatus(const CPU_CLUSTER_RUNTIME *Cl, MTK_CPUFREQ_CLUSTER_STATE *Out)
{
    RtlZeroMemory(Out, sizeof(*Out));
    Out->LutCount = Cl->LutCount;
    Out->OriginalRow = Cl->OriginalRow;
    Out->OriginalEnable = Cl->OriginalEnable;
    Out->MinMhz = Cl->MinMhz;
    Out->MaxMhz = Cl->MaxMhz;
    Out->TargetRow = Cl->TargetRow;
    Out->MaxCoreBusyPct = Cl->MaxCoreBusyPct;
    Out->AvgClusterBusyPct = Cl->AvgClusterBusyPct;
    Out->Upshifts = Cl->Upshifts;
    Out->Downshifts = Cl->Downshifts;
    Out->VerifyFaults = Cl->VerifyFaults;
    RtlCopyMemory(Out->LutWords, Cl->LutWords, sizeof(Out->LutWords));

    if (Cl->Base) {
        Out->Enable = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_ENABLE_OFFSET));
        Out->Status = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_STATUS_OFFSET));
        Out->CurrentRow = READ_REGISTER_ULONG((volatile ULONG *)(Cl->Base + MTK_CPUFREQ_LUT_PERFORMANCE_REQUEST_OFFSET));
        if (Out->CurrentRow < Cl->LutCount) {
            Out->RequestedMhz = Cl->LutWords[Out->CurrentRow] & MTK_CPUFREQ_LUT_MHZ_MASK;
        }
    }
    if (Cl->PllReg) {
        ULONG Con1 = READ_REGISTER_ULONG((volatile ULONG *)Cl->PllReg);
        Out->MeasuredPllMhz = DecodeArmPllMhz(Con1);
    }
    if (Cl->DivReg) {
        Out->Divider = READ_REGISTER_ULONG((volatile ULONG *)Cl->DivReg);
    }
}

static VOID OnIoctl(
    WDFQUEUE Queue, WDFREQUEST Request,
    size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode
)
{
    WDFDEVICE Device = WdfIoQueueGetDevice(Queue);
    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;
    size_t Info = 0;

    if (IoControlCode == IOCTL_MTK_CPUFREQ_STATUS) {
        MTK_CPUFREQ_STATUS *Out = NULL;
        if (OutputBufferLength < sizeof(*Out)) {
            Status = STATUS_BUFFER_TOO_SMALL;
        } else {
            Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*Out), (PVOID *)&Out, NULL);
            if (NT_SUCCESS(Status)) {
                ExAcquireFastMutex(&Ctx->HwMutex);
                RtlZeroMemory(Out, sizeof(*Out));
                Out->Size = sizeof(*Out);
                Out->Version = MTK_CPUFREQ_IOCTL_VERSION;
                Out->ActiveCpuCount = Ctx->ActiveCpuCount;
                Out->Mode = Ctx->Mode;
                Out->PollCount = Ctx->PollCount;
                Out->ThermalMilliC = Ctx->ThermalMilliC;
                Out->ThermalValid = Ctx->ThermalValid ? 1U : 0U;
                Out->ThermalCapA76Mhz = Ctx->ThermalCapA76Mhz;
                FillClusterStatus(&Ctx->Cluster[0], &Out->Cluster[0]);
                FillClusterStatus(&Ctx->Cluster[1], &Out->Cluster[1]);
                ExReleaseFastMutex(&Ctx->HwMutex);
                Info = sizeof(*Out);
            }
        }
    } else if (IoControlCode == IOCTL_MTK_CPUFREQ_SET_MODE) {
        MTK_CPUFREQ_SET_MODE *In = NULL;
        if (InputBufferLength < sizeof(*In)) {
            Status = STATUS_BUFFER_TOO_SMALL;
        } else {
            Status = WdfRequestRetrieveInputBuffer(Request, sizeof(*In), (PVOID *)&In, NULL);
            if (NT_SUCCESS(Status)) {
                if (In->Size != sizeof(*In) || In->Version != MTK_CPUFREQ_IOCTL_VERSION ||
                    (In->Mode != MtkCpuFreqModeAuto && In->Mode != MtkCpuFreqModeManual)) {
                    Status = STATUS_INVALID_PARAMETER;
                } else {
                    ExAcquireFastMutex(&Ctx->HwMutex);
                    Ctx->Mode = In->Mode;
                    if (In->Mode == MtkCpuFreqModeManual) {
                        Ctx->ManualA55Mhz = In->A55Mhz;
                        Ctx->ManualA76Mhz = In->A76Mhz;
                        if (In->A76Mhz > 0 && Ctx->Cluster[1].Active) {
                            ULONG T = In->A76Mhz > Ctx->ThermalCapA76Mhz ? Ctx->ThermalCapA76Mhz : In->A76Mhz;
                            WriteClusterRowChecked(&Ctx->Cluster[1], FindRowForMhz(&Ctx->Cluster[1], T));
                        }
                        if (In->A55Mhz > 0 && Ctx->Cluster[0].Active) {
                            WriteClusterRowChecked(&Ctx->Cluster[0], FindRowForMhz(&Ctx->Cluster[0], In->A55Mhz));
                        }
                    } else {
                        Ctx->ManualA55Mhz = 0;
                        Ctx->ManualA76Mhz = 0;
                    }
                    ExReleaseFastMutex(&Ctx->HwMutex);
                    Status = STATUS_SUCCESS;
                }
            }
        }
    }

    WdfRequestCompleteWithInformation(Request, Status, Info);
}

static NTSTATUS AddDevice(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);

    DECLARE_CONST_UNICODE_STRING(devName, MTK_CPUFREQ_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(dosName, MTK_CPUFREQ_DOS_NAME);
    NTSTATUS Status = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Pnp);
    Pnp.EvtDevicePrepareHardware = PrepareHardware;
    Pnp.EvtDeviceReleaseHardware = ReleaseHardware;
    Pnp.EvtDeviceD0Entry = EnterD0;
    Pnp.EvtDeviceD0Exit = ExitD0;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &Pnp);

    WDF_OBJECT_ATTRIBUTES Attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attrs, CPUFREQ_CONTEXT);
    WDFDEVICE Device;
    Status = WdfDeviceCreate(&DeviceInit, &Attrs, &Device);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    Status = WdfDeviceCreateSymbolicLink(Device, &dosName);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    CPUFREQ_CONTEXT *Ctx = CpuFreqContext(Device);
    RtlZeroMemory(Ctx, sizeof(*Ctx));
    Ctx->Device = Device;
    KeInitializeSpinLock(&Ctx->StateLock);
    ExInitializeFastMutex(&Ctx->HwMutex);

    WDF_WORKITEM_CONFIG WorkCfg;
    WDF_WORKITEM_CONFIG_INIT(&WorkCfg, OnGovernorWork);
    WorkCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES WorkAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&WorkAttrs);
    WorkAttrs.ParentObject = Device;
    Status = WdfWorkItemCreate(&WorkCfg, &WorkAttrs, &Ctx->WorkItem);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    WDF_TIMER_CONFIG TimerCfg;
    WDF_TIMER_CONFIG_INIT(&TimerCfg, OnTimer);
    TimerCfg.TolerableDelay = 10;
    TimerCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES TimerAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&TimerAttrs);
    TimerAttrs.ParentObject = Device;
    Status = WdfTimerCreate(&TimerCfg, &TimerAttrs, &Ctx->Timer);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    WDF_IO_QUEUE_CONFIG QueueCfg;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueCfg, WdfIoQueueDispatchSequential);
    QueueCfg.EvtIoDeviceControl = OnIoctl;
    return WdfIoQueueCreate(Device, &QueueCfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG Config;
    WDF_DRIVER_CONFIG_INIT(&Config, AddDevice);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
