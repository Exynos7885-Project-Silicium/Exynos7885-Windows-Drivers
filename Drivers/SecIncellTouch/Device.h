#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <hidport.h>
#include <spb.h>
#include <gpio.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>

#include "Protocol.h"

#define SEC_DEFAULT_XMIN 0u
#define SEC_DEFAULT_XMAX 719u
#define SEC_DEFAULT_YMIN 0u
#define SEC_DEFAULT_YMAX 1519u

#pragma pack(push, 1)
typedef struct
{
    UCHAR Flags;
    UCHAR ContactId;
    USHORT X;
    USHORT Y;
} SEC_HID_POINT;

typedef struct
{
    UCHAR ReportId;
    SEC_HID_POINT Points[SEC_TS_MAX_CONTACTS];
    UCHAR ContactCount;
} SEC_INPUT_REPORT;

typedef struct
{
    UCHAR ReportId;
    UCHAR MaxContacts;
} SEC_FEATURE_REPORT;
#pragma pack(pop)

typedef struct
{
    BOOLEAN Active;
    BOOLEAN PendingRelease;
    USHORT X;
    USHORT Y;
} SEC_CONTACT_STATE;

typedef struct
{
    WDFDEVICE Device;
    WDFQUEUE DefaultQueue;
    WDFQUEUE ManualQueue;
    WDFWAITLOCK Lock;

    LARGE_INTEGER PeripheralId;
    WDFIOTARGET SpbTarget;

    LARGE_INTEGER PowerGpioIds[SEC_POWER_RAIL_COUNT];
    WDFIOTARGET PowerGpioTargets[SEC_POWER_RAIL_COUNT];
    ULONG PowerGpioCount;

    WDFINTERRUPT Interrupt;
    BOOLEAN Ready;

    HID_DESCRIPTOR HidDescriptor;
    HID_DEVICE_ATTRIBUTES HidDeviceAttributes;
    UCHAR *ReportDescriptor;
    ULONG ReportDescriptorLength;

    ULONG XRevert;
    ULONG YRevert;
    ULONG XYExchange;
    ULONG XMin;
    ULONG XMax;
    ULONG YMin;
    ULONG YMax;

    SEC_CONTACT_STATE Contacts[SEC_TS_MAX_CONTACTS];
} DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, DeviceGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD OnDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP OnDeviceCleanup;
EVT_WDF_DEVICE_PREPARE_HARDWARE OnPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE OnReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY OnD0Entry;
EVT_WDF_DEVICE_D0_EXIT OnD0Exit;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL OnIoDeviceControl;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL OnIoInternalDeviceControl;
EVT_WDF_INTERRUPT_ISR OnInterruptIsr;
