#pragma once

#define SEC_TS_EVENT_SIZE                  8u
#define SEC_TS_MAX_EVENTS                  32u
#define SEC_TS_MAX_CONTACTS                10u

#define SEC_TS_CMD_SENSE_ON                0x10u
#define SEC_TS_CMD_SENSE_OFF               0x11u
#define SEC_TS_CMD_SW_RESET                0x12u
#define SEC_TS_READ_DEVICE_ID              0x22u
#define SEC_TS_CMD_SET_TOUCHFUNCTION       0x30u
#define SEC_TS_READ_BOOT_STATUS            0x55u
#define SEC_TS_READ_ONE_EVENT              0x60u
#define SEC_TS_READ_ALL_EVENT              0x61u
#define SEC_TS_CMD_CLEAR_EVENT_STACK       0x62u
#define SEC_TS_READ_TS_STATUS              0xAFu

#define SEC_TS_COORDINATE_EVENT            0u
#define SEC_TS_STATUS_EVENT                1u
#define SEC_TS_GESTURE_EVENT               2u
#define SEC_TS_EMPTY_EVENT                 3u

#define SEC_TS_COORDINATE_ACTION_NONE      0u
#define SEC_TS_COORDINATE_ACTION_PRESS     1u
#define SEC_TS_COORDINATE_ACTION_MOVE      2u
#define SEC_TS_COORDINATE_ACTION_RELEASE   3u

#define TYPE_STATUS_EVENT_INFO             2u
#define TYPE_STATUS_EVENT_VENDOR_INFO      7u
#define SEC_TS_ACK_BOOT_COMPLETE           0x00u

#define SEC_TS_BIT_SETFUNC_TOUCH           0x0001u

#define CONTROL_FEATURE_REPORT_ID          0x54u
#define SEC_POWER_RAIL_COUNT               2u
