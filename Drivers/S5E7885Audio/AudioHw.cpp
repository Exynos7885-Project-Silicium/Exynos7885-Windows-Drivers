#include "AudioHw.h"
#include "CalliopeFw.h"

extern "C" ULONGLONG ExynosSmcCall(ULONGLONG FuncId, ULONGLONG Arg1, ULONGLONG Arg2, ULONGLONG Arg3);

PDEVICE_OBJECT G_AudioDeviceObject = NULL;

static ULONG ReadReg32(const volatile VOID *Base, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((const volatile UCHAR *)Base + Offset));
}

static VOID WriteReg32(volatile VOID *Base, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((volatile UCHAR *)Base + Offset), Value);
}

static VOID OpenGateIfManual(PUCHAR Base, ULONG Offset)
{
    ULONG v = ReadReg32(Base, Offset);
    if ((v & (1u << 20)) && !(v & (1u << 21)))
    {
        WriteReg32(Base, Offset, v | (1u << 21));
        KeStallExecutionProcessor(10);
    }
}

static BOOLEAN ReadPhys32(ULONGLONG PhysAddr, PULONG OutVal)
{
    PHYSICAL_ADDRESS pa;
    ULONG *va;
    pa.QuadPart = (LONGLONG)PhysAddr;
    va = (ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!va) return FALSE;
    *OutVal = READ_REGISTER_ULONG(va);
    MmUnmapIoSpace(va, PAGE_SIZE);
    return TRUE;
}

static BOOLEAN WritePhys32(ULONGLONG PhysAddr, ULONG Value)
{
    PHYSICAL_ADDRESS pa;
    ULONG *va;
    pa.QuadPart = (LONGLONG)PhysAddr;
    va = (ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!va) return FALSE;
    WRITE_REGISTER_ULONG(va, Value);
    KeStallExecutionProcessor(10);
    MmUnmapIoSpace(va, PAGE_SIZE);
    return TRUE;
}

static NTSTATUS SpbWriteSync(AUDIO_HW_CTX *Ctx, const UCHAR *Data, ULONG Length)
{
    KEVENT event;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER offset;
    PIRP irp;
    NTSTATUS status;

    if (!Ctx->SpbDeviceObject || !Data || !Length) return STATUS_INVALID_DEVICE_STATE;

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    offset.QuadPart = 0;
    irp = IoBuildSynchronousFsdRequest(
        IRP_MJ_WRITE, Ctx->SpbDeviceObject, (PVOID)Data, Length, &offset, &event, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;

    IoGetNextIrpStackLocation(irp)->FileObject = Ctx->SpbFileObject;
    status = IoCallDriver(Ctx->SpbDeviceObject, irp);
    if (status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = iosb.Status;
    }
    return status;
}

static NTSTATUS SpbWriteReadSync(AUDIO_HW_CTX *Ctx, const UCHAR *WBuf, ULONG WLen, UCHAR *RBuf, ULONG RLen)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    SPB_TRANSFER_LIST *list = &seq.List;
    KEVENT event;
    IO_STATUS_BLOCK iosb;
    PIRP irp;
    NTSTATUS status;

    if (!Ctx->SpbDeviceObject || !WBuf || !WLen || !RBuf || !RLen) return STATUS_INVALID_DEVICE_STATE;

    SPB_TRANSFER_LIST_INIT(list, 2);
    list->Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, (PVOID)WBuf, WLen);
    list->Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, RBuf, RLen);

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(
        IOCTL_SPB_EXECUTE_SEQUENCE, Ctx->SpbDeviceObject, list, sizeof(seq), NULL, 0, FALSE, &event, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;

    IoGetNextIrpStackLocation(irp)->FileObject = Ctx->SpbFileObject;
    status = IoCallDriver(Ctx->SpbDeviceObject, irp);
    if (status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = iosb.Status;
    }
    return status;
}

static NTSTATUS SmaWriteReg(AUDIO_HW_CTX *Ctx, UCHAR Reg, UCHAR Val)
{
    UCHAR buf[2] = { Reg, Val };
    return SpbWriteSync(Ctx, buf, sizeof(buf));
}

static NTSTATUS SmaReadReg(AUDIO_HW_CTX *Ctx, UCHAR Reg, PUCHAR OutVal)
{
    return SpbWriteReadSync(Ctx, &Reg, 1, OutVal, 1);
}

static NTSTATUS SmaUpdateBits(AUDIO_HW_CTX *Ctx, UCHAR Reg, UCHAR Mask, UCHAR Value)
{
    UCHAR cur = 0;
    NTSTATUS status = SmaReadReg(Ctx, Reg, &cur);
    if (!NT_SUCCESS(status)) return status;
    return SmaWriteReg(Ctx, Reg, (UCHAR)((cur & ~Mask) | (Value & Mask)));
}

static VOID SetupPlatformClocksAndPins(VOID)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR base;
    ULONG v = 0;

    if (ReadPhys32(EXYNOS_CMU_TOP_PHYS + CMU_TOP_PERI_BUS_OFF, &v) && (v & (1u << 20)) && !(v & (1u << 21)))
        WritePhys32(EXYNOS_CMU_TOP_PHYS + CMU_TOP_PERI_BUS_OFF, v | (1u << 21));

    if (ReadPhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_BUSP1_HCLK_OFF, &v) && (v & (1u << 20)) && !(v & (1u << 21)))
        WritePhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_BUSP1_HCLK_OFF, v | (1u << 21));

    if (ReadPhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_I2C3_PCLK_OFF, &v) && (v & (1u << 20)) && !(v & (1u << 21)))
        WritePhys32(EXYNOS_CMU_PERI_PHYS + CMU_PERI_I2C3_PCLK_OFF, v | (1u << 21));

    pa.QuadPart = (LONGLONG)EXYNOS_PINCTRL_PERI_PHYS;
    base = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (base)
    {
        WriteReg32(base, GPP3_CON_OFF, (ReadReg32(base, GPP3_CON_OFF) & ~0xFFu) | 0x22u);
        WriteReg32(base, GPP3_PUD_OFF, (ReadReg32(base, GPP3_PUD_OFF) & ~0xFu) | 0xFu);
        MmUnmapIoSpace(base, PAGE_SIZE);
    }

    pa.QuadPart = (LONGLONG)EXYNOS_PMU_PHYS;
    base = (PUCHAR)MmMapIoSpaceEx(pa, 0x5000u, PAGE_READWRITE | PAGE_NOCACHE);
    if (base)
    {
        ULONG opt = ReadReg32(base, PMU_ABOX_OPTION_OFF);
        ULONG pad = ReadReg32(base, PMU_PAD_RET_ABOX_OPT_OFF);
        if (!(opt & 1u)) WriteReg32(base, PMU_ABOX_OPTION_OFF, opt | 1u);
        WriteReg32(base, PMU_PAD_RET_ABOX_OPT_OFF, pad | 0x10000000u);
        MmUnmapIoSpace(base, 0x5000u);
    }

    pa.QuadPart = (LONGLONG)EXYNOS_PINCTRL_DISPAUD_PHYS;
    base = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (base)
    {
        WriteReg32(base, GPB2_CON_OFF, (ReadReg32(base, GPB2_CON_OFF) & ~0xFFFFu) | 0x2222u);
        WriteReg32(base, GPB2_PUD_OFF, (ReadReg32(base, GPB2_PUD_OFF) & ~0xFFu) | 0x55u);
        MmUnmapIoSpace(base, PAGE_SIZE);
    }

    if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS, &v) && (v & 1u))
        WritePhys32(EXYNOS_SMMU_ABOX_PHYS, v & ~1u);

    /* Open LHM_AXI_D_ABOX in CMU_CORE (0x12000000) so ABOX RDMA0 can reach DRAM */
    if (ReadPhys32(0x12002070ull, &v))
    {
        AudioHwLogDword(L"Stage2CoreLhmAboxBefore", v);
        WritePhys32(0x12002070ull, (v & ~(1u << 20)) | (1u << 21));
    }
    if (ReadPhys32(0x12003034ull, &v))
    {
        AudioHwLogDword(L"Stage2CoreQchAboxBefore", v);
        WritePhys32(0x12003034ull, v & ~1u);
    }
}

static VOID SetupDispaudAudioClocks(AUDIO_HW_CTX *Ctx)
{
    PUCHAR cmu = Ctx->CmuDispaudVa;
    ULONG i, con0;
    static const ULONG qchOffsets[] = { 0x3000u, 0x3004u, 0x300Cu, 0x3034u, 0x3044u, 0x304Cu };

    AudioHwLogDword(L"Stage2DispaudGat206c", ReadReg32(cmu, DISPAUD_GAT_AXI_US));
    AudioHwLogDword(L"Stage2DispaudGat20d0", ReadReg32(cmu, DISPAUD_GAT_SMMU_ABOX));
    AudioHwLogDword(L"Stage2Gat2024Before", ReadReg32(cmu, 0x2024u));
    AudioHwLogDword(L"Stage2Gat20b4Before", ReadReg32(cmu, 0x20B4u));
    AudioHwLogDword(L"Stage2Qch3004Before", ReadReg32(cmu, 0x3004u));
    AudioHwLogDword(L"Stage2DispaudQch3000", ReadReg32(cmu, 0x3000u));
    AudioHwLogDword(L"Stage2DispaudQch300c", ReadReg32(cmu, 0x300Cu));
    AudioHwLogDword(L"Stage2DispaudQch3034", ReadReg32(cmu, 0x3034u));
    AudioHwLogDword(L"Stage2DispaudQch3044", ReadReg32(cmu, 0x3044u));
    {
        ULONG smmuSts = 0, val = 0;
        if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS + 0x0008ull, &smmuSts))
            AudioHwLogDword(L"Stage2SmmuSts", smmuSts);
        if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS + 0x0034ull, &val))
            AudioHwLogDword(L"Stage2SmmuVer", val);
        if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS + 0x0004ull, &val))
            AudioHwLogDword(L"Stage2SmmuCfg", val);
        if (ReadPhys32(EXYNOS_PMU_PHYS + 0x2524ull, &val))
            AudioHwLogDword(L"Stage2AboxCa7Sts", val);
        WritePhys32(EXYNOS_SMMU_ABOX_PHYS, 0x00000000u);
    }

    for (i = 0; i < ARRAYSIZE(qchOffsets); ++i) {
        ULONG q = ReadReg32(cmu, qchOffsets[i]);
        WriteReg32(cmu, qchOffsets[i], (q & ~1u) | 2u);
    }

    OpenGateIfManual(cmu, DISPAUD_GAT_ABOX_ACLK);
    OpenGateIfManual(cmu, DISPAUD_GAT_ABOX_UAIF3);
    OpenGateIfManual(cmu, DISPAUD_GAT_ABOX_CCLK_ASB);
    OpenGateIfManual(cmu, 0x2024u); /* ABOX CCLK_CA7 */
    OpenGateIfManual(cmu, 0x20B4u); /* RSTNSYNC_CLK_AUD_CPU */
    OpenGateIfManual(cmu, 0x20B8u); /* RSTNSYNC_CLK_AUD_PCLKDBG */
    WriteReg32(cmu, 0x1818u, (ReadReg32(cmu, 0x1818u) & ~0xFu) | 1u); /* DIV_CLK_AUD_PLL = /2 */
    WriteReg32(cmu, 0x1000u, ReadReg32(cmu, 0x1000u) & ~1u); /* MUX_CLK_AUD_CPU = DIV_CLK_AUD_PLL */
    WriteReg32(cmu, 0x1004u, ReadReg32(cmu, 0x1004u) & ~1u); /* MUX_CLK_AUD_CPU_HCH = MUX_CLK_AUD_CPU */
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

    WriteReg32(cmu, DISPAUD_PLL_AUD_LOCKTIME, 150u);
    WriteReg32(cmu, DISPAUD_PLL_AUD_CON3, 24319u);
    con0 = ReadReg32(cmu, DISPAUD_PLL_AUD_CON0);
    con0 &= ~((0x3FFu << 16) | (0x3Fu << 8) | 0x7u);
    con0 |= (1u << 31) | (45u << 16) | (1u << 8) | 0u;
    WriteReg32(cmu, DISPAUD_PLL_AUD_CON0, con0);

    for (i = 0; i < 1000u && !(ReadReg32(cmu, DISPAUD_PLL_AUD_CON0) & (1u << 29)); ++i)
        KeStallExecutionProcessor(10);

    WriteReg32(cmu, DISPAUD_DIV_AUD_BUS, (ReadReg32(cmu, DISPAUD_DIV_AUD_BUS) & ~0x7u) | 5u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_DIV_AUD_BUS) & (1u << 16)); ++i)
        KeStallExecutionProcessor(5);

    WriteReg32(cmu, DISPAUD_DIV_AUD_AUDIF, (ReadReg32(cmu, DISPAUD_DIV_AUD_AUDIF) & ~0x1FFu) | 47u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_DIV_AUD_AUDIF) & (1u << 16)); ++i)
        KeStallExecutionProcessor(5);

    WriteReg32(cmu, DISPAUD_MUX_AUD_UAIF3, ReadReg32(cmu, DISPAUD_MUX_AUD_UAIF3) & ~0x1u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_MUX_AUD_UAIF3) & (1u << 16)); ++i)
        KeStallExecutionProcessor(5);

    WriteReg32(cmu, DISPAUD_DIV_AUD_UAIF3, (ReadReg32(cmu, DISPAUD_DIV_AUD_UAIF3) & ~0x1Fu) | 15u);
    for (i = 0; i < 100u && (ReadReg32(cmu, DISPAUD_DIV_AUD_UAIF3) & (1u << 16)); ++i)
        KeStallExecutionProcessor(5);
}

static NTSTATUS InitSma1301Amp(AUDIO_HW_CTX *Ctx)
{
    NTSTATUS status;
    UCHAR devInfo = 0, sts1 = 0;
    BOOLEAN isEs1;

    status = SmaReadReg(Ctx, SMA1301_REG_DEVICE_INFO, &devInfo);
    if (!NT_SUCCESS(status)) return status;
    if (devInfo != SMA1301_DEVICE_ID_VALUE) return STATUS_NO_SUCH_DEVICE;

    status = SmaReadReg(Ctx, SMA1301_REG_STATUS1, &sts1);
    if (!NT_SUCCESS(status)) return status;
    isEs1 = ((sts1 & 0x38u) == 0x28u);

    SmaWriteReg(Ctx, SMA1301_REG_SYSTEM_CTRL, 0x80u);
    SmaWriteReg(Ctx, SMA1301_REG_SPK_VOL, Ctx->AmpVolumeReg);
    SmaWriteReg(Ctx, SMA1301_REG_MUTE_VOL_CTRL, 0xFFu); /* start muted */
    SmaWriteReg(Ctx, SMA1301_REG_SYSTEM_CTRL1, 0x04u);    /* SPK_MONO */
    SmaWriteReg(Ctx, SMA1301_REG_SYSTEM_CTRL2, 0x01u);    /* MONOMIX_ON */
    SmaWriteReg(Ctx, SMA1301_REG_MODULATOR, 0x12u);

    for (UCHAR r = 0x2Cu; r <= 0x30u; ++r)
        SmaUpdateBits(Ctx, r, 0x20u, 0x20u);

    SmaWriteReg(Ctx, SMA1301_REG_BOOST_CTRL1, 0x5Au);
    SmaUpdateBits(Ctx, SMA1301_REG_BOOST_CTRL2, 0x20u, 0x20u);
    SmaUpdateBits(Ctx, SMA1301_REG_BOOST_CTRL4, isEs1 ? 0x4Du : 0x4Cu, isEs1 ? 0x4Du : 0x4Cu);
    SmaWriteReg(Ctx, SMA1301_REG_CLASS_G_CTRL, 0x42u);
    SmaWriteReg(Ctx, SMA1301_REG_FDPEC_CTRL, 0x80u);
    SmaWriteReg(Ctx, SMA1301_REG_BOOST_CTRL5, 0x05u);

    if (isEs1)
    {
        SmaWriteReg(Ctx, SMA1301_REG_CLK_MON, 0x00u);
        SmaWriteReg(Ctx, SMA1301_REG_BOOST_CTRL6, 0x29u);
        SmaWriteReg(Ctx, SMA1301_REG_OTP_TRM0, 0x86u);
    }
    else
    {
        SmaWriteReg(Ctx, SMA1301_REG_CLK_MON, 0x38u);
        SmaWriteReg(Ctx, SMA1301_REG_BOOST_CTRL6, 0x21u);
        SmaWriteReg(Ctx, SMA1301_REG_OTP_TRM0, 0xA6u);
    }

    SmaWriteReg(Ctx, SMA1301_REG_BOOST_CTRL7, 0xF3u);
    SmaUpdateBits(Ctx, SMA1301_REG_INPUT1_CTRL3, 0x10u, 0x00u);

    SmaWriteReg(Ctx, SMA1301_REG_INPUT1_CTRL1, 0x00u);
    SmaWriteReg(Ctx, SMA1301_REG_TOP_MAN2, 0x08u);
    SmaWriteReg(Ctx, SMA1301_REG_PLL_POST_N, isEs1 ? 0x06u : 0x07u);
    SmaWriteReg(Ctx, SMA1301_REG_PLL_N, isEs1 ? 0xC0u : 0xE0u);
    SmaWriteReg(Ctx, SMA1301_REG_PLL_A_SETTING, 0x00u);
    SmaWriteReg(Ctx, SMA1301_REG_PLL_P_CP, 0x00u);
    SmaWriteReg(Ctx, SMA1301_REG_PLL_INPUT, 0x03u);
    SmaUpdateBits(Ctx, SMA1301_REG_PLL_POST_N, 0x20u, 0x20u);

    return STATUS_SUCCESS;
}

NTSTATUS AudioHwInit(
    _Inout_ AUDIO_HW_CTX *Ctx,
    _In_ PHYSICAL_ADDRESS AboxPa,
    _In_ ULONG AboxLen,
    _In_ PHYSICAL_ADDRESS CmuPa,
    _In_ ULONG CmuLen,
    _In_ LARGE_INTEGER SpbConnectionId)
{
    WCHAR pathBuf[128];
    UNICODE_STRING path;
    NTSTATUS status;
    ULONG i;

    RtlZeroMemory(Ctx, sizeof(*Ctx));
    Ctx->AmpVolumeReg = SMA1301_DEFAULT_VOL;
    Ctx->AmpMuted = FALSE;

    Ctx->AboxVa = (PUCHAR)MmMapIoSpaceEx(AboxPa, AboxLen, PAGE_READWRITE | PAGE_NOCACHE);
    Ctx->AboxLen = AboxLen;
    Ctx->CmuDispaudVa = (PUCHAR)MmMapIoSpaceEx(CmuPa, CmuLen, PAGE_READWRITE | PAGE_NOCACHE);
    Ctx->CmuDispaudLen = CmuLen;
    if (!Ctx->AboxVa || !Ctx->CmuDispaudVa)
    {
        AudioHwCleanup(Ctx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlInitEmptyUnicodeString(&path, pathBuf, sizeof(pathBuf));
    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, SpbConnectionId.LowPart, SpbConnectionId.HighPart);
    if (!NT_SUCCESS(status))
    {
        AudioHwCleanup(Ctx);
        return status;
    }

    status = IoGetDeviceObjectPointer(&path, FILE_ALL_ACCESS, &Ctx->SpbFileObject, &Ctx->SpbDeviceObject);
    if (!NT_SUCCESS(status))
    {
        AudioHwCleanup(Ctx);
        return status;
    }

    SetupPlatformClocksAndPins();
    SetupDispaudAudioClocks(Ctx);

    /* Read ABOX_MAGIC (set by Mu-Silicium UEFI SEC SMC 0x82000501) without overwriting it */
    {
        ULONG magic = 0;
        if (ReadPhys32(EXYNOS_PMU_PHYS + 0x0814ull, &magic))
        {
            AudioHwLogDword(L"Stage2AboxMagic", magic);
        }
    }

    /* Power on ABOX subsystem & disable Q-channel gating */
    WriteReg32(Ctx->AboxVa, ABOX_SYSPOWER_CTRL, 1u);
    for (i = 0; i < 1000u && !(ReadReg32(Ctx->AboxVa, ABOX_SYSPOWER_STATUS) & 1u); ++i)
        KeStallExecutionProcessor(10);
    WriteReg32(Ctx->AboxVa, ABOX_QCHANNEL_DISABLE, 0x7FFFFFFFu);

    /* Boot Calliope (ABOX_CA7) with calliope_sram.bin + calliope_dram.bin + SysMMU 1:1/0x14B00000 */
    {
        PHYSICAL_ADDRESS low = {0}, high = {0}, boundary = {0};
        PUCHAR dramAlloc = NULL, ptAlloc = NULL, sramVa = NULL;
        low.QuadPart = 0x80000000ull;
        high.QuadPart = 0xFFFFFFFFull;
        dramAlloc = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(0x300000u, low, high, boundary, MmNonCached);
        ptAlloc = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(0x8000u, low, high, boundary, MmNonCached);
        if (dramAlloc && ptAlloc) {
            ULONGLONG dramPhysRaw = (ULONGLONG)MmGetPhysicalAddress(dramAlloc).QuadPart;
            ULONGLONG dramPhys = (dramPhysRaw + 0xFFFFFull) & ~0xFFFFFull;
            PUCHAR dramVa = dramAlloc + (SIZE_T)(dramPhys - dramPhysRaw);

            ULONGLONG ptPhysRaw = (ULONGLONG)MmGetPhysicalAddress(ptAlloc).QuadPart;
            ULONGLONG ptPhys = (ptPhysRaw + 0x3FFFull) & ~0x3FFFull;
            volatile ULONG *ptVa = (volatile ULONG *)(ptAlloc + (SIZE_T)(ptPhys - ptPhysRaw));

            ULONG k = 0, val = 0, magic = 0;
            RtlZeroMemory(dramVa, 0x200000u);
            RtlCopyMemory(dramVa, g_CalliopeDram, CALLIOPE_DRAM_SIZE);

            for (k = 0; k < 4096u; ++k)
                ptVa[k] = (k << 20) | 0x2u;
            ptVa[0x800u] = (ULONG)(dramPhys & 0xFFF00000u) | 0x2u;
            ptVa[0x801u] = (ULONG)((dramPhys + 0x100000u) & 0xFFF00000u) | 0x2u;

            WritePhys32(EXYNOS_SMMU_ABOX_PHYS, 0x0u);
            WritePhys32(EXYNOS_SMMU_ABOX_PHYS + 0x0014ull, (ULONG)(ptPhys >> 12));
            WritePhys32(EXYNOS_SMMU_ABOX_PHYS + 0x000Cull, 0x1u);
            WritePhys32(EXYNOS_SMMU_ABOX_PHYS, 0x5u);

            if (ReadPhys32(EXYNOS_PMU_PHYS + 0x2528ull, &val))
                WritePhys32(EXYNOS_PMU_PHYS + 0x2528ull, val & ~0x8000u);
            if (ReadPhys32(EXYNOS_PMU_PHYS + 0x2520ull, &val))
                WritePhys32(EXYNOS_PMU_PHYS + 0x2520ull, val & ~1u);

            {
                PHYSICAL_ADDRESS sramPa = {0};
                sramPa.QuadPart = 0x14B00000ull;
                sramVa = (PUCHAR)MmMapIoSpace(sramPa, 0x28000u, MmNonCached);
                if (sramVa) {
                    for (k = 0; k < 0x28000u; k += 4u)
                        WriteReg32(sramVa, k, 0u);
                    for (k = 0; k < CALLIOPE_SRAM_SIZE; k += 4u)
                        WriteReg32(sramVa, k, g_CalliopeSram[k >> 2]);
                    AudioHwLogDword(L"Stage2SramWord0", ReadReg32(sramVa, 0u));
                    MmUnmapIoSpace(sramVa, 0x28000u);
                }
            }

            WriteReg32(Ctx->AboxVa, 0x0024u, 0xFFF00000u);
            WriteReg32(Ctx->AboxVa, 0x0028u, 0x14B00000u);
            WritePhys32(EXYNOS_PMU_PHYS + 0x0814ull, 0u);

            if (ReadPhys32(EXYNOS_PMU_PHYS + 0x2520ull, &val))
                WritePhys32(EXYNOS_PMU_PHYS + 0x2520ull, val | 1u);
            KeStallExecutionProcessor(100);
            if (ReadPhys32(EXYNOS_PMU_PHYS + 0x2528ull, &val))
                WritePhys32(EXYNOS_PMU_PHYS + 0x2528ull, val | 0x8000u);

            for (k = 0; k < 200u; ++k) {
                if (ReadPhys32(EXYNOS_PMU_PHYS + 0x0814ull, &magic) && magic == 0xAB0CAB0Cu)
                    break;
                KeStallExecutionProcessor(1000);
            }
            AudioHwLogDword(L"Stage2CalliopeMagic", magic);
            if (ReadPhys32(EXYNOS_PMU_PHYS + 0x2524ull, &val))
                AudioHwLogDword(L"Stage2CalliopeCa7Sts", val);
            if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS, &val))
                AudioHwLogDword(L"Stage2CalliopeSmmuCtrl", val);
            if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS + 0x0018ull, &val))
                AudioHwLogDword(L"Stage2CalliopeSmmuInt", val);
            if (ReadPhys32(EXYNOS_SMMU_ABOX_PHYS + 0x0008ull, &val))
                AudioHwLogDword(L"Stage2CalliopeSmmuSts", val);
        }
    }

    /* Static SPUS -> SIFS1 (MIXP) -> UAIF3 route with 48 kHz SIFS_CNT (196.608 MHz ACLK) */
    WriteReg32(Ctx->AboxVa, ABOX_SPUS_CTRL0, 0x00000000u);
    WriteReg32(Ctx->AboxVa, ABOX_SPUS_CTRL1, 0x00000009u);
    WriteReg32(Ctx->AboxVa, 0x0208u, 0x00000001u);
    WriteReg32(Ctx->AboxVa, ABOX_CTRL_SIFS_CNT0, 0x00001FF9u);
    WriteReg32(Ctx->AboxVa, ABOX_CTRL_SIFS_CNT1, 0x00001FF9u);
    WriteReg32(Ctx->AboxVa, ABOX_ROUTE_CTRL0, (ReadReg32(Ctx->AboxVa, ABOX_ROUTE_CTRL0) & ~(0xFu << 12)) | (2u << 12));
    WriteReg32(Ctx->AboxVa, ABOX_UAIF3_CTRL1, 0x0984F000u);
    /* Start UAIF3 BCLK before SMA1301 init so its PLL locks cleanly */
    WriteReg32(Ctx->AboxVa, ABOX_UAIF3_CTRL0, (1u << 2) | (1u << 0));
    KeStallExecutionProcessor(1000);

    status = InitSma1301Amp(Ctx);
    if (!NT_SUCCESS(status))
    {
        AudioHwCleanup(Ctx);
        return status;
    }

    return STATUS_SUCCESS;
}

VOID AudioHwCleanup(_Inout_ AUDIO_HW_CTX *Ctx)
{
    AudioHwStopStream(Ctx);
    if (Ctx->SpbFileObject)
    {
        ObDereferenceObject(Ctx->SpbFileObject);
        Ctx->SpbFileObject = NULL;
        Ctx->SpbDeviceObject = NULL;
    }
    if (Ctx->AboxVa)
    {
        WriteReg32(Ctx->AboxVa, ABOX_UAIF3_CTRL0, 0u);
        MmUnmapIoSpace(Ctx->AboxVa, Ctx->AboxLen);
        Ctx->AboxVa = NULL;
    }
    if (Ctx->CmuDispaudVa)
    {
        MmUnmapIoSpace(Ctx->CmuDispaudVa, Ctx->CmuDispaudLen);
        Ctx->CmuDispaudVa = NULL;
    }
}

NTSTATUS AudioHwStartStream(
    _Inout_ AUDIO_HW_CTX *Ctx,
    _In_ ULONG PhysStart,
    _In_ ULONG BufferBytes,
    _In_ ULONG PeriodBytes)
{
    PUCHAR abox = Ctx->AboxVa;
    ULONG ctrl0;
    ULONG alignedPeriod;
    ULONG i;

    if (!abox || !PhysStart || !BufferBytes) return STATUS_INVALID_PARAMETER;

    /* Re-ensure ABOX power, Q-channel, and routing (clocks already initialized at StartDevice) */
    WriteReg32(abox, ABOX_SYSPOWER_CTRL, 1u);
    for (i = 0; i < 1000u && !(ReadReg32(abox, ABOX_SYSPOWER_STATUS) & 1u); ++i)
        KeStallExecutionProcessor(10);
    WriteReg32(abox, ABOX_QCHANNEL_DISABLE, 0x7FFFFFFFu);

    WriteReg32(abox, ABOX_SPUS_CTRL0, 0x00000002u); /* SIFS0 first (Stage 1 startup) */
    WriteReg32(abox, ABOX_SPUS_CTRL1, 0x00000009u);
    WriteReg32(abox, ABOX_CTRL_SIFS_CNT0, 0x00001FF9u);
    WriteReg32(abox, ABOX_CTRL_SIFS_CNT1, 0x00001FF9u);
    WriteReg32(abox, ABOX_ROUTE_CTRL0, (ReadReg32(abox, ABOX_ROUTE_CTRL0) & ~(0xFu << 12)) | (1u << 12));
    WriteReg32(abox, ABOX_UAIF3_CTRL1, 0x0984F000u);

    alignedPeriod = (PeriodBytes & ~0xFu);
    if (alignedPeriod < 64u) alignedPeriod = 64u;
    if (alignedPeriod > 65520u) alignedPeriod = 65520u;

    WriteReg32(abox, 0x1020u, 0x00000040u);
    WriteReg32(abox, ABOX_RDMA0_VOL_FACTOR, 0x00800000u);
    WriteReg32(abox, ABOX_RDMA0_VOL_CHANGE, 0x00000000u);
    WriteReg32(abox, ABOX_RDMA0_BUF_STR, PhysStart);
    WriteReg32(abox, ABOX_RDMA0_BUF_END, PhysStart + (BufferBytes & ~0xFu));
    WriteReg32(abox, ABOX_RDMA0_STR_POINT, PhysStart);
    WriteReg32(abox, ABOX_RDMA0_BUF_OFFSET, alignedPeriod);

    /* Unmute SMA1301 at configured volume & mute state before starting RDMA0 */
    SmaWriteReg(Ctx, SMA1301_REG_SPK_VOL, Ctx->AmpVolumeReg);
    SmaUpdateBits(Ctx, SMA1301_REG_SYSTEM_CTRL, 0x01u, 0x01u);
    SmaWriteReg(Ctx, SMA1301_REG_SYSTEM_CTRL1, 0x04u);
    SmaUpdateBits(Ctx, SMA1301_REG_MUTE_VOL_CTRL, 0x01u, Ctx->AmpMuted ? 0x01u : 0x00u);

    ctrl0 = (0x09u << 8) | (1u << 5) | (1u << 4) | (8u << 19);
    WriteReg32(abox, ABOX_RDMA0_CTRL0, ctrl0);
    WriteReg32(abox, ABOX_RDMA0_CTRL0, ctrl0 | 1u);
    WriteReg32(abox, ABOX_RDMA0_CTRL1, 1u);

    WriteReg32(abox, ABOX_UAIF3_CTRL0, (1u << 2) | (1u << 0));
    KeStallExecutionProcessor(1000);

    /* Switch SIFS0 -> SIFS1 (MIXP) + MIXP_FLUSH + RDMA0 re-trigger (exact Stage 1 sequence) */
    WriteReg32(abox, ABOX_SPUS_CTRL0, 0x00000000u);
    WriteReg32(abox, 0x0208u, 0x00000001u);
    WriteReg32(abox, ABOX_ROUTE_CTRL0, (ReadReg32(abox, ABOX_ROUTE_CTRL0) & ~(0xFu << 12)) | (2u << 12));
    WriteReg32(abox, ABOX_RDMA0_CTRL1, 1u);

    Ctx->StreamRunning = TRUE;
    return STATUS_SUCCESS;
}

VOID AudioHwStopStream(_Inout_ AUDIO_HW_CTX *Ctx)
{
    if (!Ctx->StreamRunning) return;
    Ctx->StreamRunning = FALSE;

    if (Ctx->SpbDeviceObject)
    {
        SmaUpdateBits(Ctx, SMA1301_REG_MUTE_VOL_CTRL, 0x01u, 0x01u);
    }
    if (Ctx->AboxVa)
    {
        WriteReg32(Ctx->AboxVa, ABOX_RDMA0_CTRL0, ReadReg32(Ctx->AboxVa, ABOX_RDMA0_CTRL0) & ~1u);
    }
}

ULONG AudioHwGetRdmaPos(_In_ AUDIO_HW_CTX *Ctx, _In_ ULONG BufferBytes)
{
    ULONG sts;
    ULONG offsetBytes;

    if (!Ctx->AboxVa || !BufferBytes) return 0;
    sts = ReadReg32(Ctx->AboxVa, ABOX_RDMA0_STATUS);
    offsetBytes = ((sts >> 16) & 0x1FFFu) << 4;
    return offsetBytes % BufferBytes;
}

ULONG AudioHwReadReg(_In_ AUDIO_HW_CTX *Ctx, _In_ ULONG Offset)
{
    return Ctx && Ctx->AboxVa ? ReadReg32(Ctx->AboxVa, Offset) : 0u;
}

VOID AudioHwSetVolume(_Inout_ AUDIO_HW_CTX *Ctx, _In_ LONG DbFixed)
{
    /* Windows DbFixed is in 1/65536 dB: 0 = 0 dB, -96*65536 = -96 dB */
    LONG halfDbSteps;
    ULONG reg;

    Ctx->VolumeDbFixed = DbFixed;
    if (DbFixed >= 0)
    {
        reg = SMA1301_DEFAULT_VOL;
    }
    else
    {
        halfDbSteps = (-DbFixed) >> 15; /* 0.5 dB per step */
        reg = (ULONG)SMA1301_DEFAULT_VOL + (ULONG)halfDbSteps;
        if (reg > 0xFFu) reg = 0xFFu;
    }

    Ctx->AmpVolumeReg = (UCHAR)reg;
    if (Ctx->SpbDeviceObject && Ctx->StreamRunning)
    {
        SmaWriteReg(Ctx, SMA1301_REG_SPK_VOL, Ctx->AmpVolumeReg);
    }
}

VOID AudioHwLogDword(_In_ PCWSTR Name, _In_ ULONG Value)
{
    HANDLE hKey = NULL;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyPath, valName;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;

    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\S5E7885Audio\\Parameters");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL)))
    {
        RtlInitUnicodeString(&valName, Name);
        (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(hKey);
    }
}

VOID AudioHwSetMute(_Inout_ AUDIO_HW_CTX *Ctx, _In_ BOOLEAN Mute)
{
    Ctx->AmpMuted = Mute;
    if (Ctx->SpbDeviceObject && Ctx->StreamRunning)
    {
        SmaUpdateBits(Ctx, SMA1301_REG_MUTE_VOL_CTRL, 0x01u, Mute ? 0x01u : 0x00u);
    }
}
