#include "Device.h"

static VOID
LogDword(WDFDRIVER Driver, PCWSTR Name, ULONG Value)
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

#define FINGER_BASE_BLOCK \
    0x05, 0x0D,        /* Usage Page (Digitizer) */ \
    0x09, 0x22,        /* Usage (Finger) */ \
    0xA1, 0x02,        /* Collection (Logical) */ \
    0x09, 0x42,        /*   Usage (Tip Switch) */ \
    0x25, 0x01,        /*   Logical Maximum (1) */ \
    0x75, 0x01,        /*   Report Size (1) */ \
    0x95, 0x01,        /*   Report Count (1) */ \
    0x81, 0x02,        /*   Input (Data,Var,Abs) */ \
    0x09, 0x32,        /*   Usage (In Range) */ \
    0x81, 0x02,        /*   Input (Data,Var,Abs) */ \
    0x09, 0x47,        /*   Usage (Confidence) */ \
    0x81, 0x02,        /*   Input (Data,Var,Abs) */ \
    0x95, 0x05,        /*   Report Count (5) */ \
    0x81, 0x03,        /*   Input (Const,Var,Abs) */ \
    0x75, 0x08,        /*   Report Size (8) */ \
    0x95, 0x01,        /*   Report Count (1) */ \
    0x09, 0x51,        /*   Usage (Contact Identifier) */ \
    0x81, 0x02,        /*   Input (Data,Var,Abs) */ \
    0x05, 0x01,        /*   Usage Page (Generic Desktop) */ \
    0x26, 0xCF, 0x02,  /*   Logical Maximum (719) */ \
    0x75, 0x10,        /*   Report Size (16) */ \
    0x09, 0x30,        /*   Usage (X) */ \
    0x81, 0x02,        /*   Input (Data,Var,Abs) */ \
    0x26, 0xEF, 0x05,  /*   Logical Maximum (1519) */ \
    0x09, 0x31,        /*   Usage (Y) */ \
    0x81, 0x02,        /*   Input (Data,Var,Abs) */ \
    0xC0               /* End Collection */

static const UCHAR G_DefaultReportDescriptor[] = {
    0x05, 0x0D,        // Usage Page (Digitizer)
    0x09, 0x04,        // Usage (Touch Screen)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x54,        //   Report ID (0x54)
    0x14,              //   Logical Minimum (0)
    FINGER_BASE_BLOCK, //   Finger 0
    FINGER_BASE_BLOCK, //   Finger 1
    FINGER_BASE_BLOCK, //   Finger 2
    FINGER_BASE_BLOCK, //   Finger 3
    FINGER_BASE_BLOCK, //   Finger 4
    FINGER_BASE_BLOCK, //   Finger 5
    FINGER_BASE_BLOCK, //   Finger 6
    FINGER_BASE_BLOCK, //   Finger 7
    FINGER_BASE_BLOCK, //   Finger 8
    FINGER_BASE_BLOCK, //   Finger 9
    0x05, 0x0D,        //   Usage Page (Digitizer)
    0x09, 0x54,        //   Usage (Contact Count)
    0x75, 0x08,        //   Report Size (8)
    0x25, 0x0A,        //   Logical Maximum (10)
    0x81, 0x02,        //   Input (Data,Var,Abs)
    0x09, 0x55,        //   Usage (Contact Count Maximum)
    0xB1, 0x02,        //   Feature (Data,Var,Abs)
    0xC0               // End Collection
};

static VOID
SleepMs(ULONG Milliseconds)
{
    LARGE_INTEGER interval;
    interval.QuadPart = -(LONGLONG)Milliseconds * 10000ll;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static VOID
PatchDescriptorRanges(UCHAR *Desc, ULONG Len, USHORT XMax, USHORT YMax)
{
    ULONG i;
    for (i = 0; i + 6 < Len; ++i)
    {
        if (Desc[i] == 0x26 && Desc[i + 3] == 0x75 && Desc[i + 4] == 0x10 &&
            Desc[i + 5] == 0x09 && Desc[i + 6] == 0x30)
        {
            Desc[i + 1] = (UCHAR)(XMax & 0xFFu);
            Desc[i + 2] = (UCHAR)((XMax >> 8) & 0xFFu);
        }
        else if (Desc[i] == 0x26 && Desc[i + 3] == 0x09 && Desc[i + 4] == 0x31)
        {
            Desc[i + 1] = (UCHAR)(YMax & 0xFFu);
            Desc[i + 2] = (UCHAR)((YMax >> 8) & 0xFFu);
        }
    }
}

static VOID
QueryRegUlong(WDFKEY Key, PCWSTR Name, PULONG OutValue)
{
    UNICODE_STRING uName;
    ULONG value = 0;

    RtlInitUnicodeString(&uName, Name);
    if (NT_SUCCESS(WdfRegistryQueryULong(Key, &uName, &value)))
    {
        *OutValue = value;
    }
}

static VOID
LoadRegistrySettings(WDFDEVICE Device, DEVICE_CONTEXT *Context)
{
    WDFKEY key = NULL;
    NTSTATUS status;

    Context->XRevert = 0;
    Context->YRevert = 0;
    Context->XYExchange = 0;
    Context->XMin = SEC_DEFAULT_XMIN;
    Context->XMax = SEC_DEFAULT_XMAX;
    Context->YMin = SEC_DEFAULT_YMIN;
    Context->YMax = SEC_DEFAULT_YMAX;

    status = WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
    {
        return;
    }

    QueryRegUlong(key, L"XRevert", &Context->XRevert);
    QueryRegUlong(key, L"YRevert", &Context->YRevert);
    QueryRegUlong(key, L"XYExchange", &Context->XYExchange);
    QueryRegUlong(key, L"XMin", &Context->XMin);
    QueryRegUlong(key, L"XMax", &Context->XMax);
    QueryRegUlong(key, L"YMin", &Context->YMin);
    QueryRegUlong(key, L"YMax", &Context->YMax);

    WdfRegistryClose(key);
}

static NTSTATUS
SpbWrite(DEVICE_CONTEXT *Context, const UCHAR *Data, ULONG Length)
{
    WDF_MEMORY_DESCRIPTOR desc;

    if (!Context->SpbTarget || !Data || !Length)
    {
        return STATUS_INVALID_PARAMETER;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc, (PVOID)Data, Length);
    return WdfIoTargetSendWriteSynchronously(Context->SpbTarget, NULL, &desc, NULL, NULL, NULL);
}

static NTSTATUS
SpbWriteRead(DEVICE_CONTEXT *Context, const UCHAR *WriteBuf, ULONG WriteLen, UCHAR *ReadBuf, ULONG ReadLen)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    SPB_TRANSFER_LIST *list = &seq.List;
    WDF_MEMORY_DESCRIPTOR desc;

    if (!Context->SpbTarget || !WriteBuf || !WriteLen || !ReadBuf || !ReadLen)
    {
        return STATUS_INVALID_PARAMETER;
    }

    SPB_TRANSFER_LIST_INIT(list, 2);
    list->Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, (PVOID)WriteBuf, WriteLen);
    list->Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, ReadBuf, ReadLen);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc, list, sizeof(seq));
    return WdfIoTargetSendIoctlSynchronously(Context->SpbTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &desc, NULL, NULL, NULL);
}

static NTSTATUS
OpenResourceHubTarget(WDFDEVICE Device, LARGE_INTEGER Id, ACCESS_MASK Access, WDFIOTARGET *Target)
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

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &path, Access);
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

static NTSTATUS
SetPowerPins(DEVICE_CONTEXT *Context, UCHAR Level)
{
    ULONG i;
    NTSTATUS status = STATUS_SUCCESS;

    for (i = 0; i < Context->PowerGpioCount; ++i)
    {
        UCHAR data = Level ? 1u : 0u;
        WDF_MEMORY_DESCRIPTOR inDesc;

        if (!Context->PowerGpioTargets[i])
        {
            continue;
        }

        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &data, sizeof(data));
        status = WdfIoTargetSendIoctlSynchronously(
            Context->PowerGpioTargets[i], NULL, IOCTL_GPIO_WRITE_PINS, &inDesc, NULL, NULL, NULL);
        if (!NT_SUCCESS(status))
        {
            return status;
        }
    }

    if (Context->PowerGpioCount > 0 && Level)
    {
        SleepMs(20);
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
ConfigureTouchIc(DEVICE_CONTEXT *Context)
{
    static const UCHAR clearStackCmd[1] = { SEC_TS_CMD_CLEAR_EVENT_STACK };
    static const UCHAR touchFuncCmd[3] = {
        SEC_TS_CMD_SET_TOUCHFUNCTION,
        (UCHAR)(SEC_TS_BIT_SETFUNC_TOUCH & 0xFFu),
        (UCHAR)((SEC_TS_BIT_SETFUNC_TOUCH >> 8) & 0xFFu)
    };
    static const UCHAR senseOnCmd[1] = { SEC_TS_CMD_SENSE_ON };
    NTSTATUS status;

    (VOID)SpbWrite(Context, clearStackCmd, sizeof(clearStackCmd));
    SleepMs(5);
    (VOID)SpbWrite(Context, touchFuncCmd, sizeof(touchFuncCmd));
    SleepMs(10);
    status = SpbWrite(Context, senseOnCmd, sizeof(senseOnCmd));
    return status;
}

static USHORT
ClampRange(ULONG Val, ULONG MinVal, ULONG MaxVal)
{
    if (Val < MinVal) return (USHORT)MinVal;
    if (Val > MaxVal) return (USHORT)MaxVal;
    return (USHORT)Val;
}

static VOID
EmitTouchReport(DEVICE_CONTEXT *Context)
{
    WDFREQUEST req = NULL;
    NTSTATUS status;
    SEC_INPUT_REPORT *report = NULL;
    size_t bufSize = 0;
    UCHAR count = 0;
    ULONG i;

    status = WdfIoQueueRetrieveNextRequest(Context->ManualQueue, &req);
    if (!NT_SUCCESS(status))
    {
        for (i = 0; i < SEC_TS_MAX_CONTACTS; ++i)
        {
            Context->Contacts[i].PendingRelease = FALSE;
        }
        return;
    }

    status = WdfRequestRetrieveOutputBuffer(req, sizeof(SEC_INPUT_REPORT), (PVOID *)&report, &bufSize);
    if (!NT_SUCCESS(status))
    {
        WdfRequestComplete(req, status);
        return;
    }

    RtlZeroMemory(report, sizeof(SEC_INPUT_REPORT));
    report->ReportId = CONTROL_FEATURE_REPORT_ID;

    for (i = 0; i < SEC_TS_MAX_CONTACTS; ++i)
    {
        SEC_CONTACT_STATE *c = &Context->Contacts[i];
        USHORT x, y;

        if (!c->Active && !c->PendingRelease)
        {
            continue;
        }

        x = c->X;
        y = c->Y;
        if (Context->XYExchange)
        {
            USHORT tmp = x;
            x = y;
            y = tmp;
        }

        x = ClampRange(x, Context->XMin, Context->XMax);
        y = ClampRange(y, Context->YMin, Context->YMax);

        if (Context->XRevert)
        {
            x = (USHORT)(Context->XMax - (x - Context->XMin));
        }
        if (Context->YRevert)
        {
            y = (USHORT)(Context->YMax - (y - Context->YMin));
        }

        report->Points[count].Flags = c->Active ? 0x07u : 0x06u;
        report->Points[count].ContactId = (UCHAR)i;
        report->Points[count].X = x;
        report->Points[count].Y = y;
        ++count;

        c->PendingRelease = FALSE;
    }

    report->ContactCount = count;
    WdfRequestCompleteWithInformation(req, STATUS_SUCCESS, sizeof(SEC_INPUT_REPORT));
}

BOOLEAN
OnInterruptIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    DEVICE_CONTEXT *context = DeviceGetContext(WdfInterruptGetDevice(Interrupt));
    UCHAR events[SEC_TS_MAX_EVENTS * SEC_TS_EVENT_SIZE];
    static const UCHAR readOneCmd[1] = { SEC_TS_READ_ONE_EVENT };
    static const UCHAR readAllCmd[1] = { SEC_TS_READ_ALL_EVENT };
    static const UCHAR clearCmd[1] = { SEC_TS_CMD_CLEAR_EVENT_STACK };
    NTSTATUS status;
    ULONG remaining;
    ULONG idx;
    BOOLEAN changed = FALSE;

    UNREFERENCED_PARAMETER(MessageID);

    if (!context->Ready)
    {
        return FALSE;
    }

    WdfWaitLockAcquire(context->Lock, NULL);

    LogDword(WdfDeviceGetDriver(context->Device), L"IrqHit", 1);
    RtlZeroMemory(events, SEC_TS_EVENT_SIZE);
    status = SpbWriteRead(context, readOneCmd, sizeof(readOneCmd), events, SEC_TS_EVENT_SIZE);
    if (!NT_SUCCESS(status) || events[0] == 0u)
    {
        LogDword(WdfDeviceGetDriver(context->Device), L"LastIrqSpbStatus", (ULONG)status);
        WdfWaitLockRelease(context->Lock);
        return NT_SUCCESS(status);
    }
    LogDword(WdfDeviceGetDriver(context->Device), L"LastEvt0",
        ((ULONG)events[0]) | ((ULONG)events[1] << 8) | ((ULONG)events[2] << 16) | ((ULONG)events[3] << 24));

    remaining = events[7] & 0x3Fu;
    if (remaining >= SEC_TS_MAX_EVENTS)
    {
        SpbWrite(context, clearCmd, sizeof(clearCmd));
        WdfWaitLockRelease(context->Lock);
        return TRUE;
    }

    if (remaining > 0u)
    {
        status = SpbWriteRead(
            context, readAllCmd, sizeof(readAllCmd), events + SEC_TS_EVENT_SIZE, remaining * SEC_TS_EVENT_SIZE);
        if (!NT_SUCCESS(status))
        {
            WdfWaitLockRelease(context->Lock);
            return TRUE;
        }
    }

    for (idx = 0; idx <= remaining; ++idx)
    {
        UCHAR *e = &events[idx * SEC_TS_EVENT_SIZE];
        UCHAR eid = e[0] & 0x03u;

        if (eid == SEC_TS_STATUS_EVENT)
        {
            UCHAR stype = (e[0] >> 2) & 0x0Fu;
            if ((stype == TYPE_STATUS_EVENT_INFO || stype == TYPE_STATUS_EVENT_VENDOR_INFO) &&
                e[1] == SEC_TS_ACK_BOOT_COMPLETE)
            {
                ConfigureTouchIc(context);
            }
            continue;
        }

        if (eid == SEC_TS_COORDINATE_EVENT)
        {
            UCHAR rawTid = (e[0] >> 2) & 0x0Fu;
            UCHAR action = (e[0] >> 6) & 0x03u;
            UCHAR id;
            USHORT x;
            USHORT y;

            if (rawTid == 0u)
            {
                continue;
            }
            id = (UCHAR)(rawTid - 1u);
            if (id >= SEC_TS_MAX_CONTACTS)
            {
                continue;
            }

            x = (USHORT)(((USHORT)e[1] << 4) | (e[3] >> 4));
            y = (USHORT)(((USHORT)e[2] << 4) | (e[3] & 0x0Fu));

            if (action == SEC_TS_COORDINATE_ACTION_PRESS || action == SEC_TS_COORDINATE_ACTION_MOVE)
            {
                context->Contacts[id].Active = TRUE;
                context->Contacts[id].PendingRelease = FALSE;
                context->Contacts[id].X = x;
                context->Contacts[id].Y = y;
                changed = TRUE;
            }
            else if (action == SEC_TS_COORDINATE_ACTION_RELEASE)
            {
                if (context->Contacts[id].Active)
                {
                    context->Contacts[id].Active = FALSE;
                    context->Contacts[id].PendingRelease = TRUE;
                    context->Contacts[id].X = x;
                    context->Contacts[id].Y = y;
                    changed = TRUE;
                }
            }
        }
    }

    if (changed)
    {
        EmitTouchReport(context);
    }

    WdfWaitLockRelease(context->Lock);
    return TRUE;
}

VOID
OnIoDeviceControl(WDFQUEUE Queue,
    WDFREQUEST Request,
    size_t OutputBufferLength,
    size_t InputBufferLength,
    ULONG IoControlCode)
{
    DEVICE_CONTEXT *context = DeviceGetContext(WdfIoQueueGetDevice(Queue));
    WDFDRIVER drv = WdfDeviceGetDriver(context->Device);
    NTSTATUS status = STATUS_SUCCESS;
    PVOID outBuf = NULL;
    size_t outSize = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    LogDword(drv, L"LastHidIoctl", IoControlCode);

    switch (IoControlCode)
    {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(HID_DESCRIPTOR), &outBuf, &outSize);
        LogDword(drv, L"HidDescStatus", (ULONG)status);
        if (NT_SUCCESS(status))
        {
            RtlCopyMemory(outBuf, &context->HidDescriptor, sizeof(HID_DESCRIPTOR));
            WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(HID_DESCRIPTOR));
            return;
        }
        break;

    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(HID_DEVICE_ATTRIBUTES), &outBuf, &outSize);
        if (NT_SUCCESS(status))
        {
            RtlCopyMemory(outBuf, &context->HidDeviceAttributes, sizeof(HID_DEVICE_ATTRIBUTES));
            WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(HID_DEVICE_ATTRIBUTES));
            return;
        }
        break;

    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        status = WdfRequestRetrieveOutputBuffer(Request, context->ReportDescriptorLength, &outBuf, &outSize);
        if (NT_SUCCESS(status))
        {
            RtlCopyMemory(outBuf, context->ReportDescriptor, context->ReportDescriptorLength);
            WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, context->ReportDescriptorLength);
            return;
        }
        break;

    case IOCTL_HID_READ_REPORT:
        status = WdfRequestForwardToIoQueue(Request, context->ManualQueue);
        if (NT_SUCCESS(status))
        {
            return;
        }
        break;

    case IOCTL_HID_GET_FEATURE:
    {
        WDF_REQUEST_PARAMETERS params;
        HID_XFER_PACKET *packet;

        WDF_REQUEST_PARAMETERS_INIT(&params);
        WdfRequestGetParameters(Request, &params);
        if (params.Parameters.DeviceIoControl.OutputBufferLength < sizeof(HID_XFER_PACKET))
        {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }

        packet = (HID_XFER_PACKET *)WdfRequestWdmGetIrp(Request)->UserBuffer;
        if (!packet || !packet->reportBuffer || packet->reportId != CONTROL_FEATURE_REPORT_ID ||
            packet->reportBufferLen < sizeof(SEC_FEATURE_REPORT))
        {
            status = STATUS_INVALID_PARAMETER;
            break;
        }

        ((SEC_FEATURE_REPORT *)packet->reportBuffer)->ReportId = CONTROL_FEATURE_REPORT_ID;
        ((SEC_FEATURE_REPORT *)packet->reportBuffer)->MaxContacts = SEC_TS_MAX_CONTACTS;
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(SEC_FEATURE_REPORT));
        return;
    }

    case IOCTL_HID_SET_FEATURE:
    case IOCTL_HID_WRITE_REPORT:
    case IOCTL_HID_GET_INPUT_REPORT:
    case IOCTL_HID_SET_OUTPUT_REPORT:
    case IOCTL_HID_GET_STRING:
    case IOCTL_HID_GET_INDEXED_STRING:
    case IOCTL_HID_SEND_IDLE_NOTIFICATION_REQUEST:
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
    default:
        status = STATUS_NOT_SUPPORTED;
        break;
    }

    WdfRequestComplete(Request, status);
}

VOID
OnIoInternalDeviceControl(WDFQUEUE Queue,
    WDFREQUEST Request,
    size_t OutputBufferLength,
    size_t InputBufferLength,
    ULONG IoControlCode)
{
    OnIoDeviceControl(Queue, Request, OutputBufferLength, InputBufferLength, IoControlCode);
}

NTSTATUS
OnPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG i;
    BOOLEAN spbFound = FALSE;
    BOOLEAN irqFound = FALSE;
    ULONG irqIndex = 0;
    NTSTATUS status;
    WDF_INTERRUPT_CONFIG irqConfig;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    context->PowerGpioCount = 0;

    for (i = 0; i < count; ++i)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (!desc)
        {
            continue;
        }

        if (desc->Type == CmResourceTypeConnection)
        {
            if (desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
                desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C)
            {
                context->PeripheralId.LowPart = desc->u.Connection.IdLowPart;
                context->PeripheralId.HighPart = desc->u.Connection.IdHighPart;
                spbFound = TRUE;
            }
            else if (desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                     desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO &&
                     context->PowerGpioCount < SEC_POWER_RAIL_COUNT)
            {
                context->PowerGpioIds[context->PowerGpioCount].LowPart = desc->u.Connection.IdLowPart;
                context->PowerGpioIds[context->PowerGpioCount].HighPart = desc->u.Connection.IdHighPart;
                ++context->PowerGpioCount;
            }
        }
        else if (desc->Type == CmResourceTypeInterrupt && !irqFound)
        {
            irqFound = TRUE;
            irqIndex = i;
        }
    }

    if (!spbFound || !irqFound)
    {
        LogDword(WdfDeviceGetDriver(Device), L"Stage", 0xE1);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    LogDword(WdfDeviceGetDriver(Device), L"PwrGpioCount", context->PowerGpioCount);

    for (i = 0; i < context->PowerGpioCount; ++i)
    {
        status = OpenResourceHubTarget(
            Device, context->PowerGpioIds[i], GENERIC_WRITE, &context->PowerGpioTargets[i]);
        if (!NT_SUCCESS(status))
        {
            LogDword(WdfDeviceGetDriver(Device), L"PwrOpenStatus", (ULONG)status);
            return status;
        }
    }

    WDF_INTERRUPT_CONFIG_INIT(&irqConfig, OnInterruptIsr, NULL);
    irqConfig.PassiveHandling = TRUE;
    irqConfig.InterruptTranslated = WdfCmResourceListGetDescriptor(ResourcesTranslated, irqIndex);
    irqConfig.InterruptRaw = WdfCmResourceListGetDescriptor(ResourcesRaw, irqIndex);

    status = WdfInterruptCreate(Device, &irqConfig, WDF_NO_OBJECT_ATTRIBUTES, &context->Interrupt);
    LogDword(WdfDeviceGetDriver(Device), L"IrqCreateStatus", (ULONG)status);
    if (NT_SUCCESS(status))
    {
        LogDword(WdfDeviceGetDriver(Device), L"Stage", 3);
    }
    return status;
}

NTSTATUS
OnReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    ULONG i;

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (context->SpbTarget)
    {
        WdfIoTargetClose(context->SpbTarget);
        WdfObjectDelete(context->SpbTarget);
        context->SpbTarget = NULL;
    }

    for (i = 0; i < context->PowerGpioCount; ++i)
    {
        if (context->PowerGpioTargets[i])
        {
            WdfIoTargetClose(context->PowerGpioTargets[i]);
            WdfObjectDelete(context->PowerGpioTargets[i]);
            context->PowerGpioTargets[i] = NULL;
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS
OnD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    WDFDRIVER drv = WdfDeviceGetDriver(Device);
    NTSTATUS status;
    NTSTATUS idStatus;
    NTSTATUS bootStStatus;
    UCHAR bootStatus = 0;
    UCHAR deviceId[5] = { 0 };
    static const UCHAR readBootCmd[1] = { SEC_TS_READ_BOOT_STATUS };
    static const UCHAR readIdCmd[1] = { SEC_TS_READ_DEVICE_ID };

    UNREFERENCED_PARAMETER(PreviousState);

    LogDword(drv, L"IdStatus", 0);
    LogDword(drv, L"Id0", 0);
    LogDword(drv, L"BootStatusRet", 0);
    LogDword(drv, L"SenseOnStatus", 0);
    LogDword(drv, L"IrqHit", 0);

    status = SetPowerPins(context, 1u);
    LogDword(drv, L"PwrWriteStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    if (!context->SpbTarget)
    {
        status = OpenResourceHubTarget(
            Device, context->PeripheralId, GENERIC_READ | GENERIC_WRITE, &context->SpbTarget);
        LogDword(drv, L"SpbOpenStatus", (ULONG)status);
        if (!NT_SUCCESS(status))
        {
            return status;
        }
    }

    SleepMs(20);
    idStatus = SpbWriteRead(context, readIdCmd, sizeof(readIdCmd), deviceId, sizeof(deviceId));
    LogDword(drv, L"IdStatus", (ULONG)idStatus);
    LogDword(drv, L"Id0", ((ULONG)deviceId[0]) | ((ULONG)deviceId[1] << 8) | ((ULONG)deviceId[2] << 16) | ((ULONG)deviceId[3] << 24));
    bootStStatus = SpbWriteRead(context, readBootCmd, sizeof(readBootCmd), &bootStatus, sizeof(bootStatus));
    LogDword(drv, L"BootStatusRet", (ULONG)bootStStatus);
    LogDword(drv, L"BootStatusVal", (ULONG)bootStatus);

    status = ConfigureTouchIc(context);
    LogDword(drv, L"SenseOnStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    RtlZeroMemory(context->Contacts, sizeof(context->Contacts));
    context->Ready = TRUE;
    LogDword(drv, L"Stage", 6);
    return STATUS_SUCCESS;
}

NTSTATUS
OnD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    DEVICE_CONTEXT *context = DeviceGetContext(Device);
    static const UCHAR senseOffCmd[1] = { SEC_TS_CMD_SENSE_OFF };

    UNREFERENCED_PARAMETER(TargetState);

    context->Ready = FALSE;

    if (context->SpbTarget)
    {
        (VOID)SpbWrite(context, senseOffCmd, sizeof(senseOffCmd));
    }

    return STATUS_SUCCESS;
}

VOID
OnDeviceCleanup(WDFOBJECT Object)
{
    DEVICE_CONTEXT *context = DeviceGetContext((WDFDEVICE)Object);

    if (context->ReportDescriptor)
    {
        ExFreePoolWithTag(context->ReportDescriptor, 'TCES');
        context->ReportDescriptor = NULL;
    }
}

NTSTATUS
OnDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDFDEVICE device;
    DEVICE_CONTEXT *context;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_IO_QUEUE_CONFIG queueConfig;
    NTSTATUS status;
    USHORT maxX, maxY;

    UNREFERENCED_PARAMETER(Driver);

    WdfFdoInitSetFilter(DeviceInit);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = OnPrepareHardware;
    pnp.EvtDeviceReleaseHardware = OnReleaseHardware;
    pnp.EvtDeviceD0Entry = OnD0Entry;
    pnp.EvtDeviceD0Exit = OnD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DEVICE_CONTEXT);
    attrs.EvtCleanupCallback = OnDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    context = DeviceGetContext(device);
    RtlZeroMemory(context, sizeof(*context));
    context->Device = device;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWaitLockCreate(&attrs, &context->Lock);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    LoadRegistrySettings(device, context);

    context->ReportDescriptorLength = sizeof(G_DefaultReportDescriptor);
    context->ReportDescriptor = (UCHAR *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, context->ReportDescriptorLength, 'TCES');
    if (!context->ReportDescriptor)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlCopyMemory(context->ReportDescriptor, G_DefaultReportDescriptor, context->ReportDescriptorLength);
    maxX = (USHORT)(context->XYExchange ? context->YMax : context->XMax);
    maxY = (USHORT)(context->XYExchange ? context->XMax : context->YMax);
    PatchDescriptorRanges(context->ReportDescriptor, context->ReportDescriptorLength, maxX, maxY);

    context->HidDescriptor.bLength = sizeof(HID_DESCRIPTOR);
    context->HidDescriptor.bDescriptorType = HID_HID_DESCRIPTOR_TYPE;
    context->HidDescriptor.bcdHID = 0x0100u;
    context->HidDescriptor.bCountry = 0u;
    context->HidDescriptor.bNumDescriptors = 1u;
    context->HidDescriptor.DescriptorList[0].bReportType = HID_REPORT_DESCRIPTOR_TYPE;
    context->HidDescriptor.DescriptorList[0].wReportLength = (USHORT)context->ReportDescriptorLength;

    context->HidDeviceAttributes.Size = sizeof(HID_DEVICE_ATTRIBUTES);
    context->HidDeviceAttributes.VendorID = 0x04E8u;
    context->HidDeviceAttributes.ProductID = 0x7885u;
    context->HidDeviceAttributes.VersionNumber = 0x0001u;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoDeviceControl = OnIoDeviceControl;
    queueConfig.EvtIoInternalDeviceControl = OnIoInternalDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &context->DefaultQueue);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    queueConfig.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &context->ManualQueue);
    if (NT_SUCCESS(status))
    {
        LogDword(Driver, L"Stage", 2);
    }
    return status;
}

NTSTATUS
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDFDRIVER drv = NULL;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, OnDeviceAdd);

    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &drv);
    if (NT_SUCCESS(status) && drv)
    {
        LogDword(drv, L"Stage", 1);
    }
    return status;
}
