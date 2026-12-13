// tgsensor.c - THE FUNCTION DRIVER (KMDF). The driver Windows CHOSE for a TG sensor.
//
// LAYER: kernel mode, loaded by the PnP manager because tgsensor.inf matched the
// hardware ID TGBUS\VID_7467&PID_0001 that tgbus.sys reported for a child PDO.
//
// It never "finds" the device. By the time any code here runs, the device was already
// found (by the bus driver), identified (hardware IDs), and matched (INF ranking).
//
// WHO CALLS WHAT
//   DriverEntry                <- I/O manager, once, when tgsensor.sys is loaded
//   TgSensorEvtDeviceAdd       <- KMDF, inside the PnP manager's AddDevice call: "a PDO you
//                                 match exists; put your FDO on top of it"
//   TgSensorEvtPrepareHardware <- KMDF, inside IRP_MN_START_DEVICE: "the device has its
//                                 resources; get ready to use it"
//   TgSensorEvtIoDeviceControl <- KMDF, when an app (tgfind.exe) calls DeviceIoControl
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include "tg_public.h"

#define TG_TRACE(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "tgsensor: " fmt "\n", __VA_ARGS__)

DRIVER_INITIALIZE                  DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD          TgSensorEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE    TgSensorEvtPrepareHardware;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL TgSensorEvtIoDeviceControl;

typedef struct _TG_SENSOR_CONTEXT {
    ULONG SerialNumber;                // learned from the device in PrepareHardware
} TG_SENSOR_CONTEXT, *PTG_SENSOR_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TG_SENSOR_CONTEXT, TgSensorGetContext)

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TgSensorEvtDeviceAdd);
    TG_TRACE("DriverEntry%s", "");
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}

// ---------------------------------------------------------------------------------------------
// Talking to the hardware. On our software bus, "read a register" = send an internal IOCTL
// DOWN the device stack to the PDO, which the bus driver owns.
// A USB function driver does the same thing with URBs. A PCI function driver does NOT:
// it maps its BAR (see PrepareHardware) and reads registers directly with READ_REGISTER_ULONG.
// ---------------------------------------------------------------------------------------------
static NTSTATUS TgSensorReadRegister(WDFDEVICE Device, ULONG Offset, PULONG Value)
{
    WDF_MEMORY_DESCRIPTOR input, output;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input,  &Offset, sizeof(Offset));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, Value,   sizeof(*Value));

    // WdfDeviceGetIoTarget = "the next driver below me in this device stack" = the PDO.
    // Synchronous send: allowed only at PASSIVE_LEVEL (see ExecutionLevel in EvtDeviceAdd).
    status = WdfIoTargetSendInternalIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
                 IOCTL_TGBUS_INTERNAL_READ_REGISTER, &input, &output, NULL, &bytes);
    if (NT_SUCCESS(status) && bytes != sizeof(ULONG))
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    return status;
}

NTSTATUS TgSensorEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES        attributes;
    WDF_IO_QUEUE_CONFIG          queueConfig;
    WDFDEVICE                    device;
    NTSTATUS                     status;

    UNREFERENCED_PARAMETER(Driver);
    TG_TRACE("EvtDeviceAdd: attaching an FDO on top of the TG bus PDO%s", "");

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = TgSensorEvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TG_SENSOR_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;   // our callbacks may wait (sync sends)

    // Creates the FDO and attaches it to the top of the stack whose bottom is the PDO.
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TgSensorEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    // Register "a TG sensor lives here". KMDF ENABLES the interface after the device starts
    // and disables it on removal; enabling is what makes apps see it and get notified.
    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_TGSENSOR, NULL);
}

NTSTATUS TgSensorEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(Device);
    ULONG id = 0, serial = 0;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    // Our software bus assigns no resources, so this list is empty. For a PCI device it
    // would hold the BAR's translated physical address and length, plus an interrupt.
    TG_TRACE("PrepareHardware: %lu resources assigned", WdfCmResourceListGetCount(ResourcesTranslated));

    // Check we really have the hardware the INF promised (cheap, and catches mismatches).
    status = TgSensorReadRegister(Device, TG_REG_ID, &id);
    if (!NT_SUCCESS(status)) return status;
    if (id != TG_ID_MAGIC) {
        TG_TRACE("unexpected ID register 0x%08X", id);
        return STATUS_DEVICE_CONFIGURATION_ERROR;    // Device Manager will show the device as failed
    }
    status = TgSensorReadRegister(Device, TG_REG_SERIAL, &serial);
    if (!NT_SUCCESS(status)) return status;

    ctx->SerialNumber = serial;
    TG_TRACE("PrepareHardware: sensor serial %lu is ready", serial);
    return STATUS_SUCCESS;
}

VOID TgSensorEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                                size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    NTSTATUS  status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytes  = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode == IOCTL_TGSENSOR_READ) {
        PTG_SENSOR_READING reading;
        ULONG raw;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*reading), (PVOID *)&reading, NULL);
        if (NT_SUCCESS(status))
            status = TgSensorReadRegister(device, TG_REG_TEMPERATURE, &raw);
        if (NT_SUCCESS(status)) {
            reading->SerialNumber = TgSensorGetContext(device)->SerialNumber;
            reading->CentiCelsius = (LONG)raw;
            bytes = sizeof(*reading);
        }
    }
    WdfRequestCompleteWithInformation(Request, status, bytes);
}
