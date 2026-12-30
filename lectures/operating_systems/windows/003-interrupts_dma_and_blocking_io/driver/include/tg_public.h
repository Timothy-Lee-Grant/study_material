// tg_public.h - the contract shared by every piece of the Windows example.
//
// LAB 003 COPY: lab 002's contract, unchanged (sections 1-4), plus:
//   section 5: a touch controller on the TG bus (64-byte FIFO, an interrupt line, packets)
//   section 6: QEMU's "edu" PCI device (real MMIO, DMA and interrupts; Track B)
//
// Included by:  tgbus.sys, tgsensor.sys, tgtouch.sys, tgedu.sys (kernel)
//               tgplug.exe, tgfind.exe, tgfault.exe, tgtouch.exe, tgedu.exe (user mode)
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

// ---------------------------------------------------------------------------------------------
// 5. LAB 003, TRACK A: a touch controller on the TG bus.
//
//    What it models: a small device on a serial bus (think I2C) that collects touch reports in a
//    64-byte FIFO and tells the host "I have data" with ONE interrupt line, the way an I2C touch
//    controller signals through a GPIO pin. The host reads the FIFO with blocking bus transfers.
//
//    The bytes in the FIFO are packets:  [0xAA] [len] [len data bytes] [checksum]
//      checksum = low 8 bits of (len + every data byte)
//    A touch report has len = 4: x (2 bytes, little-endian), y (2 bytes, little-endian).
//    The device sometimes puts a stray 0x00 byte between packets (line noise), so a reader must
//    be able to skip bytes until the next 0xAA.
// ---------------------------------------------------------------------------------------------
#define TG_PRODUCT_TOUCH        0x0003  // TGBUS\VID_7467&PID_0003

// How the interrupt line signals. On real hardware the platform firmware describes this
// (an ACPI GpioInt(Level|Edge, ActiveLow|ActiveHigh, ...) resource). On our bus, tgplug.exe puts
// it in TG_DEVICE_DESCRIPTOR.Reserved[0] when the device is plugged in.
#define TG_LINE_LEVEL_LOW       0       // asserted (driven low) for as long as the FIFO holds data
#define TG_LINE_EDGE_FALLING    1       // one falling edge each time the FIFO goes empty -> not empty

#define TG_PKT_HEADER           0xAA
#define TG_PKT_MAX_DATA         8
#define TG_TOUCH_FIFO_BYTES     64
#define TG_TOUCH_BURST_MS       2000    // the device produces a burst of 3 touch reports this often

// Kernel only: touch driver (FDO) -> bus driver's child (PDO).
// "One bus transfer": read up to OutputBufferLength bytes from the FIFO. Completes with
// Information = bytes actually read (0 when the FIFO is empty). The sender's thread waits for it.
#define IOCTL_TGBUS_INTERNAL_READ_FIFO \
                              CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
// "Hard reset": the device empties its FIFO and its line logic starts over.
#define IOCTL_TGBUS_INTERNAL_RESET_DEVICE \
                              CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
// The device's view of itself (output: TG_TOUCH_DEVICE_STATUS). Real controllers often have a
// status register like this; here it is also how the lab shows what the line is doing.
#define IOCTL_TGBUS_INTERNAL_GET_STATUS \
                              CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _TG_TOUCH_DEVICE_STATUS {
    ULONG LineMode;                     // TG_LINE_LEVEL_LOW or TG_LINE_EDGE_FALLING
    ULONG LineAsserted;                 // 1 while the FIFO holds data
    ULONG FifoCount;                    // bytes waiting in the FIFO
    ULONG BytesProduced;                // every byte the device tried to put in the FIFO
    ULONG OverflowBytes;                // bytes the device dropped because the FIFO was full
    ULONG Edges;                        // empty -> not-empty transitions (edge mode delivers on these)
    ULONG Deliveries;                   // times the bus called the driver's interrupt callback
    ULONG InService;                    // 1 between a delivery and the driver's Complete call
} TG_TOUCH_DEVICE_STATUS, *PTG_TOUCH_DEVICE_STATUS;

// {953ABFE2-D12B-4889-95ED-8ADEC25254A4}  the interrupt-line interface the bus offers the touch PDO
DEFINE_GUID(GUID_TGBUS_LINE_INTERFACE,
    0x953abfe2, 0xd12b, 0x4889, 0x95, 0xed, 0x8a, 0xde, 0xc2, 0x52, 0x54, 0xa4);

#if defined(_NTDDK_) || defined(_WDMDDK_)
// Called by the bus at DISPATCH_LEVEL when the line "fires". It plays the part of the kernel's
// interrupt trap handler for a passive-level ISR: it must only schedule work (a work item) and
// return. The line stays masked (no further calls) until the driver calls Complete.
typedef VOID TG_LINE_CALLBACK(_In_ PVOID CallbackContext);

typedef struct _TGBUS_LINE_INTERFACE {
    INTERFACE Header;                   // Size, Version, Context (= the PDO), Reference/Dereference
    NTSTATUS (*Connect)(_In_ PVOID BusContext, _In_ TG_LINE_CALLBACK *Callback, _In_ PVOID CallbackContext);
    VOID     (*Disconnect)(_In_ PVOID BusContext);
    // "My ISR has finished." Level line: unmasks it, and if the FIFO still holds data the line is
    // still asserted, so it fires again at once. Edge line: allows the next edge to be delivered.
    VOID     (*Complete)(_In_ PVOID BusContext);
    ULONG    LineMode;                  // what the "firmware" says: TG_LINE_LEVEL_LOW or _EDGE_FALLING
} TGBUS_LINE_INTERFACE, *PTGBUS_LINE_INTERFACE;
#define TGBUS_LINE_INTERFACE_VERSION 1
#endif

// User mode -> touch driver.
// {D474CD38-3177-4FD2-9D08-B5852127D2CE}  "a TG touch controller that is ready to use"
DEFINE_GUID(GUID_DEVINTERFACE_TGTOUCH,
    0xd474cd38, 0x3177, 0x4fd2, 0x9d, 0x08, 0xb5, 0x85, 0x21, 0x27, 0xd2, 0xce);

// Blocks until a packet is available (the "inverted call": the request waits in the driver).
#define IOCTL_TGTOUCH_READ_PACKET CTL_CODE(FILE_DEVICE_UNKNOWN, 0x920, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_TGTOUCH_GET_STATS   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x921, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_TGTOUCH_SET_FAULT   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x922, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_TGTOUCH_RESET       CTL_CODE(FILE_DEVICE_UNKNOWN, 0x923, METHOD_BUFFERED, FILE_WRITE_ACCESS)

typedef struct _TG_TOUCH_PACKET {
    ULONG Sequence;                     // counts packets the driver parsed successfully
    UCHAR Length;
    UCHAR Data[TG_PKT_MAX_DATA];
    UCHAR Reserved[3];
} TG_TOUCH_PACKET, *PTG_TOUCH_PACKET;

typedef struct _TG_TOUCH_STATS {
    ULONG Interrupts;                   // line callbacks received
    ULONG IsrRuns;                      // passive-level "ISR" (work item) runs
    ULONG FifoReads;                    // bus transfers sent
    ULONG BytesRead;
    ULONG PacketsOk;
    ULONG ChecksumErrors;               // also counts bad lengths
    ULONG BytesSkipped;                 // bytes thrown away while looking for 0xAA
    ULONG PacketsDropped;               // ring full: the oldest packet was overwritten
    ULONG PacketsQueued;                // in the driver's ring right now
    ULONG Fault;                        // the TG_TOUCH_FAULT in force
    TG_TOUCH_DEVICE_STATUS Device;      // the device's own view (from IOCTL_TGBUS_INTERNAL_GET_STATUS)
} TG_TOUCH_STATS, *PTG_TOUCH_STATS;

// Lab faults for tgtouch.sys. They stay in force until set back to TG_TOUCH_FAULT_NONE
// (T4 fires once). Input to IOCTL_TGTOUCH_SET_FAULT: a ULONG.
typedef enum _TG_TOUCH_FAULT {
    TG_TOUCH_FAULT_NONE         = 0,
    TG_TOUCH_FAULT_READ_ONE     = 1,    // T1 each interrupt reads one packet's worth (7 bytes), not "until empty"
    TG_TOUCH_FAULT_NO_DRAIN     = 2,    // T2 the ISR returns without reading the FIFO at all
    TG_TOUCH_FAULT_NO_CARRY     = 3,    // T3 the parser forgets its state between bus transfers
    TG_TOUCH_FAULT_BLOCK_IN_DPC = 4,    // T4 the blocking FIFO read is done in the DISPATCH_LEVEL callback
    TG_TOUCH_FAULT_MAX          = 4
} TG_TOUCH_FAULT;

// ---------------------------------------------------------------------------------------------
// 6. LAB 003, TRACK B: QEMU's "edu" teaching device: a real (emulated) PCI device.
//    Needs a QEMU/KVM virtual machine started with "-device edu". Register map from QEMU's
//    docs/specs/edu.rst. Every register below 0x80 must be accessed 32 bits at a time.
// ---------------------------------------------------------------------------------------------
#define TGEDU_PCI_VENDOR        0x1234
#define TGEDU_PCI_DEVICE        0x11E8  // hardware ID PCI\VEN_1234&DEV_11E8

#define EDU_REG_ID              0x00    // RO  0xRRrr00ed: major RR, minor rr
#define EDU_REG_LIVENESS        0x04    // RW  reads back the bitwise inverse of what was written
#define EDU_REG_FACTORIAL       0x08    // RW  write n, read n! once STATUS.COMPUTING clears
#define EDU_REG_STATUS          0x20    // RW  bit 0x01 computing (RO), bit 0x80 raise interrupt when done
#define EDU_REG_IRQ_STATUS      0x24    // RO  which interrupt sources are raised
#define EDU_REG_IRQ_RAISE       0x60    // WO  ORs the value into IRQ_STATUS (and raises the interrupt)
#define EDU_REG_IRQ_ACK         0x64    // WO  clears those bits; INTx is lowered when none remain
#define EDU_REG_DMA_SRC         0x80    // RW  DMA source address (device address or 0x40000)
#define EDU_REG_DMA_DST         0x88    // RW  DMA destination address
#define EDU_REG_DMA_COUNT       0x90    // RW  bytes
#define EDU_REG_DMA_CMD         0x98    // RW  bits below

#define EDU_STATUS_COMPUTING    0x01
#define EDU_STATUS_IRQ_FACT     0x80
#define EDU_IRQ_FACT            0x00000001  // raised when a factorial finishes (if STATUS.IRQ_FACT)
#define EDU_IRQ_DMA             0x00000100  // raised when a DMA finishes (if CMD.IRQ)
#define EDU_DMA_CMD_START       0x01
#define EDU_DMA_CMD_TO_RAM      0x02        // 0: RAM -> device buffer, 1: device buffer -> RAM
#define EDU_DMA_CMD_IRQ         0x04
#define EDU_DMA_BUFFER          0x40000     // the device's own 4096-byte buffer, inside BAR 0
#define EDU_DMA_BUFFER_SIZE     4096

// {7E05DA43-C583-4252-BF60-74E17C69ED12}
DEFINE_GUID(GUID_DEVINTERFACE_TGEDU,
    0x7e05da43, 0xc583, 0x4252, 0xbf, 0x60, 0x74, 0xe1, 0x7c, 0x69, 0xed, 0x12);

#define IOCTL_TGEDU_GET_INFO      CTL_CODE(FILE_DEVICE_UNKNOWN, 0x940, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_TGEDU_FACTORIAL     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x941, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TGEDU_DMA_ROUNDTRIP CTL_CODE(FILE_DEVICE_UNKNOWN, 0x942, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_TGEDU_SET_FAULT     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x943, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define TGEDU_INTERRUPT_LINE_LEVEL   0   // INTx: a level-sensitive line resource
#define TGEDU_INTERRUPT_LINE_LATCHED 1   // a line resource marked latched (edge)
#define TGEDU_INTERRUPT_MESSAGE      2   // MSI: the device writes a message; no line to hold

typedef struct _TGEDU_INFO {
    ULONG     IdRegister;
    ULONG     LivenessOk;
    ULONGLONG BarPhysical;              // where BAR 0 sits in the physical address space
    ULONG     BarLength;
    ULONG     InterruptKind;            // TGEDU_INTERRUPT_*
    ULONG     InterruptVector;
    ULONG     Interrupts;               // ISR calls that claimed the interrupt
    ULONG     NotOurs;                  // ISR calls that found IRQ_STATUS == 0 and returned FALSE
    ULONG     DmaAddressBits;           // the width the driver gave the DMA enabler
    ULONGLONG CommonBufferDeviceAddress;// the address the DEVICE uses for our DMA buffer
    ULONG     Fault;
} TGEDU_INFO, *PTGEDU_INFO;

typedef struct _TGEDU_DMA_REQUEST {
    ULONG Length;                       // 1..2048
    ULONG Seed;                         // pattern seed
} TGEDU_DMA_REQUEST, *PTGEDU_DMA_REQUEST;

typedef struct _TGEDU_DMA_RESULT {
    ULONG Match;                        // 1 if the bytes that came back equal the bytes sent
    ULONG FirstMismatch;                // byte index, or 0xFFFFFFFF
    ULONG InterruptsSeen;               // DMA-done interrupts during this request
} TGEDU_DMA_RESULT, *PTGEDU_DMA_RESULT;

typedef enum _TGEDU_FAULT {
    TGEDU_FAULT_NONE        = 0,
    TGEDU_FAULT_NO_ACK      = 1,        // E1 the ISR claims the interrupt but never writes IRQ_ACK
    TGEDU_FAULT_DMA_NO_WAIT = 2,        // E2 the DMA round trip compares before the "done" interrupt
    TGEDU_FAULT_MAX         = 2
} TGEDU_FAULT;

// Start-time setting (device's hardware key): the DMA address width the driver tells Windows.
// The edu device can only reach the low 256 MB (28 bits) unless QEMU is told otherwise
// (-device edu,dma_mask=...). E3 = set this wider than the device really supports.
#define TGEDU_DMA_BITS_VALUE_NAME  L"DmaAddressBits"
#define TGEDU_DMA_BITS_DEFAULT     28

#endif
