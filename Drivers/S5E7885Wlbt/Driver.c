#include <ntddk.h>
#include <wdf.h>
#include "WlbtFw.h"

#define WLBT_SHARED_DRAM_PHYS   0xE9000000ull
#define WLBT_SHARED_DRAM_SIZE   0x00400000u

/* PMU_ALIVE (0x11C80000) WLBT offsets */
#define PMU_WIFI_CTRL_NS        0x0140u
#define PMU_WIFI_CTRL_S         0x0144u
#define PMU_WIFI_STAT           0x0148u
#define PMU_WIFI_DEBUG          0x014Cu
#define PMU_WIFI2AP_MEM_CFG0    0x7300u
#define PMU_WIFI2AP_MEM_CFG1    0x7304u
#define PMU_WIFI2AP_MEM_CFG2    0x7308u
#define PMU_WIFI2AP_MEM_CFG3    0x730Cu
#define PMU_WLBT_BOOT_RST_CFG   0x7330u

#define WIFI_PWRON              (1u << 1)
#define WIFI_RESET_SET          (1u << 2)
#define WIFI_ACTIVE_CLR         (1u << 6)
#define WIFI_START              (1u << 3)

/* Mailbox WLBT offsets */
#define MBOX_MCUCTRL            0x000u
#define MBOX_INTGR0             0x008u
#define MBOX_INTCR0             0x00Cu
#define MBOX_INTMR0             0x010u
#define MBOX_INTSR0             0x014u
#define MBOX_INTMSR0            0x018u
#define MBOX_INTGR1             0x01Cu
#define MBOX_INTCR1             0x020u
#define MBOX_INTMR1             0x024u
#define MBOX_INTSR1             0x028u
#define MBOX_INTMSR1            0x02Cu
#define MBOX_ISSR_BASE          0x080u
#define MBOX_ISSR(r)            (MBOX_ISSR_BASE + (4u * (r)))

#define MXCONF_MAGIC            0x79828486u
#define MBOX2_MAGIC_NUMBER      0xbcdeedcbu

#pragma pack(push, 1)
typedef struct _MXCBUFCONF {
    INT32  buffer_loc;
    UINT32 num_packets;
    UINT32 packet_size;
    INT32  read_index_loc;
    INT32  write_index_loc;
} MXCBUFCONF;

typedef struct _MXSTREAMCONF {
    MXCBUFCONF buf_conf;
    UINT8      read_bit_idx;
    UINT8      write_bit_idx;
    UINT8      pad[2];
} MXSTREAMCONF;

typedef struct _MXTRANSCONF {
    MXSTREAMCONF to_ap;
    MXSTREAMCONF from_ap;
} MXTRANSCONF;

typedef struct _MXCONF {
    UINT32       magic;
    UINT16       major;
    UINT16       minor;
    MXTRANSCONF  mx_trans_conf;
    MXTRANSCONF  mx_trans_conf_gdb_r4;
    MXTRANSCONF  mx_trans_conf_gdb_m4;
    MXSTREAMCONF mxlog_stream_conf;
} MXCONF;

typedef struct _MXMGR_MESSAGE {
    UINT8 channel_id;
    UINT8 payload[7];
} MXMGR_MESSAGE;
#pragma pack(pop)

typedef struct _WLBT_CTX {
    PUCHAR MboxR4Va;
    ULONG  MboxR4Len;
    PUCHAR MboxM4Va;
    ULONG  MboxM4Len;
    PUCHAR PmuVa;
    ULONG  PmuLen;
    PUCHAR DramVa;
} WLBT_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WLBT_CTX, WlbtGetCtx)

static ULONG ReadReg32(volatile VOID *Base, ULONG Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Base + Off));
}

static VOID WriteReg32(volatile VOID *Base, ULONG Off, ULONG Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Base + Off), Val);
}

static VOID WlbtLogDword(_In_ PCWSTR Name, _In_ ULONG Value)
{
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\S5E7885Wlbt\\Parameters");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&valName, Name);
        ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(hKey);
    }
}

static VOID FlushDramCache(PVOID Va, ULONG Len, BOOLEAN ReadFromDevice)
{
    PMDL mdl = IoAllocateMdl(Va, Len, FALSE, FALSE, NULL);
    if (mdl) {
        MmBuildMdlForNonPagedPool(mdl);
        KeFlushIoBuffers(mdl, ReadFromDevice, TRUE);
        IoFreeMdl(mdl);
    }
}

static VOID InitMbox(PUCHAR MboxVa)
{
    ULONG i;
    for (i = 0; i < 8u; ++i)
        WriteReg32(MboxVa, MBOX_ISSR(i), 0u);
    WriteReg32(MboxVa, MBOX_INTMR0, 0xFFFF0000u);
    WriteReg32(MboxVa, MBOX_INTMR1, 0x0000FFFFu);
    WriteReg32(MboxVa, MBOX_INTCR0, 0xFFFF0000u);
    WriteReg32(MboxVa, MBOX_INTCR1, 0x0000FFFFu);
}

static NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    WLBT_CTX *ctx = WlbtGetCtx(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG memIdx = 0, i;
    PHYSICAL_ADDRESS dramPa = {0};

    UNREFERENCED_PARAMETER(ResourcesRaw);
    RtlZeroMemory(ctx, sizeof(*ctx));
    WlbtLogDword(L"WlbtPrepEnter", 1u);

    for (i = 0; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory) {
            PUCHAR va = (PUCHAR)MmMapIoSpace(desc->u.Memory.Start, desc->u.Memory.Length, MmNonCached);
            if (!va) {
                WlbtLogDword(L"WlbtMapErrIdx", memIdx);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            if (memIdx == 0) { ctx->MboxR4Va = va; ctx->MboxR4Len = desc->u.Memory.Length; }
            else if (memIdx == 1) { ctx->MboxM4Va = va; ctx->MboxM4Len = desc->u.Memory.Length; }
            else if (memIdx == 2) { ctx->PmuVa = va; ctx->PmuLen = desc->u.Memory.Length; }
            else { MmUnmapIoSpace(va, desc->u.Memory.Length); }
            memIdx++;
        }
    }

    WlbtLogDword(L"WlbtMemCount", memIdx);
    if (!ctx->MboxR4Va || !ctx->MboxM4Va || !ctx->PmuVa)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    dramPa.QuadPart = (LONGLONG)WLBT_SHARED_DRAM_PHYS;
    ctx->DramVa = (PUCHAR)MmMapIoSpace(dramPa, WLBT_SHARED_DRAM_SIZE, MmCached);
    if (!ctx->DramVa)
        ctx->DramVa = (PUCHAR)MmMapIoSpace(dramPa, WLBT_SHARED_DRAM_SIZE, MmWriteCombined);
    if (!ctx->DramVa)
        ctx->DramVa = (PUCHAR)MmMapIoSpace(dramPa, WLBT_SHARED_DRAM_SIZE, MmNonCached);
    if (!ctx->DramVa) {
        WlbtLogDword(L"WlbtDramMapFail", 1u);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Log TZASC SMC result written by PlatformSec.c at 0xE9000000 */
    WlbtLogDword(L"WlbtTzascSmcRet", *(volatile ULONG *)ctx->DramVa);

    /* Hold WLBT in reset before loading firmware */
    WriteReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS, ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS) | WIFI_RESET_SET);
    WriteReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS, ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS) | WIFI_ACTIVE_CLR);

    /* Zero shared DRAM and copy mx140.bin */
    RtlZeroMemory(ctx->DramVa, WLBT_SHARED_DRAM_SIZE);
    RtlCopyMemory(ctx->DramVa, g_WlbtMx140, WLBT_MX140_SIZE);

    {
        ULONG magic = *(volatile ULONG *)(ctx->DramVa + 8);
        ULONG rtLen = *(volatile ULONG *)(ctx->DramVa + 36);
        ULONG entry = *(volatile ULONG *)(ctx->DramVa + 40);
        ULONG heapOff = (rtLen + 63u) & ~63u;
        MXCONF *mxconf = (MXCONF *)(ctx->DramVa + heapOff);
        ULONG toApBufOff = heapOff + 256u;
        ULONG fromApBufOff = heapOff + 256u + 512u;
        volatile UINT32 *toApRd = (volatile UINT32 *)(ctx->DramVa + heapOff + 1280u);
        volatile UINT32 *toApWr = (volatile UINT32 *)(ctx->DramVa + heapOff + 1284u);
        volatile UINT32 *fromApRd = (volatile UINT32 *)(ctx->DramVa + heapOff + 1288u);
        volatile UINT32 *fromApWr = (volatile UINT32 *)(ctx->DramVa + heapOff + 1292u);
        ULONG intr = 0, wrIdx = 0;

        WlbtLogDword(L"WlbtFwMagic", magic);
        WlbtLogDword(L"WlbtFwRtLen", rtLen);
        WlbtLogDword(L"WlbtFwEntry", entry);

        if (magic != 0x66786D73u /* 'smxf' */ || heapOff + 2048u >= WLBT_SHARED_DRAM_SIZE) {
            WlbtLogDword(L"WlbtBootStage", 0xE001u);
            return STATUS_SUCCESS;
        }

        RtlFillMemory(ctx->DramVa + toApBufOff, 512u, 0xFF);
        RtlZeroMemory(ctx->DramVa + fromApBufOff, 512u);
        *toApRd = 0; *toApWr = 0; *fromApRd = 0; *fromApWr = 0;

        RtlZeroMemory(mxconf, sizeof(*mxconf));
        mxconf->magic = MXCONF_MAGIC;
        mxconf->major = 0;
        mxconf->minor = 1;

        mxconf->mx_trans_conf.to_ap.buf_conf.buffer_loc = (INT32)toApBufOff;
        mxconf->mx_trans_conf.to_ap.buf_conf.num_packets = 64u;
        mxconf->mx_trans_conf.to_ap.buf_conf.packet_size = 8u;
        mxconf->mx_trans_conf.to_ap.buf_conf.read_index_loc = (INT32)(heapOff + 1280u);
        mxconf->mx_trans_conf.to_ap.buf_conf.write_index_loc = (INT32)(heapOff + 1284u);
        mxconf->mx_trans_conf.to_ap.read_bit_idx = 1;
        mxconf->mx_trans_conf.to_ap.write_bit_idx = 2;

        mxconf->mx_trans_conf.from_ap.buf_conf.buffer_loc = (INT32)fromApBufOff;
        mxconf->mx_trans_conf.from_ap.buf_conf.num_packets = 64u;
        mxconf->mx_trans_conf.from_ap.buf_conf.packet_size = 8u;
        mxconf->mx_trans_conf.from_ap.buf_conf.read_index_loc = (INT32)(heapOff + 1288u);
        mxconf->mx_trans_conf.from_ap.buf_conf.write_index_loc = (INT32)(heapOff + 1292u);
        mxconf->mx_trans_conf.from_ap.read_bit_idx = 2;
        mxconf->mx_trans_conf.from_ap.write_bit_idx = 1;

        KeMemoryBarrier();
        FlushDramCache(ctx->DramVa, WLBT_SHARED_DRAM_SIZE, FALSE);

        InitMbox(ctx->MboxR4Va);
        InitMbox(ctx->MboxM4Va);
        WriteReg32(ctx->MboxR4Va, MBOX_INTMR0, 0xFFFF0000u & ~(1u << (16u + 2u)));

        WriteReg32(ctx->MboxR4Va, MBOX_ISSR(0), entry);
        WriteReg32(ctx->MboxR4Va, MBOX_ISSR(1), heapOff);
        KeMemoryBarrier();
        FlushDramCache(ctx->DramVa, WLBT_SHARED_DRAM_SIZE, FALSE);
        WriteReg32(ctx->MboxR4Va, MBOX_ISSR(2), MBOX2_MAGIC_NUMBER);
        WriteReg32(ctx->MboxR4Va, MBOX_ISSR(3), 0u);

        /* Program PMU memory windows & release WLBT reset */
        WriteReg32(ctx->PmuVa, PMU_WLBT_BOOT_RST_CFG, 0x00000u);
        WriteReg32(ctx->PmuVa, PMU_WIFI2AP_MEM_CFG1, (ULONG)((WLBT_SHARED_DRAM_PHYS & 0xFFFFFC000ull) >> 12));
        WriteReg32(ctx->PmuVa, PMU_WIFI2AP_MEM_CFG0, WLBT_SHARED_DRAM_SIZE >> 12);
        WriteReg32(ctx->PmuVa, PMU_WIFI2AP_MEM_CFG3, 0u);
        WriteReg32(ctx->PmuVa, PMU_WIFI2AP_MEM_CFG2, 0u);

        WriteReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS, ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS) | WIFI_PWRON);
        KeStallExecutionProcessor(100);
        WriteReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS, ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS) & ~WIFI_RESET_SET);
        KeStallExecutionProcessor(100);
        WriteReg32(ctx->PmuVa, PMU_WIFI_CTRL_S, ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_S) | WIFI_START);

        for (i = 0; i < 1000u; ++i) {
            intr = ReadReg32(ctx->MboxR4Va, MBOX_INTSR0);
            FlushDramCache(ctx->DramVa + heapOff, 2048u, TRUE);
            wrIdx = *toApWr;
            if (wrIdx != 0 || (intr & 0xFFFF0000u) != 0)
                break;
            KeStallExecutionProcessor(1000);
        }

        WlbtLogDword(L"WlbtWifiCtrlNs", ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS));
        WlbtLogDword(L"WlbtWifiCtrlS", ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_S));
        WlbtLogDword(L"WlbtWifiStat", ReadReg32(ctx->PmuVa, PMU_WIFI_STAT));
        WlbtLogDword(L"WlbtWifiDebug", ReadReg32(ctx->PmuVa, PMU_WIFI_DEBUG));
        WlbtLogDword(L"WlbtCentSeqSts", ReadReg32(ctx->PmuVa, 0x0384u));
        WlbtLogDword(L"WlbtR4Intsr0", intr);
        WlbtLogDword(L"WlbtToApWrIdx", wrIdx);
        WlbtLogDword(L"WlbtIssr0After", ReadReg32(ctx->MboxR4Va, MBOX_ISSR(0)));
        WlbtLogDword(L"WlbtIssr1After", ReadReg32(ctx->MboxR4Va, MBOX_ISSR(1)));
        if (wrIdx > 0) {
            MXMGR_MESSAGE *msg = (MXMGR_MESSAGE *)(ctx->DramVa + toApBufOff);
            ULONG arg0 = 0;
            RtlCopyMemory(&arg0, &msg->payload[1], sizeof(arg0));
            WlbtLogDword(L"WlbtStartChanMsg", ((ULONG)msg->channel_id << 8) | msg->payload[0]);
            WlbtLogDword(L"WlbtRfHwVer", arg0);
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    WLBT_CTX *ctx = WlbtGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    if (ctx->PmuVa) {
        WriteReg32(ctx->PmuVa, PMU_WIFI_CTRL_S, ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_S) & ~WIFI_START);
        WriteReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS, ReadReg32(ctx->PmuVa, PMU_WIFI_CTRL_NS) | WIFI_RESET_SET);
    }
    if (ctx->DramVa) { MmUnmapIoSpace(ctx->DramVa, WLBT_SHARED_DRAM_SIZE); ctx->DramVa = NULL; }
    if (ctx->MboxR4Va) { MmUnmapIoSpace(ctx->MboxR4Va, ctx->MboxR4Len); ctx->MboxR4Va = NULL; }
    if (ctx->MboxM4Va) { MmUnmapIoSpace(ctx->MboxM4Va, ctx->MboxM4Len); ctx->MboxM4Va = NULL; }
    if (ctx->PmuVa) { MmUnmapIoSpace(ctx->PmuVa, ctx->PmuLen); ctx->PmuVa = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE device;
    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, WLBT_CTX);
    return WdfDeviceCreate(&DeviceInit, &attrs, &device);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
