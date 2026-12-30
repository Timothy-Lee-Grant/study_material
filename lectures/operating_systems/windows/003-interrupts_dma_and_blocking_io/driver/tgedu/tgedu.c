// tgedu.c - FUNCTION DRIVER FOR QEMU'S "edu" PCI DEVICE (KMDF). LAB 003, TRACK B.
//
// LAYER: kernel mode, loaded by the PnP manager because tgedu.inf matched PCI\VEN_1234&DEV_11E8.
//        The PDO below us belongs to pci.sys, Windows' real PCI bus driver: it found the device by
//        reading PCI configuration space (lab 001's simulation, for real), sized its BAR, and asked
//        the PnP manager for a memory range and an interrupt. We get both in PrepareHardware.
//
// THE DEVICE (QEMU docs/specs/edu.rst; register names in tg_public.h section 6)
//   BAR 0 (1 MB of MMIO): ID, liveness, factorial, status, interrupt status/raise/ack, DMA
//   registers, and a 4096-byte buffer at offset 0x40000 the device can DMA into and out of.
//   Interrupts: INTx (a level-sensitive PCI line) by default, or MSI when Windows enables it.
//   DMA: the device can only reach the low 256 MB (28 address bits) unless QEMU says otherwise.
//
// WHAT RUNS WHERE
//   TgEduEvtPrepareHardware   PASSIVE   map BAR 0, read the interrupt's flags, create DMA objects
//   TgEduEvtIoDeviceControl   PASSIVE   start an operation, park the request in InFlight
//   TgEduIsr                  DIRQL     "is it mine?" -> ACK the device -> queue the DPC. Nothing else.
//   TgEduDpc                  DISPATCH  read results, start DMA stage 2, complete the request
//
// Faults (lab builds): E1 the ISR never ACKs (with INTx: an interrupt storm), E2 the DMA round trip
// doesn't wait for "done". E3 is a registry setting: DmaAddressBits wider than the device can reach.
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include "tg_public.h"

#ifndef TG_FAULT_INJECTION
#define TG_FAULT_INJECTION 1
#endif

#define TG_TRACE(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "tgedu: " fmt "\n", __VA_ARGS__)

#define TGEDU_HALF          2048        // common buffer: bytes sent live in [0, 2048), bytes back in [2048, 4096)

typedef enum _TGEDU_OP { TGEDU_OP_NONE = 0, TGEDU_OP_FACTORIAL, TGEDU_OP_DMA } TGEDU_OP;

DRIVER_INITIALIZE                  DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD          TgEduEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE    TgEduEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE    TgEduEvtReleaseHardware;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL TgEduEvtIoDeviceControl;
EVT_WDF_INTERRUPT_ISR              TgEduIsr;
EVT_WDF_INTERRUPT_DPC              TgEduDpc;

typedef struct _TGEDU_CONTEXT {
    PUCHAR           Regs;              // BAR 0 as the CPU sees it: kernel virtual, uncached
    SIZE_T           RegsLength;
    PHYSICAL_ADDRESS BarPhysical;       // where pci.sys placed BAR 0 in physical address space
    WDFINTERRUPT     Interrupt;
    ULONG            InterruptKind;     // TGEDU_INTERRUPT_*
    ULONG            InterruptVector;
    ULONG            IdRegister;
    BOOLEAN          LivenessOk;
    ULONG            DmaBits;
    WDFDMAENABLER    DmaEnabler;
    WDFCOMMONBUFFER  CommonBuffer;
    PUCHAR           CommonVa;          // the DMA buffer as the CPU sees it (virtual)
    PHYSICAL_ADDRESS CommonDevice;      // the DMA buffer as the DEVICE sees it ("logical" address)
    WDFQUEUE         InFlight;          // manual queue: the one request waiting for the device
    volatile LONG    PendingStatus;     // IRQ_STATUS bits from the ISR, consumed by the DPC
    ULONG            Op;                // TGEDU_OP_*: which operation InFlight's request is for
    ULONG            DmaStage;          // 1: RAM -> device buffer, 2: device buffer -> RAM
    ULONG            DmaLength;
    ULONG            DmaInterrupts;
    volatile LONG    Interrupts;
    volatile LONG    NotOurs;
    volatile LONG    Fault;
} TGEDU_CONTEXT, *PTGEDU_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TGEDU_CONTEXT, TgEduGetContext)

// MMIO: a load or store to these addresses becomes a PCI memory transaction to the device.
// READ_/WRITE_REGISTER_ULONG do exactly one 32-bit access (edu requires that below 0x80) and act
// as compiler and CPU barriers, so accesses reach the device in program order.
static ULONG EduRead(PTGEDU_CONTEXT ctx, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(ctx->Regs + Offset));
}
static VOID EduWrite(PTGEDU_CONTEXT ctx, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->Regs + Offset), Value);
}

static LONG TgEduFault(PTGEDU_CONTEXT ctx)
{
#if TG_FAULT_INJECTION
    return InterlockedCompareExchange(&ctx->Fault, 0, 0);
#else
    UNREFERENCED_PARAMETER(ctx);
    return TGEDU_FAULT_NONE;
#endif
}

// =============================================================================================
// Driver load and device creation
// =============================================================================================
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TgEduEvtDeviceAdd);
    TG_TRACE("DriverEntry (fault injection %s)", TG_FAULT_INJECTION ? "COMPILED IN" : "off");
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}

NTSTATUS TgEduEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_INTERRUPT_CONFIG  interruptConfig;
    WDF_IO_QUEUE_CONFIG   queueConfig;
    WDFDEVICE             device;
    PTGEDU_CONTEXT        ctx;
    NTSTATUS              status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = TgEduEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = TgEduEvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TGEDU_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    ctx = TgEduGetContext(device);

    // The interrupt object. KMDF connects it to the interrupt resource pci.sys obtained for us
    // (a line or an MSI message) when the device starts, and disconnects it when it stops.
    WDF_INTERRUPT_CONFIG_INIT(&interruptConfig, TgEduIsr, TgEduDpc);
    status = WdfInterruptCreate(device, &interruptConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TgEduEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    // A request waiting for the device's "done" interrupt waits here, not in a thread.
    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->InFlight);
    if (!NT_SUCCESS(status)) return status;

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_TGEDU, NULL);
}

// =============================================================================================
// Start: the resources pci.sys obtained for us
// =============================================================================================
static ULONG TgEduReadDmaBits(WDFDEVICE Device)
{
    WDFKEY key;
    ULONG bits = TGEDU_DMA_BITS_DEFAULT;
    DECLARE_CONST_UNICODE_STRING(name, TGEDU_DMA_BITS_VALUE_NAME);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &bits)))
            bits = TGEDU_DMA_BITS_DEFAULT;
        WdfRegistryClose(key);
    }
    if (bits < 24 || bits > 32) bits = TGEDU_DMA_BITS_DEFAULT;
    return bits;
}

NTSTATUS TgEduEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PTGEDU_CONTEXT ctx = TgEduGetContext(Device);
    WDF_DMA_ENABLER_CONFIG dmaConfig;
    ULONG i, count, live;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    // Walk the TRANSLATED list: addresses and vectors as the CPU sees them. (The raw list has
    // them as the bus sees them.)
    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d == NULL) continue;
        switch (d->Type) {
        case CmResourceTypeMemory:
            if (ctx->Regs == NULL) {
                // BAR 0. Map that physical range into kernel virtual space, UNCACHED: every
                // access must reach the device (a cached read could return an old value, a
                // cached write might never be sent).
                ctx->BarPhysical = d->u.Memory.Start;
                ctx->RegsLength  = d->u.Memory.Length;
                ctx->Regs = (PUCHAR)MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length,
                                                   PAGE_READWRITE | PAGE_NOCACHE);
            }
            break;
        case CmResourceTypeInterrupt:
            // HOW WILL THIS INTERRUPT SIGNAL? The descriptor's flags say so.
            if (d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) {
                ctx->InterruptKind   = TGEDU_INTERRUPT_MESSAGE;          // MSI: a memory write
                ctx->InterruptVector = d->u.MessageInterrupt.Translated.Vector;
            } else {
                ctx->InterruptKind   = (d->Flags & CM_RESOURCE_INTERRUPT_LATCHED)
                                       ? TGEDU_INTERRUPT_LINE_LATCHED         // edge
                                       : TGEDU_INTERRUPT_LINE_LEVEL;          // level (PCI INTx)
                ctx->InterruptVector = d->u.Interrupt.Vector;
            }
            break;
        default:
            break;
        }
    }
    if (ctx->Regs == NULL) {
        TG_TRACE("PrepareHardware: no memory resource (BAR 0) or mapping failed%s", "");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    // Is this really an edu device, and is it alive?
    ctx->IdRegister = EduRead(ctx, EDU_REG_ID);
    EduWrite(ctx, EDU_REG_LIVENESS, 0x5A5AA5A5);
    live = EduRead(ctx, EDU_REG_LIVENESS);
    ctx->LivenessOk = (live == (ULONG)~0x5A5AA5A5u);
    TG_TRACE("PrepareHardware: BAR0 at phys 0x%I64X (%Iu bytes), ID 0x%08X, liveness %s, interrupt %s, vector 0x%X",
             ctx->BarPhysical.QuadPart, ctx->RegsLength, ctx->IdRegister, ctx->LivenessOk ? "OK" : "FAILED",
             ctx->InterruptKind == TGEDU_INTERRUPT_MESSAGE ? "MSI" :
             ctx->InterruptKind == TGEDU_INTERRUPT_LINE_LATCHED ? "line, latched (edge)" : "line, level",
             ctx->InterruptVector);
    if ((ctx->IdRegister & 0xFF) != 0xED || !ctx->LivenessOk)
        return STATUS_DEVICE_HARDWARE_ERROR;

    // DMA. The device can't use our virtual addresses, or even, in general, physical ones: it
    // uses "logical" (device) addresses, which Windows hands out through a DMA adapter (and an
    // IOMMU, if there is one). We must tell Windows how many address bits the device can drive,
    // so the buffer lands where the device can reach. Default 28: edu's default DMA mask.
    ctx->DmaBits = TgEduReadDmaBits(Device);
    WDF_DMA_ENABLER_CONFIG_INIT(&dmaConfig, WdfDmaProfilePacket, EDU_DMA_BUFFER_SIZE);
    dmaConfig.AddressWidthOverride = ctx->DmaBits;      // KMDF 1.11+, Windows 8+; <= 32 for this profile
    status = WdfDmaEnablerCreate(Device, &dmaConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->DmaEnabler);
    if (!NT_SUCCESS(status)) return status;

    // A COMMON buffer: one allocation both sides use for the device's whole lifetime. The CPU
    // reaches it through CommonVa, the device through CommonDevice.
    status = WdfCommonBufferCreate(ctx->DmaEnabler, 2 * TGEDU_HALF, WDF_NO_OBJECT_ATTRIBUTES, &ctx->CommonBuffer);
    if (!NT_SUCCESS(status)) return status;
    ctx->CommonVa     = (PUCHAR)WdfCommonBufferGetAlignedVirtualAddress(ctx->CommonBuffer);
    ctx->CommonDevice = WdfCommonBufferGetAlignedLogicalAddress(ctx->CommonBuffer);
    TG_TRACE("PrepareHardware: DMA width %lu bits, common buffer VA %p, device address 0x%I64X",
             ctx->DmaBits, ctx->CommonVa, ctx->CommonDevice.QuadPart);
    if (ctx->CommonDevice.HighPart != 0)                 // we program 32-bit address registers
        return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_SUCCESS;
}

NTSTATUS TgEduEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    PTGEDU_CONTEXT ctx = TgEduGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    if (ctx->CommonBuffer) { WdfObjectDelete(ctx->CommonBuffer); ctx->CommonBuffer = NULL; }
    if (ctx->DmaEnabler)   { WdfObjectDelete(ctx->DmaEnabler);   ctx->DmaEnabler   = NULL; }
    if (ctx->Regs)         { MmUnmapIoSpace(ctx->Regs, ctx->RegsLength); ctx->Regs = NULL; }
    return STATUS_SUCCESS;
}

// =============================================================================================
// The interrupt
// =============================================================================================

// DIRQL. Interrupts of this level and below are blocked on this CPU while it runs, so: no
// waiting, no allocating, no pageable code, and be quick. Three jobs only:
//   1. Is it ours? (On a shared line, other devices' interrupts arrive here too.)
//   2. Make the device stop asserting: write IRQ_ACK. For a LEVEL line this is essential: the
//      line stays asserted until the device sees the ACK, and the CPU re-enters this ISR the
//      moment it returns. That loop is an interrupt storm.
//   3. Hand everything else to the DPC.
BOOLEAN TgEduIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    PTGEDU_CONTEXT ctx = TgEduGetContext(WdfInterruptGetDevice(Interrupt));
    ULONG status;

    UNREFERENCED_PARAMETER(MessageID);

    status = EduRead(ctx, EDU_REG_IRQ_STATUS);
    if (status == 0) {
        InterlockedIncrement(&ctx->NotOurs);
        return FALSE;                                   // not ours: let the next ISR on this line look
    }
    if (TgEduFault(ctx) != TGEDU_FAULT_NO_ACK)          // E1: forget step 2
        EduWrite(ctx, EDU_REG_IRQ_ACK, status);
    InterlockedOr(&ctx->PendingStatus, (LONG)status);
    InterlockedIncrement(&ctx->Interrupts);
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

static VOID TgEduStartDma(PTGEDU_CONTEXT ctx, ULONG Source, ULONG Destination, ULONG Command)
{
    EduWrite(ctx, EDU_REG_DMA_SRC,   Source);
    EduWrite(ctx, EDU_REG_DMA_DST,   Destination);
    EduWrite(ctx, EDU_REG_DMA_COUNT, ctx->DmaLength);
    EduWrite(ctx, EDU_REG_DMA_CMD,   Command | EDU_DMA_CMD_START);    // last: this starts it
}

static VOID TgEduFinishDma(PTGEDU_CONTEXT ctx, WDFREQUEST Request)
{
    PTGEDU_DMA_RESULT out = NULL;
    NTSTATUS status;
    ULONG i;

    KeMemoryBarrier();                                  // read the buffer only after "done"
    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
    if (NT_SUCCESS(status)) {
        out->Match = 1;
        out->FirstMismatch = 0xFFFFFFFF;
        for (i = 0; i < ctx->DmaLength; i++) {
            if (ctx->CommonVa[TGEDU_HALF + i] != ctx->CommonVa[i]) {
                out->Match = 0;
                out->FirstMismatch = i;
                break;
            }
        }
        out->InterruptsSeen = ctx->DmaInterrupts;
    }
    WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? sizeof(*out) : 0);
}

// DISPATCH_LEVEL. Runs after the ISR returns, with device interrupts enabled again.
VOID TgEduDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
    PTGEDU_CONTEXT ctx = TgEduGetContext(WdfInterruptGetDevice(Interrupt));
    LONG bits = InterlockedExchange(&ctx->PendingStatus, 0);
    WDFREQUEST request;

    UNREFERENCED_PARAMETER(AssociatedObject);

    if ((bits & EDU_IRQ_FACT) && ctx->Op == TGEDU_OP_FACTORIAL) {
        ULONG result = EduRead(ctx, EDU_REG_FACTORIAL);
        ctx->Op = TGEDU_OP_NONE;
        if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(ctx->InFlight, &request))) {
            PULONG out = NULL;
            NTSTATUS status = WdfRequestRetrieveOutputBuffer(request, sizeof(*out), (PVOID *)&out, NULL);
            if (NT_SUCCESS(status)) *out = result;
            WdfRequestCompleteWithInformation(request, status, NT_SUCCESS(status) ? sizeof(*out) : 0);
        }
    }

    if ((bits & EDU_IRQ_DMA) && ctx->Op == TGEDU_OP_DMA) {
        ctx->DmaInterrupts++;
        if (ctx->DmaStage == 1) {
            // Stage 1 done (RAM -> device buffer). Stage 2: device buffer -> the second half.
            ctx->DmaStage = 2;
            TgEduStartDma(ctx, EDU_DMA_BUFFER, ctx->CommonDevice.LowPart + TGEDU_HALF,
                          EDU_DMA_CMD_TO_RAM | EDU_DMA_CMD_IRQ);
        } else if (ctx->DmaStage == 2) {
            ctx->DmaStage = 0;
            ctx->Op = TGEDU_OP_NONE;
            if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(ctx->InFlight, &request)))
                TgEduFinishDma(ctx, request);
        }
    }
}

// =============================================================================================
// Requests from user mode
// =============================================================================================
static BOOLEAN TgEduBusy(PTGEDU_CONTEXT ctx)
{
    ULONG waiting = 0;
    if (ctx->Op == TGEDU_OP_NONE) return FALSE;
    WdfIoQueueGetState(ctx->InFlight, &waiting, NULL);
    if (waiting == 0) {                                 // the app gave up (cancelled): start over
        ctx->Op = TGEDU_OP_NONE;
        ctx->DmaStage = 0;
        return FALSE;
    }
    return TRUE;
}

VOID TgEduEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                             size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
    PTGEDU_CONTEXT ctx = TgEduGetContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS  status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytes  = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_TGEDU_GET_INFO: {
        PTGEDU_INFO out = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (!NT_SUCCESS(status)) break;
        RtlZeroMemory(out, sizeof(*out));
        out->IdRegister      = ctx->IdRegister;
        out->LivenessOk      = ctx->LivenessOk;
        out->BarPhysical     = (ULONGLONG)ctx->BarPhysical.QuadPart;
        out->BarLength       = (ULONG)ctx->RegsLength;
        out->InterruptKind   = ctx->InterruptKind;
        out->InterruptVector = ctx->InterruptVector;
        out->Interrupts      = (ULONG)ctx->Interrupts;
        out->NotOurs         = (ULONG)ctx->NotOurs;
        out->DmaAddressBits  = ctx->DmaBits;
        out->CommonBufferDeviceAddress = (ULONGLONG)ctx->CommonDevice.QuadPart;
        out->Fault           = (ULONG)TgEduFault(ctx);
        bytes = sizeof(*out);
        break;
    }
    case IOCTL_TGEDU_FACTORIAL: {
        PULONG in = NULL, out = NULL;
        ULONG n;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
        if (NT_SUCCESS(status))
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (!NT_SUCCESS(status)) break;
        n = *in;                                         // read input first (one buffer for both)
        if (n > 12) { status = STATUS_INVALID_PARAMETER; break; }      // 13! doesn't fit in 32 bits
        if (TgEduBusy(ctx) || (EduRead(ctx, EDU_REG_STATUS) & EDU_STATUS_COMPUTING)) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
        // ORDER MATTERS: park the request BEFORE starting the device. Start first, and the
        // "done" interrupt can arrive (and the DPC look for a request) before it's parked:
        // the result is thrown away and the request waits forever.
        ctx->Op = TGEDU_OP_FACTORIAL;
        status = WdfRequestForwardToIoQueue(Request, ctx->InFlight);
        if (!NT_SUCCESS(status)) { ctx->Op = TGEDU_OP_NONE; break; }
        EduWrite(ctx, EDU_REG_STATUS, EDU_STATUS_IRQ_FACT);           // "interrupt me when done"
        EduWrite(ctx, EDU_REG_FACTORIAL, n);                          // start
        return;                                                       // completed by TgEduDpc
    }
    case IOCTL_TGEDU_DMA_ROUNDTRIP: {
        PTGEDU_DMA_REQUEST in = NULL;
        ULONG i, length, seed;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
        if (!NT_SUCCESS(status)) break;
        length = in->Length;
        seed   = in->Seed;
        if (length == 0 || length > TGEDU_HALF) { status = STATUS_INVALID_PARAMETER; break; }
        if (TgEduBusy(ctx)) { status = STATUS_DEVICE_BUSY; break; }

        for (i = 0; i < length; i++) ctx->CommonVa[i] = (UCHAR)(seed * 31 + i * 7 + (i >> 8));
        RtlZeroMemory(ctx->CommonVa + TGEDU_HALF, length);
        KeMemoryBarrier();                               // buffer contents before the device starts

        ctx->DmaLength     = length;
        ctx->DmaInterrupts = 0;
        ctx->DmaStage      = 1;
        ctx->Op            = TGEDU_OP_DMA;
#if TG_FAULT_INJECTION
        if (TgEduFault(ctx) == TGEDU_FAULT_DMA_NO_WAIT) {
            // E2: start the transfer and look at the result right away, as if DMA were instant.
            // (It takes the device about 100 ms per stage.)
            ctx->Op = TGEDU_OP_NONE;                     // the DPC will ignore the late interrupt
            ctx->DmaStage = 0;
            TgEduStartDma(ctx, ctx->CommonDevice.LowPart, EDU_DMA_BUFFER, EDU_DMA_CMD_IRQ);
            TgEduFinishDma(ctx, Request);
            return;
        }
#endif
        status = WdfRequestForwardToIoQueue(Request, ctx->InFlight);  // park first, then start
        if (!NT_SUCCESS(status)) { ctx->Op = TGEDU_OP_NONE; ctx->DmaStage = 0; break; }
        TgEduStartDma(ctx, ctx->CommonDevice.LowPart, EDU_DMA_BUFFER, EDU_DMA_CMD_IRQ);   // RAM -> device
        return;                                                       // TgEduDpc does stage 2
    }
    case IOCTL_TGEDU_SET_FAULT: {
        PULONG in = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
        if (!NT_SUCCESS(status)) break;
#if TG_FAULT_INJECTION
        if (*in > TGEDU_FAULT_MAX) { status = STATUS_INVALID_PARAMETER; break; }
        InterlockedExchange(&ctx->Fault, (LONG)*in);
        TG_TRACE("fault set to E%lu (0 = none)", *in);
#else
        status = STATUS_NOT_SUPPORTED;
#endif
        break;
    }
    default:
        break;
    }
    WdfRequestCompleteWithInformation(Request, status, bytes);
}
