// tgtouch.c - THE TOUCH CONTROLLER'S FUNCTION DRIVER (KMDF). LAB 003, TRACK A.
//
// LAYER: kernel mode, loaded by the PnP manager because tgtouch.inf matched
//        TGBUS\VID_7467&PID_0003 (a touch controller on the TG bus).
//
// THE DEVICE (simulated by tgbus.sys, see tg_public.h section 5)
//   A chip with a 64-byte FIFO of packets  [0xAA][len][data...][checksum]  and ONE interrupt line.
//   Level mode: the line is held low while the FIFO holds data.  Edge mode: one falling edge each
//   time the FIFO goes from empty to not empty. The FIFO is read with blocking bus transfers.
//
// THE PATH OF ONE TOUCH, AND WHO RUNS EACH STEP
//   chip pushes bytes, line fires ─► bus calls TgTouchLineFired        (DISPATCH_LEVEL: schedule only)
//                                  ─► TgTouchIsr work item              (PASSIVE_LEVEL: may block)
//                                       loop: blocking FIFO read ─► parser ─► packet
//                                       until the FIFO is empty (that is what releases a level line)
//                                       then line.Complete ("my ISR returned": unmask)
//                                  ─► TgTouchDeliverPacket               ring buffer, or straight to a
//                                                                        reader already waiting
//   tgtouch.exe ─ IOCTL_TGTOUCH_READ_PACKET ─► TgTouchEvtIoDeviceControl: a packet if one is queued,
//                                       otherwise the REQUEST waits in WaitingReads (inverted call)
//
// WHY A WORK ITEM AND NOT THE DPC: reading the FIFO is a bus transfer that blocks until it's done.
// Blocking is only allowed below DISPATCH_LEVEL, and a DPC runs AT DISPATCH_LEVEL. On real
// hardware this driver would ask KMDF for a passive-level interrupt (WDF_INTERRUPT_CONFIG.
// PassiveHandling = TRUE), and the kernel would do what tgbus does here: mask the line, run the
// ISR at PASSIVE_LEVEL, unmask when it returns. Fault T4 shows what the DPC version does.
//
// Build: KMDF driver project, include path ..\include. TG_FAULT_INJECTION 0 removes T1-T4.
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include "tg_public.h"

#ifndef TG_FAULT_INJECTION
#define TG_FAULT_INJECTION 1
#endif

#define TG_TRACE(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "tgtouch: " fmt "\n", __VA_ARGS__)

#define TG_RING_PACKETS  16     // packets the driver holds for a reader that isn't keeping up
#define TG_READ_CHUNK    16     // bytes per bus transfer. Smaller than a burst (21-22 bytes), so a
                                // packet often starts in one transfer and ends in the next.
#define TG_ONE_PACKET    7      // bytes in one touch report (header, len, 4 data, checksum)

DRIVER_INITIALIZE                  DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD          TgTouchEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE    TgTouchEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE    TgTouchEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY            TgTouchEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT             TgTouchEvtD0Exit;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL TgTouchEvtIoDeviceControl;
EVT_WDF_WORKITEM                   TgTouchIsr;
TG_LINE_CALLBACK                   TgTouchLineFired;

// ---- The packet parser: a state machine that survives across bus transfers ------------------
typedef enum _TG_PARSE_STATE {
    TG_PARSE_HEADER = 0,                // looking for 0xAA; anything else is skipped
    TG_PARSE_LENGTH,                    // next byte is the data length
    TG_PARSE_DATA,                      // collecting Length data bytes
    TG_PARSE_CHECKSUM                   // next byte must equal the running sum
} TG_PARSE_STATE;

typedef struct _TG_PARSER {
    TG_PARSE_STATE State;
    UCHAR          Length;
    UCHAR          Got;
    UCHAR          Sum;                 // low 8 bits of length + data so far
    UCHAR          Data[TG_PKT_MAX_DATA];
} TG_PARSER;

typedef struct _TG_TOUCH_CONTEXT {
    WDFIOTARGET          BusTarget;     // the next device down: our PDO, owned by tgbus.sys
    TGBUS_LINE_INTERFACE Line;          // the interrupt line, from IRP_MN_QUERY_INTERFACE
    BOOLEAN              HaveLine;
    BOOLEAN              Connected;
    WDFWORKITEM          IsrWork;       // the passive-level "ISR"
    WDFQUEUE             WaitingReads;  // manual queue: reads waiting for a packet
    WDFSPINLOCK          RingLock;      // protects the ring AND the decision "queue it or hand it over"
    TG_TOUCH_PACKET      Ring[TG_RING_PACKETS];
    ULONG                RingHead;
    ULONG                RingCount;
    TG_PARSER            Parser;        // used only by TgTouchIsr, which never runs twice at once
    volatile LONG        ResetParser;   // set by IOCTL_TGTOUCH_RESET, consumed by TgTouchIsr
    TG_TOUCH_STATS       Stats;
    volatile LONG        Fault;         // a TG_TOUCH_FAULT
} TG_TOUCH_CONTEXT, *PTG_TOUCH_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TG_TOUCH_CONTEXT, TgTouchGetContext)

#define TG_COUNT(field) InterlockedIncrement((volatile LONG *)&ctx->Stats.field)

static LONG TgFault(PTG_TOUCH_CONTEXT ctx)
{
#if TG_FAULT_INJECTION
    return InterlockedCompareExchange(&ctx->Fault, 0, 0);   // an atomic read
#else
    UNREFERENCED_PARAMETER(ctx);
    return TG_TOUCH_FAULT_NONE;
#endif
}

// =============================================================================================
// Driver load and device creation
// =============================================================================================
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TgTouchEvtDeviceAdd);
    TG_TRACE("DriverEntry (fault injection %s)", TG_FAULT_INJECTION ? "COMPILED IN" : "off");
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}

NTSTATUS TgTouchEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG   queueConfig;
    WDF_WORKITEM_CONFIG   workConfig;
    WDFDEVICE             device;
    PTG_TOUCH_CONTEXT     ctx;
    NTSTATUS              status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = TgTouchEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = TgTouchEvtReleaseHardware;
    pnp.EvtDeviceD0Entry         = TgTouchEvtD0Entry;
    pnp.EvtDeviceD0Exit          = TgTouchEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TG_TOUCH_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;   // our I/O callbacks may block
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    ctx = TgTouchGetContext(device);
    ctx->BusTarget = WdfDeviceGetIoTarget(device);

    // The passive-level "ISR".
    WDF_WORKITEM_CONFIG_INIT(&workConfig, TgTouchIsr);
    workConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfWorkItemCreate(&workConfig, &attributes, &ctx->IsrWork);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfSpinLockCreate(&attributes, &ctx->RingLock);
    if (!NT_SUCCESS(status)) return status;

    // App requests arrive here.
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TgTouchEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    // Reads that arrive when no packet is ready wait HERE. A manual queue never calls us back:
    // TgTouchDeliverPacket takes requests out of it when packets arrive. If the app gives up
    // (CancelIoEx, or it exits), KMDF cancels the waiting request for us.
    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    queueConfig.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->WaitingReads);
    if (!NT_SUCCESS(status)) return status;

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_TGTOUCH, NULL);
}

// =============================================================================================
// Start and stop
// =============================================================================================
NTSTATUS TgTouchEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PTG_TOUCH_CONTEXT ctx = TgTouchGetContext(Device);
    NTSTATUS status;
    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    // A real I2C touch driver would find two resources here: a connection ID for its I2C
    // controller, and an interrupt (a GPIO pin) whose flags say level or edge. Our bus offers
    // the line as an interface instead, and says which kind it is in Line.LineMode.
    RtlZeroMemory(&ctx->Line, sizeof(ctx->Line));
    status = WdfFdoQueryForInterface(Device, &GUID_TGBUS_LINE_INTERFACE, (PINTERFACE)&ctx->Line,
                                     sizeof(ctx->Line), TGBUS_LINE_INTERFACE_VERSION, NULL);
    if (!NT_SUCCESS(status)) {
        TG_TRACE("PrepareHardware: the bus offers no interrupt line (0x%08X)", status);
        return status;
    }
    ctx->HaveLine = TRUE;
    TG_TRACE("PrepareHardware: interrupt line is %s",
             ctx->Line.LineMode == TG_LINE_LEVEL_LOW ? "LEVEL-triggered, active low" : "EDGE-triggered, falling");
    return STATUS_SUCCESS;
}

NTSTATUS TgTouchEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    PTG_TOUCH_CONTEXT ctx = TgTouchGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    if (ctx->HaveLine && ctx->Line.Header.InterfaceDereference)
        ctx->Line.Header.InterfaceDereference(ctx->Line.Header.Context);
    ctx->HaveLine = FALSE;
    return STATUS_SUCCESS;
}

NTSTATUS TgTouchEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PTG_TOUCH_CONTEXT ctx = TgTouchGetContext(Device);
    NTSTATUS status;
    UNREFERENCED_PARAMETER(PreviousState);

    status = ctx->Line.Connect(ctx->Line.Header.Context, TgTouchLineFired, (PVOID)Device);
    if (!NT_SUCCESS(status)) return status;
    ctx->Connected = TRUE;

    // Look once, now. An EDGE line whose FIFO filled up while no driver was connected is already
    // low: there will never be another falling edge until someone empties the FIFO. A driver that
    // only waits for an interrupt would wait forever. (A level line fires on connect anyway.)
    WdfWorkItemEnqueue(ctx->IsrWork);
    return STATUS_SUCCESS;
}

NTSTATUS TgTouchEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PTG_TOUCH_CONTEXT ctx = TgTouchGetContext(Device);
    UNREFERENCED_PARAMETER(TargetState);
    if (ctx->Connected) {
        ctx->Line.Disconnect(ctx->Line.Header.Context);    // no new deliveries after this returns
        ctx->Connected = FALSE;
    }
    WdfWorkItemFlush(ctx->IsrWork);                         // and wait for the one that may be running
    return STATUS_SUCCESS;
}

// =============================================================================================
// Talking to the device: one blocking bus transfer
// =============================================================================================
static NTSTATUS TgTouchReadFifo(PTG_TOUCH_CONTEXT ctx, PUCHAR Buffer, ULONG Length, PULONG Got)
{
    WDF_MEMORY_DESCRIPTOR output;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, Buffer, Length);
    // "Synchronously" = this thread waits until the bus driver completes the request. On a real
    // I2C bus at 400 kHz, 16 bytes take roughly 0.4 ms of wire time. That wait is why this
    // function may only be called at PASSIVE_LEVEL.
    status = WdfIoTargetSendInternalIoctlSynchronously(ctx->BusTarget, NULL, IOCTL_TGBUS_INTERNAL_READ_FIFO,
                                                       NULL, &output, NULL, &bytes);
    *Got = NT_SUCCESS(status) ? (ULONG)bytes : 0;
    TG_COUNT(FifoReads);
    InterlockedExchangeAdd((volatile LONG *)&ctx->Stats.BytesRead, (LONG)*Got);
    return status;
}

static NTSTATUS TgTouchBusCall(PTG_TOUCH_CONTEXT ctx, ULONG Ioctl, PVOID Out, ULONG OutLength)
{
    WDF_MEMORY_DESCRIPTOR output;
    if (Out == NULL)
        return WdfIoTargetSendInternalIoctlSynchronously(ctx->BusTarget, NULL, Ioctl, NULL, NULL, NULL, NULL);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, Out, OutLength);
    return WdfIoTargetSendInternalIoctlSynchronously(ctx->BusTarget, NULL, Ioctl, NULL, &output, NULL, NULL);
}

// =============================================================================================
// The interrupt path
// =============================================================================================

// Called by the bus at DISPATCH_LEVEL when the line fires. The line is now masked: no more
// calls until TgTouchIsr calls Line.Complete. Rule: schedule, don't work.
VOID TgTouchLineFired(PVOID CallbackContext)
{
    WDFDEVICE device = (WDFDEVICE)CallbackContext;
    PTG_TOUCH_CONTEXT ctx = TgTouchGetContext(device);

    TG_COUNT(Interrupts);
#if TG_FAULT_INJECTION
    if (InterlockedCompareExchange(&ctx->Fault, TG_TOUCH_FAULT_NONE, TG_TOUCH_FAULT_BLOCK_IN_DPC)
            == TG_TOUCH_FAULT_BLOCK_IN_DPC) {
        // T4. The tempting mistake: read the FIFO right here. The read waits for a request to
        // complete, and waiting at DISPATCH_LEVEL is illegal.
        UCHAR chunk[TG_READ_CHUNK];
        ULONG got;
        TG_TRACE("T4: blocking FIFO read at DISPATCH_LEVEL%s", "");
        (VOID)TgTouchReadFifo(ctx, chunk, sizeof(chunk), &got);
    }
#endif
    WdfWorkItemEnqueue(ctx->IsrWork);
}

// One byte into the parser. Returns TRUE when it completes a valid packet in *Out.
static BOOLEAN TgParseByte(PTG_TOUCH_CONTEXT ctx, UCHAR Byte, PTG_TOUCH_PACKET Out)
{
    TG_PARSER *p = &ctx->Parser;
    switch (p->State) {
    case TG_PARSE_HEADER:
        if (Byte == TG_PKT_HEADER) p->State = TG_PARSE_LENGTH;
        else                       TG_COUNT(BytesSkipped);           // noise, or a lost position
        return FALSE;
    case TG_PARSE_LENGTH:
        if (Byte == 0 || Byte > TG_PKT_MAX_DATA) {                   // impossible length: resync
            TG_COUNT(ChecksumErrors);
            p->State = TG_PARSE_HEADER;
            return FALSE;
        }
        p->Length = Byte;
        p->Got    = 0;
        p->Sum    = Byte;
        p->State  = TG_PARSE_DATA;
        return FALSE;
    case TG_PARSE_DATA:
        p->Data[p->Got++] = Byte;
        p->Sum = (UCHAR)(p->Sum + Byte);
        if (p->Got == p->Length) p->State = TG_PARSE_CHECKSUM;
        return FALSE;
    case TG_PARSE_CHECKSUM:
    default:
        p->State = TG_PARSE_HEADER;
        if (Byte != p->Sum) {
            TG_COUNT(ChecksumErrors);
            return FALSE;
        }
        RtlZeroMemory(Out, sizeof(*Out));
        Out->Length = p->Length;
        RtlCopyMemory(Out->Data, p->Data, p->Length);
        Out->Sequence = (ULONG)TG_COUNT(PacketsOk);
        return TRUE;
    }
}

static VOID TgTouchCompleteRead(WDFREQUEST Request, const TG_TOUCH_PACKET *Packet)
{
    PTG_TOUCH_PACKET out = NULL;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
    if (NT_SUCCESS(status)) *out = *Packet;
    WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? sizeof(*out) : 0);
}

// A finished packet goes to a reader that is already waiting, or into the ring.
// The decision is made under RingLock, and so is the reader's "nothing queued, I'll wait" in
// TgTouchEvtIoDeviceControl. Without that, a packet could slip into the ring in the instant
// between a reader finding the ring empty and parking itself, and the reader would sleep while
// a packet sat waiting (a lost wakeup).
static VOID TgTouchDeliverPacket(PTG_TOUCH_CONTEXT ctx, const TG_TOUCH_PACKET *Packet)
{
    WDFREQUEST waiting = NULL;
    NTSTATUS   status  = STATUS_NO_MORE_ENTRIES;

    WdfSpinLockAcquire(ctx->RingLock);
    if (ctx->RingCount == 0)
        status = WdfIoQueueRetrieveNextRequest(ctx->WaitingReads, &waiting);
    if (!NT_SUCCESS(status)) {
        waiting = NULL;
        if (ctx->RingCount == TG_RING_PACKETS) {                     // full: drop the OLDEST
            ctx->RingHead = (ctx->RingHead + 1) % TG_RING_PACKETS;
            ctx->RingCount--;
            TG_COUNT(PacketsDropped);
        }
        ctx->Ring[(ctx->RingHead + ctx->RingCount) % TG_RING_PACKETS] = *Packet;
        ctx->RingCount++;
    }
    WdfSpinLockRelease(ctx->RingLock);

    if (waiting != NULL) TgTouchCompleteRead(waiting, Packet);       // never complete under a lock
}

// THE PASSIVE-LEVEL ISR. Runs on a system worker thread with the line masked.
// Its job: service the device until it no longer needs service, then return (Complete).
// For this device "service" means: empty the FIFO. An empty FIFO is what releases a level line,
// and it's what makes the next burst produce a new edge on an edge line.
VOID TgTouchIsr(WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PTG_TOUCH_CONTEXT ctx = TgTouchGetContext(device);
    LONG fault = TgFault(ctx);
    UCHAR chunk[TG_READ_CHUNK];
    TG_TOUCH_PACKET packet;
    ULONG got, i;

    TG_COUNT(IsrRuns);
    if (InterlockedExchange(&ctx->ResetParser, 0))
        RtlZeroMemory(&ctx->Parser, sizeof(ctx->Parser));

    if (fault == TG_TOUCH_FAULT_NO_DRAIN)                // T2: "acknowledge" without servicing
        goto done;

    for (;;) {
        ULONG want = (fault == TG_TOUCH_FAULT_READ_ONE) ? TG_ONE_PACKET : TG_READ_CHUNK;
        if (!NT_SUCCESS(TgTouchReadFifo(ctx, chunk, want, &got)) || got == 0)
            break;                                       // empty: the device needs nothing more
        if (fault == TG_TOUCH_FAULT_NO_CARRY)
            ctx->Parser.State = TG_PARSE_HEADER;         // T3: assume every transfer starts a packet
        for (i = 0; i < got; i++)
            if (TgParseByte(ctx, chunk[i], &packet))
                TgTouchDeliverPacket(ctx, &packet);
        if (fault == TG_TOUCH_FAULT_READ_ONE)
            break;                                       // T1: one packet per interrupt, then stop
    }

done:
    // "The ISR has returned." Must be the LAST thing this routine does: a level line that is
    // still asserted fires again immediately, and another run of this work item may start.
    if (ctx->Connected)
        ctx->Line.Complete(ctx->Line.Header.Context);
}

// =============================================================================================
// Requests from user mode
// =============================================================================================
VOID TgTouchEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                               size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PTG_TOUCH_CONTEXT ctx = TgTouchGetContext(device);
    NTSTATUS  status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytes  = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_TGTOUCH_READ_PACKET: {
        PTG_TOUCH_PACKET out = NULL;
        TG_TOUCH_PACKET  packet;
        BOOLEAN          have = FALSE;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (!NT_SUCCESS(status)) break;

        WdfSpinLockAcquire(ctx->RingLock);
        if (ctx->RingCount > 0) {
            packet = ctx->Ring[ctx->RingHead];
            ctx->RingHead = (ctx->RingHead + 1) % TG_RING_PACKETS;
            ctx->RingCount--;
            have = TRUE;
        } else {
            // Nothing ready: the REQUEST waits in the driver, not the app's thread in a loop.
            // The app's DeviceIoControl call simply doesn't return yet.
            status = WdfRequestForwardToIoQueue(Request, ctx->WaitingReads);
        }
        WdfSpinLockRelease(ctx->RingLock);

        if (have) { TgTouchCompleteRead(Request, &packet); return; }
        if (NT_SUCCESS(status)) return;                  // pending: TgTouchDeliverPacket completes it
        break;
    }
    case IOCTL_TGTOUCH_GET_STATS: {
        PTG_TOUCH_STATS out = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (!NT_SUCCESS(status)) break;
        *out = ctx->Stats;                               // a snapshot; counters may move meanwhile
        WdfSpinLockAcquire(ctx->RingLock);
        out->PacketsQueued = ctx->RingCount;
        WdfSpinLockRelease(ctx->RingLock);
        out->Fault = (ULONG)TgFault(ctx);
        (VOID)TgTouchBusCall(ctx, IOCTL_TGBUS_INTERNAL_GET_STATUS, &out->Device, sizeof(out->Device));
        bytes = sizeof(*out);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_TGTOUCH_SET_FAULT: {
        PULONG in = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*in), (PVOID *)&in, NULL);
        if (!NT_SUCCESS(status)) break;
#if TG_FAULT_INJECTION
        if (*in > TG_TOUCH_FAULT_MAX) { status = STATUS_INVALID_PARAMETER; break; }
        InterlockedExchange(&ctx->Fault, (LONG)*in);
        TG_TRACE("fault set to T%lu (0 = none)", *in);
#else
        status = STATUS_NOT_SUPPORTED;
#endif
        break;
    }
    case IOCTL_TGTOUCH_RESET:
        // Like a hard reset line: the chip empties its FIFO and its line logic starts over.
        // Then look once, as at start (an edge line gives no edge for data it already holds).
        status = TgTouchBusCall(ctx, IOCTL_TGBUS_INTERNAL_RESET_DEVICE, NULL, 0);
        InterlockedExchange(&ctx->ResetParser, 1);
        if (NT_SUCCESS(status) && ctx->Connected) WdfWorkItemEnqueue(ctx->IsrWork);
        break;
    default:
        break;
    }
    WdfRequestCompleteWithInformation(Request, status, bytes);
}
