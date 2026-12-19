#include "AudioHw.h"

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD OnDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE OnPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE OnReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY OnD0Entry;
EVT_WDF_DEVICE_D0_EXIT OnD0Exit;

VOID
AudioLogDword(WDFDRIVER Driver, PCWSTR Name, ULONG Value)
{
    WDFKEY key = NULL;
    UNICODE_STRING uName;

    if (!Driver)
    {
        return;
    }

    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
    {
        RtlInitUnicodeString(&uName, Name);
        (VOID)WdfRegistryAssignULong(key, &uName, Value);
        WdfRegistryClose(key);
    }
}

static NTSTATUS
OpenSpbTarget(WDFDEVICE Device, LARGE_INTEGER Id, WDFIOTARGET *Target)
{
    WCHAR pathBuf[128];
    UNICODE_STRING path;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    NTSTATUS status;

    RtlInitEmptyUnicodeString(&path, pathBuf, sizeof(pathBuf));
    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, Id.LowPart, Id.HighPart);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = Device;
    status = WdfIoTargetCreate(Device, &attrs, Target);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &path, GENERIC_READ | GENERIC_WRITE);
    openParams.ShareAccess = 0;
    openParams.CreateDisposition = FILE_OPEN;
    openParams.FileAttributes = FILE_ATTRIBUTE_NORMAL;

    status = WdfIoTargetOpen(*Target, &openParams);
    if (!NT_SUCCESS(status))
    {
        WdfObjectDelete(*Target);
        *Target = NULL;
    }

    return status;
}

NTSTATUS
OnPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG i;
    NTSTATUS status;
    PHYSICAL_ADDRESS pa;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    for (i = 0; i < count; ++i)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (!desc)
        {
            continue;
        }

        if (desc->Type == CmResourceTypeConnection &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C &&
            !context->HasSpb)
        {
            context->SpbConnectionId.LowPart = desc->u.Connection.IdLowPart;
            context->SpbConnectionId.HighPart = desc->u.Connection.IdHighPart;
            context->HasSpb = TRUE;
        }
        else if (desc->Type == CmResourceTypeMemory)
        {
            ULONGLONG start = (ULONGLONG)desc->u.Memory.Start.QuadPart;
            ULONG len = desc->u.Memory.Length;
            if (start == EXYNOS_ABOX_PHYS && !context->AboxVa)
            {
                context->AboxVa = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
                context->AboxLen = len;
            }
            else if (start == EXYNOS_CMU_DISPAUD_PHYS && !context->CmuDispaudVa)
            {
                context->CmuDispaudVa = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
                context->CmuDispaudLen = len;
            }
        }
    }

    /* Fallback map if DSDT only exposed subset of memory regions */
    if (!context->AboxVa)
    {
        pa.QuadPart = (LONGLONG)EXYNOS_ABOX_PHYS;
        context->AboxVa = (PUCHAR)MmMapIoSpaceEx(pa, EXYNOS_ABOX_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        context->AboxLen = EXYNOS_ABOX_SIZE;
    }
    if (!context->CmuDispaudVa)
    {
        pa.QuadPart = (LONGLONG)EXYNOS_CMU_DISPAUD_PHYS;
        context->CmuDispaudVa = (PUCHAR)MmMapIoSpaceEx(pa, EXYNOS_CMU_DISPAUD_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        context->CmuDispaudLen = EXYNOS_CMU_DISPAUD_SIZE;
    }

    if (!context->HasSpb || !context->AboxVa || !context->CmuDispaudVa)
    {
        AudioLogDword(context->Driver, L"Stage", 0xE0u);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    status = OpenSpbTarget(Device, context->SpbConnectionId, &context->SpbTarget);
    AudioLogDword(context->Driver, L"OpenSpbStatus", (ULONG)status);
    return status;
}

NTSTATUS
OnReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    AudioStopPlayback(context);

    if (context->DmaBuffer)
    {
        MmFreeContiguousMemorySpecifyCache(context->DmaBuffer, AUDIO_DMA_BUFFER_BYTES, MmNonCached);
        context->DmaBuffer = NULL;
    }
    if (context->SpbTarget)
    {
        WdfIoTargetClose(context->SpbTarget);
        WdfObjectDelete(context->SpbTarget);
        context->SpbTarget = NULL;
    }
    if (context->AboxVa)
    {
        MmUnmapIoSpace(context->AboxVa, context->AboxLen);
        context->AboxVa = NULL;
    }
    if (context->CmuDispaudVa)
    {
        MmUnmapIoSpace(context->CmuDispaudVa, context->CmuDispaudLen);
        context->CmuDispaudVa = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
OnD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    (VOID)AudioRunStage1Bringup(context);
    return STATUS_SUCCESS;
}

NTSTATUS
OnD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    UNREFERENCED_PARAMETER(TargetState);

    AudioStopPlayback(context);
    return STATUS_SUCCESS;
}

NTSTATUS
OnDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE device;
    DEVICE_CONTEXT *context;
    NTSTATUS status;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = OnPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = OnReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry = OnD0Entry;
    pnpCallbacks.EvtDeviceD0Exit = OnD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DEVICE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    context = DeviceGetContext(device);
    RtlZeroMemory(context, sizeof(*context));
    context->Device = device;
    context->Driver = Driver;
    return STATUS_SUCCESS;
}

NTSTATUS
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, OnDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
