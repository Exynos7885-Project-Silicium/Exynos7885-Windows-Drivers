#include "Miniports.h"

/* ============================================================================
 * WaveRT Pin / Format Descriptor (48 kHz, 16-bit, Stereo)
 * ============================================================================ */

static KSDATARANGE_AUDIO G_WaveDataRanges[] =
{
    {
        {
            sizeof(KSDATARANGE_AUDIO),
            0,
            0,
            0,
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
        },
        2,      /* MaximumChannels */
        16,     /* MinimumBitsPerSample */
        16,     /* MaximumBitsPerSample */
        48000,  /* MinimumSampleFrequency */
        48000   /* MaximumSampleFrequency */
    }
};

static PKSDATARANGE G_WavePinDataRangePtrs[] =
{
    (PKSDATARANGE)&G_WaveDataRanges[0]
};

static KSDATARANGE G_BridgeDataRanges[] =
{
    {
        sizeof(KSDATARANGE),
        0,
        0,
        0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
    }
};

static PKSDATARANGE G_BridgePinDataRangePtrs[] =
{
    (PKSDATARANGE)&G_BridgeDataRanges[0]
};

static PCPIN_DESCRIPTOR G_WavePins[] =
{
    /* Pin 0: Wave Host Sink */
    {
        1, 1, 0,
        NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(G_WavePinDataRangePtrs),
            G_WavePinDataRangePtrs,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    /* Pin 1: Wave Bridge Out -> Topology */
    {
        0, 0, 0,
        NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(G_BridgePinDataRangePtrs),
            G_BridgePinDataRangePtrs,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    }
};

static PCNODE_DESCRIPTOR G_WaveNodes[] =
{
    {
        0,
        NULL,
        &KSNODETYPE_DAC,
        NULL
    }
};

static PCCONNECTION_DESCRIPTOR G_WaveConnections[] =
{
    { PCFILTER_NODE, 0, 0, 1 },
    { 0, 0, PCFILTER_NODE, 1 }
};

static PCFILTER_DESCRIPTOR G_WaveFilterDescriptor =
{
    0,
    NULL,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(G_WavePins),
    G_WavePins,
    sizeof(PCNODE_DESCRIPTOR),
    SIZEOF_ARRAY(G_WaveNodes),
    G_WaveNodes,
    SIZEOF_ARRAY(G_WaveConnections),
    G_WaveConnections,
    0,
    NULL
};

/* ============================================================================
 * WaveRT Stream
 * ============================================================================ */

static VOID FillSineDiag(_Out_writes_bytes_(ByteLen) PVOID Buffer, _In_ ULONG ByteLen);

class CMiniportWaveRTStream :
    public IMiniportWaveRTStreamNotification,
    public CUnknown
{
private:
    AUDIO_HW_CTX *m_Hw;
    PVOID m_Buffer;
    PHYSICAL_ADDRESS m_PhysAddr;
    ULONG m_BufferSize;
    ULONG m_NotificationCount;
    PKEVENT m_NotificationEvent;
    KSSTATE m_State;
    KTIMER m_Timer;
    KDPC m_Dpc;
    BOOLEAN m_TimerActive;
    LARGE_INTEGER m_StartQpc;
    LARGE_INTEGER m_QpcFreq;
    BOOLEAN m_HwPosSeen;
    ULONG m_NonZeroSample;
    ULONG m_DpcCount;
    BOOLEAN m_DiagLogged;

    static KDEFERRED_ROUTINE DpcRoutine;
    static IO_WORKITEM_ROUTINE DiagWorkItem;

public:
    DECLARE_STD_UNKNOWN();
    CMiniportWaveRTStream(PUNKNOWN UnknownOuter, AUDIO_HW_CTX *Hw)
        : CUnknown(UnknownOuter)
        , m_Hw(Hw)
        , m_Buffer(NULL)
        , m_BufferSize(0)
        , m_NotificationCount(0)
        , m_NotificationEvent(NULL)
        , m_State(KSSTATE_STOP)
        , m_TimerActive(FALSE)
        , m_HwPosSeen(FALSE)
        , m_NonZeroSample(0)
        , m_DpcCount(0)
        , m_DiagLogged(FALSE)
    {
        m_PhysAddr.QuadPart = 0;
        m_StartQpc.QuadPart = 0;
        m_QpcFreq.QuadPart = 0;
        KeInitializeTimer(&m_Timer);
        KeInitializeDpc(&m_Dpc, DpcRoutine, this);
    }

    ~CMiniportWaveRTStream()
    {
        SetState(KSSTATE_STOP);
        if (m_Buffer)
        {
            MmFreeContiguousMemorySpecifyCache(m_Buffer, m_BufferSize, MmNonCached);
            m_Buffer = NULL;
        }
    }

    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(
        _In_ ULONG RequestedSize,
        _Out_ PMDL *AudioBufferMdl,
        _Out_ ULONG *ActualSize,
        _Out_ ULONG *OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE *CacheType)
    {
        PHYSICAL_ADDRESS low = { 0 }, high = { 0 }, boundary = { 0 };
        ULONG allocSize;
        PMDL mdl;

        if (m_Buffer)
        {
            MmFreeContiguousMemorySpecifyCache(m_Buffer, m_BufferSize, MmNonCached);
            m_Buffer = NULL;
        }

        allocSize = (RequestedSize + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
        if (allocSize < 16384u) allocSize = 16384u;
        if (allocSize > 65536u) allocSize = 65536u;

        high.QuadPart = 0xBFFFFFFFll;
        m_Buffer = MmAllocateContiguousMemorySpecifyCache(
            allocSize, low, high, boundary, MmNonCached);
        if (!m_Buffer) return STATUS_INSUFFICIENT_RESOURCES;

        RtlZeroMemory(m_Buffer, allocSize);
        m_PhysAddr = MmGetPhysicalAddress(m_Buffer);
        m_BufferSize = allocSize;

        mdl = IoAllocateMdl(m_Buffer, allocSize, FALSE, FALSE, NULL);
        if (!mdl)
        {
            MmFreeContiguousMemorySpecifyCache(m_Buffer, m_BufferSize, MmNonCached);
            m_Buffer = NULL;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        MmBuildMdlForNonPagedPool(mdl);

        *AudioBufferMdl = mdl;
        *ActualSize = allocSize;
        *OffsetFromFirstPage = 0;
        *CacheType = MmNonCached;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(VOID) FreeAudioBuffer(_In_opt_ PMDL AudioBufferMdl, _In_ ULONG BufferSize)
    {
        UNREFERENCED_PARAMETER(BufferSize);
        if (AudioBufferMdl) IoFreeMdl(AudioBufferMdl);
        if (m_Buffer)
        {
            MmFreeContiguousMemorySpecifyCache(m_Buffer, m_BufferSize, MmNonCached);
            m_Buffer = NULL;
            m_BufferSize = 0;
        }
    }

    STDMETHODIMP_(NTSTATUS) AllocateBufferWithNotification(
        _In_ ULONG NotificationCount,
        _In_ ULONG RequestedSize,
        _Out_ PMDL *AudioBufferMdl,
        _Out_ ULONG *ActualSize,
        _Out_ ULONG *OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE *CacheType)
    {
        m_NotificationCount = NotificationCount ? NotificationCount : 2u;
        return AllocateAudioBuffer(RequestedSize, AudioBufferMdl, ActualSize, OffsetFromFirstPage, CacheType);
    }

    STDMETHODIMP_(VOID) FreeBufferWithNotification(_In_ PMDL AudioBufferMdl, _In_ ULONG BufferSize)
    {
        m_NotificationEvent = NULL;
        m_NotificationCount = 0;
        FreeAudioBuffer(AudioBufferMdl, BufferSize);
    }

    STDMETHODIMP_(NTSTATUS) RegisterNotificationEvent(_In_ PKEVENT NotificationEvent)
    {
        m_NotificationEvent = NotificationEvent;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) UnregisterNotificationEvent(_In_ PKEVENT NotificationEvent)
    {
        if (m_NotificationEvent == NotificationEvent) m_NotificationEvent = NULL;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(VOID) GetHWLatency(_Out_ KSRTAUDIO_HWLATENCY *hwLatency)
    {
        hwLatency->FifoSize = 128;
        hwLatency->ChipsetDelay = 0;
        hwLatency->CodecDelay = 0;
    }

    STDMETHODIMP_(NTSTATUS) GetPositionRegister(_Out_ KSRTAUDIO_HWREGISTER *Register)
    {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_NOT_SUPPORTED;
    }

    STDMETHODIMP_(NTSTATUS) GetClockRegister(_Out_ KSRTAUDIO_HWREGISTER *Register)
    {
        UNREFERENCED_PARAMETER(Register);
        return STATUS_NOT_SUPPORTED;
    }

    STDMETHODIMP_(NTSTATUS) GetPosition(_Out_ PKSAUDIO_POSITION Position)
    {
        ULONG pos = 0;
        if (m_State == KSSTATE_RUN && m_BufferSize)
        {
            ULONG hwPos = AudioHwGetRdmaPos(m_Hw, m_BufferSize);
            if (hwPos != 0)
            {
                m_HwPosSeen = TRUE;
            }
            if (m_HwPosSeen)
            {
                pos = hwPos;
            }
            else if (m_QpcFreq.QuadPart > 0)
            {
                LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
                ULONGLONG ticks = (ULONGLONG)(now.QuadPart - m_StartQpc.QuadPart);
                ULONGLONG bytes = (ticks * 192000ull) / (ULONGLONG)m_QpcFreq.QuadPart;
                pos = (ULONG)(bytes % m_BufferSize) & ~3u;
            }
        }
        Position->PlayOffset = pos;
        Position->WriteOffset = pos;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) SetFormat(_In_ PKSDATAFORMAT DataFormat)
    {
        UNREFERENCED_PARAMETER(DataFormat);
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) SetState(_In_ KSSTATE State)
    {
        if (State == m_State) return STATUS_SUCCESS;

        if (State == KSSTATE_RUN)
        {
            static ULONG s_RunCount = 0;
            ULONG periodBytes = m_BufferSize / (m_NotificationCount ? m_NotificationCount : 2u);
            ULONG periodMs = (periodBytes * 1000u) / 192000u;
            LARGE_INTEGER due;

            if (periodMs < 5u) periodMs = 5u;
            if (periodMs > 50u) periodMs = 50u;

            AudioHwLogDword(L"Stage2RunCount", ++s_RunCount);
            m_HwPosSeen = FALSE;
            m_NonZeroSample = 0;
            m_DpcCount = 0;
            m_DiagLogged = FALSE;
            ExSetTimerResolution(10000, TRUE);
            if (m_Buffer && m_BufferSize) FillSineDiag(m_Buffer, m_BufferSize);
            AudioHwStartStream(m_Hw, m_PhysAddr.LowPart, m_BufferSize, periodBytes);
            m_StartQpc = KeQueryPerformanceCounter(&m_QpcFreq);
            due.QuadPart = -(LONGLONG)periodMs * 10000ll;
            m_TimerActive = TRUE;
            KeSetTimerEx(&m_Timer, due, (LONG)periodMs, &m_Dpc);
        }
        else if (m_State == KSSTATE_RUN)
        {
            if (m_TimerActive)
            {
                KeCancelTimer(&m_Timer);
                KeFlushQueuedDpcs();
                m_TimerActive = FALSE;
            }
            if (m_Buffer && m_BufferSize >= 4u && m_NonZeroSample == 0u)
            {
                PULONG p = (PULONG)m_Buffer;
                ULONG count = m_BufferSize / 4u;
                for (ULONG k = 0; k < count; ++k)
                {
                    if (p[k] != 0u) { m_NonZeroSample = p[k]; break; }
                }
            }
            AudioHwLogDword(L"Stage2SampleNonZero", m_NonZeroSample);
            AudioHwStopStream(m_Hw);
            ExSetTimerResolution(0, FALSE);
        }

        m_State = State;
        return STATUS_SUCCESS;
    }
};

static VOID FillSineDiag(_Out_writes_bytes_(ByteLen) PVOID Buffer, _In_ ULONG ByteLen)
{
    static const SHORT kSine64[64] = {
        0, 1567, 3120, 4642, 6120, 7539, 8885, 10146,
        11309, 12363, 13298, 14105, 14776, 15305, 15686, 15916,
        16000, 15916, 15686, 15305, 14776, 14105, 13298, 12363,
        11309, 10146, 8885, 7539, 6120, 4642, 3120, 1567,
        0, -1567, -3120, -4642, -6120, -7539, -8885, -10146,
        -11309, -12363, -13298, -14105, -14776, -15305, -15686, -15916,
        -16000, -15916, -15686, -15305, -14776, -14105, -13298, -12363,
        -11309, -10146, -8885, -7539, -6120, -4642, -3120, -1567
    };
    SHORT *s = (SHORT *)Buffer;
    ULONG frames = ByteLen / 4u;
    for (ULONG i = 0; i < frames; ++i)
    {
        SHORT v = kSine64[i & 63u];
        s[i * 2u] = v;
        s[i * 2u + 1u] = v;
    }
}

typedef struct _DIAG_WI_CTX {
    PIO_WORKITEM WorkItem;
    CMiniportWaveRTStream *Stream;
} DIAG_WI_CTX;

VOID CMiniportWaveRTStream::DiagWorkItem(_In_ PDEVICE_OBJECT DeviceObject, _In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    DIAG_WI_CTX *ctx = (DIAG_WI_CTX *)Context;
    if (ctx)
    {
        CMiniportWaveRTStream *s = ctx->Stream;
        if (s && s->m_Hw)
        {
            AudioHwLogDword(L"Stage2DpcSample", s->m_NonZeroSample);
            AudioHwLogDword(L"Stage2DpcCount", s->m_DpcCount);
            AudioHwLogDword(L"Stage2DpcRdmaSts", AudioHwReadReg(s->m_Hw, ABOX_RDMA0_STATUS));
            AudioHwLogDword(L"Stage2DpcUaifSts", AudioHwReadReg(s->m_Hw, ABOX_UAIF3_STATUS));
            AudioHwLogDword(L"Stage2AmpVol", s->m_Hw->AmpVolumeReg);
            AudioHwLogDword(L"Stage2AmpMute", s->m_Hw->AmpMuted ? 1u : 0u);
        }
        if (s) s->Release();
        if (ctx->WorkItem) IoFreeWorkItem(ctx->WorkItem);
        ExFreePoolWithTag(ctx, S5E7885_POOL_TAG);
    }
}

VOID CMiniportWaveRTStream::DpcRoutine(
    _In_ PKDPC Dpc, _In_opt_ PVOID DeferredContext, _In_opt_ PVOID SystemArgument1, _In_opt_ PVOID SystemArgument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    CMiniportWaveRTStream *stream = (CMiniportWaveRTStream *)DeferredContext;
    if (stream && stream->m_TimerActive)
    {
        stream->m_DpcCount++;
        if (stream->m_Buffer && stream->m_BufferSize >= 4u && stream->m_NonZeroSample == 0u)
        {
            PULONG p = (PULONG)stream->m_Buffer;
            ULONG count = stream->m_BufferSize / 4u;
            for (ULONG k = 0; k < count; ++k)
            {
                if (p[k] != 0u) { stream->m_NonZeroSample = p[k]; break; }
            }
        }
        if (!stream->m_DiagLogged && G_AudioDeviceObject &&
            (stream->m_NonZeroSample != 0u || stream->m_DpcCount == 15u))
        {
            PIO_WORKITEM wi = IoAllocateWorkItem(G_AudioDeviceObject);
            DIAG_WI_CTX *ctx = (DIAG_WI_CTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(DIAG_WI_CTX), S5E7885_POOL_TAG);
            if (wi && ctx)
            {
                stream->m_DiagLogged = TRUE;
                stream->AddRef();
                ctx->WorkItem = wi;
                ctx->Stream = stream;
                IoQueueWorkItem(wi, DiagWorkItem, DelayedWorkQueue, ctx);
            }
            else
            {
                if (wi) IoFreeWorkItem(wi);
                if (ctx) ExFreePoolWithTag(ctx, S5E7885_POOL_TAG);
            }
        }
        if (stream->m_Buffer && stream->m_BufferSize)
        {
            FillSineDiag(stream->m_Buffer, stream->m_BufferSize);
        }
        if (stream->m_NotificationEvent)
        {
            KeSetEvent(stream->m_NotificationEvent, 0, FALSE);
        }
    }
}

STDMETHODIMP CMiniportWaveRTStream::NonDelegatingQueryInterface(_In_ REFIID Interface, _COM_Outptr_ PVOID *Object)
{
    if (IsEqualGUIDAligned(Interface, IID_IUnknown) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStream) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStreamNotification))
    {
        *Object = (PVOID)(PMINIPORTWAVERTSTREAMNOTIFICATION)this;
        ((PUNKNOWN)*Object)->AddRef();
        return STATUS_SUCCESS;
    }
    *Object = NULL;
    return STATUS_INVALID_PARAMETER;
}

/* ============================================================================
 * WaveRT Miniport
 * ============================================================================ */

class CMiniportWaveRT :
    public IMiniportWaveRT,
    public CUnknown
{
private:
    PPORTWAVERT m_Port;
    AUDIO_HW_CTX *m_Hw;

public:
    DECLARE_STD_UNKNOWN();
    CMiniportWaveRT(PUNKNOWN UnknownOuter, AUDIO_HW_CTX *Hw)
        : CUnknown(UnknownOuter), m_Port(NULL), m_Hw(Hw)
    {
    }

    ~CMiniportWaveRT()
    {
        if (m_Port)
        {
            m_Port->Release();
            m_Port = NULL;
        }
    }

    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR *Description)
    {
        *Description = &G_WaveFilterDescriptor;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG PinId,
        _In_ PKSDATARANGE ClientDataRange,
        _In_ PKSDATARANGE MyDataRange,
        _In_ ULONG OutputBufferLength,
        _Out_writes_bytes_opt_(OutputBufferLength) PVOID ResultantFormat,
        _Out_ PULONG ResultantFormatLength)
    {
        if (PinId != 0 || !ClientDataRange || !MyDataRange || !ResultantFormatLength)
        {
            return STATUS_NO_MATCH;
        }

        if (ClientDataRange->FormatSize >= sizeof(KSDATARANGE_AUDIO))
        {
            PKSDATARANGE_AUDIO audio = (PKSDATARANGE_AUDIO)ClientDataRange;
            if (audio->MaximumChannels < 2 ||
                audio->MinimumSampleFrequency > 48000 ||
                audio->MaximumSampleFrequency < 48000 ||
                audio->MinimumBitsPerSample > 16 ||
                audio->MaximumBitsPerSample < 16)
            {
                return STATUS_NO_MATCH;
            }
        }

        *ResultantFormatLength = sizeof(KSDATAFORMAT_WAVEFORMATEX);
        if (OutputBufferLength == 0)
        {
            return STATUS_BUFFER_OVERFLOW;
        }
        if (OutputBufferLength < sizeof(KSDATAFORMAT_WAVEFORMATEX) || !ResultantFormat)
        {
            return STATUS_BUFFER_TOO_SMALL;
        }

        PKSDATAFORMAT_WAVEFORMATEX fmt = (PKSDATAFORMAT_WAVEFORMATEX)ResultantFormat;
        RtlZeroMemory(fmt, sizeof(*fmt));
        fmt->DataFormat = *MyDataRange;
        fmt->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);
        fmt->DataFormat.SampleSize = 4;
        fmt->WaveFormatEx.wFormatTag = WAVE_FORMAT_PCM;
        fmt->WaveFormatEx.nChannels = 2;
        fmt->WaveFormatEx.nSamplesPerSec = 48000;
        fmt->WaveFormatEx.wBitsPerSample = 16;
        fmt->WaveFormatEx.nBlockAlign = 4;
        fmt->WaveFormatEx.nAvgBytesPerSec = 192000;
        fmt->WaveFormatEx.cbSize = 0;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN UnknownAdapter,
        _In_ PRESOURCELIST ResourceList,
        _In_ PPORTWAVERT Port)
    {
        UNREFERENCED_PARAMETER(UnknownAdapter);
        UNREFERENCED_PARAMETER(ResourceList);
        m_Port = Port;
        m_Port->AddRef();
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) NewStream(
        _Out_ PMINIPORTWAVERTSTREAM *Stream,
        _In_ PPORTWAVERTSTREAM PortStream,
        _In_ ULONG Pin,
        _In_ BOOLEAN Capture,
        _In_ PKSDATAFORMAT DataFormat)
    {
        UNREFERENCED_PARAMETER(PortStream);
        UNREFERENCED_PARAMETER(Pin);
        UNREFERENCED_PARAMETER(DataFormat);

        if (Capture) return STATUS_INVALID_PARAMETER;

        static ULONG s_StreamCount = 0;
        AudioHwLogDword(L"Stage2NewStreamCount", ++s_StreamCount);

        CMiniportWaveRTStream *obj = new (NonPagedPoolNx, S5E7885_POOL_TAG) CMiniportWaveRTStream(NULL, m_Hw);
        if (!obj) return STATUS_INSUFFICIENT_RESOURCES;
        obj->AddRef();
        *Stream = (PMINIPORTWAVERTSTREAM)(PMINIPORTWAVERTSTREAMNOTIFICATION)obj;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(_Out_ PDEVICE_DESCRIPTION DeviceDescription)
    {
        RtlZeroMemory(DeviceDescription, sizeof(*DeviceDescription));
        DeviceDescription->Version = DEVICE_DESCRIPTION_VERSION;
        DeviceDescription->Master = TRUE;
        DeviceDescription->ScatterGather = FALSE;
        DeviceDescription->Dma32BitAddresses = TRUE;
        DeviceDescription->InterfaceType = Internal;
        DeviceDescription->MaximumLength = 65536u;
        return STATUS_SUCCESS;
    }
};

/* ============================================================================
 * Topology Miniport (Speaker Volume & Mute -> SMA1301)
 * ============================================================================ */

class CMiniportTopology;
static NTSTATUS TopoPropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);

static PCPROPERTY_ITEM G_VolumeProperties[] =
{
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_VOLUMELEVEL,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT,
        TopoPropertyHandler
    }
};

static PCPROPERTY_ITEM G_MuteProperties[] =
{
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_MUTE,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT,
        TopoPropertyHandler
    }
};

static PCAUTOMATION_TABLE G_VolumeAutomation = {
    sizeof(PCPROPERTY_ITEM), SIZEOF_ARRAY(G_VolumeProperties), G_VolumeProperties,
    0, 0, NULL, 0, 0, NULL
};

static PCAUTOMATION_TABLE G_MuteAutomation = {
    sizeof(PCPROPERTY_ITEM), SIZEOF_ARRAY(G_MuteProperties), G_MuteProperties,
    0, 0, NULL, 0, 0, NULL
};

static PCPIN_DESCRIPTOR G_TopoPins[] =
{
    /* Pin 0: Bridge In from WaveRT */
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(G_BridgePinDataRangePtrs), G_BridgePinDataRangePtrs,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0
        }
    },
    /* Pin 1: Speaker Out */
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(G_BridgePinDataRangePtrs), G_BridgePinDataRangePtrs,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, NULL, 0
        }
    }
};

static PCNODE_DESCRIPTOR G_TopoNodes[] =
{
    { 0, &G_VolumeAutomation, &KSNODETYPE_VOLUME, NULL },
    { 0, &G_MuteAutomation,   &KSNODETYPE_MUTE,   NULL }
};

static PCCONNECTION_DESCRIPTOR G_TopoConnections[] =
{
    { PCFILTER_NODE, 0, 0, 1 },
    { 0, 0, 1, 1 },
    { 1, 0, PCFILTER_NODE, 1 }
};

static PCFILTER_DESCRIPTOR G_TopoFilterDescriptor =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(G_TopoPins), G_TopoPins,
    sizeof(PCNODE_DESCRIPTOR), SIZEOF_ARRAY(G_TopoNodes), G_TopoNodes,
    SIZEOF_ARRAY(G_TopoConnections), G_TopoConnections,
    0, NULL
};

class CMiniportTopology :
    public IMiniportTopology,
    public CUnknown
{
public:
    AUDIO_HW_CTX *m_Hw;
    PPORTTOPOLOGY m_Port;

    DECLARE_STD_UNKNOWN();
    CMiniportTopology(PUNKNOWN UnknownOuter, AUDIO_HW_CTX *Hw)
        : CUnknown(UnknownOuter), m_Hw(Hw), m_Port(NULL)
    {
    }

    ~CMiniportTopology()
    {
        if (m_Port)
        {
            m_Port->Release();
            m_Port = NULL;
        }
    }

    STDMETHODIMP_(NTSTATUS) GetDescription(_Out_ PPCFILTER_DESCRIPTOR *Description)
    {
        *Description = &G_TopoFilterDescriptor;
        return STATUS_SUCCESS;
    }

    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(
        _In_ ULONG PinId, _In_ PKSDATARANGE ClientDataRange, _In_ PKSDATARANGE MyDataRange,
        _In_ ULONG OutputBufferLength, _Out_writes_bytes_opt_(OutputBufferLength) PVOID ResultantFormat,
        _Out_ PULONG ResultantFormatLength)
    {
        UNREFERENCED_PARAMETER(PinId);
        UNREFERENCED_PARAMETER(ClientDataRange);
        UNREFERENCED_PARAMETER(MyDataRange);
        UNREFERENCED_PARAMETER(OutputBufferLength);
        UNREFERENCED_PARAMETER(ResultantFormat);
        UNREFERENCED_PARAMETER(ResultantFormatLength);
        return STATUS_NOT_IMPLEMENTED;
    }

    STDMETHODIMP_(NTSTATUS) Init(
        _In_ PUNKNOWN UnknownAdapter,
        _In_ PRESOURCELIST ResourceList,
        _In_ PPORTTOPOLOGY Port)
    {
        UNREFERENCED_PARAMETER(UnknownAdapter);
        UNREFERENCED_PARAMETER(ResourceList);
        m_Port = Port;
        m_Port->AddRef();
        return STATUS_SUCCESS;
    }
};

static NTSTATUS TopoPropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    CMiniportTopology *topo = (CMiniportTopology *)(PMINIPORTTOPOLOGY)PropertyRequest->MajorTarget;
    if (!topo || !topo->m_Hw) return STATUS_INVALID_PARAMETER;

    if (PropertyRequest->PropertyItem->Id == KSPROPERTY_AUDIO_VOLUMELEVEL)
    {
        if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT)
        {
            ULONG needed = sizeof(KSPROPERTY_DESCRIPTION) + sizeof(KSPROPERTY_MEMBERSHEADER) + sizeof(KSPROPERTY_STEPPING_LONG);
            if (PropertyRequest->ValueSize == 0)
            {
                PropertyRequest->ValueSize = needed;
                return STATUS_BUFFER_OVERFLOW;
            }
            if (PropertyRequest->ValueSize < needed) return STATUS_BUFFER_TOO_SMALL;

            PKSPROPERTY_DESCRIPTION desc = (PKSPROPERTY_DESCRIPTION)PropertyRequest->Value;
            desc->AccessFlags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
            desc->DescriptionSize = needed;
            desc->PropTypeSet.Set = KSPROPTYPESETID_General;
            desc->PropTypeSet.Id = VT_I4;
            desc->PropTypeSet.Flags = 0;
            desc->MembersListCount = 1;
            desc->Reserved = 0;

            PKSPROPERTY_MEMBERSHEADER hdr = (PKSPROPERTY_MEMBERSHEADER)(desc + 1);
            hdr->MembersFlags = KSPROPERTY_MEMBER_STEPPEDRANGES;
            hdr->MembersSize = sizeof(KSPROPERTY_STEPPING_LONG);
            hdr->MembersCount = 1;
            hdr->Flags = 0;

            PKSPROPERTY_STEPPING_LONG rng = (PKSPROPERTY_STEPPING_LONG)(hdr + 1);
            rng->SteppingDelta = 0x8000;          /* 0.5 dB */
            rng->Bounds.SignedMinimum = -96 * 65536;
            rng->Bounds.SignedMaximum = 0;
            PropertyRequest->ValueSize = needed;
            return STATUS_SUCCESS;
        }

        if (PropertyRequest->ValueSize < sizeof(LONG)) return STATUS_BUFFER_TOO_SMALL;
        PLONG val = (PLONG)PropertyRequest->Value;
        if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET)
        {
            *val = topo->m_Hw->VolumeDbFixed;
            PropertyRequest->ValueSize = sizeof(LONG);
            return STATUS_SUCCESS;
        }
        if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET)
        {
            AudioHwSetVolume(topo->m_Hw, *val);
            return STATUS_SUCCESS;
        }
    }
    else if (PropertyRequest->PropertyItem->Id == KSPROPERTY_AUDIO_MUTE)
    {
        if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT)
        {
            return STATUS_SUCCESS;
        }
        if (PropertyRequest->ValueSize < sizeof(BOOL)) return STATUS_BUFFER_TOO_SMALL;
        PBOOL val = (PBOOL)PropertyRequest->Value;
        if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET)
        {
            *val = topo->m_Hw->AmpMuted ? TRUE : FALSE;
            PropertyRequest->ValueSize = sizeof(BOOL);
            return STATUS_SUCCESS;
        }
        if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET)
        {
            AudioHwSetMute(topo->m_Hw, (*val != FALSE));
            return STATUS_SUCCESS;
        }
    }

    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP CMiniportWaveRT::NonDelegatingQueryInterface(_In_ REFIID Interface, _COM_Outptr_ PVOID *Object)
{
    if (IsEqualGUIDAligned(Interface, IID_IUnknown) ||
        IsEqualGUIDAligned(Interface, IID_IMiniport) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportWaveRT))
    {
        *Object = (PVOID)(PMINIPORTWAVERT)this;
        ((PUNKNOWN)*Object)->AddRef();
        return STATUS_SUCCESS;
    }
    *Object = NULL;
    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP CMiniportTopology::NonDelegatingQueryInterface(_In_ REFIID Interface, _COM_Outptr_ PVOID *Object)
{
    if (IsEqualGUIDAligned(Interface, IID_IUnknown) ||
        IsEqualGUIDAligned(Interface, IID_IMiniport) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportTopology))
    {
        *Object = (PVOID)(PMINIPORTTOPOLOGY)this;
        ((PUNKNOWN)*Object)->AddRef();
        return STATUS_SUCCESS;
    }
    *Object = NULL;
    return STATUS_INVALID_PARAMETER;
}

NTSTATUS CreateWaveRTMiniport(_Out_ PUNKNOWN *Unknown, _In_ AUDIO_HW_CTX *HwCtx)
{
    CMiniportWaveRT *obj = new (NonPagedPoolNx, S5E7885_POOL_TAG) CMiniportWaveRT(NULL, HwCtx);
    if (!obj) return STATUS_INSUFFICIENT_RESOURCES;
    obj->AddRef();
    *Unknown = (PUNKNOWN)(PMINIPORTWAVERT)obj;
    return STATUS_SUCCESS;
}

NTSTATUS CreateTopologyMiniport(_Out_ PUNKNOWN *Unknown, _In_ AUDIO_HW_CTX *HwCtx)
{
    CMiniportTopology *obj = new (NonPagedPoolNx, S5E7885_POOL_TAG) CMiniportTopology(NULL, HwCtx);
    if (!obj) return STATUS_INSUFFICIENT_RESOURCES;
    obj->AddRef();
    *Unknown = (PUNKNOWN)(PMINIPORTTOPOLOGY)obj;
    return STATUS_SUCCESS;
}
