#define INITGUID
#include "Miniports.h"

static AUDIO_HW_CTX G_AudioHw;

static NTSTATUS InstallSubdevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PWCHAR Name,
    _In_ REFGUID PortClassId,
    _In_ PUNKNOWN MiniportUnknown,
    _In_ PRESOURCELIST ResourceList,
    _Out_opt_ PUNKNOWN *OutPortUnknown)
{
    PPORT port = NULL;
    NTSTATUS status;

    status = PcNewPort(&port, PortClassId);
    if (!NT_SUCCESS(status)) return status;

    status = port->Init(DeviceObject, Irp, MiniportUnknown, NULL, ResourceList);
    if (NT_SUCCESS(status))
    {
        status = PcRegisterSubdevice(DeviceObject, Name, port);
    }

    if (NT_SUCCESS(status) && OutPortUnknown)
    {
        *OutPortUnknown = port;
        port->AddRef();
    }

    port->Release();
    return status;
}

static NTSTATUS StartDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PRESOURCELIST ResourceList)
{
    PHYSICAL_ADDRESS aboxPa = { 0 }, cmuPa = { 0 };
    ULONG aboxLen = 0, cmuLen = 0;
    LARGE_INTEGER spbId = { 0 };
    BOOLEAN hasSpb = FALSE;
    ULONG i, count = ResourceList->NumberOfEntries();
    PUNKNOWN waveMini = NULL, topoMini = NULL;
    PUNKNOWN wavePort = NULL, topoPort = NULL;
    NTSTATUS status;

    for (i = 0; i < count; ++i)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = ResourceList->FindTranslatedEntry(CmResourceTypeMemory, i);
        if (desc)
        {
            if ((ULONGLONG)desc->u.Memory.Start.QuadPart == EXYNOS_ABOX_PHYS)
            {
                aboxPa = desc->u.Memory.Start;
                aboxLen = desc->u.Memory.Length;
            }
            else if ((ULONGLONG)desc->u.Memory.Start.QuadPart == EXYNOS_CMU_DISPAUD_PHYS)
            {
                cmuPa = desc->u.Memory.Start;
                cmuLen = desc->u.Memory.Length;
            }
        }
    }

    for (i = 0; i < ResourceList->NumberOfEntries(); ++i)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = ResourceList->FindTranslatedEntry(CmResourceTypeConnection, i);
        if (desc &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C)
        {
            spbId.LowPart = desc->u.Connection.IdLowPart;
            spbId.HighPart = desc->u.Connection.IdHighPart;
            hasSpb = TRUE;
            break;
        }
    }

    if (!aboxLen) { aboxPa.QuadPart = (LONGLONG)EXYNOS_ABOX_PHYS; aboxLen = EXYNOS_ABOX_SIZE; }
    if (!cmuLen) { cmuPa.QuadPart = (LONGLONG)EXYNOS_CMU_DISPAUD_PHYS; cmuLen = EXYNOS_CMU_DISPAUD_SIZE; }
    if (!hasSpb) return STATUS_DEVICE_CONFIGURATION_ERROR;

    G_AudioDeviceObject = DeviceObject;
    status = AudioHwInit(&G_AudioHw, aboxPa, aboxLen, cmuPa, cmuLen, spbId);
    if (!NT_SUCCESS(status)) return status;

    status = CreateWaveRTMiniport(&waveMini, &G_AudioHw);
    if (!NT_SUCCESS(status)) goto exit;

    status = CreateTopologyMiniport(&topoMini, &G_AudioHw);
    if (!NT_SUCCESS(status)) goto exit;

    status = InstallSubdevice(DeviceObject, Irp, L"Wave", CLSID_PortWaveRT, waveMini, ResourceList, &wavePort);
    if (!NT_SUCCESS(status)) goto exit;

    status = InstallSubdevice(DeviceObject, Irp, L"Topology", CLSID_PortTopology, topoMini, ResourceList, &topoPort);
    if (!NT_SUCCESS(status)) goto exit;

    status = PcRegisterPhysicalConnection(DeviceObject, wavePort, 1, topoPort, 0);

exit:
    if (wavePort) wavePort->Release();
    if (topoPort) topoPort->Release();
    if (waveMini) waveMini->Release();
    if (topoMini) topoMini->Release();
    if (!NT_SUCCESS(status)) AudioHwCleanup(&G_AudioHw);
    return status;
}

static NTSTATUS AddDevice(_In_ PDRIVER_OBJECT DriverObject, _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    return PcAddAdapterDevice(DriverObject, PhysicalDeviceObject, StartDevice, 2, 0);
}

static NTSTATUS PnpUnloadHandler(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp)
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    if (irpSp->MajorFunction == IRP_MJ_PNP &&
        (irpSp->MinorFunction == IRP_MN_REMOVE_DEVICE || irpSp->MinorFunction == IRP_MN_STOP_DEVICE))
    {
        AudioHwCleanup(&G_AudioHw);
    }
    return PcDispatchIrp(DeviceObject, Irp);
}

extern "C" NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    NTSTATUS status = PcInitializeAdapterDriver(DriverObject, RegistryPath, AddDevice);
    if (NT_SUCCESS(status))
    {
        DriverObject->MajorFunction[IRP_MJ_PNP] = PnpUnloadHandler;
    }
    return status;
}
