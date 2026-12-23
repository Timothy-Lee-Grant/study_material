// tgbus.c - THE BUS DRIVER (KMDF). It plays the role pci.sys or usbhub3.sys plays on real hardware.
//
// LAB 002 COPY: identical to 001's tgbus.c except ONE line, marked "002 CHANGE" below:
// the child PDO's queue is not power-managed, so the sensor driver can read its
// "registers" from a work item even while the sensor is powering down or idle.
//
// LAYER: kernel mode, loaded by the PnP manager as a service (tgbus.sys).
//
// WHAT IT OWNS
//   1. Its own device node "Root\TgBus". The PnP manager's built-in ROOT enumerator
//      created that node because tgbus.inf was installed against the ID Root\TgBus.
//      For that node, tgbus.sys is the FUNCTION driver (it creates the FDO).
//   2. The bus behind it. For every device on the bus, tgbus.sys creates a PDO
//      (physical device object) and answers the PnP manager's questions about it:
//      "what are your IDs?", "what can you do?", "what resources do you need?".
//
// WHO CALLS WHAT
//   DriverEntry                    <- I/O manager, once, when tgbus.sys is loaded
//   TgBusEvtDeviceAdd              <- KMDF, when the PnP manager hands us the Root\TgBus node
//   TgBusEvtIoDeviceControl        <- KMDF, when tgplug.exe calls DeviceIoControl on the bus
//   TgBusEvtChildListCreateDevice  <- KMDF, when the PnP manager asks for bus relations and
//                                     KMDF sees a child it hasn't built a PDO for yet
//   TgPdoEvtIoInternalDeviceControl<- KMDF, when the function driver above a child PDO
//                                     (tgsensor.sys) sends "read register"
//
// SIMULATION NOTE: there is no real wire. A "device" is a TG_DEVICE_DESCRIPTOR that
// tgplug.exe gives us, and its "registers" are answered from memory in
// TgPdoEvtIoInternalDeviceControl. Everything ABOVE that point is exactly what a real
// bus driver does.
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <initguid.h>          // so tg_public.h DEFINES the GUIDs in this driver
#include "tg_public.h"

#define TG_TRACE(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "tgbus: " fmt "\n", __VA_ARGS__)

DRIVER_INITIALIZE                                   DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD                           TgBusEvtDeviceAdd;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL                  TgBusEvtIoDeviceControl;
EVT_WDF_CHILD_LIST_CREATE_DEVICE                    TgBusEvtChildListCreateDevice;
EVT_WDF_CHILD_LIST_IDENTIFICATION_DESCRIPTION_COMPARE TgBusEvtChildCompare;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL         TgPdoEvtIoInternalDeviceControl;

// ---------------------------------------------------------------------------------------------
// One entry in KMDF's child list = one device on our bus.
// KMDF copies this struct into its list. When we report a child, KMDF uses the compare
// callback to decide: "is this a device I already have a PDO for, or a new one?"
// ---------------------------------------------------------------------------------------------
typedef struct _TG_CHILD_ID {
    WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER Header;   // KMDF requires this first
    TG_DEVICE_DESCRIPTOR                        Descriptor;
} TG_CHILD_ID, *PTG_CHILD_ID;

// Memory attached to each child PDO: the simulated device's state.
typedef struct _TG_PDO_CONTEXT {
    TG_DEVICE_DESCRIPTOR Descriptor;
    LONG                 Reads;
} TG_PDO_CONTEXT, *PTG_PDO_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TG_PDO_CONTEXT, TgPdoGetContext)

// =============================================================================================
// Driver load
// =============================================================================================
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TgBusEvtDeviceAdd);   // "call me when you have a device for me"
    TG_TRACE("DriverEntry%s", "");
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}

// =============================================================================================
// Reporting changes on the bus. This is the bus driver's half of enumeration:
// "here is the current set of devices". The PnP manager does the rest.
// =============================================================================================
static NTSTATUS TgBusReportPresent(WDFDEVICE Bus, const TG_DEVICE_DESCRIPTOR *Descriptor)
{
    TG_CHILD_ID id;
    NTSTATUS status;

    RtlZeroMemory(&id, sizeof(id));
    WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER_INIT(&id.Header, sizeof(id));
    id.Descriptor = *Descriptor;

    // KMDF adds the child to its list and tells the PnP manager "my children changed"
    // (IoInvalidateDeviceRelations(BusRelations) underneath). It returns immediately;
    // the PDO is built later, when the PnP manager comes back and asks.
    status = WdfChildListAddOrUpdateChildDescriptionAsPresent(
                 WdfFdoGetDefaultChildList(Bus), &id.Header, NULL);

    if (status == STATUS_OBJECT_NAME_EXISTS) {            // same serial already on the bus
        TG_TRACE("serial %lu is already present", Descriptor->SerialNumber);
        return STATUS_DEVICE_ALREADY_ATTACHED;
    }
    TG_TRACE("reported PRESENT: VID_%04X PID_%04X serial %lu -> 0x%08X",
             Descriptor->VendorId, Descriptor->ProductId, Descriptor->SerialNumber, status);
    return status;
}

static NTSTATUS TgBusReportMissing(WDFDEVICE Bus, ULONG SerialNumber)
{
    TG_CHILD_ID id;
    NTSTATUS status;

    RtlZeroMemory(&id, sizeof(id));
    WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER_INIT(&id.Header, sizeof(id));
    id.Descriptor.SerialNumber = SerialNumber;            // compare callback only looks at this

    status = WdfChildListUpdateChildDescriptionAsMissing(WdfFdoGetDefaultChildList(Bus), &id.Header);
    TG_TRACE("reported MISSING: serial %lu -> 0x%08X", SerialNumber, status);
    return status;
}

// "Same device?" = same serial number. Without this callback KMDF would compare the
// whole struct byte-for-byte, so a device whose revision changed would look like a
// different device.
BOOLEAN TgBusEvtChildCompare(WDFCHILDLIST ChildList,
                             PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER First,
                             PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER Second)
{
    UNREFERENCED_PARAMETER(ChildList);
    return CONTAINING_RECORD(First,  TG_CHILD_ID, Header)->Descriptor.SerialNumber ==
           CONTAINING_RECORD(Second, TG_CHILD_ID, Header)->Descriptor.SerialNumber;
}

// =============================================================================================
// The bus's own device (the FDO on Root\TgBus)
// =============================================================================================
NTSTATUS TgBusEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_CHILD_LIST_CONFIG childConfig;
    WDF_IO_QUEUE_CONFIG   queueConfig;
    WDFDEVICE             bus;
    NTSTATUS              status;

    UNREFERENCED_PARAMETER(Driver);
    TG_TRACE("EvtDeviceAdd: building the FDO for Root\\TgBus%s", "");

    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_BUS_EXTENDER);
    WdfDeviceInitSetExclusive(DeviceInit, FALSE);

    // Declare "I am a bus: I keep a list of children, and here is how to build a PDO for one".
    WDF_CHILD_LIST_CONFIG_INIT(&childConfig, sizeof(TG_CHILD_ID), TgBusEvtChildListCreateDevice);
    childConfig.EvtChildListIdentificationDescriptionCompare = TgBusEvtChildCompare;
    WdfFdoInitSetDefaultChildListConfig(DeviceInit, &childConfig, WDF_NO_OBJECT_ATTRIBUTES);

    status = WdfDeviceCreate(&DeviceInit, WDF_NO_OBJECT_ATTRIBUTES, &bus);
    if (!NT_SUCCESS(status)) return status;

    // Control path for tgplug.exe (stands in for "a cable was plugged in").
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TgBusEvtIoDeviceControl;
    status = WdfIoQueueCreate(bus, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    status = WdfDeviceCreateDeviceInterface(bus, &GUID_DEVINTERFACE_TGBUS, NULL);
    if (!NT_SUCCESS(status)) return status;

    // One sensor is "already connected when the machine boots". A real bus driver finds
    // these by scanning the hardware when it starts (pci.sys walks config space here).
    {
        TG_DEVICE_DESCRIPTOR bootDevice = { TG_VENDOR_ID, TG_PRODUCT_SENSOR, 0x01, { 0 }, 1 };
        status = TgBusReportPresent(bus, &bootDevice);
    }
    return status;
}

// tgplug.exe -> DeviceIoControl -> I/O manager -> KMDF -> here.
VOID TgBusEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                             size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
    WDFDEVICE bus = WdfIoQueueGetDevice(Queue);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_TGBUS_PLUG_IN: {
        PTG_DEVICE_DESCRIPTOR descriptor;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*descriptor), (PVOID *)&descriptor, NULL);
        if (!NT_SUCCESS(status)) break;
        if (descriptor->VendorId != TG_VENDOR_ID || descriptor->SerialNumber == 0) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        status = TgBusReportPresent(bus, descriptor);
        break;
    }
    case IOCTL_TGBUS_UNPLUG: {
        PULONG serial;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*serial), (PVOID *)&serial, NULL);
        if (!NT_SUCCESS(status)) break;
        status = TgBusReportMissing(bus, *serial);
        break;
    }
    default:
        break;
    }
    WdfRequestComplete(Request, status);
}

// =============================================================================================
// Building a child PDO. KMDF calls this while it answers the PnP manager's
// IRP_MN_QUERY_DEVICE_RELATIONS (BusRelations), once per NEW child.
// Everything we set on ChildInit becomes an answer to a later PnP question.
// =============================================================================================
NTSTATUS TgBusEvtChildListCreateDevice(WDFCHILDLIST ChildList,
                                       PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER IdentificationDescription,
                                       PWDFDEVICE_INIT ChildInit)
{
    const TG_DEVICE_DESCRIPTOR *d = &CONTAINING_RECORD(IdentificationDescription, TG_CHILD_ID, Header)->Descriptor;
    WDF_OBJECT_ATTRIBUTES       attributes;
    WDF_IO_QUEUE_CONFIG         queueConfig;
    WDF_DEVICE_PNP_CAPABILITIES caps;
    WDFDEVICE                   child;
    NTSTATUS                    status;

    DECLARE_UNICODE_STRING_SIZE(deviceId,    64);
    DECLARE_UNICODE_STRING_SIZE(hardwareId,  64);
    DECLARE_UNICODE_STRING_SIZE(instanceId,  16);
    DECLARE_UNICODE_STRING_SIZE(description, 80);
    DECLARE_CONST_UNICODE_STRING(compatibleId, L"TGBUS\\CLASS_SENSOR");
    DECLARE_CONST_UNICODE_STRING(location,     L"TG bus");

    UNREFERENCED_PARAMETER(ChildList);
    TG_TRACE("EvtChildListCreateDevice: building a PDO for serial %lu", d->SerialNumber);

    // ---- Identity: answers to IRP_MN_QUERY_ID -------------------------------------------
    // Hardware IDs: most specific first. "<bus>\<vendor>&<product>[&<revision>]" is the same
    // shape pci.sys (PCI\VEN_&DEV_&SUBSYS_&REV_) and usbhub3 (USB\VID_&PID_&REV_) use.
    status = RtlUnicodeStringPrintf(&hardwareId, L"TGBUS\\VID_%04X&PID_%04X&REV_%02X",
                                    d->VendorId, d->ProductId, d->Revision);
    if (!NT_SUCCESS(status)) return status;
    status = RtlUnicodeStringPrintf(&deviceId, L"TGBUS\\VID_%04X&PID_%04X", d->VendorId, d->ProductId);
    if (!NT_SUCCESS(status)) return status;
    // Instance ID: tells apart two identical devices on THIS bus. Here: the serial number.
    status = RtlUnicodeStringPrintf(&instanceId, L"%08X", d->SerialNumber);
    if (!NT_SUCCESS(status)) return status;
    status = RtlUnicodeStringPrintf(&description, L"TG device %04X:%04X (serial %lu)",
                                    d->VendorId, d->ProductId, d->SerialNumber);
    if (!NT_SUCCESS(status)) return status;

    status = WdfPdoInitAssignDeviceID(ChildInit, &deviceId);           // BusQueryDeviceID
    if (!NT_SUCCESS(status)) return status;
    status = WdfPdoInitAddHardwareID(ChildInit, &hardwareId);          // BusQueryHardwareIDs [0]
    if (!NT_SUCCESS(status)) return status;
    status = WdfPdoInitAddHardwareID(ChildInit, &deviceId);            // BusQueryHardwareIDs [1]
    if (!NT_SUCCESS(status)) return status;
    status = WdfPdoInitAddCompatibleID(ChildInit, &compatibleId);      // BusQueryCompatibleIDs
    if (!NT_SUCCESS(status)) return status;
    status = WdfPdoInitAssignInstanceID(ChildInit, &instanceId);       // BusQueryInstanceID
    if (!NT_SUCCESS(status)) return status;

    // ---- Text shown in Device Manager until a driver's INF supplies a better name ----------
    status = WdfPdoInitAddDeviceText(ChildInit, &description, &location, 0x409);  // IRP_MN_QUERY_DEVICE_TEXT
    if (!NT_SUCCESS(status)) return status;
    WdfPdoInitSetDefaultLocale(ChildInit, 0x409);

    // ---- Create the PDO itself ------------------------------------------------------------
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TG_PDO_CONTEXT);
    status = WdfDeviceCreate(&ChildInit, &attributes, &child);
    if (!NT_SUCCESS(status)) return status;
    TgPdoGetContext(child)->Descriptor = *d;

    // The PDO's own queue: requests the function driver sends DOWN the stack land here.
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoInternalDeviceControl = TgPdoEvtIoInternalDeviceControl;
    queueConfig.PowerManaged = WdfFalse;  // 002 CHANGE: answer register reads in any power state.
                                          // (A power-managed PDO queue would hold the sensor's reads
                                          // while the PDO is in D3, and nothing would ever wake it.)
    status = WdfIoQueueCreate(child, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    // ---- Capabilities: answers to IRP_MN_QUERY_CAPABILITIES -------------------------------
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
    caps.Removable         = WdfTrue;     // can disappear while running (hot-plug)
    caps.SurpriseRemovalOK = WdfTrue;     // ...even without warning; don't nag the user
    caps.UniqueID          = WdfFalse;    // serial is unique on this bus only, so the PnP
                                          // manager makes the instance path unique for us
    caps.Address           = d->SerialNumber;   // "where on the bus" (shown as Address in Device Manager)
    caps.UINumber          = d->SerialNumber;
    WdfDeviceSetPnpCapabilities(child, &caps);

    // No WdfPdoInitAssignRawDevice: this PDO needs a function driver from an INF to work.
    // No resources: a PCI PDO would report its BARs and interrupt here (resource requirements).
    return STATUS_SUCCESS;
}

// =============================================================================================
// The "device's registers". A real bus driver would move these requests onto the wire
// (a USB transfer, a PCI read). Ours answers from memory.
// =============================================================================================
VOID TgPdoEvtIoInternalDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                                     size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
    PTG_PDO_CONTEXT ctx = TgPdoGetContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS  status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytes  = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode == IOCTL_TGBUS_INTERNAL_READ_REGISTER) {
        PULONG in = NULL, out = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&in, NULL);
        if (NT_SUCCESS(status))
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&out, NULL);
        if (NT_SUCCESS(status)) {
            ULONG offset = *in;           // read input FIRST: METHOD_BUFFERED uses one buffer for both
            ULONG value;
            switch (offset) {
            case TG_REG_ID:          value = TG_ID_MAGIC; break;
            case TG_REG_SERIAL:      value = ctx->Descriptor.SerialNumber; break;
            case TG_REG_TEMPERATURE: value = 2150 + (ctx->Descriptor.SerialNumber % 10) * 25
                                           + (ULONG)(InterlockedIncrement(&ctx->Reads) % 5) * 10; break;
            default:                 value = 0xFFFFFFFF; break;   // like an unclaimed PCI read
            }
            *out  = value;
            bytes = sizeof(ULONG);
        }
    }
    WdfRequestCompleteWithInformation(Request, status, bytes);
}
