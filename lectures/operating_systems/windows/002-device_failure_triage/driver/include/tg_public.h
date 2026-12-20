// tg_public.h - the contract shared by every piece of the Windows example.
//
// LAB 002 COPY: 001's contract, unchanged, plus section 4 (fault injection) at the end.
//
// Included by:  tgbus.sys (bus driver, kernel)     tgsensor.sys (function driver, kernel)
//               tgplug.exe (pretend hardware event)  tgfind.exe (an application)
//
// Before including it, include <ntddk.h> (kernel) or <windows.h> + <winioctl.h> (user mode).
// In exactly ONE .c file of each program, include <initguid.h> first so the GUIDs
// below are defined (storage allocated) rather than only declared.
#ifndef TG_PUBLIC_H
#define TG_PUBLIC_H

// ---------------------------------------------------------------------------------------------
// 1. What a TG device says about itself.
//    On real buses this is the identity data the bus driver reads from the hardware:
//    PCI config-space IDs, a USB device descriptor, an ACPI _HID. On our software bus,
//    tgplug.exe hands it to the bus driver to simulate "a device was plugged in".
// ---------------------------------------------------------------------------------------------
#define TG_VENDOR_ID        0x7467      // made-up vendor ID for this course
#define TG_PRODUCT_SENSOR   0x0001      // a model our INF knows
#define TG_PRODUCT_UNKNOWN  0x0002      // a model NO INF knows (to see what Windows does then)

typedef struct _TG_DEVICE_DESCRIPTOR {
    USHORT VendorId;
    USHORT ProductId;
    UCHAR  Revision;
    UCHAR  Reserved[3];
    ULONG  SerialNumber;                // must be unique among devices on one TG bus
} TG_DEVICE_DESCRIPTOR, *PTG_DEVICE_DESCRIPTOR;

// The sensor's "registers": what the function driver can read through the bus driver.
#define TG_REG_ID           0x00        // reads 'TGS1' (0x31534754)
#define TG_REG_SERIAL       0x04
#define TG_REG_TEMPERATURE  0x08        // hundredths of a degree Celsius
#define TG_ID_MAGIC         0x31534754u

// ---------------------------------------------------------------------------------------------
// 2. Device interface classes: how software FINDS a device without knowing its name.
//    A driver registers an interface of a class; Windows gives each instance a
//    symbolic-link path; apps ask "list every enabled interface of class X".
// ---------------------------------------------------------------------------------------------
// {E0BA6F8C-F098-46BB-A2C8-C1F1C68832B3}  the bus's control panel (tgplug.exe opens it)
DEFINE_GUID(GUID_DEVINTERFACE_TGBUS,
    0xe0ba6f8c, 0xf098, 0x46bb, 0xa2, 0xc8, 0xc1, 0xf1, 0xc6, 0x88, 0x32, 0xb3);

// {161A90E9-79BB-4F85-989C-434A679EE6DA}  "a TG sensor that is ready to use" (tgfind.exe looks for it)
DEFINE_GUID(GUID_DEVINTERFACE_TGSENSOR,
    0x161a90e9, 0x79bb, 0x4f85, 0x98, 0x9c, 0x43, 0x4a, 0x67, 0x9e, 0xe6, 0xda);

// ---------------------------------------------------------------------------------------------
// 3. I/O control codes.
// ---------------------------------------------------------------------------------------------
// User mode -> bus FDO: simulate plugging a device in / pulling it out.
#define IOCTL_TGBUS_PLUG_IN   CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x800, METHOD_BUFFERED, FILE_WRITE_ACCESS)
                                        // input: TG_DEVICE_DESCRIPTOR
#define IOCTL_TGBUS_UNPLUG    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)
                                        // input: ULONG serial number

// Kernel only: function driver (FDO) -> bus driver's child (PDO). "Read register at offset."
// Internal IOCTLs can only be sent by kernel code; user mode cannot send them.
#define IOCTL_TGBUS_INTERNAL_READ_REGISTER \
                              CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
                                        // input: ULONG offset   output: ULONG value

// User mode -> sensor FDO: read the current temperature.
#define IOCTL_TGSENSOR_READ   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_READ_ACCESS)

typedef struct _TG_SENSOR_READING {
    ULONG SerialNumber;
    LONG  CentiCelsius;                 // 2150 = 21.50 C
} TG_SENSOR_READING, *PTG_SENSOR_READING;

// ---------------------------------------------------------------------------------------------
// 4. LAB 002: fault injection. LAB BUILDS ONLY (tgsensor.c compiles the fault paths only when
//    TG_FAULT_INJECTION is 1). Each ID matches a row of the lab's fault catalog.
// ---------------------------------------------------------------------------------------------
typedef enum _TG_FAULT_ID {
    TG_FAULT_NONE               = 0,
    // F01 needs no driver fault (plug in model TG_PRODUCT_UNKNOWN).
    TG_FAULT_START_FAILS        = 2,  // F02  PrepareHardware fails         -> Code 10   (start-time: registry)
    TG_FAULT_FAIL_AFTER_START   = 3,  // F03  WdfDeviceSetFailed after N reads -> Code 43
    TG_FAULT_BAD_POINTER        = 4,  // F04  NULL structure dereference on the next read
    TG_FAULT_DOUBLE_COMPLETE    = 5,  // F05  the next read's request is completed twice
    TG_FAULT_PAGED_AT_DISPATCH  = 6,  // F06  the timer DPC calls a function in a PAGE section
    TG_FAULT_WAIT_AT_DISPATCH   = 7,  // F07  the timer DPC waits on an event
    TG_FAULT_LONG_DPC           = 8,  // F08  the timer DPC spins for 30 seconds
    TG_FAULT_LOST_REQUEST       = 9,  // F09  the next read is parked and never completed
    TG_FAULT_STUCK_POWER_DOWN   = 10, // F10  EvtDeviceD0Exit never returns
    TG_FAULT_TIMER_AFTER_FREE   = 11, // F11  teardown frees the sampler without cancelling its timer
    TG_FAULT_BOOT_CRASH         = 12, // F12  F04's crash, but inside PrepareHardware   (start-time: registry)
    TG_FAULT_MAX                = 12
} TG_FAULT_ID;

// Runtime faults (3-11) are armed with this IOCTL. The fault fires ONCE, at its trigger point.
// ProbabilityPercent < 100 makes the arming itself a coin flip (used for "flaky" scenarios):
// the driver draws once when armed and silently ignores the fault if the draw misses.
#define IOCTL_TGSENSOR_ARM_FAULT CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_WRITE_ACCESS)

typedef struct _TG_FAULT_REQUEST {
    ULONG FaultId;                      // a TG_FAULT_ID
    ULONG ProbabilityPercent;           // 1-100
} TG_FAULT_REQUEST, *PTG_FAULT_REQUEST;

// Start-time faults (2, 12) must exist BEFORE the driver starts, so they live in the device's
// hardware registry key (HKLM\SYSTEM\CurrentControlSet\Enum\<instance path>\Device Parameters).
// tgfault.exe writes it with CM_Open_DevNode_Key; the driver reads it in PrepareHardware.
#define TG_START_FAULT_VALUE_NAME  L"FaultOnStart"

#endif
