#pragma once

#define HSI2C_FUNC_MODE_I2C              (1u << 0)
#define HSI2C_MASTER                     (1u << 3)
#define HSI2C_RXCHON                     (1u << 6)
#define HSI2C_TXCHON                     (1u << 7)
#define HSI2C_EXT_MSB                    (1u << 29)
#define HSI2C_EXT_ADDR                   (1u << 30)
#define HSI2C_SW_RST                     (1u << 31)

#define HSI2C_TRAILING_COUNT             0x00FFFFFFu

#define HSI2C_RXFIFO_EN                  (1u << 0)
#define HSI2C_TXFIFO_EN                  (1u << 1)
#define HSI2C_RXFIFO_TRIGGER_LEVEL(x)    (((ULONG)(x) & 0x3Fu) << 4)
#define HSI2C_TXFIFO_TRIGGER_LEVEL(x)    (((ULONG)(x) & 0x3Fu) << 16)
#define HSI2C_EXYNOS_FIFO_SIZE           16u

#define HSI2C_INT_TRANSFER_DONE          (1u << 7)
#define HSI2C_INT_I2C                    (1u << 9)
#define HSI2C_INT_NO_DEV                 (1u << 10)
#define HSI2C_INT_CHK_TRANS_STATE        (0xFu << 8)

#define HSI2C_TX_FIFO_LVL_MASK           0x7Fu
#define HSI2C_TX_FIFO_EMPTY              (1u << 8)
#define HSI2C_RX_FIFO_EMPTY              (1u << 24)

#define HSI2C_HS_MODE                    (1u << 29)
#define HSI2C_10BIT_ADDR_MODE            (1u << 30)
#define HSI2C_AUTO_MODE                  (1u << 31)

#define HSI2C_READ_WRITE                 (1u << 16)
#define HSI2C_STOP_AFTER_TRANS           (1u << 17)
#define HSI2C_MASTER_RUN                 (1u << 31)

#define HSI2C_TIMEOUT_EN                 (1u << 31)

#define HSI2C_MASTER_ST_MASK             0xFu
#define HSI2C_MASTER_ST_NO_ACK           0xBu
#define HSI2C_MASTER_ST_LOSE             0xCu

#define HSI2C_SLV_ADDR_MAS(x)            (((ULONG)(x) & 0x3FFu) << 10)
#define HSI2C_MASTER_ID(x)               (((ULONG)(x) & 0xFFu) << 24)
#define HSI2C_DEFAULT_MASTER_ID          0x0Du

#define USI_V1_NONE_SW_CONF              0x0u
#define USI_V1_I2C0_SW_CONF              0x1u
#define USI_V1_I2C1_SW_CONF              0x2u
#define USI_V1_I2C0_I2C1_SW_CONF         0x3u
#define USI_V1_UART_SW_CONF              0x8u
#define USI_V1_UART_I2C1_SW_CONF         0xAu
#define USI_V1_SW_CONF_MASK              0xFu

typedef struct
{
    ULONG Control;          // +0x00
    ULONG FifoControl;      // +0x04
    ULONG TrailingControl;  // +0x08
    ULONG Reserved1[5];     // +0x0C..0x1C
    ULONG IntEnable;        // +0x20
    ULONG IntStatus;        // +0x24
    ULONG Reserved2[2];     // +0x28..0x2C
    ULONG FifoStatus;       // +0x30
    ULONG TxData;           // +0x34
    ULONG RxData;           // +0x38
    ULONG Reserved3;        // +0x3C
    ULONG Conf;             // +0x40
    ULONG AutoConf;         // +0x44
    ULONG Timeout;          // +0x48
    ULONG ManualCmd;        // +0x4C
    ULONG TransStatus;      // +0x50
    ULONG TimingHs1;        // +0x54
    ULONG TimingHs2;        // +0x58
    ULONG TimingHs3;        // +0x5C
    ULONG TimingFs1;        // +0x60
    ULONG TimingFs2;        // +0x64
    ULONG TimingFs3;        // +0x68
    ULONG TimingSla;        // +0x6C
    ULONG Address;          // +0x70
    ULONG Reserved4[20];    // +0x74..0xC0
    ULONG UsiCon;           // +0xC4
} HSI2C_REGISTERS;
