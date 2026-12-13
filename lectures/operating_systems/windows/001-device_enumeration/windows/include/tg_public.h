// tg_public.h - the contract shared by every piece of the Windows example.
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

#endif
