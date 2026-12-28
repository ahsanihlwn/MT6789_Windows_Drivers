/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntifs.h>
#include <acpiioct.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".mtkwdf"
#include <wdf.h>

#include "MtkLvtsThermal.h"
#include "MtkLvtsThermalIoctl.h"

C_ASSERT(sizeof(MTK_GPU_THERMAL_SAMPLE) == 52);
C_ASSERT(sizeof(MTK_GPU_THERMAL_TIMED_SAMPLE) == 64);

enum { ThermalPollMs = 100 };

typedef struct {
    PUCHAR Controller;
    WDFTIMER Timer;
    WDFWORKITEM PowerWork;
    PVOID ConsoleCallback;
    volatile LONG DisplayOff;
    HANDLE CallbackHandle;
    PVOID Registration;
    KSPIN_LOCK CacheLock;
    BOOLEAN Sampling;
    ULONGLONG MaxAgeQpc;
    MTK_GPU_THERMAL_TIMED_SAMPLE Cached;
} THERMAL_CONTEXT;

/* GUID_CONSOLE_DISPLAY_STATE (0=OFF, 1=ON, 2=DIM). */
static const GUID gLvtsConsoleDisplayGuid = {
    0x6FE69556U, 0x704AU, 0x47A0U, { 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U }
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(THERMAL_CONTEXT, ThermalContext)

static EVT_WDF_DEVICE_PREPARE_HARDWARE PrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE ReleaseHardware;
static EVT_WDF_DEVICE_D0_ENTRY EnterD0;
static EVT_WDF_DEVICE_D0_EXIT ExitD0;
static EVT_WDF_TIMER PollTemperature;
static EVT_WDF_WORKITEM OnThermalPowerWork;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL SampleTemperature;
static EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
DRIVER_INITIALIZE DriverEntry;

static MTK_GPU_THERMAL_TIMED_SAMPLE ReadCachedTemperature(THERMAL_CONTEXT *context)
{
    KIRQL irql;
    KeAcquireSpinLock(&context->CacheLock, &irql);
    MTK_GPU_THERMAL_TIMED_SAMPLE sample = context->Cached;
    KeReleaseSpinLock(&context->CacheLock, irql);
    const ULONGLONG now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    if (sample.Sensor.Status == MtkGpuThermalValid &&
        (!sample.SampleQpc || sample.SampleQpc > now || now - sample.SampleQpc >= context->MaxAgeQpc)) {
        sample.Sensor.Status = MtkGpuThermalNotSampling;
        sample.Sensor.MilliC1 = 0;
        sample.Sensor.MilliC2 = 0;
        sample.SampleQpc = 0;
    }
    return sample;
}

static VOID CachedTemperature(PVOID registrationContext, PVOID argument1, PVOID argument2)
{
    MTK_GPU_THERMAL_TIMED_SAMPLE *reply = argument1;
    if (reply && !argument2 && reply->Sensor.Size == sizeof(*reply) && reply->Sensor.Version == 2)
        *reply = ReadCachedTemperature(registrationContext);
}

static NTSTATUS PrepareHardware(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    if (WdfCmResourceListGetCount(translated) != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    const CM_PARTIAL_RESOURCE_DESCRIPTOR *resource = WdfCmResourceListGetDescriptor(translated, 0);
    if (!resource || resource->Type != CmResourceTypeMemory ||
        resource->u.Memory.Start.QuadPart != MTK_LVTS_BASE ||
        resource->u.Memory.Length != MTK_LVTS_LENGTH)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    THERMAL_CONTEXT *context = ThermalContext(device);
    context->Controller = MmMapIoSpaceEx(resource->u.Memory.Start,
        resource->u.Memory.Length, PAGE_READONLY | PAGE_NOCACHE);
    if (!context->Controller)
        return STATUS_INSUFFICIENT_RESOURCES;

    DECLARE_CONST_UNICODE_STRING(name, MTK_GPU_THERMAL_CALLBACK);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, (PUNICODE_STRING)&name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
    PCALLBACK_OBJECT callback = NULL;
    NTSTATUS status = ExCreateCallback(&callback, &attributes, TRUE, FALSE);
    if (NT_SUCCESS(status)) {
        HANDLE handle = NULL;
        status = ObOpenObjectByPointer(callback, OBJ_KERNEL_HANDLE, NULL,
                                       0, NULL, KernelMode, &handle);
        /* ExCreateCallback closes its own handle. Keep the name published through
         * our kernel handle, and let the object manager unlink it on last close. */
        ObMakeTemporaryObject(callback);
        if (NT_SUCCESS(status)) {
            context->Registration = ExRegisterCallback(callback, CachedTemperature, context);
            ObDereferenceObject(callback);
            if (context->Registration) {
                context->CallbackHandle = handle;
                return STATUS_SUCCESS;
            }
            ZwClose(handle);
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            ObDereferenceObject(callback);
        }
    }
    MmUnmapIoSpace(context->Controller, MTK_LVTS_LENGTH);
    context->Controller = NULL;
    return status;
}

static NTSTATUS ReleaseHardware(WDFDEVICE device, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    THERMAL_CONTEXT *context = ThermalContext(device);
    if (context->Registration) {
        ExUnregisterCallback(context->Registration);
        context->Registration = NULL;
    }
    if (context->CallbackHandle) {
        ZwClose(context->CallbackHandle);
        context->CallbackHandle = NULL;
    }
    if (context->Controller) {
        MmUnmapIoSpace(context->Controller, MTK_LVTS_LENGTH);
        context->Controller = NULL;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN IsThermalSuspended(THERMAL_CONTEXT *context)
{
    return (InterlockedCompareExchange(&context->DisplayOff, 0, 0) != 0) ? TRUE : FALSE;
}

static NTSTATUS NTAPI OnThermalPowerSetting(
    _In_ LPCGUID settingGuid,
    _In_reads_bytes_(valueLength) PVOID value,
    _In_ ULONG valueLength,
    _Inout_opt_ PVOID ctx
)
{
    THERMAL_CONTEXT *context = (THERMAL_CONTEXT *)ctx;
    if (!context || !settingGuid || !value || valueLength < sizeof(ULONG))
        return STATUS_SUCCESS;
    const ULONG v = *(const ULONG *)value;
    if (RtlEqualMemory(settingGuid, &gLvtsConsoleDisplayGuid, sizeof(GUID))) {
        const LONG next = (v == 0U) ? 1 : 0;
        if (InterlockedExchange(&context->DisplayOff, next) != next && context->PowerWork)
            WdfWorkItemEnqueue(context->PowerWork);
    }
    return STATUS_SUCCESS;
}

static VOID OnThermalPowerWork(WDFWORKITEM workItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(workItem);
    THERMAL_CONTEXT *context = ThermalContext(device);
    if (IsThermalSuspended(context)) {
        WdfTimerStop(context->Timer, TRUE);
    } else {
        KIRQL irql;
        KeAcquireSpinLock(&context->CacheLock, &irql);
        if (context->Sampling)
            WdfTimerStart(context->Timer, WDF_REL_TIMEOUT_IN_MS(1));
        KeReleaseSpinLock(&context->CacheLock, irql);
    }
}

static NTSTATUS EnterD0(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    THERMAL_CONTEXT *context = ThermalContext(device);
    InterlockedExchange(&context->DisplayOff, 0);
    if (!context->ConsoleCallback) {
        (VOID)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(device),
            &gLvtsConsoleDisplayGuid, OnThermalPowerSetting, context, &context->ConsoleCallback);
    }
    KIRQL irql;
    KeAcquireSpinLock(&context->CacheLock, &irql);
    context->Sampling = TRUE;
    if (!IsThermalSuspended(context))
        WdfTimerStart(context->Timer, WDF_REL_TIMEOUT_IN_MS(1));
    KeReleaseSpinLock(&context->CacheLock, irql);
    return STATUS_SUCCESS;
}

static NTSTATUS ExitD0(WDFDEVICE device, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    THERMAL_CONTEXT *context = ThermalContext(device);
    if (context->ConsoleCallback) {
        (VOID)PoUnregisterPowerSettingCallback(context->ConsoleCallback);
        context->ConsoleCallback = NULL;
    }
    KIRQL irql;
    KeAcquireSpinLock(&context->CacheLock, &irql);
    context->Sampling = FALSE;
    context->Cached = (MTK_GPU_THERMAL_TIMED_SAMPLE){
        .Sensor = {.Size = sizeof(context->Cached), .Version = 2, .Status = MtkGpuThermalNotSampling}
    };
    KeReleaseSpinLock(&context->CacheLock, irql);
    if (context->PowerWork)
        WdfWorkItemFlush(context->PowerWork);
    WdfTimerStop(context->Timer, TRUE);
    return STATUS_SUCCESS;
}

static BOOLEAN FirmwareState(WDFDEVICE device, MTK_GPU_THERMAL_SAMPLE *sample)
{
    ACPI_EVAL_INPUT_BUFFER input = {.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE,
                                    .MethodName = {'T','G','S','T'}};
    ULONG state[3];
    union {
        ACPI_EVAL_OUTPUT_BUFFER Header;
        UCHAR Bytes[FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) +
                    FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) + sizeof(state)];
    } output = {0};
    WDF_MEMORY_DESCRIPTOR in, out;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR written = 0;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, &input, sizeof(input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out, &output, sizeof(output));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(750));

    const NTSTATUS status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(device), NULL,
        IOCTL_ACPI_EVAL_METHOD, &in, &out, &options, &written);
    if (!NT_SUCCESS(status) || written != sizeof(output) || output.Header.Length != written ||
        output.Header.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || output.Header.Count != 1 ||
        output.Header.Argument[0].Type != ACPI_METHOD_ARGUMENT_BUFFER ||
        output.Header.Argument[0].DataLength != sizeof(state))
        return FALSE;
    RtlCopyMemory(state, output.Header.Argument[0].Data, sizeof(state));
    if (state[0] != 1 || state[2] == 0 || state[2] >= 0xff)
        return FALSE;
    sample->Gate = state[1];
    sample->Golden = state[2];
    return TRUE;
}

static ULONG ReadRegister(const THERMAL_CONTEXT *context, ULONG offset)
{
    return READ_REGISTER_ULONG((PULONG)(context->Controller + offset));
}

static VOID ReadTemperature(WDFDEVICE device, MTK_GPU_THERMAL_TIMED_SAMPLE *timed)
{
    const THERMAL_CONTEXT *context = ThermalContext(device);
    MTK_GPU_THERMAL_SAMPLE *sample = &timed->Sensor;
    RtlZeroMemory(timed, sizeof(*timed));
    sample->Size = sizeof(*timed);
    sample->Version = 2;
    sample->Status = MtkGpuThermalNoFirmware;
    if (FirmwareState(device, sample)) {
        sample->Status = MtkGpuThermalGateClosed;
        if (!(sample->Gate & MTK_LVTS_GATE)) {
            sample->Clock = ReadRegister(context, MTK_LVTS_CLOCK);
            sample->Monitor = ReadRegister(context, MTK_LVTS_MONITOR);
            sample->Status = MtkGpuThermalNotSampling;
            if (sample->Clock != MAXULONG && sample->Monitor != MAXULONG &&
                (sample->Clock & 1U) && (sample->Monitor & 3U) == 3U) {
                sample->Calibration1 = ReadRegister(context, MTK_LVTS_EDATA1);
                sample->Calibration2 = ReadRegister(context, MTK_LVTS_EDATA2);
                const LONGLONG qpc = KeQueryPerformanceCounter(NULL).QuadPart;
                sample->Raw1 = ReadRegister(context, MTK_LVTS_SAMPLE1);
                sample->Raw2 = ReadRegister(context, MTK_LVTS_SAMPLE2);
                sample->MilliC1 = MtkLvtsThermalMilliC(sample->Golden, sample->Raw1);
                sample->MilliC2 = MtkLvtsThermalMilliC(sample->Golden, sample->Raw2);
                if (sample->Calibration1 && sample->Calibration1 != MAXULONG &&
                    sample->Calibration2 && sample->Calibration2 != MAXULONG &&
                    sample->MilliC1 != INT32_MIN && sample->MilliC2 != INT32_MIN && qpc > 0) {
                    sample->Status = MtkGpuThermalValid;
                    timed->SampleQpc = (ULONGLONG)qpc;
                }
            }
        }
    }
}

static VOID PollTemperature(WDFTIMER timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(timer);
    THERMAL_CONTEXT *context = ThermalContext(device);
    if (IsThermalSuspended(context))
        return;
    MTK_GPU_THERMAL_TIMED_SAMPLE sample;
    ReadTemperature(device, &sample);

    KIRQL irql;
    KeAcquireSpinLock(&context->CacheLock, &irql);
    if (context->Sampling && !IsThermalSuspended(context)) {
        context->Cached = sample;
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(ThermalPollMs));
    }
    KeReleaseSpinLock(&context->CacheLock, irql);
}

static VOID SampleTemperature(WDFQUEUE queue, WDFREQUEST request, size_t outLength, size_t inLength, ULONG code)
{
    UNREFERENCED_PARAMETER(outLength);
    const BOOLEAN timed = code == MTK_GPU_THERMAL_READ_TIMED;
    if (inLength != 0 || (!timed && code != MTK_GPU_THERMAL_READ)) {
        WdfRequestComplete(request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    WDFDEVICE device = WdfIoQueueGetDevice(queue);
    const size_t size = timed ? sizeof(MTK_GPU_THERMAL_TIMED_SAMPLE) : sizeof(MTK_GPU_THERMAL_SAMPLE);
    PVOID buffer;
    const NTSTATUS status = WdfRequestRetrieveOutputBuffer(request, size, &buffer, NULL);
    if (!NT_SUCCESS(status) || !ThermalContext(device)->Controller) {
        WdfRequestComplete(request, NT_SUCCESS(status) ? STATUS_DEVICE_NOT_READY : status);
        return;
    }
    MTK_GPU_THERMAL_TIMED_SAMPLE snapshot = ReadCachedTemperature(ThermalContext(device));
    if (!timed) {
        snapshot.Sensor.Size = sizeof(snapshot.Sensor);
        snapshot.Sensor.Version = 1;
    }
    RtlCopyMemory(buffer, &snapshot, size);
    WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, size);
}

static NTSTATUS AddDevice(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\MtkLvtsThermal");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\MtkLvtsThermal");
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GR;;;BA)");
    NTSTATUS status = WdfDeviceInitAssignName(init, &name);
    if (NT_SUCCESS(status))
        status = WdfDeviceInitAssignSDDLString(init, &sddl);
    if (!NT_SUCCESS(status))
        return status;
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = PrepareHardware;
    pnp.EvtDeviceReleaseHardware = ReleaseHardware;
    pnp.EvtDeviceD0Entry = EnterD0;
    pnp.EvtDeviceD0Exit = ExitD0;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, THERMAL_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE device;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    THERMAL_CONTEXT *context = ThermalContext(device);
    KeInitializeSpinLock(&context->CacheLock);
    LARGE_INTEGER frequency;
    KeQueryPerformanceCounter(&frequency);
    if (frequency.QuadPart < 4)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    context->MaxAgeQpc = (ULONGLONG)frequency.QuadPart / 4u;
    context->Cached = (MTK_GPU_THERMAL_TIMED_SAMPLE){
        .Sensor = {.Size = sizeof(context->Cached), .Version = 2, .Status = MtkGpuThermalNotSampling}
    };
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer, PollTemperature);
    timer.AutomaticSerialization = FALSE;
    timer.TolerableDelay = 15;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfTimerCreate(&timer, &attributes, &context->Timer);
    if (!NT_SUCCESS(status))
        return status;
    WDF_WORKITEM_CONFIG workCfg;
    WDF_WORKITEM_CONFIG_INIT(&workCfg, OnThermalPowerWork);
    workCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfWorkItemCreate(&workCfg, &attributes, &context->PowerWork);
    if (!NT_SUCCESS(status))
        return status;
    status = WdfDeviceCreateSymbolicLink(device, &link);
    if (!NT_SUCCESS(status))
        return status;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.EvtIoDeviceControl = SampleTemperature;
    return WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddDevice);
    return WdfDriverCreate(object, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
