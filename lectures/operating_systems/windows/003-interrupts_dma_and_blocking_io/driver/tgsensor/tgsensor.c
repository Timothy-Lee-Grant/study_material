// tgsensor.c - THE FUNCTION DRIVER (KMDF), LAB 002 VERSION.
//
// LAB 003 COPY: unchanged from lab 002 (it is rebuilt only because tg_public.h grew).
//
// LAYER: kernel mode, loaded by the PnP manager because tgsensor.inf matched the hardware ID
// TGBUS\VID_7467&PID_0001 that tgbus.sys reported for a child PDO. (Same as 001.)
//
// WHAT'S NEW COMPARED TO 001
//   1. A sampling engine with REAL execution contexts:
//        - a kernel timer whose DPC runs at DISPATCH_LEVEL once a second (TgSampleDpc),
//        - a work item that runs at PASSIVE_LEVEL (TgSampleWorkItem), queued by that DPC,
//        - a spin lock protecting the samples they share.
//      The DPC stands in for the DPC half of an interrupt path (ISR -> DPC -> work item).
//   2. Device idle power-down: after 5 s without I/O the sensor goes to D3 and comes back to D0
//      when the next request arrives, so the power callbacks really run during tests.
//   3. Fault knobs for the lab's fault catalog (F02-F12). LAB BUILDS ONLY: every fault path is
//      compiled only when TG_FAULT_INJECTION is 1, and each fires only when armed.
//
// WHO CALLS WHAT (new entries marked *)
//     DriverEntry                 <- I/O manager, once, when tgsensor.sys is loaded
//     TgSensorEvtDeviceAdd        <- KMDF, inside AddDevice: build the FDO and its objects
//     TgSensorEvtPrepareHardware  <- KMDF, during IRP_MN_START_DEVICE (PASSIVE_LEVEL)
//   * TgSensorEvtD0Entry          <- KMDF, every time the device enters D0 (PASSIVE): start sampling
//   * TgSensorEvtD0Exit           <- KMDF, every time the device leaves D0 (PASSIVE): stop sampling
//   * TgSensorEvtReleaseHardware  <- KMDF, during stop/remove after D0Exit (PASSIVE): free the sampler
//   * TgSampleDpc                 <- the KERNEL, when the timer expires: a DPC at DISPATCH_LEVEL
//   * TgSampleWorkItem            <- a system worker thread at PASSIVE_LEVEL, queued by the DPC
//     TgSensorEvtIoDeviceControl  <- KMDF, for DeviceIoControl from user mode (PASSIVE, see AddDevice)
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include "tg_public.h"

#ifndef TG_FAULT_INJECTION
#define TG_FAULT_INJECTION 1          // THIS IS A LAB BUILD. Set to 0 to compile out every fault path.
#endif

// Every call passes at least one argument after the format, so the macro works with both the
// traditional and the standards-conforming MSVC preprocessor.
#define TG_TRACE(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "tgsensor: " fmt "\n", __VA_ARGS__)

#define TG_SAMPLER_TAG     'pmSG'     // pool tag; WinDbg's !pool shows it as "GSmp" (tags read backwards)
#define TG_SAMPLE_RING     16
#define TG_SAMPLE_PERIOD_MS 1000
#define TG_IDLE_TIMEOUT_MS 5000

DRIVER_INITIALIZE                  DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD          TgSensorEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE    TgSensorEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE    TgSensorEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY            TgSensorEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT             TgSensorEvtD0Exit;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL TgSensorEvtIoDeviceControl;
EVT_WDF_WORKITEM                   TgSampleWorkItem;
KDEFERRED_ROUTINE                  TgSampleDpc;

// ---------------------------------------------------------------------------------------------
// The sampler: memory THIS driver allocates from non-paged pool (not a WDF context), so Driver
// Verifier's special pool can watch it. Everything the DPC touches must live in non-paged memory.
// ---------------------------------------------------------------------------------------------
typedef struct _TG_SAMPLER {
    KTIMER      Timer;                // kernel timer object: while set, the kernel's timer table points HERE
    KDPC        Dpc;                  // what the kernel queues when the timer expires
    KSPIN_LOCK  Lock;                 // protects Ring/Next; taken at DISPATCH_LEVEL
    WDFDEVICE   Device;               // back-pointer, so the DPC can find the device
    WDFWORKITEM WorkItem;             // the PASSIVE_LEVEL half of the sampling path
    LONG        Ring[TG_SAMPLE_RING]; // the last samples, hundredths of a degree C
    ULONG       Next;
    ULONG       Ticks;                // how many times the DPC has run
    KEVENT      NeverSignaled;        // F07/F10 wait on this; nothing ever sets it
} TG_SAMPLER, *PTG_SAMPLER;

typedef struct _TG_SENSOR_CONTEXT {
    ULONG       SerialNumber;         // learned from the device in PrepareHardware
    PTG_SAMPLER Sampler;              // allocated in PrepareHardware, freed in ReleaseHardware
    WDFWORKITEM WorkItem;
    WDFQUEUE    ParkQueue;            // F09: a manual queue nobody ever reads from
    LONG        ArmedFault;           // a TG_FAULT_ID; fires once at its trigger point
    ULONG       ReadsAfterArm;        // F03 counts reads after arming
    BOOLEAN     TimerLeaked;          // F11: the timer was deliberately not cancelled
} TG_SENSOR_CONTEXT, *PTG_SENSOR_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TG_SENSOR_CONTEXT, TgSensorGetContext)

// =============================================================================================
// Fault plumbing (lab builds only)
// =============================================================================================

// "Is fault <Id> armed? If so, disarm it and say yes" (atomically, so it fires exactly once).
static FORCEINLINE BOOLEAN TgFaultFires(PTG_SENSOR_CONTEXT Ctx, TG_FAULT_ID Id)
{
#if TG_FAULT_INJECTION
    return InterlockedCompareExchange(&Ctx->ArmedFault, TG_FAULT_NONE, (LONG)Id) == (LONG)Id;
#else
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Id);
    return FALSE;
#endif
}

// "Is fault <Id> armed?" without disarming it.
static FORCEINLINE BOOLEAN TgFaultArmed(PTG_SENSOR_CONTEXT Ctx, TG_FAULT_ID Id)
{
#if TG_FAULT_INJECTION
    return ReadAcquire(&Ctx->ArmedFault) == (LONG)Id;
#else
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Id);
    return FALSE;
#endif
}

#if TG_FAULT_INJECTION
// F06's helper. It rounds a sample to 0.1 C and was "accidentally" placed in the PAGEABLE section.
// It's only ever called from the DPC, while holding a spin lock: that is the bug.
// (Real code would start with PAGED_CODE(); in a debug build that assertion would catch the bug
// immediately. It's left out here so the lesson is what Driver Verifier does.)
DECLSPEC_NOINLINE LONG TgRoundSamplePaged(LONG CentiCelsius);
#pragma alloc_text(PAGE, TgRoundSamplePaged)
DECLSPEC_NOINLINE LONG TgRoundSamplePaged(LONG CentiCelsius)
{
    return (CentiCelsius / 10) * 10;
}

// A structure pointer that "should have been" initialized. volatile so the compiler must load it.
static PTG_SAMPLER volatile g_MissingSampler = NULL;
#endif

// Start-time faults (F02, F12) live in the device's hardware key, "Device Parameters\FaultOnStart".
static ULONG TgReadStartFault(WDFDEVICE Device)
{
    ULONG value = TG_FAULT_NONE;
#if TG_FAULT_INJECTION
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(valueName, TG_START_FAULT_VALUE_NAME);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &valueName, &value)))
            value = TG_FAULT_NONE;
        WdfRegistryClose(key);
    }
#else
    UNREFERENCED_PARAMETER(Device);
#endif
    return value;
}

// =============================================================================================
// Driver load
// =============================================================================================
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TgSensorEvtDeviceAdd);
    TG_TRACE("DriverEntry (fault injection %s)", TG_FAULT_INJECTION ? "COMPILED IN" : "off");
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}

// =============================================================================================
// Talking to the hardware: unchanged from 001. "Read a register" = an internal IOCTL sent DOWN
// the stack to the PDO that tgbus.sys owns. Synchronous, so PASSIVE_LEVEL only.
// =============================================================================================
static NTSTATUS TgSensorReadRegister(WDFDEVICE Device, ULONG Offset, PULONG Value)
{
    WDF_MEMORY_DESCRIPTOR input, output;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input,  &Offset, sizeof(Offset));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, Value,   sizeof(*Value));
    status = WdfIoTargetSendInternalIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
                 IOCTL_TGBUS_INTERNAL_READ_REGISTER, &input, &output, NULL, &bytes);
    if (NT_SUCCESS(status) && bytes != sizeof(ULONG))
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    return status;
}

// =============================================================================================
// AddDevice: build the FDO and everything that lives as long as it does
// =============================================================================================
NTSTATUS TgSensorEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS                pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES                       attributes;
    WDF_IO_QUEUE_CONFIG                         queueConfig;
    WDF_WORKITEM_CONFIG                         workConfig;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS       idle;
    PTG_SENSOR_CONTEXT                          ctx;
    WDFDEVICE                                   device;
    NTSTATUS                                    status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = TgSensorEvtPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = TgSensorEvtReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry         = TgSensorEvtD0Entry;
    pnpCallbacks.EvtDeviceD0Exit          = TgSensorEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TG_SENSOR_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;   // KMDF callbacks for this device may wait
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    ctx = TgSensorGetContext(device);

    // The PASSIVE_LEVEL half of sampling. Created once; the DPC queues it every tick.
    WDF_WORKITEM_CONFIG_INIT(&workConfig, TgSampleWorkItem);
    workConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfWorkItemCreate(&workConfig, &attributes, &ctx->WorkItem);
    if (!NT_SUCCESS(status)) return status;

    // The app-facing queue, as in 001. Power-managed (the default): a request that arrives while
    // the device is in D3 makes KMDF bring it back to D0 before dispatching the request.
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TgSensorEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    // F09's parking lot: a manual queue. Requests sit there until someone retrieves them, and in
    // this driver nobody ever does. KMDF still cancels them if the app's handle closes.
    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    queueConfig.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->ParkQueue);
    if (!NT_SUCCESS(status)) return status;

    // Device idle power-down: D0 -> D3 after TG_IDLE_TIMEOUT_MS with no I/O, back on demand.
    // Not fatal if it fails: the lab still works, only F10 needs it.
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS_INIT(&idle, IdleCannotWakeFromS0);
    idle.IdleTimeout = TG_IDLE_TIMEOUT_MS;
    status = WdfDeviceAssignS0IdleSettings(device, &idle);
    if (!NT_SUCCESS(status))
        TG_TRACE("idle power-down not available (0x%08X); continuing without it", status);

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_TGSENSOR, NULL);
}

// =============================================================================================
// Start: check the hardware, allocate the sampler. (Sampling itself starts in D0Entry.)
// =============================================================================================
NTSTATUS TgSensorEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(Device);
    PTG_SAMPLER s;
    ULONG id = 0, serial = 0, startFault;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    status = TgSensorReadRegister(Device, TG_REG_ID, &id);
    if (!NT_SUCCESS(status)) return status;
    if (id != TG_ID_MAGIC) return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = TgSensorReadRegister(Device, TG_REG_SERIAL, &serial);
    if (!NT_SUCCESS(status)) return status;
    ctx->SerialNumber = serial;

    startFault = TgReadStartFault(Device);
#if TG_FAULT_INJECTION
    if (startFault == TG_FAULT_START_FAILS) {
        // F02. A real driver gets here when the hardware doesn't answer the way it should.
        TG_TRACE("F02: failing start for serial %lu", serial);
        return STATUS_DEVICE_HARDWARE_ERROR;                 // -> Device Manager Code 10
    }
    if (startFault == TG_FAULT_BOOT_CRASH) {
        // F12. Same bug as F04, but here it runs every time the device starts, including at boot.
        TG_TRACE("F12: crashing in PrepareHardware for serial %lu", serial);
        ctx->SerialNumber = (ULONG)g_MissingSampler->Ring[3];
    }
#else
    UNREFERENCED_PARAMETER(startFault);
#endif

    // Non-paged, because the DPC (DISPATCH_LEVEL) touches it. ExAllocatePool2 zeroes the memory.
    s = (PTG_SAMPLER)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(TG_SAMPLER), TG_SAMPLER_TAG);
    if (s == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    KeInitializeTimerEx(&s->Timer, NotificationTimer);
    KeInitializeDpc(&s->Dpc, TgSampleDpc, s);              // "when the timer expires, run TgSampleDpc(s)"
    KeInitializeSpinLock(&s->Lock);
    KeInitializeEvent(&s->NeverSignaled, NotificationEvent, FALSE);
    s->Device   = Device;
    s->WorkItem = ctx->WorkItem;
    ctx->Sampler = s;
    ctx->TimerLeaked = FALSE;

    TG_TRACE("PrepareHardware: serial %lu ready, sampler at %p", serial, s);
    return STATUS_SUCCESS;
}

// =============================================================================================
// Power: start sampling in D0, stop it before leaving D0.
// =============================================================================================
NTSTATUS TgSensorEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(Device);
    LARGE_INTEGER dueTime;

    dueTime.QuadPart = -10LL * 1000 * TG_SAMPLE_PERIOD_MS;   // negative = relative, in 100 ns units
    if (ctx->Sampler != NULL)
        KeSetTimerEx(&ctx->Sampler->Timer, dueTime, TG_SAMPLE_PERIOD_MS, &ctx->Sampler->Dpc);
    // WDF_POWER_DEVICE_STATE values: 1 = D0, 2 = D1, 3 = D2, 4 = D3, 5 = D3Final (leaving for good)
    TG_TRACE("D0Entry (previous WDF power state %d): sampling every %d ms", PreviousState, TG_SAMPLE_PERIOD_MS);
    return STATUS_SUCCESS;
}

NTSTATUS TgSensorEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(Device);
    PTG_SAMPLER s = ctx->Sampler;

    TG_TRACE("D0Exit (target WDF power state %d: 4 = D3 idle, 5 = D3Final removal)", TargetState);

    if (TgFaultFires(ctx, TG_FAULT_STUCK_POWER_DOWN) && s != NULL) {
        // F10. Waiting for something that never happens. This callback runs inside a power
        // transition, so the device's power IRP never completes and everything queued behind it waits.
        TG_TRACE("F10: D0Exit now waits forever%s", "");
        KeWaitForSingleObject(&s->NeverSignaled, Executive, KernelMode, FALSE, NULL);
    }
    if (TgFaultFires(ctx, TG_FAULT_TIMER_AFTER_FREE)) {
        // F11. "Forget" to stop the timer. ReleaseHardware will then free memory the kernel's
        // timer table still points to.
        TG_TRACE("F11: leaving the sample timer running%s", "");
        ctx->TimerLeaked = TRUE;
    }
    if (s == NULL || ctx->TimerLeaked)
        return STATUS_SUCCESS;

    // The correct teardown order: stop future expirations, wait for any DPC already running on
    // another CPU, then wait for the work item that DPC may have queued.
    KeCancelTimer(&s->Timer);
    KeFlushQueuedDpcs();                                     // PASSIVE_LEVEL only
    WdfWorkItemFlush(ctx->WorkItem);
    return STATUS_SUCCESS;
}

NTSTATUS TgSensorEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(Device);
    PTG_SAMPLER s = ctx->Sampler;

    UNREFERENCED_PARAMETER(ResourcesTranslated);
    if (s == NULL) return STATUS_SUCCESS;

    if (!ctx->TimerLeaked) {                                 // defensive: D0Exit already did this
        KeCancelTimer(&s->Timer);
        KeFlushQueuedDpcs();
    }
    ctx->Sampler = NULL;
    ExFreePoolWithTag(s, TG_SAMPLER_TAG);                    // F11: the timer inside is still SET
    TG_TRACE("ReleaseHardware: sampler %p freed%s", s, ctx->TimerLeaked ? " WITH ITS TIMER STILL RUNNING" : "");
    return STATUS_SUCCESS;
}

// =============================================================================================
// The DPC: DISPATCH_LEVEL, on whichever CPU the timer expired on. Rules here: no waiting,
// no pageable code or data, and finish quickly.
// =============================================================================================
VOID TgSampleDpc(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2)
{
    PTG_SAMPLER s = (PTG_SAMPLER)DeferredContext;
    PTG_SENSOR_CONTEXT ctx;
    KIRQL oldIrql;
    LONG latest;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    s->Ticks++;                                              // F11: with special pool, this access faults
    ctx = TgSensorGetContext(s->Device);
    UNREFERENCED_PARAMETER(ctx);                             // only the fault paths use it

    KeAcquireSpinLock(&s->Lock, &oldIrql);                   // already at DISPATCH_LEVEL; takes the lock
    latest = s->Ring[(s->Next + TG_SAMPLE_RING - 1) % TG_SAMPLE_RING];
#if TG_FAULT_INJECTION
    if (TgFaultFires(ctx, TG_FAULT_PAGED_AT_DISPATCH)) {
        TG_TRACE("F06: calling pageable code under a spin lock%s", "");
        latest = TgRoundSamplePaged(latest);                 // F06: code from the PAGE section, here
    }
#endif
    KeReleaseSpinLock(&s->Lock, oldIrql);
    UNREFERENCED_PARAMETER(latest);

#if TG_FAULT_INJECTION
    if (TgFaultFires(ctx, TG_FAULT_WAIT_AT_DISPATCH)) {
        LARGE_INTEGER timeout;
        timeout.QuadPart = -10LL * 1000 * 100;               // 100 ms: any non-zero wait is illegal here
        TG_TRACE("F07: waiting inside the DPC%s", "");
        KeWaitForSingleObject(&s->NeverSignaled, Executive, KernelMode, FALSE, &timeout);
    }
    if (TgFaultFires(ctx, TG_FAULT_LONG_DPC)) {
        ULONGLONG start = KeQueryInterruptTime();            // 100 ns units
        TG_TRACE("F08: spinning in the DPC for 30 seconds%s", "");
        while (KeQueryInterruptTime() - start < 30ULL * 1000 * 1000 * 10)
            KeStallExecutionProcessor(50);                   // busy-wait 50 us at a time
    }
#endif

    WdfWorkItemEnqueue(s->WorkItem);                         // hand the slow part to PASSIVE_LEVEL
}

// =============================================================================================
// The work item: PASSIVE_LEVEL on a system worker thread. Allowed to wait, so it may do the
// synchronous register read the DPC can't.
// =============================================================================================
VOID TgSampleWorkItem(WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(device);
    PTG_SAMPLER s = ctx->Sampler;
    KIRQL oldIrql;
    ULONG raw;

    if (s == NULL) return;
    if (!NT_SUCCESS(TgSensorReadRegister(device, TG_REG_TEMPERATURE, &raw))) return;

    KeAcquireSpinLock(&s->Lock, &oldIrql);                   // raises PASSIVE -> DISPATCH while held
    s->Ring[s->Next] = (LONG)raw;
    s->Next = (s->Next + 1) % TG_SAMPLE_RING;
    KeReleaseSpinLock(&s->Lock, oldIrql);
}

// =============================================================================================
// Requests from user mode
// =============================================================================================
static NTSTATUS TgArmFault(PTG_SENSOR_CONTEXT Ctx, WDFREQUEST Request)
{
#if TG_FAULT_INJECTION
    PTG_FAULT_REQUEST fr;
    ULONG percent, draw;
    NTSTATUS status = WdfRequestRetrieveInputBuffer(Request, sizeof(*fr), (PVOID *)&fr, NULL);
    if (!NT_SUCCESS(status)) return status;
    if (fr->FaultId < TG_FAULT_FAIL_AFTER_START || fr->FaultId > TG_FAULT_TIMER_AFTER_FREE)
        return STATUS_INVALID_PARAMETER;                     // start-time faults go through the registry
    percent = (fr->ProbabilityPercent == 0 || fr->ProbabilityPercent > 100) ? 100 : fr->ProbabilityPercent;

    draw = (ULONG)((KeQueryInterruptTime() / 10000) % 100);  // 0-99, from the clock's milliseconds
    if (draw >= percent) {
        TG_TRACE("F%02lu: arming skipped by the coin flip (draw %lu, chance %lu%%)", fr->FaultId, draw, percent);
        return STATUS_SUCCESS;                               // "flaky": the caller can't tell
    }
    Ctx->ReadsAfterArm = 0;
    InterlockedExchange(&Ctx->ArmedFault, (LONG)fr->FaultId);
    TG_TRACE("F%02lu: armed on serial %lu", fr->FaultId, Ctx->SerialNumber);
    return STATUS_SUCCESS;
#else
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Request);
    return STATUS_NOT_SUPPORTED;
#endif
}

VOID TgSensorEvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                                size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(device);
    NTSTATUS  status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytes  = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode == IOCTL_TGSENSOR_ARM_FAULT) {
        WdfRequestComplete(Request, TgArmFault(ctx, Request));
        return;
    }

    if (IoControlCode == IOCTL_TGSENSOR_READ) {
        PTG_SENSOR_READING reading = NULL;
        ULONG raw = 0;

        if (TgFaultFires(ctx, TG_FAULT_LOST_REQUEST)) {
            // F09. Park the request where nothing will ever complete it. The app's
            // DeviceIoControl call now waits forever; the system itself stays healthy.
            TG_TRACE("F09: parking a read request forever%s", "");
            if (NT_SUCCESS(WdfRequestForwardToIoQueue(Request, ctx->ParkQueue)))
                return;
        }

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*reading), (PVOID *)&reading, NULL);
        if (NT_SUCCESS(status))
            status = TgSensorReadRegister(device, TG_REG_TEMPERATURE, &raw);
        if (NT_SUCCESS(status)) {
            reading->SerialNumber = ctx->SerialNumber;
            reading->CentiCelsius = (LONG)raw;
            bytes = sizeof(*reading);
        }

#if TG_FAULT_INJECTION
        if (NT_SUCCESS(status) && TgFaultFires(ctx, TG_FAULT_BAD_POINTER)) {
            // F04. Reads through a structure pointer nobody initialized.
            TG_TRACE("F04: dereferencing a NULL sampler pointer%s", "");
            reading->CentiCelsius = g_MissingSampler->Ring[3];
        }
        if (NT_SUCCESS(status) && TgFaultArmed(ctx, TG_FAULT_FAIL_AFTER_START) && ++ctx->ReadsAfterArm >= 3 &&
            TgFaultFires(ctx, TG_FAULT_FAIL_AFTER_START)) {
            // F03. The driver decides its device is broken and says so. KMDF reports the device
            // as failed to the PnP manager, which stops it: Device Manager Code 43.
            TG_TRACE("F03: reporting the device as failed%s", "");
            WdfDeviceSetFailed(device, WdfDeviceFailedNoRestart);
            status = STATUS_DEVICE_HARDWARE_ERROR;
            bytes = 0;
        }
        if (TgFaultFires(ctx, TG_FAULT_DOUBLE_COMPLETE)) {
            // F05. Completes the request here AND again below. After the first completion the
            // request handle belongs to the framework, and touching it again breaks a KMDF rule.
            TG_TRACE("F05: completing the same request twice%s", "");
            WdfRequestCompleteWithInformation(Request, status, bytes);
        }
#endif
    }
    WdfRequestCompleteWithInformation(Request, status, bytes);
}
