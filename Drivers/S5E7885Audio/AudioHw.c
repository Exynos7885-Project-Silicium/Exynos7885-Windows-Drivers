#include "AudioHw.h"

/* 64-entry 16-bit signed sine table (48000 / 64 = 750 Hz, clear audible beep) */
static const SHORT G_Sine64[64] = {
        0,  1950,  3882,  5777,  7617,  9384, 11060, 12630,
    14078, 15390, 16553, 17557, 18391, 19049, 19523, 19809,
    19905, 19809, 19523, 19049, 18391, 17557, 16553, 15390,
    14078, 12630, 11060,  9384,  7617,  5777,  3882,  1950,
        0, -1950, -3882, -5777, -7617, -9384,-11060,-12630,
   -14078,-15390,-16553,-17557,-18391,-19049,-19523,-19809,
   -19905,-19809,-19523,-19049,-18391,-17557,-16553,-15390,
   -14078,-12630,-11060, -9384, -7617, -5777, -3882, -1950
};

static VOID
SleepMs(ULONG Milliseconds)
{
    LARGE_INTEGER interval;
    interval.QuadPart = -(LONGLONG)Milliseconds * 10000ll;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static ULONG
ReadReg32(const volatile VOID *Base, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((const volatile UCHAR *)Base + Offset));
}

static VOID
WriteReg32(volatile VOID *Base, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)Base + Offset), Value);
}

static VOID
OpenGateIfManual(PUCHAR Base, ULONG Offset)
{
    ULONG v = ReadReg32(Base, Offset);
    if ((v & (1u << 20)) && !(v & (1u << 21)))
    {
        WriteReg32(Base, Offset, v | (1u << 21));
        KeStallExecutionProcessor(10);
    }
}

static BOOLEAN
ReadPhys32(ULONGLONG PhysAddr, PULONG OutVal)
{
    PHYSICAL_ADDRESS pa;
    ULONG *va;
    pa.QuadPart = (LONGLONG)PhysAddr;
    va = (ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!va)
    {
        return FALSE;
    }
    *OutVal = READ_REGISTER_ULONG(va);
    MmUnmapIoSpace(va, PAGE_SIZE);
    return TRUE;
}

static BOOLEAN
WritePhys32(ULONGLONG PhysAddr, ULONG Value)
{
    PHYSICAL_ADDRESS pa;
    ULONG *va;
    pa.QuadPart = (LONGLONG)PhysAddr;
    va = (ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!va)
    {
        return FALSE;
    }
    WRITE_REGISTER_ULONG(va, Value);
    KeStallExecutionProcessor(10);
    MmUnmapIoSpace(va, PAGE_SIZE);
    return TRUE;
}

static NTSTATUS
SmaWriteReg(DEVICE_CONTEXT *Context, UCHAR Reg, UCHAR Val)
{
    UCHAR buf[2] = { Reg, Val };
    WDF_MEMORY_DESCRIPTOR desc;

    if (!Context->SpbTarget)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc, buf, sizeof(buf));
    return WdfIoTargetSendWriteSynchronously(Context->SpbTarget, NULL, &desc, NULL, NULL, NULL);
}

static NTSTATUS
SmaReadReg(DEVICE_CONTEXT *Context, UCHAR Reg, PUCHAR OutVal)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    SPB_TRANSFER_LIST *list = &seq.List;
    WDF_MEMORY_DESCRIPTOR desc;

    if (!Context->SpbTarget)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    SPB_TRANSFER_LIST_INIT(list, 2);
    list->Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &Reg, 1);
    list->Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, OutVal, 1);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc, list, sizeof(seq));
    return WdfIoTargetSendIoctlSynchronously(Context->SpbTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &desc, NULL, NULL, NULL);
}

static NTSTATUS
SmaUpdateBits(DEVICE_CONTEXT *Context, UCHAR Reg, UCHAR Mask, UCHAR Value)
{
    UCHAR cur = 0;
    NTSTATUS status = SmaReadReg(Context, Reg, &cur);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    return SmaWriteReg(Context, Reg, (UCHAR)((cur & ~Mask) | (Value & Mask)));
}

static VOID
SetupPlatformClocksAndPins(DEVICE_CONTEXT *Context)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR base;
    ULONG v = 0;

    /* 1. Ensure CMU_TOP & CMU_PERI gates for I2C3 are open */
    if (ReadPhys32(EXYNOS_CMU_TOP_PHYS + CMU_TOP_PERI_BUS_OFF, &v))
    {
        AudioLogDword(Context->Driver, L"CmuTopPeriBus", v);
        if ((v & (1u << 20)) && !(v & (1u << 21)))
        {
            WritePhys32(EXYNOS_CMU_TOP_PHYS + CMU_TOP_PERI_BUS_OFF, v | (1u << 21));
        }
    }
    if (ReadPhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_BUSP1_HCLK_OFF, &v))
    {
        AudioLogDword(Context->Driver, L"CmuPeriBusp1", v);
        if ((v & (1u << 20)) && !(v & (1u << 21)))
        {
            WritePhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_BUSP1_HCLK_OFF, v | (1u << 21));
        }
    }
    if (ReadPhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_I2C3_PCLK_OFF, &v))
    {
        AudioLogDword(Context->Driver, L"CmuPeriI2c3", v);
        if ((v & (1u << 20)) && !(v & (1u << 21)))
        {
            WritePhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_I2C3_PCLK_OFF, v | (1u << 21));
        }
    }

    /* 2. Configure GPP3 (I2C3: gpp3-0, gpp3-1 func 2, PUD pull-up=3 -> 0xF) */
    pa.QuadPart = (LONGLONG)EXYNOS_PINCTRL_PERI_PHYS;
    base = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (base)
    {
        ULONG con = ReadReg32(base, GPP3_CON_OFF);
        ULONG pud = ReadReg32(base, GPP3_PUD_OFF);
        AudioLogDword(Context->Driver, L"Gpp3ConBefore", con);
        WriteReg32(base, GPP3_CON_OFF, (con & ~0xFFu) | 0x22u);
        WriteReg32(base, GPP3_PUD_OFF, (pud & ~0xFu) | 0xFu);
        MmUnmapIoSpace(base, PAGE_SIZE);
    }

    /* 3. Check PMU pd-dispaud, ABOX option, and release ABOX pad retention */
    pa.QuadPart = (LONGLONG)EXYNOS_PMU_PHYS;
    base = (PUCHAR)MmMapIoSpaceEx(pa, 0x5000u, PAGE_READWRITE | PAGE_NOCACHE);
    if (base)
    {
        ULONG pdCfg = ReadReg32(base, PMU_PD_DISPAUD_CFG_OFF);
        ULONG pdSts = ReadReg32(base, PMU_PD_DISPAUD_STS_OFF);
        ULONG opt = ReadReg32(base, PMU_ABOX_OPTION_OFF);
        ULONG pad = ReadReg32(base, PMU_PAD_RET_ABOX_OPT_OFF);

        AudioLogDword(Context->Driver, L"PdDispaudCfg", pdCfg);
        AudioLogDword(Context->Driver, L"PdDispaudSts", pdSts);
        AudioLogDword(Context->Driver, L"PmuAboxOptBefore", opt);
        AudioLogDword(Context->Driver, L"PmuPadRetBefore", pad);

        if (!(opt & 1u))
        {
            WriteReg32(base, PMU_ABOX_OPTION_OFF, opt | 1u);
        }
        WriteReg32(base, PMU_PAD_RET_ABOX_OPT_OFF, pad | 0x10000000u);
        MmUnmapIoSpace(base, 0x5000u);
    }

    /* 4. Configure GPB2 (UAIF3: gpb2-0..3 func 2, PUD pull-down=1 -> 0x55) */
    pa.QuadPart = (LONGLONG)EXYNOS_PINCTRL_DISPAUD_PHYS;
    base = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (base)
    {
        ULONG con = ReadReg32(base, GPB2_CON_OFF);
        ULONG pud = ReadReg32(base, GPB2_PUD_OFF);
        AudioLogDword(Context->Driver, L"Gpb2ConBefore", con);
        WriteReg32(base, GPB2_CON_OFF, (con & ~0xFFFFu) | 0x2222u);
        WriteReg32(base, GPB2_PUD_OFF, (pud & ~0xFFu) | 0x55u);
        MmUnmapIoSpace(base, PAGE_SIZE);
    }

    /* 5. Verify SMMU_ABOX (0x14A30000) is bypassed (MMU_CTRL bit 0 == 0) */
    if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS, &v))
    {
        AudioLogDword(Context->Driver, L"SmmuAboxCtrl", v);
        if (v & 1u)
        {
            WritePhys32(EXYNOS_SMMU_ABOX_PHYS, v & ~1u);
        }
    }
    if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS + 0x10u, &v))
    {
        AudioLogDword(Context->Driver, L"SmmuAboxSts10", v);
    }
    if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS + 0x20u, &v))
    {
        AudioLogDword(Context->Driver, L"SmmuAboxSts20", v);
    }
}

static NTSTATUS
SetupDispaudAudioClocks(DEVICE_CONTEXT *Context)
{
    PUCHAR cmu = Context->CmuDispaudVa;
    ULONG i;
    ULONG con0;

    if (!cmu)
    {
        return STATUS_INVALID_DEVICE_STATE;
    }

    /* Open all ABOX & AXI clock gates in CMU_DISPAUD */
    OpenGateIfManual(cmu, DISPAUD_GAT_ABOX_ACLK);
    OpenGateIfManual(cmu, DISPAUD_GAT_ABOX_UAIF3);
    OpenGateIfManual(cmu, DISPAUD_GAT_ABOX_CCLK_ASB);
    OpenGateIfManual(cmu, DISPAUD_GAT_AXI_US);
    OpenGateIfManual(cmu, DISPAUD_GAT_LHS_AXI_ABOX);
    OpenGateIfManual(cmu, DISPAUD_GAT_PERI_ACLKM);
    OpenGateIfManual(cmu, DISPAUD_GAT_PERI_ACLKS);
    OpenGateIfManual(cmu, DISPAUD_GAT_PERI_PCLK);
    OpenGateIfManual(cmu, DISPAUD_GAT_RST_AUD_BUS);
    OpenGateIfManual(cmu, DISPAUD_GAT_RST_CPU_ACLK);
    OpenGateIfManual(cmu, DISPAUD_GAT_RST_AUD_UAIF3);
    OpenGateIfManual(cmu, DISPAUD_GAT_SMMU_ABOX);
    OpenGateIfManual(cmu, DISPAUD_GAT_SYSREG);
    OpenGateIfManual(cmu, DISPAUD_GAT_XIU_P);

    /* Program PLL_AUD = 1,179,648,000 Hz (M=45, P=1, S=0, K=24319) */
    WriteReg32(cmu, DISPAUD_PLL_AUD_LOCKTIME, 150u);
    WriteReg32(cmu, DISPAUD_PLL_AUD_CON3, 24319u);
    con0 = ReadReg32(cmu, DISPAUD_PLL_AUD_CON0);
    con0 &= ~((0x3FFu << 16) | (0x3Fu << 8) | 0x7u);
    con0 |= (1u << 31) | (45u << 16) | (1u << 8) | 0u;
    WriteReg32(cmu, DISPAUD_PLL_AUD_CON0, con0);

    for (i = 0; i < 1000u; ++i)
    {
        if (ReadReg32(cmu, DISPAUD_PLL_AUD_CON0) & (1u << 29))
        {
            break;
        }
        KeStallExecutionProcessor(10);
    }
    AudioLogDword(Context->Driver, L"PllAudCon0", ReadReg32(cmu, DISPAUD_PLL_AUD_CON0));

    /* DIV_CLK_AUD_BUS: /6 = 196.6 MHz (divratio = 5) */
    WriteReg32(cmu, DISPAUD_DIV_AUD_BUS, (ReadReg32(cmu, DISPAUD_DIV_AUD_BUS) & ~0x7u) | 5u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_DIV_AUD_BUS) & (1u << 16)); ++i)
    {
        KeStallExecutionProcessor(5);
    }

    /* DIV_CLK_AUD_AUDIF: 1,179,648,000 / 48 = 24.576 MHz (divratio = 47) */
    WriteReg32(cmu, DISPAUD_DIV_AUD_AUDIF, (ReadReg32(cmu, DISPAUD_DIV_AUD_AUDIF) & ~0x1FFu) | 47u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_DIV_AUD_AUDIF) & (1u << 16)); ++i)
    {
        KeStallExecutionProcessor(5);
    }

    /* MUX_CLK_AUD_UAIF3 = 0 (DIV_CLK_AUD_UAIF3) */
    WriteReg32(cmu, DISPAUD_MUX_AUD_UAIF3, ReadReg32(cmu, DISPAUD_MUX_AUD_UAIF3) & ~0x1u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_MUX_AUD_UAIF3) & (1u << 16)); ++i)
    {
        KeStallExecutionProcessor(5);
    }

    /* DIV_CLK_AUD_UAIF3: 24.576 MHz / 16 = 1.536 MHz BCLK (divratio = 15) */
    WriteReg32(cmu, DISPAUD_DIV_AUD_UAIF3, (ReadReg32(cmu, DISPAUD_DIV_AUD_UAIF3) & ~0x1Fu) | 15u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_DIV_AUD_UAIF3) & (1u << 16)); ++i)
    {
        KeStallExecutionProcessor(5);
    }

    AudioLogDword(Context->Driver, L"DivAudBus", ReadReg32(cmu, DISPAUD_DIV_AUD_BUS));
    AudioLogDword(Context->Driver, L"GatAboxAclk", ReadReg32(cmu, DISPAUD_GAT_ABOX_ACLK));
    AudioLogDword(Context->Driver, L"GatLhsAxiAbox", ReadReg32(cmu, DISPAUD_GAT_LHS_AXI_ABOX));
    AudioLogDword(Context->Driver, L"DivAudif", ReadReg32(cmu, DISPAUD_DIV_AUD_AUDIF));
    AudioLogDword(Context->Driver, L"DivUaif3", ReadReg32(cmu, DISPAUD_DIV_AUD_UAIF3));
    return STATUS_SUCCESS;
}

static NTSTATUS
InitSma1301Amp(DEVICE_CONTEXT *Context)
{
    NTSTATUS status;
    UCHAR devInfo = 0;
    UCHAR sts1 = 0;
    UCHAR rev;
    BOOLEAN isEs1;

    status = SmaReadReg(Context, SMA1301_REG_DEVICE_INFO, &devInfo);
    AudioLogDword(Context->Driver, L"SmaReadIdStatus", (ULONG)status);
    AudioLogDword(Context->Driver, L"SmaDeviceId", devInfo);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    if (devInfo != SMA1301_DEVICE_ID_VALUE)
    {
        return STATUS_NO_SUCH_DEVICE;
    }

    status = SmaReadReg(Context, SMA1301_REG_STATUS1, &sts1);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    rev = sts1 & 0x38u;
    isEs1 = (rev == 0x28u);
    AudioLogDword(Context->Driver, L"SmaRevBits", rev);

    /* Minimal verified init sequence from sma1301.c */
    SmaWriteReg(Context, SMA1301_REG_SYSTEM_CTRL, 0x80u); /* EXT_24_576 */
    SmaWriteReg(Context, SMA1301_REG_SPK_VOL, SMA1301_DEFAULT_VOL);
    SmaWriteReg(Context, SMA1301_REG_MUTE_VOL_CTRL, 0xFFu);
    SmaWriteReg(Context, SMA1301_REG_SYSTEM_CTRL1, 0x04u); /* SPK_MONO */
    SmaWriteReg(Context, SMA1301_REG_SYSTEM_CTRL2, 0x01u); /* MONOMIX_ON */
    SmaWriteReg(Context, SMA1301_REG_MODULATOR, 0x12u);

    for (UCHAR r = 0x2Cu; r <= 0x30u; ++r)
    {
        SmaUpdateBits(Context, r, 0x20u, 0x20u); /* EQ bypass */
    }

    SmaWriteReg(Context, SMA1301_REG_BOOST_CTRL1, 0x5Au);
    SmaUpdateBits(Context, SMA1301_REG_BOOST_CTRL2, 0x20u, 0x20u);
    SmaUpdateBits(Context, SMA1301_REG_BOOST_CTRL4, isEs1 ? 0x4Du : 0x4Cu, isEs1 ? 0x4Du : 0x4Cu);
    SmaWriteReg(Context, SMA1301_REG_CLASS_G_CTRL, 0x42u);
    SmaWriteReg(Context, SMA1301_REG_FDPEC_CTRL, 0x80u);
    SmaWriteReg(Context, SMA1301_REG_BOOST_CTRL5, 0x05u);

    if (isEs1)
    {
        SmaWriteReg(Context, SMA1301_REG_CLK_MON, 0x00u);
        SmaWriteReg(Context, SMA1301_REG_BOOST_CTRL6, 0x29u);
        SmaWriteReg(Context, SMA1301_REG_OTP_TRM0, 0x86u);
    }
    else
    {
        SmaWriteReg(Context, SMA1301_REG_CLK_MON, 0x38u);
        SmaWriteReg(Context, SMA1301_REG_BOOST_CTRL6, 0x21u);
        SmaWriteReg(Context, SMA1301_REG_OTP_TRM0, 0xA6u);
    }

    SmaWriteReg(Context, SMA1301_REG_BOOST_CTRL7, 0xF3u);
    SmaUpdateBits(Context, SMA1301_REG_INPUT1_CTRL3, 0x10u, 0x00u); /* BP_SRC_NORMAL */

    /* I2S slave, 16-bit, 48 kHz (BCLK = 1.536 MHz), PLL enabled */
    SmaWriteReg(Context, SMA1301_REG_INPUT1_CTRL1, 0x00u);
    SmaWriteReg(Context, SMA1301_REG_TOP_MAN2, 0x08u);
    SmaWriteReg(Context, SMA1301_REG_PLL_POST_N, isEs1 ? 0x06u : 0x07u);
    SmaWriteReg(Context, SMA1301_REG_PLL_N, isEs1 ? 0xC0u : 0xE0u);
    SmaWriteReg(Context, SMA1301_REG_PLL_A_SETTING, 0x00u);
    SmaWriteReg(Context, SMA1301_REG_PLL_P_CP, 0x00u);
    SmaWriteReg(Context, SMA1301_REG_PLL_INPUT, 0x03u);
    SmaUpdateBits(Context, SMA1301_REG_PLL_POST_N, 0x20u, 0x20u); /* PLL_EN_ENABLE */

    /* Power on & unmute speaker */
    SmaUpdateBits(Context, SMA1301_REG_SYSTEM_CTRL, 0x01u, 0x01u);
    SmaWriteReg(Context, SMA1301_REG_SYSTEM_CTRL1, 0x04u);
    SmaUpdateBits(Context, SMA1301_REG_MUTE_VOL_CTRL, 0x01u, 0x00u);

    return STATUS_SUCCESS;
}

static VOID
FillSineBuffer(PVOID Buffer, ULONG ByteLen)
{
    SHORT *samples = (SHORT *)Buffer;
    ULONG frames = ByteLen / 4u; /* 16-bit stereo = 4 bytes/frame */
    ULONG i;

    for (i = 0; i < frames; ++i)
    {
        SHORT s = G_Sine64[i & 63u];
        samples[i * 2u] = s;
        samples[i * 2u + 1u] = s;
    }
}

static VOID
StartAboxRdma0Tone(DEVICE_CONTEXT *Context)
{
    PUCHAR abox = Context->AboxVa;
    ULONG physStart = Context->DmaPhys.LowPart;
    ULONG physEnd = physStart + AUDIO_DMA_BUFFER_BYTES;
    ULONG ctrl0;
    ULONG i;

    if (!abox || !Context->DmaBuffer)
    {
        return;
    }

    FillSineBuffer(Context->DmaBuffer, AUDIO_DMA_BUFFER_BYTES);

    /* Power on ABOX subsystem & DRAM interface */
    WriteReg32(abox, ABOX_SYSPOWER_CTRL, 1u);
    for (i = 0; i < 1000u; ++i)
    {
        if (ReadReg32(abox, ABOX_SYSPOWER_STATUS) & 1u)
        {
            break;
        }
        KeStallExecutionProcessor(10);
    }
    AudioLogDword(Context->Driver, L"AboxSyspowerSts", ReadReg32(abox, ABOX_SYSPOWER_STATUS));
    AudioLogDword(Context->Driver, L"AboxDynClkBefore", ReadReg32(abox, ABOX_DYN_CLOCK_OFF));
    AudioLogDword(Context->Driver, L"AboxQchanBefore", ReadReg32(abox, ABOX_QCHANNEL_DISABLE));

    /* Disable Q-channel clock gating so ABOX AXI/DMA clocks stay active */
    WriteReg32(abox, ABOX_QCHANNEL_DISABLE, 0x7FFFFFFFu);
    AudioLogDword(Context->Driver, L"AboxQchanAfter", ReadReg32(abox, ABOX_QCHANNEL_DISABLE));

    /* Route SPUS_IN0 -> SIFS0 -> UAIF3 */
    WriteReg32(abox, ABOX_SPUS_CTRL0, 0x00000002u);    /* SIFS0 output, no ASRC */
    WriteReg32(abox, ABOX_SPUS_CTRL1, 0x00000009u);    /* MIXP_FORMAT = 16b 2ch (0x09) */
    WriteReg32(abox, ABOX_CTRL_SIFS_CNT0, 0x00005FF8u);
    WriteReg32(abox, ABOX_CTRL_SIFS_CNT1, 0x00005FF8u);
    WriteReg32(abox, ABOX_ROUTE_CTRL0, (ReadReg32(abox, ABOX_ROUTE_CTRL0) & ~(0xFu << 12)) | (1u << 12));

    /* RDMA0: SBANK_LIMIT = 0x40, VOL_FACTOR = 0x00800000 (1.0x gain!), ringbuf=1, format=0x09, burst=8 */
    AudioLogDword(Context->Driver, L"AboxRdma0SbankBefore", ReadReg32(abox, 0x1020u));
    WriteReg32(abox, 0x1020u, 0x00000040u);
    WriteReg32(abox, ABOX_RDMA0_VOL_FACTOR, 0x00800000u);
    WriteReg32(abox, ABOX_RDMA0_VOL_CHANGE, 0x00000000u);
    WriteReg32(abox, ABOX_RDMA0_BUF_STR, physStart);
    WriteReg32(abox, ABOX_RDMA0_BUF_END, physEnd);
    WriteReg32(abox, ABOX_RDMA0_STR_POINT, physStart);
    WriteReg32(abox, ABOX_RDMA0_BUF_OFFSET, AUDIO_DMA_PERIOD_BYTES);

    ctrl0 = (0x09u << 8) | (1u << 5) | (4u << 16) | (8u << 19); /* FORMAT=0x09, RINGBUF=1, BURST_LEN=4, BURST=8 */
    WriteReg32(abox, ABOX_RDMA0_CTRL0, ctrl0);
    WriteReg32(abox, ABOX_RDMA0_CTRL0, ctrl0 | 1u); /* ENABLE */
    WriteReg32(abox, ABOX_RDMA0_CTRL1, 1u); /* RESTART / TRIGGER */

    /* UAIF3: 16-bit 2ch, BCLK_POL=1, SLOT_MAX=1, SBIT_MAX=15 -> 0x0984F000 */
    WriteReg32(abox, ABOX_UAIF3_CTRL1, 0x0984F000u);
    WriteReg32(abox, ABOX_UAIF3_CTRL0, (1u << 2) | (1u << 0)); /* Master + SPK_ENABLE */

    AudioLogDword(Context->Driver, L"AboxSysCfg0", ReadReg32(abox, ABOX_SYSTEM_CONFIG0));
    AudioLogDword(Context->Driver, L"AboxRemapMask", ReadReg32(abox, 0x0024u));
    AudioLogDword(Context->Driver, L"AboxRemapAddr", ReadReg32(abox, 0x0028u));
    AudioLogDword(Context->Driver, L"AboxSpusCtrl0", ReadReg32(abox, ABOX_SPUS_CTRL0));
    AudioLogDword(Context->Driver, L"AboxRouteCtrl0", ReadReg32(abox, ABOX_ROUTE_CTRL0));
    AudioLogDword(Context->Driver, L"AboxRdma0Ctrl0", ReadReg32(abox, ABOX_RDMA0_CTRL0));
    AudioLogDword(Context->Driver, L"AboxRdma0BufStr", ReadReg32(abox, ABOX_RDMA0_BUF_STR));
    AudioLogDword(Context->Driver, L"AboxRdma0BufEnd", ReadReg32(abox, ABOX_RDMA0_BUF_END));
    AudioLogDword(Context->Driver, L"AboxRdma0BufOff", ReadReg32(abox, ABOX_RDMA0_BUF_OFFSET));
    AudioLogDword(Context->Driver, L"AboxRdma0VolFac", ReadReg32(abox, ABOX_RDMA0_VOL_FACTOR));
    AudioLogDword(Context->Driver, L"AboxRdma0Sbank", ReadReg32(abox, 0x1020u));
    AudioLogDword(Context->Driver, L"Rdma0PhysStart", physStart);
    AudioLogDword(Context->Driver, L"AboxUaif3StsStart", ReadReg32(abox, ABOX_UAIF3_STATUS));
    AudioLogDword(Context->Driver, L"Rdma0StatusStart", ReadReg32(abox, ABOX_RDMA0_STATUS));
    SleepMs(500);
    ULONG st = ReadReg32(abox, ABOX_RDMA0_STATUS);
    AudioLogDword(Context->Driver, L"Rdma0StatusAfter500ms", st);
    AudioLogDword(Context->Driver, L"AboxUaif3StsAfter", ReadReg32(abox, ABOX_UAIF3_STATUS));

    /* If SIFS0 did not advance RDMA0, also test SIFS1 (MIXP) route */
    if ((st & 0x1FFFFFFFu) == 0u)
    {
        WriteReg32(abox, ABOX_SPUS_CTRL0, 0x00000000u); /* SIFS1 (MIXP) */
        WriteReg32(abox, ABOX_SPUS_CTRL2, 0x00000001u); /* MIXP_FLUSH */
        WriteReg32(abox, ABOX_ROUTE_CTRL0, (ReadReg32(abox, ABOX_ROUTE_CTRL0) & ~(0xFu << 12)) | (2u << 12));
        WriteReg32(abox, ABOX_RDMA0_CTRL1, 1u);
        SleepMs(500);
        AudioLogDword(Context->Driver, L"Rdma0StatusSifs1", ReadReg32(abox, ABOX_RDMA0_STATUS));
    }
}

VOID
AudioStopPlayback(DEVICE_CONTEXT *Context)
{
    if (Context->SpbTarget)
    {
        SmaUpdateBits(Context, SMA1301_REG_MUTE_VOL_CTRL, 0x01u, 0x01u);
        SmaUpdateBits(Context, SMA1301_REG_SYSTEM_CTRL, 0x01u, 0x00u);
    }
    if (Context->AboxVa)
    {
        WriteReg32(Context->AboxVa, ABOX_RDMA0_CTRL0, ReadReg32(Context->AboxVa, ABOX_RDMA0_CTRL0) & ~1u);
        WriteReg32(Context->AboxVa, ABOX_UAIF3_CTRL0, 0u);
    }
}

NTSTATUS
AudioRunStage1Bringup(DEVICE_CONTEXT *Context)
{
    NTSTATUS status;
    PHYSICAL_ADDRESS low = { 0 }, high = { 0 }, boundary = { 0 };

    AudioLogDword(Context->Driver, L"Stage", 1u);
    SetupPlatformClocksAndPins(Context);

    status = SetupDispaudAudioClocks(Context);
    AudioLogDword(Context->Driver, L"ClkSetupStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    if (!Context->DmaBuffer)
    {
        high.QuadPart = 0xBFFFFFFFll;
        Context->DmaBuffer = MmAllocateContiguousMemorySpecifyCache(
            AUDIO_DMA_BUFFER_BYTES, low, high, boundary, MmNonCached);
        if (!Context->DmaBuffer)
        {
            AudioLogDword(Context->Driver, L"Stage", 0xE2u);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Context->DmaPhys = MmGetPhysicalAddress(Context->DmaBuffer);
    }

    status = InitSma1301Amp(Context);
    AudioLogDword(Context->Driver, L"SmaInitStatus", (ULONG)status);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    StartAboxRdma0Tone(Context);
    SleepMs(1000);
    AudioStopPlayback(Context);

    AudioLogDword(Context->Driver, L"Stage", 0x100u); /* Stage 1 complete */
    return STATUS_SUCCESS;
}
