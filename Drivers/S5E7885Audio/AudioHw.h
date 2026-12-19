#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <spb.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>

/*
 * Physical base addresses (Exynos 7885 / SM-A105F)
 * Exposed in ACPI _CRS on ACPI\EXNS788A or mapped for platform bringup.
 */
#define EXYNOS_ABOX_PHYS            0x14A50000ull
#define EXYNOS_ABOX_SIZE            0x00003000u

#define EXYNOS_ABOX_GICD_PHYS       0x14AF1000ull
#define EXYNOS_ABOX_GICD_SIZE       0x00001000u

#define EXYNOS_ABOX_GICC_PHYS       0x14AF2000ull
#define EXYNOS_ABOX_GICC_SIZE       0x00001004u

#define EXYNOS_CMU_DISPAUD_PHYS     0x14800000ull
#define EXYNOS_CMU_DISPAUD_SIZE     0x00004000u

#define EXYNOS_CMU_PERI_PHYS        0x10010000ull
#define EXYNOS_CMU_TOP_PHYS         0x12060000ull
#define EXYNOS_PMU_PHYS             0x11C80000ull
#define EXYNOS_PINCTRL_DISPAUD_PHYS 0x148F0000ull
#define EXYNOS_PINCTRL_PERI_PHYS    0x139B0000ull
#define EXYNOS_SMMU_ABOX_PHYS       0x14A30000ull

/* PMU offsets */
#define PMU_ABOX_OPTION_OFF         0x1308u
#define PMU_PAD_RET_ABOX_OPT_OFF    0x3048u
#define PMU_PD_DISPAUD_CFG_OFF      0x4020u
#define PMU_PD_DISPAUD_STS_OFF      0x4024u

/* PINCTRL_PERI (0x139B0000) GPP3 (I2C3: gpp3-0 SDA, gpp3-1 SCL) */
#define GPP3_CON_OFF                0x0080u
#define GPP3_PUD_OFF                0x0088u

/* PINCTRL_DISPAUD (0x148F0000) GPB2 (UAIF3: gpb2-0..3) */
#define GPB2_CON_OFF                0x0040u
#define GPB2_PUD_OFF                0x0048u

/* CMU_TOP / CMU_PERI gate offsets */
#define CMU_TOP_PERI_BUS_OFF        0x207Cu
#define CMU_PERI_BUSP1_HCLK_OFF     0x201Cu
#define CMU_PERI_I2C3_PCLK_OFF      0x2044u

/* CMU_DISPAUD (0x14800000) offsets */
#define DISPAUD_PLL_AUD_LOCKTIME    0x0000u
#define DISPAUD_PLL_AUD_CON0        0x0160u
#define DISPAUD_PLL_AUD_CON3        0x016Cu
#define DISPAUD_MUX_AUD_UAIF3       0x1014u
#define DISPAUD_DIV_AUD_AUDIF       0x1800u
#define DISPAUD_DIV_AUD_BUS         0x1804u
#define DISPAUD_DIV_AUD_UAIF3       0x1824u

#define DISPAUD_GAT_ABOX_ACLK       0x200Cu
#define DISPAUD_GAT_ABOX_UAIF3      0x201Cu
#define DISPAUD_GAT_ABOX_CCLK_ASB   0x2020u
#define DISPAUD_GAT_AXI_US          0x206Cu
#define DISPAUD_GAT_LHS_AXI_ABOX    0x2088u
#define DISPAUD_GAT_PERI_ACLKM      0x2090u
#define DISPAUD_GAT_PERI_ACLKS      0x2094u
#define DISPAUD_GAT_PERI_PCLK       0x2098u
#define DISPAUD_GAT_RST_AUD_BUS     0x20ACu
#define DISPAUD_GAT_RST_CPU_ACLK    0x20B0u
#define DISPAUD_GAT_RST_AUD_UAIF3   0x20C4u
#define DISPAUD_GAT_SMMU_ABOX       0x20D0u
#define DISPAUD_GAT_SYSREG          0x20DCu
#define DISPAUD_GAT_XIU_P           0x20E4u

/* ABOX (0x14A50000) offsets */
#define ABOX_SYSPOWER_CTRL          0x0010u
#define ABOX_SYSPOWER_STATUS        0x0014u
#define ABOX_SYSTEM_CONFIG0         0x0020u
#define ABOX_DYN_CLOCK_OFF          0x0034u
#define ABOX_QCHANNEL_DISABLE       0x0038u
#define ABOX_ROUTE_CTRL0            0x0040u
#define ABOX_SPUS_CTRL0             0x0200u
#define ABOX_SPUS_CTRL1             0x0204u
#define ABOX_SPUS_CTRL2             0x0208u
#define ABOX_CTRL_SIFS_CNT0         0x0280u
#define ABOX_CTRL_SIFS_CNT1         0x0284u
#define ABOX_UAIF3_CTRL0            0x0530u
#define ABOX_UAIF3_CTRL1            0x0534u
#define ABOX_UAIF3_STATUS           0x053Cu

/* ABOX RDMA0 (0x14A51000) offsets */
#define ABOX_RDMA0_CTRL0            0x1000u
#define ABOX_RDMA0_CTRL1            0x1004u
#define ABOX_RDMA0_BUF_STR          0x1008u
#define ABOX_RDMA0_BUF_END          0x100Cu
#define ABOX_RDMA0_BUF_OFFSET       0x1010u
#define ABOX_RDMA0_STR_POINT        0x1014u
#define ABOX_RDMA0_VOL_FACTOR       0x1018u
#define ABOX_RDMA0_VOL_CHANGE       0x101Cu
#define ABOX_RDMA0_STATUS           0x1030u

/* SMA1301 registers */
#define SMA1301_REG_SYSTEM_CTRL     0x00u
#define SMA1301_REG_INPUT1_CTRL1    0x01u
#define SMA1301_REG_INPUT1_CTRL2    0x02u
#define SMA1301_REG_INPUT1_CTRL3    0x03u
#define SMA1301_REG_SPK_VOL         0x0Au
#define SMA1301_REG_MUTE_VOL_CTRL   0x0Eu
#define SMA1301_REG_SYSTEM_CTRL1    0x10u
#define SMA1301_REG_SYSTEM_CTRL2    0x11u
#define SMA1301_REG_SYSTEM_CTRL3    0x12u
#define SMA1301_REG_MODULATOR       0x14u
#define SMA1301_REG_TONE_FINE_VOL   0x2Cu
#define SMA1301_REG_CLK_MON         0x37u
#define SMA1301_REG_BOOST_CTRL1     0x3Bu
#define SMA1301_REG_BOOST_CTRL2     0x3Cu
#define SMA1301_REG_BOOST_CTRL4     0x3Fu
#define SMA1301_REG_PLL_POST_N      0x8Bu
#define SMA1301_REG_PLL_N           0x8Cu
#define SMA1301_REG_PLL_A_SETTING   0x8Du
#define SMA1301_REG_PLL_P_CP        0x8Eu
#define SMA1301_REG_PLL_INPUT       0x8Fu
#define SMA1301_REG_CLASS_G_CTRL    0x91u
#define SMA1301_REG_FDPEC_CTRL      0x92u
#define SMA1301_REG_BOOST_CTRL5     0x94u
#define SMA1301_REG_BOOST_CTRL6     0x95u
#define SMA1301_REG_BOOST_CTRL7     0x96u
#define SMA1301_REG_OTP_TRM0        0x97u
#define SMA1301_REG_TOP_MAN2        0xA2u
#define SMA1301_REG_STATUS1         0xFAu
#define SMA1301_REG_DEVICE_INFO     0xFFu

#define SMA1301_DEVICE_ID_VALUE     0x0Au
#define SMA1301_DEFAULT_VOL         0x32u /* 0 dB from a10_fdt.dtb */

/* 48 kHz, 16-bit stereo: 192000 bytes/sec. 160 ms ring buffer = 30720 bytes (16B aligned) */
#define AUDIO_DMA_BUFFER_BYTES      30720u
#define AUDIO_DMA_PERIOD_BYTES      3840u /* 20 ms */

typedef struct
{
    WDFDEVICE Device;
    WDFDRIVER Driver;

    LARGE_INTEGER SpbConnectionId;
    BOOLEAN HasSpb;
    WDFIOTARGET SpbTarget;

    PUCHAR AboxVa;
    SIZE_T AboxLen;
    PUCHAR CmuDispaudVa;
    SIZE_T CmuDispaudLen;

    PVOID DmaBuffer;
    PHYSICAL_ADDRESS DmaPhys;
} DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, DeviceGetContext)

VOID AudioLogDword(WDFDRIVER Driver, PCWSTR Name, ULONG Value);
NTSTATUS AudioRunStage1Bringup(DEVICE_CONTEXT *Context);
VOID AudioStopPlayback(DEVICE_CONTEXT *Context);
