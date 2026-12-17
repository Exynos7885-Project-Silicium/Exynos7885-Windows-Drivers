#include "Controller.h"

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

static ULONG
ReadReg(ULONG *Reg)
{
    return READ_REGISTER_ULONG(Reg);
}

static VOID
WriteReg(ULONG *Reg, ULONG Value)
{
    WRITE_REGISTER_ULONG(Reg, Value);
}

static VOID
ConfigureUsi(DEVICE_CONTEXT *Context, WDFDRIVER Driver)
{
    ULONG val;
    ULONG low;
    ULONG next;

    if (!Context->UsiReg)
    {
        LogDword(Driver, L"UsiMapped", 0);
        return;
    }

    val = ReadReg(Context->UsiReg);
    LogDword(Driver, L"UsiBefore", val);
    low = val & USI_V1_SW_CONF_MASK;

    if (low == USI_V1_UART_SW_CONF || low == USI_V1_UART_I2C1_SW_CONF)
    {
        next = (val & ~USI_V1_SW_CONF_MASK) | USI_V1_UART_I2C1_SW_CONF;
    }
    else if (low == USI_V1_I2C0_SW_CONF || low == USI_V1_I2C0_I2C1_SW_CONF)
    {
        next = (val & ~USI_V1_SW_CONF_MASK) | USI_V1_I2C0_I2C1_SW_CONF;
    }
    else
    {
        next = (val & ~USI_V1_SW_CONF_MASK) | USI_V1_I2C1_SW_CONF;
    }

    if (next != val)
    {
        WriteReg(Context->UsiReg, next);
        KeStallExecutionProcessor(10);
    }

    LogDword(Driver, L"UsiAfter", ReadReg(Context->UsiReg));
}

static VOID
ProbePhysDword(WDFDRIVER Driver, PCWSTR Name, ULONGLONG PhysAddr)
{
    PHYSICAL_ADDRESS pa;
    ULONG *va;
    ULONG v = 0xDEAD0000u;

    pa.QuadPart = (LONGLONG)PhysAddr;
    va = (ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (va)
    {
        v = READ_REGISTER_ULONG(va);
        MmUnmapIoSpace(va, PAGE_SIZE);
    }
    LogDword(Driver, Name, v);
}

static VOID
EnsureGateOpen(WDFDRIVER Driver, PCWSTR Name, ULONGLONG PhysAddr)
{
    PHYSICAL_ADDRESS pa;
    ULONG *va;
    ULONG v = 0xDEAD0000u;

    pa.QuadPart = (LONGLONG)PhysAddr;
    va = (ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (va)
    {
        v = READ_REGISTER_ULONG(va);
        LogDword(Driver, Name, v);
        /* If MANUAL(bit20)==1 and CG_VAL(bit21)==0, open clock gate */
        if ((v & (1u << 20)) && !(v & (1u << 21)))
        {
            WRITE_REGISTER_ULONG(va, v | (1u << 21));
            KeStallExecutionProcessor(10);
        }
        MmUnmapIoSpace(va, PAGE_SIZE);
    }
}

static VOID
ProbeAndFixPlatform(WDFDRIVER Driver)
{
    /* Check pinmux gpc2-2/gpc2-3 (0x139B0200) and tsp_ldo_en gpg2-1 (0x139B0160) */
    ProbePhysDword(Driver, L"Gpc2Con", 0x139B0200ull);
    ProbePhysDword(Driver, L"Gpc2Dat", 0x139B0204ull);
    ProbePhysDword(Driver, L"Gpc2Pud", 0x139B0208ull);
    ProbePhysDword(Driver, L"Gpg2Con", 0x139B0160ull);
    ProbePhysDword(Driver, L"Gpg2Dat", 0x139B0164ull);

    /* Ensure CMU_TOP and CMU_PERI gates for HSI2C5 / USI0 are open */
    EnsureGateOpen(Driver, L"CmuTopPeriBus", 0x1206207Cull);
    EnsureGateOpen(Driver, L"CmuTopPeriUsi0", 0x12062090ull);
    EnsureGateOpen(Driver, L"CmuPeriHsi2cGat", 0x10012028ull);
    EnsureGateOpen(Driver, L"CmuPeriUsi0Pclk", 0x10012084ull);
    EnsureGateOpen(Driver, L"CmuPeriUsi0Sclk", 0x10012088ull);
    ProbePhysDword(Driver, L"CmuPeriHsi2cQch", 0x10013008ull);
    ProbePhysDword(Driver, L"CmuPeriUsi0Qch", 0x10013050ull);
}

static VOID
SetTiming(DEVICE_CONTEXT *Context, ULONG SpeedHz)
{
    ULONG opClk = (SpeedHz >= 400000u) ? 400000u : 100000u;
    ULONG tFtlCycle = (ReadReg(&Context->Regs->Conf) >> 16) & 0x7u;
    ULONG utemp0 = (HSI2C_SOURCE_HZ / opClk) - (tFtlCycle + 3u) * 2u;
    ULONG div = 0;
    ULONG clkCycle = 14u;
    ULONG tSclH, tSclL, tDataSu, tDataHd;
    ULONG s1, s2, s3;

    for (div = 0; div < 256u; ++div)
    {
        ULONG utemp1 = (utemp0 + ((tFtlCycle + 3u) % (div + 1u)) * 2u) / (div + 1u);
        if (utemp1 < 512u && utemp1 > 4u)
        {
            clkCycle = utemp1 - 2u;
            break;
        }
    }

    tSclH = clkCycle / 2u;
    tSclL = clkCycle - tSclH;
    tDataSu = tSclL / 2u;
    tDataHd = tSclL / 2u;

    s1 = (tSclL << 24) | (tSclL << 16) | (tSclL << 8) | 10u;
    s2 = (0xFu << 16) | (tDataSu << 24) | (tSclL << 8) | tSclH;
    s3 = (div << 16) | clkCycle;

    WriteReg(&Context->Regs->TimingFs1, s1);
    WriteReg(&Context->Regs->TimingFs2, s2);
    WriteReg(&Context->Regs->TimingFs3, s3);
    WriteReg(&Context->Regs->TimingSla, tDataHd);
    Context->ConfiguredSpeed = SpeedHz;
}

static VOID
ResetController(DEVICE_CONTEXT *Context, ULONG SpeedHz)
{
    ULONG ctrl = ReadReg(&Context->Regs->Control);

    WriteReg(&Context->Regs->Control, ctrl | HSI2C_SW_RST);
    KeStallExecutionProcessor(5);
    WriteReg(&Context->Regs->Control, ctrl & ~HSI2C_SW_RST);

    SetTiming(Context, SpeedHz ? SpeedHz : HSI2C_MAX_SPEED_HZ);

    WriteReg(&Context->Regs->Control, HSI2C_MASTER);
    WriteReg(&Context->Regs->TrailingControl, HSI2C_TRAILING_COUNT);
    WriteReg(&Context->Regs->Address, HSI2C_MASTER_ID(HSI2C_DEFAULT_MASTER_ID));
    WriteReg(&Context->Regs->Conf, ReadReg(&Context->Regs->Conf) | HSI2C_AUTO_MODE);
    WriteReg(&Context->Regs->IntEnable, 0);
    WriteReg(&Context->Regs->IntStatus, ReadReg(&Context->Regs->IntStatus));
}

static NTSTATUS
CheckTransferError(DEVICE_CONTEXT *Context)
{
    ULONG intStat = ReadReg(&Context->Regs->IntStatus);
    ULONG transStat = ReadReg(&Context->Regs->TransStatus);

    if (intStat & HSI2C_INT_NO_DEV)
    {
        return STATUS_NO_SUCH_DEVICE;
    }

    if ((intStat & HSI2C_INT_CHK_TRANS_STATE) || (intStat & HSI2C_INT_I2C))
    {
        ULONG state = transStat & HSI2C_MASTER_ST_MASK;
        if (state == HSI2C_MASTER_ST_NO_ACK)
        {
            return STATUS_DEVICE_PROTOCOL_ERROR;
        }
        if (state == HSI2C_MASTER_ST_LOSE)
        {
            return STATUS_DEVICE_BUSY;
        }
    }

    return STATUS_SUCCESS;
}

static VOID
PollPause(ULONG *FastPolls)
{
    if (*FastPolls < HSI2C_FAST_POLL_US)
    {
        KeStallExecutionProcessor(1);
        ++(*FastPolls);
    }
    else
    {
        LARGE_INTEGER delay;
        delay.QuadPart = -10000;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
}

static NTSTATUS
TransferMessage(DEVICE_CONTEXT *Context,
    TARGET_CONTEXT *Target,
    SPBREQUEST Request,
    SPB_TRANSFER_DESCRIPTOR *Descriptor,
    PMDL Mdl,
    BOOLEAN StopAfter,
    ULONG_PTR *Information)
{
    BOOLEAN read = Descriptor->Direction == SpbTransferDirectionFromDevice;
    ULONG totalLen = (ULONG)Descriptor->TransferLength;
    ULONG trigLevel = (totalLen >= 8u) ? 8u : totalLen;
    ULONG ctrl;
    ULONG addr;
    ULONG autoConf;
    ULONG fastPolls = 0;
    ULONGLONG deadline;
    SIZE_T mdlOffset = 0;
    PUCHAR buffer = NULL;
    ULONG processed = 0;
    NTSTATUS status;

    if (Descriptor->DelayInUs)
    {
        if (Descriptor->DelayInUs < 1000u)
        {
            KeStallExecutionProcessor(Descriptor->DelayInUs);
        }
        else
        {
            LARGE_INTEGER delay;
            delay.QuadPart = -(LONGLONG)Descriptor->DelayInUs * 10;
            KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
    }

    if (WdfRequestIsCanceled((WDFREQUEST)Request))
    {
        return STATUS_CANCELLED;
    }

    if (Context->ConfiguredSpeed != Target->Speed)
    {
        ResetController(Context, Target->Speed);
    }

    WriteReg(&Context->Regs->Timeout, ReadReg(&Context->Regs->Timeout) & ~HSI2C_TIMEOUT_EN);
    WriteReg(&Context->Regs->IntStatus, ReadReg(&Context->Regs->IntStatus));

    WriteReg(&Context->Regs->FifoControl,
        HSI2C_RXFIFO_EN | HSI2C_TXFIFO_EN |
        HSI2C_RXFIFO_TRIGGER_LEVEL(trigLevel) |
        HSI2C_TXFIFO_TRIGGER_LEVEL(trigLevel));

    ctrl = ReadReg(&Context->Regs->Control) & ~(HSI2C_RXCHON | HSI2C_TXCHON);
    ctrl |= HSI2C_MASTER | (read ? HSI2C_RXCHON : HSI2C_TXCHON);
    WriteReg(&Context->Regs->Control, ctrl);

    addr = ReadReg(&Context->Regs->Address) & ~HSI2C_SLV_ADDR_MAS(0x3FFu);
    addr |= HSI2C_SLV_ADDR_MAS(Target->Address);
    WriteReg(&Context->Regs->Address, addr);

    autoConf = (totalLen & 0xFFFFu) |
               (read ? HSI2C_READ_WRITE : 0u) |
               (StopAfter ? HSI2C_STOP_AFTER_TRANS : 0u);
    WriteReg(&Context->Regs->AutoConf, autoConf);
    WriteReg(&Context->Regs->AutoConf, autoConf | HSI2C_MASTER_RUN);
    WriteReg(&Context->Regs->IntEnable, HSI2C_INT_TRANSFER_DONE);

    deadline = KeQueryInterruptTime() + HSI2C_TRANSFER_TIMEOUT_100NS;

    while (processed < totalLen)
    {
        if (WdfRequestIsCanceled((WDFREQUEST)Request))
        {
            return STATUS_CANCELLED;
        }

        status = CheckTransferError(Context);
        if (!NT_SUCCESS(status))
        {
            return status;
        }

        while (Mdl && mdlOffset >= MmGetMdlByteCount(Mdl))
        {
            mdlOffset -= MmGetMdlByteCount(Mdl);
            Mdl = Mdl->Next;
            buffer = NULL;
        }

        if (!Mdl)
        {
            return STATUS_INVALID_BUFFER_SIZE;
        }

        if (!buffer)
        {
            buffer = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority | MdlMappingNoExecute);
            if (!buffer)
            {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
        }

        if (read)
        {
            if (!(ReadReg(&Context->Regs->FifoStatus) & HSI2C_RX_FIFO_EMPTY))
            {
                buffer[mdlOffset] = (UCHAR)ReadReg(&Context->Regs->RxData);
                ++mdlOffset;
                ++processed;
                ++(*Information);
                continue;
            }
        }
        else
        {
            if ((ReadReg(&Context->Regs->FifoStatus) & HSI2C_TX_FIFO_LVL_MASK) < HSI2C_EXYNOS_FIFO_SIZE)
            {
                WriteReg(&Context->Regs->TxData, buffer[mdlOffset]);
                ++mdlOffset;
                ++processed;
                ++(*Information);
                continue;
            }
        }

        if (KeQueryInterruptTime() >= deadline)
        {
            return STATUS_IO_TIMEOUT;
        }

        PollPause(&fastPolls);
    }

    for (;;)
    {
        ULONG intStat = ReadReg(&Context->Regs->IntStatus);
        ULONG fifoStat = ReadReg(&Context->Regs->FifoStatus);

        if (WdfRequestIsCanceled((WDFREQUEST)Request))
        {
            return STATUS_CANCELLED;
        }

        status = CheckTransferError(Context);
        if (!NT_SUCCESS(status))
        {
            return status;
        }

        if ((intStat & HSI2C_INT_TRANSFER_DONE) &&
            (read || (fifoStat & HSI2C_TX_FIFO_EMPTY)))
        {
            WriteReg(&Context->Regs->IntStatus, intStat);
            break;
        }

        if (KeQueryInterruptTime() >= deadline)
        {
            return STATUS_IO_TIMEOUT;
        }

        PollPause(&fastPolls);
    }

    return STATUS_SUCCESS;
}

static VOID
Execute(WDFDEVICE Device, SPBTARGET Target, SPBREQUEST Request, ULONG Count)
{
    DEVICE_CONTEXT *context = DeviceContext(Device);
    TARGET_CONTEXT *target = TargetContext(Target);
    SPB_REQUEST_PARAMETERS parameters;
    SPB_TRANSFER_DESCRIPTOR descriptor;
    PMDL mdl;
    ULONG index;
    ULONG_PTR information = 0;
    NTSTATUS status = STATUS_SUCCESS;

    SPB_REQUEST_PARAMETERS_INIT(&parameters);
    SpbRequestGetParameters(Request, &parameters);

    if (!Count || Count > HSI2C_MAX_SEQUENCE_TRANSFERS)
    {
        status = STATUS_INVALID_PARAMETER;
    }

    for (index = 0; NT_SUCCESS(status) && index < Count; ++index)
    {
        SPB_TRANSFER_DESCRIPTOR_INIT(&descriptor);
        SpbRequestGetTransferParameters(Request, index, &descriptor, &mdl);

        if (!descriptor.TransferLength || descriptor.TransferLength > HSI2C_MAX_TRANSFER_LENGTH ||
            descriptor.DelayInUs > HSI2C_MAX_DELAY_US ||
            (descriptor.Direction != SpbTransferDirectionFromDevice &&
             descriptor.Direction != SpbTransferDirectionToDevice))
        {
            status = STATUS_NOT_SUPPORTED;
        }
    }

    for (index = 0; NT_SUCCESS(status) && index < Count; ++index)
    {
        BOOLEAN isLastInTransfer = (index + 1 == Count) &&
            (parameters.Position == SpbRequestSequencePositionSingle ||
             parameters.Position == SpbRequestSequencePositionLast);

        SPB_TRANSFER_DESCRIPTOR_INIT(&descriptor);
        SpbRequestGetTransferParameters(Request, index, &descriptor, &mdl);
        status = TransferMessage(context, target, Request, &descriptor, mdl, isLastInTransfer, &information);
    }

    if (!NT_SUCCESS(status))
    {
        LogDword(WdfDeviceGetDriver(Device), L"ErrIntStat", ReadReg(&context->Regs->IntStatus));
        LogDword(WdfDeviceGetDriver(Device), L"ErrTransStat", ReadReg(&context->Regs->TransStatus));
        LogDword(WdfDeviceGetDriver(Device), L"ErrFifoStat", ReadReg(&context->Regs->FifoStatus));
        ResetController(context, target->Speed);
    }

    context->XferCount++;
    LogDword(WdfDeviceGetDriver(Device), L"XferCount", context->XferCount);
    LogDword(WdfDeviceGetDriver(Device), L"LastAddr", target->Address);
    LogDword(WdfDeviceGetDriver(Device), L"LastXferStatus", (ULONG)status);
    LogDword(WdfDeviceGetDriver(Device), L"LastXferInfo", (ULONG)information);

    WdfRequestSetInformation((WDFREQUEST)Request, information);
    SpbRequestComplete(Request, status);
}

VOID
Read(WDFDEVICE Device, SPBTARGET Target, SPBREQUEST Request, size_t Length)
{
    UNREFERENCED_PARAMETER(Length);
    Execute(Device, Target, Request, 1);
}

VOID
Write(WDFDEVICE Device, SPBTARGET Target, SPBREQUEST Request, size_t Length)
{
    UNREFERENCED_PARAMETER(Length);
    Execute(Device, Target, Request, 1);
}

VOID
Sequence(WDFDEVICE Device, SPBTARGET Target, SPBREQUEST Request, ULONG Count)
{
    Execute(Device, Target, Request, Count);
}

VOID
ControllerLock(WDFDEVICE Device, SPBTARGET Target, SPBREQUEST Request)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Target);
    SpbRequestComplete(Request, STATUS_SUCCESS);
}

VOID
ControllerUnlock(WDFDEVICE Device, SPBTARGET Target, SPBREQUEST Request)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Target);
    SpbRequestComplete(Request, STATUS_SUCCESS);
}

NTSTATUS
TargetConnect(WDFDEVICE Device, SPBTARGET Target)
{
    SPB_CONNECTION_PARAMETERS parameters;
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER properties;
    I2C_CONNECTION connection;
    TARGET_CONTEXT *context = TargetContext(Target);

    UNREFERENCED_PARAMETER(Device);

    SPB_CONNECTION_PARAMETERS_INIT(&parameters);
    SpbTargetGetConnectionParameters(Target, &parameters);
    properties = parameters.ConnectionParameters;

    if (!properties || properties->PropertiesLength < sizeof(connection))
    {
        return STATUS_INVALID_PARAMETER;
    }

    RtlCopyMemory(&connection, properties->ConnectionProperties, sizeof(connection));

    if (connection.Header.SerialBusType != I2C_SERIAL_BUS_TYPE ||
        (connection.Header.TypeSpecificFlags & I2C_FLAG_10BIT_ADDRESS) ||
        (connection.Header.GeneralFlags & SERIAL_BUS_FLAG_SLAVE_MODE) ||
        connection.Address > HSI2C_MAX_7BIT_ADDRESS ||
        connection.Speed < HSI2C_MIN_SPEED_HZ ||
        connection.Speed > HSI2C_MAX_SPEED_HZ)
    {
        return STATUS_NOT_SUPPORTED;
    }

    context->Address = connection.Address;
    context->Speed = connection.Speed;

    return STATUS_SUCCESS;
}

NTSTATUS
PrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    DEVICE_CONTEXT *context = DeviceContext(Device);
    WDFDRIVER drv = WdfDeviceGetDriver(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR mem0 = NULL;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR mem1 = NULL;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR resource;
    ULONG index;
    ULONG memCnt = 0;
    ULONG interrupts = 0;

    UNREFERENCED_PARAMETER(Raw);

    for (index = 0; index < WdfCmResourceListGetCount(Translated); ++index)
    {
        resource = WdfCmResourceListGetDescriptor(Translated, index);
        if (!resource)
        {
            LogDword(drv, L"Stage", 0xE1);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }

        if (resource->Type == CmResourceTypeMemory)
        {
            ++memCnt;
            if (!mem0)
            {
                mem0 = resource;
            }
            else if (!mem1)
            {
                mem1 = resource;
            }
            else
            {
                LogDword(drv, L"Stage", 0xE2);
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
        }
        else if (resource->Type == CmResourceTypeInterrupt)
        {
            ++interrupts;
        }
    }

    LogDword(drv, L"MemCnt", memCnt);
    LogDword(drv, L"IntCnt", interrupts);

    if (!mem0 || mem0->u.Memory.Length < sizeof(HSI2C_REGISTERS) || interrupts != 1)
    {
        LogDword(drv, L"Stage", 0xE3);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    context->MapLength = mem0->u.Memory.Length;
    context->Regs = MmMapIoSpaceEx(mem0->u.Memory.Start, context->MapLength, PAGE_READWRITE | PAGE_NOCACHE);
    if (!context->Regs)
    {
        LogDword(drv, L"Stage", 0xE4);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (mem1 && mem1->u.Memory.Length >= sizeof(ULONG))
    {
        context->UsiLength = mem1->u.Memory.Length;
        context->UsiReg = MmMapIoSpaceEx(mem1->u.Memory.Start, context->UsiLength, PAGE_READWRITE | PAGE_NOCACHE);
        if (!context->UsiReg)
        {
            MmUnmapIoSpace(context->Regs, context->MapLength);
            context->Regs = NULL;
            LogDword(drv, L"Stage", 0xE5);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    LogDword(drv, L"Stage", 3);
    return STATUS_SUCCESS;
}

NTSTATUS
ReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Resources)
{
    DEVICE_CONTEXT *context = DeviceContext(Device);

    UNREFERENCED_PARAMETER(Resources);

    if (context->Regs)
    {
        MmUnmapIoSpace(context->Regs, context->MapLength);
        context->Regs = NULL;
    }

    if (context->UsiReg)
    {
        MmUnmapIoSpace(context->UsiReg, context->UsiLength);
        context->UsiReg = NULL;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
D0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE State)
{
    DEVICE_CONTEXT *context = DeviceContext(Device);
    WDFDRIVER drv = WdfDeviceGetDriver(Device);

    UNREFERENCED_PARAMETER(State);

    ProbeAndFixPlatform(drv);
    ConfigureUsi(context, drv);
    ResetController(context, HSI2C_MAX_SPEED_HZ);
    context->XferCount = 0;
    LogDword(drv, L"XferCount", 0);
    LogDword(drv, L"LastXferStatus", 0);
    LogDword(drv, L"ErrIntStat", 0);
    LogDword(drv, L"ErrTransStat", 0);
    LogDword(drv, L"ErrFifoStat", 0);
    LogDword(drv, L"Stage", 4);
    LogDword(drv, L"HsiCtrl", ReadReg(&context->Regs->Control));
    LogDword(drv, L"HsiConf", ReadReg(&context->Regs->Conf));
    LogDword(drv, L"HsiTimingFs3", ReadReg(&context->Regs->TimingFs3));

    return STATUS_SUCCESS;
}

NTSTATUS
D0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE State)
{
    DEVICE_CONTEXT *context = DeviceContext(Device);

    UNREFERENCED_PARAMETER(State);

    WriteReg(&context->Regs->IntEnable, 0);
    WriteReg(&context->Regs->Control, 0);

    return STATUS_SUCCESS;
}

NTSTATUS
DeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    SPB_CONTROLLER_CONFIG config;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    status = SpbDeviceInitConfig(Init);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = PrepareHardware;
    pnp.EvtDeviceReleaseHardware = ReleaseHardware;
    pnp.EvtDeviceD0Entry = D0Entry;
    pnp.EvtDeviceD0Exit = D0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DEVICE_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&Init, &attributes, &device);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    SPB_CONTROLLER_CONFIG_INIT(&config);
    config.ControllerDispatchType = WdfIoQueueDispatchSequential;
    config.PowerManaged = WdfTrue;
    config.EvtSpbTargetConnect = TargetConnect;
    config.EvtSpbIoRead = Read;
    config.EvtSpbIoWrite = Write;
    config.EvtSpbIoSequence = Sequence;
    config.EvtSpbControllerLock = ControllerLock;
    config.EvtSpbControllerUnlock = ControllerUnlock;
    status = SpbDeviceInitialize(device, &config);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TARGET_CONTEXT);
    SpbControllerSetTargetAttributes(device, &attributes);
    return STATUS_SUCCESS;
}

NTSTATUS
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDFDRIVER drv = NULL;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, DeviceAdd);

    status = WdfDriverCreate(
        DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &drv);
    if (NT_SUCCESS(status) && drv)
    {
        LogDword(drv, L"Stage", 1);
    }
    return status;
}
