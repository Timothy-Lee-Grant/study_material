2026_12_25_18_00-(Deadlocks-In-Kernel-Drivers)

# Lecture — Deadlocks: how kernel code ends up waiting on itself, using lab 002's driver

> **For:** Timothy · **Date:** 2026-12-25
> **Prerequisites:** none. Every piece of driver code used here is shown here. It helps to know the lab's sampling path (timer → DPC → work item), and §1 recaps it.
> **Why this lecture:** you're getting familiar with `tgsensor.c`, and it already contains every ingredient a deadlock needs: a spin lock shared by two contexts, a worker that's flushed during teardown, synchronous I/O, and power-managed queues. The code as written avoids deadlock. This lecture changes one line at a time to show how each safeguard works and what breaks without it.
> **Debugger outputs** in this document are **simulated** (realistic format, made-up values), and labeled as such. Addresses use the apostrophe separator.

---

## Core ideas (the answer key)

1. **A deadlock is a cycle of waits:** A waits for something only B can provide, and B waits for something only A can provide (or a longer loop). No cycle, no deadlock.
2. **Four conditions must all hold:** exclusive ownership, holding while waiting, no forced release, and a circular wait. Breaking any one prevents deadlock. In practice you break the last two: **a fixed lock order**, and **never waiting while holding**.
3. **Kernel waiting comes in two forms, with different symptoms.** *Spinning* (spin locks) burns a CPU and ends in a watchdog bug check. *Blocking* (events, mutexes, flushes, synchronous I/O) puts threads to sleep and leaves the machine quiet, with no dump unless you take one.
4. **Many waits are hidden inside ordinary-looking calls.** `WdfWorkItemFlush`, `KeFlushQueuedDpcs`, `WdfIoTargetSend...Synchronously` and a request to a power-managed queue all wait. Every one is an edge in the wait graph.
5. **A lock can deadlock with itself.** Take a spin lock without raising IRQL, and an interrupt or DPC on the same CPU that wants the same lock spins forever, waiting for code that can't resume until it finishes. That's why `KeAcquireSpinLock` raises IRQL.
6. **Two locks taken in opposite orders on two CPUs deadlock only when the timing lines up,** so the bug can pass every test. Driver Verifier's deadlock detection reports the *order violation* the first time it sees both orders, without needing the timing.
7. **Teardown is where most driver deadlocks live:** a power or removal callback waits for a worker, while the worker waits for something the power transition has stopped.
8. **Triage = build the wait-for graph from evidence.** For each stuck thread or CPU: what is it waiting on, and who could release it? A cycle proves a deadlock. A chain that ends at "nobody" is a different bug: a lost wakeup (F10) or a forgotten request (F09).

---

## Table of contents

0. [Direct answers](#0-direct-answers)
1. [The code we'll break](#1-the-code-well-break)
2. [What a deadlock is, and what it isn't](#2-what-a-deadlock-is-and-what-it-isnt)
3. [Two kinds of waiting, two kinds of symptoms](#3-two-kinds-of-waiting-two-kinds-of-symptoms)
4. [Every wait in tgsensor.c](#4-every-wait-in-tgsensorc)
5. [Case 1 — One lock, one CPU: the self-deadlock](#5-case-1--one-lock-one-cpu-the-self-deadlock)
6. [Case 2 — Two locks, two CPUs: lock-order inversion](#6-case-2--two-locks-two-cpus-lock-order-inversion)
7. [Case 3 — Hold a lock, wait for a worker that needs it](#7-case-3--hold-a-lock-wait-for-a-worker-that-needs-it)
8. [Case 4 — The teardown cycle: power-down waits on a worker that waits on power](#8-case-4--the-teardown-cycle-power-down-waits-on-a-worker-that-waits-on-power)
9. [Triage recipe](#9-triage-recipe)
10. [Rules that prevent deadlocks](#10-rules-that-prevent-deadlocks)
11. [Where this shows up in real systems](#11-where-this-shows-up-in-real-systems)
12. [Misconceptions](#12-misconceptions)
13. [Self-check](#13-self-check)
14. [Sources](#sources)

---

## 0. Direct answers

**What is a deadlock?** Two or more parties (threads, CPUs, a thread and a DPC) each wait for something another one holds, in a loop, so none can ever continue.

**What should you look out for?** Five things, in order of how often they cause trouble in drivers:

1. **Waiting while holding something:** a lock, a request, or a power transition.
2. **Locks taken in different orders** on different code paths.
3. **Flushing or waiting for a worker from a place the worker itself might need**, for example holding a lock the worker takes, or a power callback when the worker needs the device powered.
4. **Synchronous I/O that can come back into your own driver.**
5. **Using a lock API that doesn't match the IRQL**, for example acquiring a spin lock without raising IRQL.

**How do you tell a deadlock from other hangs?** Build the chain of waits. If it loops back to where it started, it's a deadlock. If it ends at something nobody will ever do, it's a hang of another kind.

---

## 1. The code we'll break

Lab 002's sensor driver samples the temperature once a second, in two halves:

```
  kernel timer (1 s)
     │ expires
     ▼
  TgSampleDpc            DISPATCH_LEVEL · can't wait · takes s->Lock briefly · queues the work item
     │ WdfWorkItemEnqueue
     ▼
  TgSampleWorkItem       PASSIVE_LEVEL (system worker thread) · may wait
     │ synchronous register read, sent DOWN to the bus driver
     ▼
  tgbus PDO queue        answers with the "register" value
     │
     ▼ back in the work item: takes s->Lock, stores the sample in the ring
```

The shared data and its lock:

```c
typedef struct _TG_SAMPLER {
    KTIMER      Timer;
    KDPC        Dpc;
    KSPIN_LOCK  Lock;                 // protects Ring and Next
    WDFDEVICE   Device;
    WDFWORKITEM WorkItem;
    LONG        Ring[16];             // last samples
    ULONG       Next;                 // where the next sample goes
    ULONG       Ticks;
    KEVENT      NeverSignaled;
} TG_SAMPLER, *PTG_SAMPLER;
```

The DPC reads the ring under the lock:

```c
VOID TgSampleDpc(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2)
{
    PTG_SAMPLER s = (PTG_SAMPLER)DeferredContext;
    KIRQL oldIrql;
    LONG latest;
    ...
    KeAcquireSpinLock(&s->Lock, &oldIrql);                   // already at DISPATCH_LEVEL; takes the lock
    latest = s->Ring[(s->Next + TG_SAMPLE_RING - 1) % TG_SAMPLE_RING];
    KeReleaseSpinLock(&s->Lock, oldIrql);
    ...
    WdfWorkItemEnqueue(s->WorkItem);                         // hand the slow part to PASSIVE_LEVEL
}
```

The work item does the slow read, then writes the ring under the same lock:

```c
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
```

The register read is **synchronous I/O**. The calling thread sleeps until the bus driver completes the request:

```c
static NTSTATUS TgSensorReadRegister(WDFDEVICE Device, ULONG Offset, PULONG Value)
{
    ...
    status = WdfIoTargetSendInternalIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
                 IOCTL_TGBUS_INTERNAL_READ_REGISTER, &input, &output, NULL, &bytes);
    ...
}
```

And the power-down callback stops the whole pipeline, waiting for each stage in turn:

```c
NTSTATUS TgSensorEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    ...
    KeCancelTimer(&s->Timer);           // no NEW expirations
    KeFlushQueuedDpcs();                // WAIT for a DPC already running on another CPU
    WdfWorkItemFlush(ctx->WorkItem);    // WAIT for the work item that DPC may have queued
    return STATUS_SUCCESS;
}
```

Keep those three blocks in mind: **one lock shared by two contexts, a synchronous request, and a teardown that waits.** Every case below is built from them.

---

## 2. What a deadlock is, and what it isn't

### 2.1 The four conditions

A deadlock needs all four of these at once:

| # | Condition | In driver terms | In tgsensor |
|---|---|---|---|
| 1 | **Mutual exclusion:** a resource has one owner at a time | A lock, a request, a power transition | `s->Lock` has one holder |
| 2 | **Hold and wait:** an owner waits for something else while still holding | Holding a lock while waiting; being inside a power callback while waiting | D0Exit is "inside" the power-down while it waits for the work item |
| 3 | **No preemption:** nobody can force the owner to let go | Locks can't be taken away; callbacks can't be aborted | True for all kernel locks |
| 4 | **Circular wait:** the waits form a loop | A → B → A | Absent in the real code. The cases below add it |

Conditions 1 and 3 come with the territory: a lock that could be taken away wouldn't protect anything. So prevention means breaking **2** (don't wait while holding) or **4** (always acquire in the same order, so no loop can form).

### 2.2 The wait-for graph

Draw one node per party (a thread, a CPU running a DPC, a callback). Draw an arrow from each party to whoever it's waiting on.

```
   deadlock:                              not a deadlock (a chain that ends):

   ┌──────────┐  waits on  ┌──────────┐    ┌──────────┐  waits on  ┌─────────────┐  waits on
   │ thread A │ ─────────► │ thread B │    │ thread A │ ─────────► │ queue Q     │ ─────────► (nobody)
   └──────────┘ ◄───────── └──────────┘    └──────────┘            └─────────────┘
                 waits on
```

**A cycle = deadlock.** A chain that ends at "nobody" means someone forgot to do something, which is a different bug with a different fix.

### 2.3 Its neighbors

| Condition | What's happening | CPU use | Lab example |
|---|---|---|---|
| **Deadlock** | A cycle of waits. Nobody can move | 0 % (blocking) or 100 % (spinning) | Cases 1–4 below (built for this lecture) |
| **Self-deadlock** | A cycle of length one: a party waits for itself | Same | Case 1 |
| **Lost wakeup / never signaled** | Waiting for an event nobody will ever set. No cycle | 0 % | **F10**: D0Exit waits on `NeverSignaled` |
| **Forgotten work** | A request parked where nothing will process it. No cycle | 0 % | **F09**: request in a manual queue nobody reads |
| **Livelock** | Everyone keeps moving, retrying and backing off, but nobody makes progress | High | — |
| **Starvation** | Progress is possible, but one party never gets its turn | Varies | A DPC flood starving threads on a CPU |
| **Too slow** | No waiting at all, just long work | 100 % | **F08**: a 30 s DPC |

F09 and F10 *look* like deadlocks from outside (something never finishes), but their wait chains end. Fixing a missing `KeSetEvent` is a different job from untangling a lock order, so this distinction is worth making in every triage note.

---

## 3. Two kinds of waiting, two kinds of symptoms

| | Spinning | Blocking |
|---|---|---|
| Used by | Spin locks (`KSPIN_LOCK`, `WDFSPINLOCK`) | Dispatcher objects: events, mutexes, semaphores, `ERESOURCE`, fast mutexes, `WDFWAITLOCK`. Also anything built on them: flushes, synchronous I/O |
| IRQL | Held at `DISPATCH_LEVEL` or above | Waiting is only allowed below `DISPATCH_LEVEL` |
| The waiter | Loops on the CPU, checking the lock | Is taken off the CPU by the scheduler until signaled |
| A deadlock looks like | CPUs stuck at 100 %, the system stuttering or frozen, then **`0x133 DPC_WATCHDOG_VIOLATION`** | A quiet machine: one app, a device, or the whole system stuck, **no bug check** |
| Evidence | The crash dump: the stacks of **every** CPU | A **live** dump: thread stacks, wait objects, lock owners |

**Spinning is only correct because lock holders are fast and can't be preempted.** A spin lock holder runs at `DISPATCH_LEVEL`, so the scheduler can't switch it out on that CPU. The waiter spins knowing the holder is running *somewhere else* and will finish in microseconds. Each case below breaks one of those assumptions.

---

## 4. Every wait in tgsensor.c

Before changing anything, list every place the real code waits or holds. This list is the raw material for a wait graph.

| Where | Call | Waits for | While holding |
|---|---|---|---|
| `TgSampleDpc` | `KeAcquireSpinLock(&s->Lock)` | the lock (spins) | — (takes it) |
| `TgSampleWorkItem` | `KeAcquireSpinLock(&s->Lock)` | the lock (spins) | — |
| `TgSampleWorkItem` | `WdfIoTargetSendInternalIoctlSynchronously` | the bus driver to complete the read | nothing: the lock isn't held yet, on purpose |
| `TgSensorEvtD0Exit` | `KeFlushQueuedDpcs()` | every queued or running DPC to finish | the device's power-down transition |
| `TgSensorEvtD0Exit` | `WdfWorkItemFlush` | the work item to finish | the device's power-down transition |
| `TgSensorEvtIoDeviceControl` | (sequential queue) | — | one request at a time: the next request waits for this one |
| An app's `DeviceIoControl` | the I/O manager | the driver to complete the request | — |

Three details already do protective work:

- The work item does the slow read **before** taking the lock. It never waits while holding `s->Lock` (rule: don't hold while waiting).
- The DPC and the work item take **only one lock**, so there's no order to get wrong.
- The bus driver's queue was made **not power-managed** in lab 002:

```c
    queueConfig.EvtIoInternalDeviceControl = TgPdoEvtIoInternalDeviceControl;
    queueConfig.PowerManaged = WdfFalse;  // 002 CHANGE: answer register reads in any power state.
```

So the work item's read is answered regardless of the bus device's power state. That way, a flush during a power transition can't end up waiting on a queue that's paused for that same transition (Case 4 shows what happens otherwise).

---

## 5. Case 1 — One lock, one CPU: the self-deadlock

### 5.1 The one-line change

Suppose someone "optimizes" the work item to use the cheaper call that doesn't touch IRQL:

```c
    // BROKEN: KeAcquireSpinLockAtDpcLevel assumes the caller is ALREADY at DISPATCH_LEVEL.
    // The work item runs at PASSIVE_LEVEL, so the lock is now held at PASSIVE_LEVEL.
    KeAcquireSpinLockAtDpcLevel(&s->Lock);
    s->Ring[s->Next] = (LONG)raw;
    s->Next = (s->Next + 1) % TG_SAMPLE_RING;
    KeReleaseSpinLockFromDpcLevel(&s->Lock);
```

### 5.2 What happens: a timeline on one CPU

```
 CPU 2   work item thread (PASSIVE)                       timer DPC (DISPATCH)
 t0      acquires s->Lock  (IRQL stays 0!)
 t1      writing s->Ring...
 t2      ── the 1 s timer expires and its DPC is delivered to CPU 2 (it can land on any CPU;
            this is the unlucky case). This thread is at PASSIVE, so nothing holds the DPC
            back ──►                                         TgSampleDpc starts on CPU 2
 t3                                                         KeAcquireSpinLock(&s->Lock): held → spin
 t4                                                         spin... (the holder is the thread it
                                                            interrupted, on this same CPU, and it
                                                            can't resume until the DPC returns)
 ~20 s                                                      DPC watchdog: 0x133
```

The wait-for graph has only two nodes and they point at each other:

```
   TgSampleDpc (CPU 2, spinning)  ──waits for s->Lock──►  work item (CPU 2, preempted while holding it)
            ▲                                                          │
            └──────────── can't run again until the DPC returns ───────┘
```

**Why `KeAcquireSpinLock` prevents this:** it raises the CPU to `DISPATCH_LEVEL` *before* taking the lock. While the work item holds the lock, DPCs can't run on that CPU, so the DPC can only ever start on *another* CPU. There it spins briefly while the holder, running on its own CPU, finishes and releases. **Raising IRQL is what makes "the holder is running elsewhere" true.** The same reasoning is why a lock shared with an interrupt service routine has to be taken at that interrupt's IRQL (`KeAcquireInterruptSpinLock`), not at `DISPATCH_LEVEL`.

### 5.3 What the evidence looks like

Without Verifier, simulated:

```
DPC_WATCHDOG_VIOLATION (133)
Arguments:
Arg1: 0000000000000000, A single DPC or ISR exceeded its time allotment.
Arg2: 0000000000000501, The DPC time count (in ticks).
Arg3: 0000000000000500, The DPC time allotment (in ticks).
...
STACK_TEXT:
nt!KeBugCheckEx
nt!KeAccumulateTicks+0x...
nt!KeClockInterruptNotify+0x...
hal!HalpTimerClockInterrupt+0x...
nt!KiInterruptDispatchNoLockNoEtw+0x...       ← interrupt boundary
nt!KxWaitForSpinLockAndAcquire+0x2c           ← spinning on a lock
nt!KeAcquireSpinLockRaiseToDpc+0x...
tgsensor!TgSampleDpc+0x5e
nt!KiExecuteAllDpcs+0x...
nt!KiRetireDpcList+0x...
nt!KiDispatchInterruptContinue+0x...
nt!KiDpcInterrupt+0x...                       ← the DPC interrupted a thread...
tgsensor!TgSampleWorkItem+0x6b                ← ...which was in the middle of the ring update
Wdf01000!FxWorkItem::WorkItemHandler+0x...
nt!IopProcessWorkItem+0x...
nt!ExpWorkerThread+0x...
```

**Reading it:** below the clock interrupt, the DPC is spinning (`KxWaitForSpinLockAndAcquire`). Further down the *same* stack is what the DPC interrupted: `TgSampleWorkItem+0x6b`, the lock's holder. **The holder and the waiter are on one stack, one CPU.** That single picture proves a self-deadlock: the lock can never be released, because the holder can't run until the waiter gives up the CPU.

With Driver Verifier on (the lab's Verifier snapshot), the mistake is caught *before* any deadlock, at the wrong call itself. Microsoft's table for `0xC4` lists parameter 1 = **`0x40`**: "The driver called KeAcquireSpinLockAtDpcLevel with IRQL < DISPATCH_LEVEL". Parameter 2 is the current IRQL (0) and parameter 3 the lock's address. This is the general pattern again: **Verifier catches the rule violation every time, not just on the unlucky day the timer fires mid-update.**

**Self-deadlock variant:** the DPC calls a helper that takes `s->Lock` again while the DPC already holds it. Spin locks don't support recursion, so the second acquire spins on a lock its own CPU holds. Same symptom, and an even shorter cycle: one party waiting for itself.

---

## 6. Case 2 — Two locks, two CPUs: lock-order inversion

### 6.1 The change

Suppose the driver grows a second lock, protecting a calibration offset the app can set through a new IOCTL:

```c
// Added to TG_SAMPLER:
    KSPIN_LOCK  CalLock;              // protects CalOffset
    LONG        CalOffset;            // added to every sample
```

The DPC wants a consistent "latest sample + calibration", so it takes **Lock, then CalLock**:

```c
    KeAcquireSpinLock(&s->Lock, &oldIrql);
    KeAcquireSpinLockAtDpcLevel(&s->CalLock);          // fine here: already at DISPATCH
    latest = s->Ring[(s->Next + 15) % 16] + s->CalOffset;
    KeReleaseSpinLockFromDpcLevel(&s->CalLock);
    KeReleaseSpinLock(&s->Lock, oldIrql);
```

The new IOCTL updates the calibration and rewrites the stored ring to match, taking **CalLock, then Lock**:

```c
    KeAcquireSpinLock(&s->CalLock, &oldIrql);
    KeAcquireSpinLockAtDpcLevel(&s->Lock);
    for (i = 0; i < 16; i++) s->Ring[i] += newOffset - s->CalOffset;
    s->CalOffset = newOffset;
    KeReleaseSpinLockFromDpcLevel(&s->Lock);
    KeReleaseSpinLock(&s->CalLock, oldIrql);
```

Each block is correct on its own. Together they deadlock, but only when the timing lines up.

### 6.2 The timeline

```
          CPU 0: TgSampleDpc                  CPU 1: calibration IOCTL
 t0       takes Lock                          takes CalLock
 t1       wants CalLock → spins               wants Lock → spins
 t2       spins (CalLock is held by CPU 1)    spins (Lock is held by CPU 0)
 ...      forever                             forever
```

```
   CPU 0 (holds Lock) ──waits for CalLock──► CPU 1 (holds CalLock)
         ▲                                          │
         └──────────────waits for Lock──────────────┘
```

The window is a few instructions wide (both must take their first lock before either takes its second), so this can run for days without colliding. Then a load test runs the IOCTL in a loop, and it collides within minutes.

### 6.3 The evidence

The CPU running the DPC trips the single-DPC watchdog (about 20 s) first. Simulated:

```
DPC_WATCHDOG_VIOLATION (133)
Arg1: 0000000000000000, A single DPC or ISR exceeded its time allotment.
...
STACK_TEXT (CPU 0):
nt!KeBugCheckEx
... clock interrupt frames ...
nt!KxWaitForSpinLockAndAcquire+0x2c
tgsensor!TgSampleDpc+0x7a               ← holds Lock, waiting for CalLock
nt!KiExecuteAllDpcs+0x...
```

**`!analyze` shows one CPU. A deadlock always involves at least two parties, so look at the others:**

```
▶ kd> !running -it
```

Simulated:

```
System Processors:  (000000000000000f)
  Idle Processors:  (000000000000000c)

     Prcbs             Current         (pri) Next            (pri) Idle
  0  fffff800'1c3e4180  ffffd60a'3a5c1080 (12)                       fffff800'1c4f2440  ................
     nt!KeBugCheckEx
     ...
     nt!KxWaitForSpinLockAndAcquire+0x2c
     tgsensor!TgSampleDpc+0x7a
     ...
  1  ffffa080'4c8e0180  ffffd60a'3b7e9080 (8)                        ffffa080'4c8eb240  ................
     nt!KxWaitForSpinLockAndAcquire+0x2c
     nt!KeAcquireSpinLockAtDpcLevel+0x...
     tgsensor!TgSensorSetCalibration+0x91          ← holds CalLock, waiting for Lock
     tgsensor!TgSensorEvtIoDeviceControl+0x1e0
     Wdf01000!FxIoQueueIoDeviceControl::Invoke+0x...
     ...
     nt!NtDeviceIoControlFile+0x56
```

**Reading it:** two CPUs, both in `KxWaitForSpinLockAndAcquire`, both in tgsensor. To prove which lock each one holds and which it wants, check the addresses each is spinning on against the structure (`dt tgsensor!TG_SAMPLER <address>` shows where `Lock` and `CalLock` live), and read the code at each return address. CPU 0 is waiting for `CalLock`, which CPU 1 holds. CPU 1 is waiting for `Lock`, which CPU 0 holds. **Two arrows, one cycle.**

### 6.4 Catching it without the unlucky timing

Driver Verifier's **deadlock detection** (part of `verifier /standard`) records, for every lock a verified driver takes, which locks were already held at that moment. Once it has seen *Lock → CalLock* on one path, the first time it sees *CalLock → Lock* on another path, it bug checks with `0xC4`, parameter 1 = **`0x1001`** ("a lock hierarchy violation has been found"), even though the two never collided. The documentation points to the **`!deadlock`** extension, which prints the two acquisition orders and the stacks where each was first seen.

**The fix** is a lock order, written down where the locks are declared:

```c
    // LOCK ORDER: Lock, then CalLock. Never the other way around.
    KSPIN_LOCK  Lock;
    KSPIN_LOCK  CalLock;
```

The IOCTL is then rewritten to take `Lock` first. Even better: reconsider whether two locks are needed at all. One lock over both fields removes the question.

---

## 7. Case 3 — Hold a lock, wait for a worker that needs it

This one uses **blocking** waits, so nothing spins and nothing crashes.

### 7.1 The change

Suppose the driver adds a `WDFWAITLOCK` (a lock that's allowed to be held at PASSIVE and waited on) to protect sampler *settings*. The arm-fault IOCTL takes it, and while holding it calls `WdfWorkItemFlush` to make sure no sample is in flight before changing a setting:

```c
    WdfWaitLockAcquire(ctx->SettingsLock, NULL);        // hold the settings lock...
    WdfWorkItemFlush(ctx->WorkItem);                    // ...and wait for the work item to finish
    ctx->SampleRateMs = newRate;
    WdfWaitLockRelease(ctx->SettingsLock);
```

And the work item reads the settings under the same lock:

```c
VOID TgSampleWorkItem(WDFWORKITEM WorkItem)
{
    ...
    WdfWaitLockAcquire(ctx->SettingsLock, NULL);        // waits if the IOCTL holds it
    rate = ctx->SampleRateMs;
    WdfWaitLockRelease(ctx->SettingsLock);
    ...
}
```

### 7.2 The cycle

```
   app thread in the IOCTL ──"WdfWorkItemFlush": waits for the work item──► worker thread in TgSampleWorkItem
   (holds SettingsLock)                                                      (waits for SettingsLock)
            ▲                                                                           │
            └─────────────────────────waits for SettingsLock────────────────────────────┘
```

The deadlock needs the work item to be *running* (queued and started) at the moment the IOCTL takes the lock. With a sample every second, that happens often enough to show up in testing, but not every time.

### 7.3 The evidence

No bug check. `tgfault` hangs, and the device stops sampling. A live dump, simulated:

```
▶ kd> !process 0 7 tgfault.exe
        THREAD ffffd60a'3e1a4080  ... WAIT: (Executive) KernelMode Non-Alertable
            ffffd60a'3a9b2c58  NotificationEvent
        Call stack:
            nt!KiSwapContext+0x...
            nt!KeWaitForSingleObject+0x...
            Wdf01000!FxWorkItem::WaitForSignal+0x...
            Wdf01000!FxWorkItem::FlushAndRundown+0x...
            Wdf01000!imp_WdfWorkItemFlush+0x...
            tgsensor!TgSensorSetRate+0x58                       ← inside the IOCTL, waiting for the flush
            tgsensor!TgSensorEvtIoDeviceControl+0x1f4
            ...

▶ kd> !stacks 2 tgsensor
   4.0001e8  ffffd60a'1c1a5080 ... Blocked
            nt!KeWaitForSingleObject+0x...
            Wdf01000!FxWaitLockInternal::AcquireLock+0x...
            Wdf01000!imp_WdfWaitLockAcquire+0x...
            tgsensor!TgSampleWorkItem+0x2a                      ← waiting for SettingsLock
            Wdf01000!FxWorkItem::WorkItemHandler+0x...
            nt!ExpWorkerThread+0x...
```

**Reading it:** two threads, both asleep in `KeWaitForSingleObject`. One is in `WdfWorkItemFlush` (waiting for the work item). The other *is* the work item, waiting for a wait lock. Who holds the wait lock? Here's the catch with event-based locks: an event has **no owner field**. The kernel doesn't record who "holds" it. You establish the holder by reading the code paths: the only code that takes `SettingsLock` and is still inside its acquire/release pair is the IOCTL thread's `TgSensorSetRate`. (Kernel **mutexes** and **ERESOURCEs** do record their owner, and `!locks` lists ERESOURCE owners and waiters directly. Event-based locks like `WDFWAITLOCK` don't, so you have to infer the owner from the stacks.)

**The fix:** never call a flush (or anything that waits for another thread) while holding a lock that thread might take. Here: release `SettingsLock` before flushing, or use a design that needs no flush (atomically swap the setting and let the next sample pick it up).

### 7.4 The degenerate case: a worker that flushes itself

`WdfWorkItemFlush` waits until the work item's callback returns. Called *from inside* the work item's own callback, it waits for itself, a cycle of length one. KMDF's documentation for `WdfWorkItemFlush` forbids calling it from the work item's callback for exactly this reason.

---

## 8. Case 4 — The teardown cycle: power-down waits on a worker that waits on power

This is the most common deadlock shape in real drivers, and the lab's D0Exit is one wrong arrow away from it.

### 8.1 The facts it depends on

1. **KMDF stops power-managed queues when the device leaves D0.** Requests that arrive during or after the power-down are held, not dispatched, until the device is back in D0. (That's the behavior F10 relied on: the second read waited in the default queue.)
2. **D0Exit waits for the work item** (`WdfWorkItemFlush`). That's correct, and needed for the teardown order.
3. **The work item does synchronous I/O.** In the real code it goes **down** to the bus driver's queue, which is *not* power-managed (the lab 002 change in §4).

### 8.2 The change

Suppose the work item, instead of asking the bus for the raw register, sends a read request to **the sensor's own default queue**, reusing the IOCTL path with its calibration logic. (Drivers do this, for example by opening a handle to their own device or sending to the top of their own stack.)

```c
    // BROKEN: the request goes back UP to this driver's own power-managed default queue.
    status = WdfIoTargetSendIoctlSynchronously(ctx->SelfTarget, NULL, IOCTL_TGSENSOR_READ,
                                               NULL, &output, NULL, &bytes);
```

### 8.3 The cycle

Idle timeout expires, and power-down begins:

```
 1. KMDF stops the sensor's power-managed default queue (the device is leaving D0).
 2. KMDF calls TgSensorEvtD0Exit  →  KeCancelTimer, KeFlushQueuedDpcs, then WdfWorkItemFlush: WAIT.
 3. Meanwhile the work item (queued by the last DPC) runs: sends IOCTL_TGSENSOR_READ to its own
    device → the request lands in the default queue → the queue is stopped → the request is HELD.
 4. The work item waits for its request.  The request waits for D0.  D0 waits for the power-down
    to finish.  The power-down waits for D0Exit.  D0Exit waits for the work item.
```

```
   D0Exit (worker thread, power-down) ──WdfWorkItemFlush──► TgSampleWorkItem
            ▲                                                        │ synchronous IOCTL
            │                                                        ▼
   power-down must finish ◄────waits for D0────── read request held in the stopped default queue
```

**Compare with F10.** F10's chain ended at `NeverSignaled`, an event nothing sets: a lost wakeup. Here the chain **loops**. Every party is waiting for another party in the loop, and each wait is individually reasonable. The device stays stuck mid-power-down, and every later request queues behind it. During a *system* sleep, the same cycle would stall the machine's power transition and end in `0x9F DRIVER_POWER_STATE_FAILURE` when the power watchdog's timer runs out.

### 8.4 The evidence

A live dump, simulated. `!stacks 2 tgsensor` shows the two halves of the loop:

```
   4.0001d8  ffffd60a'1c1a5080 ... Blocked
            nt!KeWaitForSingleObject+0x...
            Wdf01000!FxWorkItem::FlushAndRundown+0x...
            Wdf01000!imp_WdfWorkItemFlush+0x...
            tgsensor!TgSensorEvtD0Exit+0xa4                     ← power-down, waiting for the work item
            Wdf01000!FxPnpDeviceD0Exit::Invoke+0x...
            Wdf01000!FxPkgPnp::PowerGotoDxIoStopped+0x...
            ...
   4.0002a0  ffffd60a'1d33e080 ... Blocked
            nt!KeWaitForSingleObject+0x...
            Wdf01000!FxIoTarget::SubmitSync+0x...
            Wdf01000!imp_WdfIoTargetSendIoctlSynchronously+0x...
            tgsensor!TgSampleWorkItem+0x48                      ← the work item, waiting for its request
            Wdf01000!FxWorkItem::WorkItemHandler+0x...
```

and `!wdfkd.wdfdevicequeues` shows the last link:

```
Queue: 1 !wdfqueue  0x00007470c2d3a018
    Sequential, Default, Power-managed, PowerOff, Can accept, Cannot dispatch, ...
    Number of waiting requests: 1
        !wdfrequest 0x00007470c2d61a20  !irp 0xffffd60a1d7b2e10    ← the work item's own request
```

**Reading it:** the flush (thread 1) waits for the work item (thread 2). The work item waits for request `0x...a20`. That request sits in a power-managed queue that's `PowerOff, Cannot dispatch`, so it waits for D0. Getting back to D0 needs the power-down that thread 1 is stuck inside. Every arrow has evidence, and they close into a loop.

### 8.5 The rule, and why the real code is safe

> **Inside a power-down or removal callback, never wait for anything that itself needs the device to be powered or its queues to be running.**

The real `TgSampleWorkItem` sends its request **down** the stack, to the bus driver, through a queue that answers in any power state. The flush in D0Exit therefore waits on a worker whose own wait never depends on this device's power state. The cycle can't close.

---

## 9. Triage recipe

When something never finishes:

```
 1. Is anything spinning?  (CPUs at 100 %, stutter, then 0x133)
      yes → crash dump → !analyze → then EVERY CPU: !running -it
            look for KxWaitForSpinLockAndAcquire (or similar) frames: who spins, on which lock?
            who holds that lock? (look further down the same stack: Case 1; another CPU: Case 2)
      no  → take a LIVE dump before touching anything (no bug check is coming)

 2. List the stuck parties: !process 0 7 <app>, !stacks 2 <driver>, power state (!wdfkd.wdfdevice),
    queues (!wdfkd.wdfdevicequeues), ERESOURCE owners (!locks).

 3. For each party, write ONE arrow: "waits for X; X can only be released by Y".
    Back each arrow with evidence: a stack frame, a queue state, a lock address.

 4. Follow the arrows.
      loops back → DEADLOCK. The note names every edge and the edge to break.
      ends at "nobody will ever do this" → lost wakeup (F10) or forgotten work (F09).
      ends at something slow but alive → not stuck, just slow (F08's family).

 5. If the timing won't reproduce it: rerun under Driver Verifier (deadlock detection,
    IRQL checking) to catch the rule violation without the collision.
```

The note for a deadlock has one extra line compared with the lab's template: **the cycle**, written as arrows, each with its evidence.

> **Triage note (example, Case 2):** *tgsensor deadlocks between its sampling DPC and the calibration IOCTL (lock-order inversion)*
> **Shape:** watchdog (`0x133`, P1 0) caused by a spin-lock deadlock
> **Cycle:** CPU 0 `TgSampleDpc+0x7a` holds `Lock`, waits `CalLock` → CPU 1 `TgSensorSetCalibration+0x91` holds `CalLock`, waits `Lock` → CPU 0. Lock addresses match `TG_SAMPLER.Lock` and `.CalLock` (`dt`).
> **Owner:** tgsensor. **Fix:** one documented lock order (Lock → CalLock), or merge the locks. **Verify:** Verifier deadlock detection clean over a calibration stress loop.

---

## 10. Rules that prevent deadlocks

| Rule | Breaks condition | In tgsensor |
|---|---|---|
| **Don't wait while holding a lock.** Do slow work (I/O, flushes, allocations that can wait) before taking it or after releasing it | Hold and wait | The work item reads the register *before* taking `s->Lock` |
| **One global lock order, written next to the declarations** | Circular wait | Only one lock exists. If you add a second, write the order down (Case 2) |
| **Match the lock API to the IRQL.** Spin locks raise IRQL to the level of every context that takes them | Self-deadlock (Case 1) | `KeAcquireSpinLock` in both the DPC and the work item |
| **Never flush or wait for a worker while holding something the worker needs** | Hold and wait | D0Exit flushes holding no driver lock (Case 3) |
| **In power and removal callbacks, wait only for things that don't need power** | Circular wait through the power state | The work item's I/O goes down to a non-power-managed queue (Case 4) |
| **Avoid synchronous I/O back into your own stack** | Circular wait through queues | The work item never sends to its own device |
| **Don't call out (into other drivers, callbacks, the I/O manager) while holding your lock.** You can't know what locks the callee takes | Unknown lock orders | No outcalls under `s->Lock` |
| **Keep lock hold times tiny** | Shrinks the collision window (not a fix) | A few loads and stores under `s->Lock` |
| **Run under Driver Verifier during development** | Finds order violations and IRQL mistakes before the timing collides | The lab's Verifier snapshot |

---

## 11. Where this shows up in real systems

Driver bugs are only one source. The same shapes appear wherever components wait on each other:

- **Power transitions:** a driver's power callback waits for I/O that needs the device powered (Case 4). These surface as hangs during sleep and resume, and as `0x9F` when a power request never completes.
- **Removal and surprise removal:** teardown waits for outstanding requests or workers that are stuck waiting on the device being removed.
- **Storage and file system stacks:** a component holding an `ERESOURCE` issues I/O whose completion path needs the same resource. `!locks` is the first command for these.
- **Callbacks across drivers:** driver A calls driver B while holding its lock, and B calls back into A (directly or through a notification), which needs that same lock. This is lock-order inversion across two codebases, which is why "don't call out holding a lock" is a rule.
- **Interrupt paths:** data shared between an ISR and a DPC protected by a lock taken at the wrong IRQL: Case 1, one level up.

When a system hangs, the person triaging rarely sees the cycle first. They see one stuck thread. The skill is following arrows until either the loop closes or the chain ends.

---

## 12. Misconceptions

| You might think | Actually |
|---|---|
| Every hang is a deadlock | Only a *cycle* is. F09 (forgotten request) and F10 (event never set) hang without one |
| A deadlock always crashes | Blocking deadlocks leave a quiet machine and no dump. Only spinning deadlocks end in a watchdog bug check |
| `!analyze -v` shows the deadlock | It shows *one* party. A deadlock has at least two, so look at all CPUs (`!running -it`) or all stuck threads |
| If tests pass, there's no lock-order problem | Inversion needs a timing collision. Verifier's deadlock detection catches the *order* without it |
| Spin locks are safe as long as you release them | They're safe only if every context that takes them runs at or above the lock's IRQL. Otherwise one CPU can deadlock with itself (Case 1) |
| `KeAcquireSpinLockAtDpcLevel` is just a faster `KeAcquireSpinLock` | It skips raising IRQL, so it's only correct when you're *already* at `DISPATCH_LEVEL`, as in a DPC |
| A flush is a harmless "wait until done" | It's a wait like any other: an edge in the graph. Ask what the flushed work might be waiting on |
| Events have owners you can look up | Events don't record an owner. Mutexes and ERESOURCEs do. For event-based locks, infer the holder from the stacks |
| Short lock hold times fix deadlocks | They make collisions rarer, which makes the bug harder to find. Only breaking a condition fixes it |

---

## 13. Self-check

<details><summary>1. Name the four conditions for deadlock, and the two that drivers actually break to prevent it.</summary>

Mutual exclusion, hold and wait, no preemption, circular wait. Drivers break **hold and wait** (don't wait while holding) and **circular wait** (one fixed lock order).
</details>

<details><summary>2. Why does KeAcquireSpinLock raise IRQL to DISPATCH_LEVEL, and what goes wrong in the work item if it doesn't?</summary>

Raising IRQL stops DPCs (and the scheduler) from running on that CPU while the lock is held, so the holder can't be interrupted by another taker on the same CPU. Without it, the timer DPC can interrupt the work item on its own CPU and spin forever on a lock the interrupted thread holds (Case 1). Verifier reports it as `0xC4` / `0x40`.
</details>

<details><summary>3. In the Case 1 dump, what single detail proves it's a self-deadlock rather than two CPUs?</summary>

The spinning DPC and the lock's holder (`TgSampleWorkItem`) are on **the same stack**: the DPC interrupted the holder on the same CPU.
</details>

<details><summary>4. Case 2 ran fine for a week. Why, and how would you have caught it on day one?</summary>

The deadlock needs both CPUs to take their first lock inside a window a few instructions wide. Verifier's deadlock detection flags the opposite acquisition orders (`0xC4` / `0x1001`, then `!deadlock`) the first time both orders are seen, with no collision needed.
</details>

<details><summary>5. Why does `!analyze -v` alone never prove a deadlock?</summary>

It shows the stack of the CPU that bug checked: one party. A deadlock needs at least two. You need the other CPU's stack (`!running -it`) or the other thread's to close the cycle.
</details>

<details><summary>6. F10 and Case 4 both leave the device stuck in power-down. What's the difference, and why does it matter for the fix?</summary>

F10's chain ends at an event nothing sets (a lost wakeup): fix it by signaling or not waiting. Case 4's chain loops: D0Exit → work item → its own request → a stopped queue → D0 → the power-down → D0Exit. Fix it by breaking an edge (don't send I/O back into your own power-managed stack from work that power-down flushes).
</details>

<details><summary>7. Why is the real TgSampleWorkItem safe to flush from D0Exit?</summary>

Its only wait is the register read, which goes **down** to the bus driver's queue, and that queue isn't power-managed. Nothing the work item waits for depends on the sensor's own power state, so the flush always finishes.
</details>

<details><summary>8. In Case 3, `!locks` shows nothing. Why, and how do you find who holds the wait lock?</summary>

`!locks` lists ERESOURCEs, and `WDFWAITLOCK` is event-based, which has no owner field. Find the holder from the stacks: which thread is between an acquire and a release of that lock in the code (the IOCTL thread in `TgSensorSetRate`).
</details>

<details><summary>9. Give two rules that would have prevented Case 3.</summary>

Don't wait (flush) while holding a lock, and never flush a worker while holding something the worker needs. Either one breaks the cycle: release the lock before flushing, or don't take the lock in the work item.
</details>

<details><summary>10. A system hangs with all CPUs idle. Spinning or blocking deadlock, and what do you capture first?</summary>

Blocking: spinning would show busy CPUs and end in a watchdog crash. Capture a **live kernel dump** first, before rebooting destroys the state. Then build the wait graph from thread stacks, queue states and lock owners.
</details>

---

## Sources

Checked 2026-12-20 / 2026-12-25.

- Microsoft Learn: Bug Check 0xC4 DRIVER_VERIFIER_DETECTED_VIOLATION (parameter `0x40`: `KeAcquireSpinLockAtDpcLevel` at IRQL < DISPATCH_LEVEL; `0x1001`: lock hierarchy violation, see `!deadlock`): https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xc4--driver-verifier-detected-violation
- Microsoft Learn: Bug Check 0x133 DPC_WATCHDOG_VIOLATION: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x133-dpc-watchdog-violation
- Microsoft Learn: Bug Check 0x9F DRIVER_POWER_STATE_FAILURE: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x9f--driver-power-state-failure
- Microsoft Learn: Driver Verifier, Deadlock Detection: https://learn.microsoft.com/windows-hardware/drivers/devtest/deadlock-detection
- Microsoft Learn: `!deadlock`, `!locks`, `!running`, `!stacks` (debugger command reference): https://learn.microsoft.com/windows-hardware/drivers/debuggercmds/
- Microsoft Learn: Introduction to spin locks; `KeAcquireSpinLock`, `KeAcquireSpinLockAtDpcLevel`: https://learn.microsoft.com/windows-hardware/drivers/kernel/introduction-to-spin-locks
- Microsoft Learn: `WdfWorkItemFlush`: https://learn.microsoft.com/windows-hardware/drivers/ddi/wdfworkitem/nf-wdfworkitem-wdfworkitemflush
- Microsoft Learn: Power management for I/O queues (power-managed queues stop when the device leaves D0): https://learn.microsoft.com/windows-hardware/drivers/wdf/power-management-for-i-o-queues
