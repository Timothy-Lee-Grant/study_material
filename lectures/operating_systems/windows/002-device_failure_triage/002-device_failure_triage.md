# OS-Win 002 — Device Failure Triage

> **Status:** lab built 2026-12-20, **not run yet.** The drivers are syntax-checked but haven't been WDK-compiled. The tools compile, and the harness is unit-tested and has run against a simulated VM (§13). Every dump, stop code and log excerpt in this document is **illustrative** (marked as such) until its session runs. Then the real one replaces it.
> **Builds on:** [`001-device_enumeration`](../001-device_enumeration/). Its two drivers and its tools are the starting code.
> **Plan:** [`002-device_failure_triage_plan.md`](002-device_failure_triage_plan.md) covers why these topics, the budget and the risks. **Files and build commands:** [`README.md`](README.md).

---

## The question

001 asked how Windows finds a device, gives it a driver and lets an app open it. 002 asks what happens next:

> **A device, a driver or a test failed. Which layer failed, whose code is it, and what evidence proves it? And how does a machine collect that evidence and sort the failures for you?**

Most failures in a device lab aren't fixed by the person who finds them. They get **routed** to the owner of a driver, firmware, a test or the lab itself, and a failure can only be routed well if it arrives with evidence. This lab practices that loop on failures you planted yourself. The code always has the answer, so every triage can be graded.

## Core ideas

1. **Every failure has a shape before it has a cause:** not working, crash, watchdog, hang or corruption. The shape decides which tool you reach for first (§1).
2. **A bug check is the kernel refusing to continue after a rule was broken.** The stop code names the rule and the four parameters fill in the details. `!analyze -v` gives a first guess that you check, not a verdict.
3. **No matching symbols, no triage.** Symbols have to match the exact build of every module on the stack, including your own driver's PDB.
4. **Most driver crashes are broken execution-context rules.** At `DISPATCH_LEVEL`, code can't wait, can't touch pageable memory, and has to finish quickly (§3).
5. **Watchdogs turn "too slow" into evidence.** The dump shows what was still *running* or still *pending*, not a bad instruction.
6. **A hang writes no dump, so you have to take one.** Then the question becomes *who is waiting on whom*.
7. **Corruption crashes the victim, not the culprit.** Driver Verifier moves the crash to the culprit and turns "sometimes" into "every time".
8. **"Not working" is a question about layers.** Install failures (Code 28), start failures (Code 10) and failures after start (Code 43) each have a different owner and a different log.
9. **Capture evidence before you recover.** A reboot, a re-image or a snapshot revert destroys it.
10. **A test lab needs a controller that survives the device under test.** A red result isn't a bug until it's been classified as a product bug, test bug, infrastructure failure or flaky.
11. **The output is a triage note someone else can act on:** symptom, repro rate, evidence, layer, owner (labeled as a guess), and what was ruled out.

## Contents

- [1. The five failure shapes](#1-the-five-failure-shapes)
- [2. The lab in one picture](#2-the-lab-in-one-picture)
- [3. Execution contexts: the rules most crashes break](#3-execution-contexts-the-rules-most-crashes-break)
- [4. What changed in the drivers](#4-what-changed-in-the-drivers)
- [5. S0 — Environment check](#5-s0--environment-check)
- [6. S1 — Finish 001](#6-s1--finish-001)
- [7. S2 — First crashes (F04, F05) and the first five minutes](#7-s2--first-crashes-f04-f05-and-the-first-five-minutes)
- [8. S3 — Execution contexts (F06, F07, F08)](#8-s3--execution-contexts-f06-f07-f08)
- [9. S4 — Hangs (F09, F10)](#9-s4--hangs-f09-f10)
- [10. S5 — Automate: the controller](#10-s5--automate-the-controller)
- [11. S6 — Not working, no crash (F01, F02, F03)](#11-s6--not-working-no-crash-f01-f02-f03)
- [12. S7 — Corruption (F11)](#12-s7--corruption-f11)
- [13. S8 — Classify, then triage blind](#13-s8--classify-then-triage-blind)
- [14. Optional sessions (S9–S12)](#14-optional-sessions-s9s12)
- [15. Misconceptions](#15-misconceptions)
- [16. Self-check](#16-self-check)
- [17. Verification status](#17-verification-status)
- [Sources](#sources)

---

## 1. The five failure shapes

Every scenario in this lab fits one row of this table, and every triage starts by asking *which row am I in?*

| Shape | What you see | Is there a dump? | The first question | First tools |
|---|---|---|---|---|
| **Not working** | The device is there but has a problem code. Nothing crashed | No | Which step failed: install, start, or after start? | `Get-PnpDevice`, `ProblemStatus`, `setupapi.dev.log`, Kernel-PnP events |
| **Crash** | Bug check, reboot | Yes | Which rule broke, in whose code? | `!analyze -v`, `k`, `lm`, `!irql`, `.trap` |
| **Watchdog** | A bug check because something didn't finish in time | Yes | What was still running, or still pending? | `!analyze -v`, `!dpcwatchdog`, `!irp`, `!poaction` |
| **Hang** | Nothing crashes, but something never finishes | Only if you take one | Who is waiting on whom? | Live kernel dump, `!process`, `!thread`, `!irp`, `!stacks` |
| **Corruption** | A crash in a component that did nothing wrong | Yes, but it points at the victim | Who wrote memory they didn't own? | Driver Verifier (special pool, pool tracking), `!pool`, rerun |

The harness (§10) can observe four of these from the outside: the device didn't work, the machine rebooted, the test never finished, or the test failed. It can't tell a watchdog or corruption from an ordinary crash, because all three look like "rebooted". Telling them apart takes reading the dump, which is why a human (you) still triages.

---

## 2. The lab in one picture

```
 CONTROLLER (host, PowerShell 7)                          DEVICE UNDER TEST (the Windows VM)
 ┌────────────────────────────────────┐                   ┌────────────────────────────────────────────┐
 │ harness, one scenario at a time:   │                   │ user mode:  tgfault.exe   tgplug.exe       │
 │                                    │                   │             tgfind.exe                     │
 │ 1 revert to the baseline snapshot  │ ── hypervisor ──► │                                            │
 │ 2 arm the fault                    │  ───── SSH ─────► │ kernel:     tgsensor.sys                   │
 │ 3 run the workload                 │  ───── SSH ─────► │             (fault knobs, timer DPC,       │
 │ 4 watch: alive? rebooted? hung?    │ ◄── SSH / ping ── │              work item, idle power)        │
 │ 5 collect the evidence             │ ◄── SSH copy ──── │             tgbus.sys                      │
 │ 6 triage the dump (kd, !analyze)   │ ◄── SSH (kd) ──── │                                            │
 │ 7 classify, write the results      │                   │ evidence:   MEMORY.DMP, live dumps,        │
 │                                    │                   │             event logs, setupapi.dev.log,  │
 │                                    │                   │             PnP state                      │
 └────────────────────────────────────┘                   └────────────────────────────────────────────┘
```

Two ideas carry over to any real device lab:

- **The controller isn't the device under test.** The device under test is *supposed* to crash and hang, so whatever runs the tests, waits, collects and records has to live somewhere else. Here that's the host, which drives the VM over SSH and through the hypervisor's command line (`vmrun`). `vmrun` stands in for a lab's remote power switch and re-flash hardware.
- **Evidence (steps 5–6) is collected before the next scenario's step 1.** Reverting the snapshot is the "re-flash", and it destroys everything.

### The fault catalog

Every fault is a lab-only code path in `tgsensor.sys`. It's compiled only when `TG_FAULT_INJECTION` is 1 and fires only when armed. Runtime faults are armed by `tgfault arm` (an IOCTL). Start-time faults (F02, F12) go through a registry value, because they have to exist before the driver starts.

| ID | Shape | What the driver does wrong | Expected symptom (to confirm when run) |
|---|---|---|---|
| F01 | Not working | Nothing. A model no INF matches is plugged in | Code 28 |
| F02 | Not working | `PrepareHardware` returns an error | Code 10 |
| F03 | Not working | Reports a failure after 3 reads (`WdfDeviceSetFailed`) | Code 43 |
| F04 | Crash | Reads through a NULL pointer in the IOCTL path | Bug check, `tgsensor` on the stack |
| F05 | Crash | Completes the same request twice | With KMDF Verifier: `0x10D WDF_VIOLATION` |
| F06 | Crash | Timer DPC calls code in a pageable section | With Verifier: every time. Without it: almost never |
| F07 | Crash | Timer DPC waits on an event | `0xB8 ATTEMPTED_SWITCH_FROM_DPC` |
| F08 | Watchdog | Timer DPC spins for 30 s | `0x133 DPC_WATCHDOG_VIOLATION`, parameter 1 = 0 |
| F09 | Hang | A read request is parked forever | `tgfault read` hangs; the system is fine |
| F10 | Hang | Power-down (`D0Exit`) never returns | The next read after idling hangs |
| F11 | Corruption | Frees memory that holds a running timer | With Verifier: `0xC4`, parameter 1 = `0x15`, at the free |
| F12 | Crash at boot (optional) | F04, but in `PrepareHardware` | Boot loop |
| H1 | Lab | The SSH service is stopped | Must be classified INFRA |
| H2 | Test | The test's pass condition is wrong | FAIL, but the device was fine |
| H3 | Flaky | F04 armed with a 30 % chance | FLAKY (k of 5) |

---

## 3. Execution contexts: the rules most crashes break

The **IRQL** (interrupt request level) is a per-CPU number. While a CPU runs at a given level, nothing at that level or below can interrupt it, and that includes the thread scheduler.

| IRQL | Who runs there | Can it wait? | Can it touch pageable code or data? | Time budget |
|---|---|---|---|---|
| `PASSIVE_LEVEL` (0) | Threads: apps in the kernel, system worker threads, most KMDF callbacks | Yes | Yes | None |
| `APC_LEVEL` (1) | APCs, some filesystem paths | Yes | Yes | None |
| `DISPATCH_LEVEL` (2) | **DPCs**, the scheduler, any code holding a **spin lock** | **No** | **No** | Microseconds (watchdog: about 20 s for one DPC) |
| `DIRQL` (> 2) | Interrupt service routines | No | No | As short as possible |

Why the rules exist:

- **No waiting at `DISPATCH_LEVEL`.** Waiting means "let the scheduler run something else", but the scheduler itself runs at `DISPATCH_LEVEL`, so it can't preempt you. From a DPC, Windows stops with `0xB8 ATTEMPTED_SWITCH_FROM_DPC`.
- **No pageable memory at `DISPATCH_LEVEL`.** If a page isn't in RAM, bringing it back means reading the disk, and a disk read is a wait. Touching a paged-out page at `DISPATCH_LEVEL` gives `0xA` or `0xD1`, but **only if the page happens to be out**. That's why this bug can survive for years until Driver Verifier pages things out deliberately.
- **Finish quickly.** While a DPC runs, that CPU can't run threads. The **DPC watchdog** bug checks rather than let one DPC hold a CPU forever.

The interrupt path in a real driver uses all three levels:

```
 device raises an interrupt
   └─► ISR at DIRQL          : acknowledge the device, queue a DPC           (microseconds)
         └─► DPC at DISPATCH : move data out of the device, queue a work item (short, no waits)
               └─► work item at PASSIVE : the slow part, may wait            (any length)
```

The software bus has no interrupts, so this lab can't have an ISR. Instead a **kernel timer** queues the DPC once a second, which makes the DPC and work-item halves real. Real interrupts are a later module.

A **spin lock** is how code at `DISPATCH_LEVEL` shares data. `KeAcquireSpinLock` raises the CPU to `DISPATCH_LEVEL` and then spins until the lock is free. So **holding a spin lock means you're at `DISPATCH_LEVEL`, with all its rules**, even inside a work item that started at `PASSIVE_LEVEL`.

---

## 4. What changed in the drivers

`tgbus.sys` has one change. Its PDO queue is no longer power-managed, so the sensor can still read registers while it's powering down. Everything else is in `tgsensor.sys`.

### 4.1 The sampler: memory the driver owns

```c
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
```

It's allocated with `ExAllocatePool2(POOL_FLAG_NON_PAGED, ..., 'pmSG')` in `PrepareHardware` and freed in `ReleaseHardware`. Three design choices exist so the lab's faults behave:

- **Non-paged memory**, because the DPC touches it.
- **The driver's own allocation, not a WDF context.** That way Driver Verifier's special pool and pool tracking watch *this* memory (F11).
- **Raw `KTIMER`/`KDPC`/`KSPIN_LOCK` instead of WDF wrappers.** The device's callbacks run at `PASSIVE_LEVEL` (`ExecutionLevel = WdfExecutionLevelPassive`, from 001), and a WDF timer would inherit that. The raw DPC always runs at `DISPATCH_LEVEL`, which is the point.

### 4.2 The lifecycle: who starts and stops sampling

```
 START (IRP_MN_START_DEVICE)            POWER                                STOP / REMOVE
 ─────────────────────────────          ─────────────────────────────        ─────────────────────────
 EvtPrepareHardware                     EvtD0Entry   (D3 → D0)               EvtD0Exit (→ D3Final)
   read ID + serial                       KeSetTimerEx(1 s period)           EvtReleaseHardware
   allocate + init the sampler        idle 5 s, no I/O ──►                     free the sampler
                                        EvtD0Exit    (D0 → D3)
                                          KeCancelTimer
                                          KeFlushQueuedDpcs
                                          WdfWorkItemFlush
                                      next request ──► EvtD0Entry again
```

Device idle power-down (`WdfDeviceAssignS0IdleSettings`, 5 s) makes `D0Exit` and `D0Entry` run during ordinary tests. Without it, they'd only run at removal, and F10 would have nothing to break.

### 4.3 The correct teardown order

```c
// The correct teardown order: stop future expirations, wait for any DPC already running on
// another CPU, then wait for the work item that DPC may have queued.
KeCancelTimer(&s->Timer);
KeFlushQueuedDpcs();                                     // PASSIVE_LEVEL only
WdfWorkItemFlush(ctx->WorkItem);
```

Each line closes a different window. `KeCancelTimer` stops *future* expirations, but a DPC from an *earlier* expiration may already be running on another CPU. `KeFlushQueuedDpcs` waits for that one, and that DPC may already have queued the work item, which is why the last flush is needed. Skip a step and you get exactly F11's bug, just rarer.

### 4.4 Fault plumbing

```c
// "Is fault <Id> armed? If so, disarm it and say yes" (atomically, so it fires exactly once).
static FORCEINLINE BOOLEAN TgFaultFires(PTG_SENSOR_CONTEXT Ctx, TG_FAULT_ID Id)
{
#if TG_FAULT_INJECTION
    return InterlockedCompareExchange(&Ctx->ArmedFault, TG_FAULT_NONE, (LONG)Id) == (LONG)Id;
#else
    return FALSE;
#endif
}
```

The compare-exchange matters because the DPC and the IOCTL path can check the same fault on two CPUs at once. A plain `if (armed == X) { armed = 0; ... }` could fire twice. With `TG_FAULT_INJECTION` set to 0, every fault path compiles away. That's the normal practice for fault injection: test-only builds, never shipped.

`tgfault arm 2 F04 30` adds a **coin flip**. The driver draws 0–99 from the clock and arms only if the draw is under 30. The caller can't tell whether it armed, which is H3's flakiness.

---

## 5. S0 — Environment check

**Goal:** prove the VM can produce *useful* evidence before crashing anything. About 1–2 hours.

```powershell
# On the VM, elevated
pwsh C:\lab\002\env\Test-LabEnvironment.ps1     # writes env_check.md; exit code = number of FAIL lines
```

What it checks, and why each check matters:

| Check | Why |
|---|---|
| `symchk` on `ntoskrnl.exe` against the public symbol server | Without kernel symbols, `!analyze` can't name a single kernel function. **Preview builds can be ahead of the symbol server.** If this check fails, nothing else in the lab is worth doing until it passes: move to a build that has symbols and pause updates |
| Dump type = kernel or automatic; automatic restart on | No dump means no evidence. No restart means the harness can't see the crash (it watches the boot time) |
| Page file present, ≥ 10 GB free | The dump is written through the page file at crash time and then copied to `MEMORY.DMP` at the next boot |
| Test signing on | The lab drivers are test-signed |
| **Kernel debugging off** | With a kernel debugger attached, the DPC watchdog may never fire (F08) |
| `kd.exe` installed | The harness triages on the VM with `kd -z <dump> -c "..."` |
| Driver Verifier off | The baseline snapshot must have it off. The Verifier snapshot turns it on deliberately |
| `powercfg /a` | Records which system sleep states the VM supports (F10 uses device idle either way) |
| A storage subsystem exists | The harness takes live dumps through `Get-StorageDiagnosticInfo -IncludeLiveDump` |
| OpenSSH server, PowerShell 7 | The controller's only way in |

Then take the snapshots from the README: `lab002-baseline` and, after `verifier /standard /driver tgsensor.sys` and a reboot, `lab002-verifier`. **Checkpoint:** `env_check.md` with no FAIL lines, both snapshots listed by `vmrun listSnapshots`.

---

## 6. S1 — Finish 001

001's KMDF drivers have never been compiled. Build them first (the 001 README), install them, run `tgplug in 2` and `tgfind list`, and replace 001's illustrative outputs with real ones. Then build 002's versions. **They're installed instead of 001's, not next to them:** both claim the same hardware IDs.

Expect a few compile errors. Fix them in a separate step from any 002 work, so a change in behavior always has exactly one cause.

**Checkpoint:** `tgfault list` shows serial 1 started, and `tgplug in 2; tgfault read 2 3` prints three readings around 22 °C.

---

## 7. S2 — First crashes (F04, F05) and the first five minutes

### 7.1 F04: the easy case

```c
if (NT_SUCCESS(status) && TgFaultFires(ctx, TG_FAULT_BAD_POINTER)) {
    // F04. Reads through a structure pointer nobody initialized.
    reading->CentiCelsius = g_MissingSampler->Ring[3];
}
```

```bat
tgplug in 2
tgfault arm 2 F04
tgfault read 2 1          &:: the VM bug checks and restarts
```

The read runs inside the app's own `DeviceIoControl` system call, so the most likely stop code is **`0x3B SYSTEM_SERVICE_EXCEPTION`** with exception code `c0000005` (access violation). The same NULL read in another context can show up as `0x7E`, `0x50` or `0xD1`. Write down what you actually get: the stop code depends on *where* the bad read ran, not just on the bug.

### 7.2 The first five minutes of any dump

```powershell
# On the VM, after it restarts. The harness does the same thing in harness\dut\Invoke-Triage.ps1.
kd -z C:\Windows\MEMORY.DMP -y "srv*C:\symbols*https://msdl.microsoft.com/download/symbols;C:\lab\002\symbols"
```

1. **`!analyze -v`** gives the stop code, the parameters, the faulting stack and a failure bucket. It's a guess to check.
2. **`k`** shows the stack. Whose code is on top? Is it the culprit, or just where the problem was *noticed*?
3. **`lm m tg*`** shows which module it is and whether its symbols are loaded. "No symbols" or "export symbols" means your PDB isn't in the path.
4. **`!irql`, `!thread`** show which context was running, and on which thread.
5. Then the commands for the shape (§1). For any KMDF driver, also run **`!wdfkd.wdflogdump tgsensor`**, the framework's own record of its last steps.

Illustrative only (the shape of real output, not a real dump):

```
SYSTEM_SERVICE_EXCEPTION (3b)
Arguments:
Arg1: 00000000c0000005, Exception code that caused the BugCheck
Arg2: fffff806'4a3112c4, Address of the instruction which caused the BugCheck
Arg3: ffffb88f'2c96e5f0, Address of the context record for the exception that caused the BugCheck

PROCESS_NAME:  tgfault.exe
SYMBOL_NAME:  tgsensor!TgSensorEvtIoDeviceControl+1c4
MODULE_NAME: tgsensor
FAILURE_BUCKET_ID:  AV_tgsensor!TgSensorEvtIoDeviceControl
```

`PROCESS_NAME: tgfault.exe` is a clue, not an accusation. The *app* was whatever thread happened to be in the kernel, but the *bad code* is in `tgsensor`. The app's request was legitimate.

### 7.3 Reading ARM64 at the crash site

`!analyze` gives you the context record. **`.cxr <address>`** switches to it, and then:

```
1: kd> .cxr ffffb88f'2c96e5f0
1: kd> r
 x0=ffffd70c'5e1f2a40   x1=0000000000000000  ...   x8=0000000000000000  ...
 fp=ffffb88f'2c96ec10   lr=fffff806'4a311290   sp=ffffb88f'2c96ebe0   pc=fffff806'4a3112c4
1: kd> u @pc L1
tgsensor!TgSensorEvtIoDeviceControl+0x1c4:
fffff806'4a3112c4 b9406108  ldr  w8,[x8,#0x60]         ; illustrative offset
```

On ARM64, `ldr w8,[x8,#0x60]` means "load 32 bits from the address in `x8` plus 0x60". **`x8` is 0**, so the address was `0x60`: a NULL pointer plus the offset of a field (`Ring[3]`). The faulting load plus the register holding the bad base address is often the whole answer. Other registers worth knowing: `x0`–`x7` carry the first arguments, `lr` (x30) is the return address, and `fp` (x29) is the frame pointer `k` walks.

### 7.4 F05: a framework that checks its own rules

```c
if (TgFaultFires(ctx, TG_FAULT_DOUBLE_COMPLETE)) {
    WdfRequestCompleteWithInformation(Request, status, bytes);   // first completion...
}
// ...
WdfRequestCompleteWithInformation(Request, status, bytes);       // ...and the second
```

After the first completion, the request handle belongs to the framework again. Run it on the **Verifier snapshot**: `verifier /standard` also turns on **KMDF Verifier** for the driver, which turns this into `0x10D WDF_VIOLATION`. Parameter 1 names which rule broke. Then:

```
!wdfkd.wdflogdump tgsensor       # the framework's in-flight recorder: the last things KMDF saw
```

The log should show the request being completed, then the second completion attempt. **The lesson:** the framework already knows its rules. Turning on its checking is cheaper than finding the corruption later.

**Checkpoint:** notes `F04-bad-pointer.md` and `F05-double-complete.md` from `triage_notes/TEMPLATE.md`.

---

## 8. S3 — Execution contexts (F06, F07, F08)

All three faults live in the **timer DPC**, so the crash comes within about a second of arming, with no help from the app. The scenario's test is `soak` (40 reads, one per second), just to keep the device in D0 while waiting.

### 8.1 F06: a bug that hides until Verifier looks

```c
#pragma alloc_text(PAGE, TgRoundSamplePaged)     // F06's helper lives in the PAGEABLE section

KeAcquireSpinLock(&s->Lock, &oldIrql);           // now at DISPATCH_LEVEL
...
    latest = TgRoundSamplePaged(latest);         // F06: code from the PAGE section, here
KeReleaseSpinLock(&s->Lock, oldIrql);
```

On the baseline snapshot this will very likely **pass**. The page holding `TgRoundSamplePaged` is almost always in RAM, so nothing goes wrong. Run it, see it pass, and write that down: it's the most important observation of the session.

Then run it on the Verifier snapshot. Driver Verifier's **force IRQL checking** (part of `/standard`) evicts the driver's pageable code and data whenever it raises IRQL or takes a spin lock. The call now faults every time: expect `0xD1 DRIVER_IRQL_NOT_LESS_OR_EQUAL` (or `0xA`), with `TgSampleDpc` → `TgRoundSamplePaged` on the stack and `!irql` = 2. This works because the driver takes the lock itself with `KeAcquireSpinLock`, a call Verifier can see.

**The lesson:** "it passed" didn't mean "it's correct". Verifier turned a timing-dependent bug into a deterministic one.

### 8.2 F07: waiting in a DPC

```c
timeout.QuadPart = -10LL * 1000 * 100;           // 100 ms: any non-zero wait is illegal here
KeWaitForSingleObject(&s->NeverSignaled, Executive, KernelMode, FALSE, &timeout);
```

Expect **`0xB8 ATTEMPTED_SWITCH_FROM_DPC`**. Parameters 1 and 2 are the original thread and the thread the scheduler tried to switch to. The stack leads back into `TgSampleDpc`. A zero timeout would be legal (it's just a poll), but this one isn't. "Only 100 ms" doesn't make it safe.

### 8.3 F08: the DPC watchdog

```c
ULONGLONG start = KeQueryInterruptTime();            // 100 ns units
while (KeQueryInterruptTime() - start < 30ULL * 1000 * 1000 * 10)
    KeStallExecutionProcessor(50);                   // busy-wait 50 us at a time
```

Nothing here is *illegal*. It's just too slow. Expect **`0x133 DPC_WATCHDOG_VIOLATION`** after about 20 s, with **parameter 1 = 0** ("a single DPC or ISR exceeded its time allotment"). Parameter 1 = 1 would mean the CPU spent too long at `DISPATCH_LEVEL` *in total* across many DPCs, a different problem with a different fix.

```
!analyze -v          # look for TgSampleDpc on the stack of the CPU that tripped it
!dpcwatchdog         # the watchdog's own view: per-CPU DPC time vs its limits
```

If F08 *doesn't* crash, check S0's "kernel debugging off" line first.

**Checkpoint:** three notes. For F06, write the baseline run and the Verifier run in the same note.

---

## 9. S4 — Hangs (F09, F10)

A hang is the shape the harness can't capture by waiting. No dump appears on its own.

### 9.1 F09: a request nobody completes

```c
if (TgFaultFires(ctx, TG_FAULT_LOST_REQUEST)) {
    if (NT_SUCCESS(WdfRequestForwardToIoQueue(Request, ctx->ParkQueue)))
        return;                                       // parked in a manual queue nobody reads
}
```

`tgfault read 2 5` prints nothing and never returns. The rest of the system is fine. **Take a live kernel dump before doing anything else** (the harness does this on a HANG verdict), using Task Manager → Details → right-click *System* → *Create live kernel memory dump file*, or:

```powershell
Get-StorageDiagnosticInfo -StorageSubSystemFriendlyName (Get-StorageSubSystem)[0].FriendlyName `
    -IncludeLiveDump -DestinationPath C:\lab\002\evidence\f09
```

Then walk the chain of *who is waiting on whom*:

```
!process 0 7 tgfault.exe     # the app's threads; one is waiting in NtDeviceIoControlFile
!irp <address>               # the IRP that thread is waiting for: which device stack holds it?
!wdfkd.wdfdriverinfo tgsensor  # → the device → its queues: one manual queue holding 1 request
```

The chain is **thread → IRP → device stack → queue**. The note should name the queue that holds the request and say that nothing ever retrieves from it. That's the evidence a driver owner needs.

Closing the app (Ctrl+C) *will* unstick it here: KMDF cancels a queued request when its handle closes. That's a hint, but the note should explain why.

### 9.2 F10: a power transition that never finishes

```c
if (TgFaultFires(ctx, TG_FAULT_STUCK_POWER_DOWN) && s != NULL) {
    KeWaitForSingleObject(&s->NeverSignaled, Executive, KernelMode, FALSE, NULL);
}
```

The `idle-read` test reads once, sleeps 12 s (idle power-down starts after 5 s), then reads again. `D0Exit` never returns, so the device's power IRP never completes, and the second read waits for a D0 that never comes. In a live dump:

```
!stacks 2 tgsensor           # a thread inside TgSensorEvtD0Exit, waiting
!devstack <tgsensor FDO>     # the device stack
!poaction                    # power IRPs in flight
!wdfkd.wdflogdump tgsensor   # the framework saw the D0 → Dx transition start and never finish
```

During a *system* sleep, the same stuck power request becomes `0x9F DRIVER_POWER_STATE_FAILURE` once its timer runs out. The VM's `powercfg /a` result from S0 decides whether you can try that as an extra.

**Checkpoint:** two notes, each naming the waiting thread, the IRP, and the component holding it.

---

## 10. S5 — Automate: the controller

Up to here you've run each fault by hand. Now the controller does it unattended: revert → arm → run → watch → collect → triage → classify → report.

### 10.1 The catalog is data

The harness doesn't know any fault. `harness/scenarios.psd1` describes them:

```powershell
'read' = @{ Command = '.\tgfault.exe read {serial} 5 200'; TimeoutSec = 30 }
...
@{ Id = 'F04'; Fault = 'bad pointer'; Snapshot = 'Baseline'; ExpectedShape = 'CRASH'; Test = 'read'
   Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F04') }
```

A **test** is a workload with a pass condition. A **scenario** is a known starting state (a snapshot), setup steps and one test. `ExpectedShape` is the answer key, and blind mode hides it.

### 10.2 How it sees what happened

The controller can only observe from outside, so every verdict is built from a handful of facts gathered over SSH:

| Fact | How |
|---|---|
| Reachable before the test? | `ssh ... Write-Output alive` |
| Did it reboot? | **Last boot time** before vs after. A changed boot time is the most reliable crash signal there is: it needs nothing from the crashed machine |
| Did the test finish? | A timeout on the SSH call |
| Did the connection drop? | SSH exit code 255 |
| Problem code? | `Get-CimInstance Win32_PnPEntity` → `ConfigManagerErrorCode` for `TGBUS\*` + the serial |
| Test result? | Exit code, plus readings in range (`read 2: serial 2 22.10 C`) |

The facts go through **one function, in a fixed order**:

```powershell
function Get-TgOutcome {
    param([Parameter(Mandatory)][hashtable]$Observation)
    $o = $Observation
    if (-not $o.ReachableBefore)  { INFRA: unreachable before the test started }
    if ($o.BootChanged)           { CRASH: rebooted during the test }
    if (-not $o.CameBack)         { INFRA: stopped answering and didn't come back }
    if ($o.TestTimedOut)          { HANG:  test didn't finish; DUT still up }
    if ($o.ConnectionLost)        { INFRA: ssh dropped mid-test, same boot }
    if ($o.ProblemCode -ne 0)     { NOT_WORKING }
    if ($o.ExitCode -ne 0)        { FAIL }
    if (-not $o.ValuesInRange)    { FAIL }
    PASS
}
```

(Abridged. The real function in `TgLab.psm1` returns a shape and a reason.) **The order is the design.** A crash also kills the SSH session (connection lost), and the test also didn't finish (timeout), so "rebooted" has to be checked first, or every crash would be called a hang or infrastructure. A hang also leaves the test's exit code empty, so "timed out" comes before "failed". `harness/tests/TgLab.Tests.ps1` pins these orderings down: run it after any change.

### 10.3 Collect before you revert

On any red result, while the VM is still in its failed state, the controller runs `harness\dut\Collect-Evidence.ps1` on the VM. For a HANG it first takes a live dump (§9). The script gathers the dump info, event logs, PnP state, the setupapi log tail and Verifier status, runs `kd !analyze -v` there, and copies the folder back over `scp`. **Only then** does the next scenario revert the snapshot.

The triage runs on the VM because that's where `kd` and the matching symbols are. The controller only parses the result (`ConvertFrom-TgAnalyze` pulls `BUGCHECK_CODE`, `MODULE_NAME`, `FAILURE_BUCKET_ID` and so on).

### 10.4 Run it

```bash
cd harness
pwsh ./tests/TgLab.Tests.ps1              # 33 checks, no VM needed
pwsh ./Invoke-TestPass.ps1 -Scenario BASE # must PASS before anything else means anything
pwsh ./Invoke-TestPass.ps1 -Set Smoke     # BASE, F02, F04, F09: pass, not working, crash, hang
```

Each pass writes `results/pass-<time>/`: `results.xml` (JUnit, the format a CI system's "publish test results" step reads), `summary.md`, `results.json`, and one evidence folder per failing run. Illustrative:

```
| Run  | Fault                   | Verdict     | Expected shape | Match | Stop code                    | Failure bucket                       |
|------|-------------------------|-------------|----------------|-------|------------------------------|--------------------------------------|
| BASE | none                    | PASS        | PASS           | yes   |                              |                                      |
| F02  | start fails             | NOT_WORKING | NOT_WORKING    | yes   |                              |                                      |
| F04  | bad pointer             | CRASH       | CRASH          | yes   | 0x3b SYSTEM_SERVICE_EXCEPTION | AV_tgsensor!TgSensorEvtIoDeviceControl |
| F09  | request never completed | HANG        | HANG           | yes   |                              |                                      |
```

**Checkpoint:** a Smoke pass that ran with nobody touching the VM, with four matches.

---

## 11. S6 — Not working, no crash (F01, F02, F03)

Three faults, one shape, three different owners:

| Fault | Code | Which step failed | Where the evidence is | Likely owner |
|---|---|---|---|---|
| F01 | **28**: drivers not installed | Install: no INF matches the hardware IDs | `setupapi.dev.log` (the search), the device's hardware IDs vs the INF's models section | Driver package / INF |
| F02 | **10**: device cannot start | Start: `PrepareHardware` returned an error | `ProblemStatus` (the NTSTATUS the driver returned), Kernel-PnP event "failed to start", the KMDF log | Driver (or the hardware it talks to) |
| F03 | **43**: device reported a problem | After start: the driver called `WdfDeviceSetFailed` | The driver's own trace/log, the time it happened, what the device did just before | Driver or device |

```powershell
Get-PnpDevice | Where-Object InstanceId -like 'TGBUS\*' | Format-Table Status, Problem, InstanceId
Get-PnpDeviceProperty -InstanceId '<id>' -KeyName DEVPKEY_Device_ProblemStatus   # F02: an NTSTATUS; decode it
Get-WinEvent -LogName Microsoft-Windows-Kernel-PnP/Configuration -MaxEvents 20
```

For F02, decode the `ProblemStatus` value yourself (`!error <value>` in kd, or a lookup). It should be the exact status `PrepareHardware` returned (`STATUS_DEVICE_HARDWARE_ERROR`). **The lesson:** "Code 10" tells you which step failed, and `ProblemStatus` tells you what the driver said when it failed.

F02 and F12 are armed with `tgfault start 2 F02` (a value in the device's hardware key, read in `PrepareHardware`), then `tgfault restart 2`. Clear them with `tgfault start 2 none`.

**Checkpoint:** three short notes.

---

## 12. S7 — Corruption (F11)

```c
if (TgFaultFires(ctx, TG_FAULT_TIMER_AFTER_FREE)) {
    ctx->TimerLeaked = TRUE;                 // "forget" to stop the timer in D0Exit
}
...
ExFreePoolWithTag(s, TG_SAMPLER_TAG);        // in ReleaseHardware: the timer inside is still SET
```

The `unplug` test reads, then pulls the sensor out (surprise removal). `D0Exit` skips the cancel, `ReleaseHardware` frees the sampler, and **the kernel's timer table still points into the freed memory.**

**Baseline snapshot:** the result is whatever the freed memory becomes. It might be a crash a second later in the kernel's own timer code, with **no `tgsensor` on the stack** (the victim is `nt`), or a crash much later somewhere unrelated, or nothing at all. Run it three times and write down all three results. That spread *is* the symptom of corruption.

**Verifier snapshot:** Driver Verifier's pool tracking checks freed memory for live timers *at the moment of the free*. Expect **`0xC4 DRIVER_VERIFIER_DETECTED_VIOLATION` with parameter 1 = `0x15`** ("the pool the caller is trying to free contains an active timer"), with `tgsensor!TgSensorEvtReleaseHardware` → `ExFreePoolWithTag` on the stack. The culprit, caught in the act.

```
!analyze -v
!pool <parameter 3>          # the freed block: tag 'GSmp' (pool tags print backwards: 'pmSG' in the source)
!verifier                    # what Verifier is checking
```

This is the clearest demonstration of idea 7: the same bug produces a crash *in someone else's code, sometimes* without Verifier, and a crash *at the culprit's free, every time* with it.

**Checkpoint:** one note with both columns: baseline (victim) vs Verifier (culprit).

---

## 13. S8 — Classify, then triage blind

### 13.1 Not every red result is a product bug

| Class | Meaning | Who it goes to | Planted as |
|---|---|---|---|
| **Product bug** | The device or driver misbehaved | The driver/firmware owner | F01–F11 |
| **Infrastructure** | The lab couldn't run the test | The lab | H1: SSH service stopped → `INFRA` |
| **Test bug** | The device was fine; the test was wrong | The test owner | H2: `read-strict` expects ≤ 21.0 °C from a 22 °C sensor → `FAIL`, but the evidence shows correct readings |
| **Flaky** | Different results from the same inputs | Whoever owns the fault, with the repro rate | H3: F04 at 30 %, run 5 times → `FLAKY (k of 5 ...)` |

```bash
pwsh ./Invoke-TestPass.ps1 -Set Core       # every scenario, including H1-H3
```

H2 is the subtle one. The harness says FAIL, and nothing distinguishes it from a product failure *except reading the evidence*: five readings of 22.00–22.40 °C from a sensor whose spec says 22 °C. The note should say "test bug, owner: whoever wrote the 21.0 limit".

**Grouping crashes:** `!analyze`'s `FAILURE_BUCKET_ID` is designed so the same bug crashing many times lands in the same bucket. `Invoke-TestPass.ps1` prints the buckets at the end of a pass. Two runs, one bucket: probably one bug. In a real lab, that's how a thousand crash reports become a short list.

### 13.2 The blind pass

```bash
pwsh ./Invoke-TestPass.ps1 -Blind -Count 3
```

The harness picks three faults at random and labels them B1–B3. `summary.md` shows verdicts and evidence but no answers. Write three notes (`B1-blind.md` ...) within **15 minutes each**, **from the evidence alone**, without opening the driver code. Then open `answers.md` and grade each note at the bottom of the template.

**Checkpoint (the lab's finish line):** three blind notes that name the shape, the stop code in words, the layer and the module, with the ground truth agreeing.

---

## 14. Optional sessions (S9–S12)

| # | Session | What happens |
|---|---|---|
| S9 | **Tracing** | Add TraceLogging events to both drivers, capture with WPR, read next to a dump. Look at DPC durations in WPA: a 5 ms DPC is a latency problem long before a 20 s DPC is a bug check |
| S10 | **Described vs discovered** | Group the VM's devnodes by enumerator (ACPI, PCI, USB, ROOT, SWD, TGBUS) and compare with 001's PCI scan |
| S11 | **Crash at boot** | F12: `tgfault start 1 F12` on the *boot-time* sensor, reboot, then a boot loop. Recover with automatic repair or Safe Mode, find the dump, then revert. Take a snapshot first |
| S12 | **Pipeline** | Make the controller a self-hosted CI agent that runs `Invoke-TestPass.ps1` and publishes `results.xml` |

---

## 15. Misconceptions

| Misconception | Correction |
|---|---|
| "The module on top of the stack is the culprit" | It's where the problem was *noticed*. In F11 without Verifier, the top is `nt`, which only touched a timer someone else freed |
| "`!analyze -v` tells you the cause" | It tells you the stop code and a heuristic guess. F04 names the process `tgfault.exe`, but the app did nothing wrong |
| "It passed, so the code is correct" | F06 passes on the baseline almost every time. Some bugs only show under Verifier or the right timing |
| "A hang means the system froze" | F09 hangs one app while the system is fine. A *hard* hang (nothing answers) is a different, rarer shape |
| "A watchdog crash means the code is wrong" | F08's code is legal. It's just slow. Watchdogs enforce *time*, not rules |
| "Code 10 and Code 43 are both just 'broken'" | Code 10 is the start step returning an error. Code 43 is the stack declaring the device failed *after* it started. Different step, different log |
| "Reboot it and see if it happens again" | First collect. Reverting or rebooting destroys the live state, and a reboot can overwrite the dump |
| "Red means bug" | Red means *something to classify*: product, test, infrastructure or flaky (H1–H3) |
| "A wait at `DISPATCH_LEVEL` is fine if the timeout is short" | Any non-zero wait at `DISPATCH_LEVEL` is illegal (F07 waits only 100 ms) |
| "KMDF catches everything" | KMDF Verifier catches *framework* rule breaks (F05). Pool and IRQL rules need Driver Verifier (F06, F11) |

---

## 16. Self-check

<details><summary>1. The harness sees: SSH dropped, the test timed out, and the boot time changed. What's the verdict, and why that one?</summary>

CRASH. A reboot explains the other two facts (a crashed machine drops the connection, and the test never finishes), so it's checked first. Checked in another order, every crash would be called a hang or infrastructure.
</details>

<details><summary>2. Why does F06 need the Verifier snapshot, and which Verifier option makes it fire?</summary>

The pageable function is almost always resident, so calling it at `DISPATCH_LEVEL` usually works. Force IRQL checking (part of `/standard`) evicts the driver's pageable code whenever it takes a spin lock or raises IRQL, so the call faults every time.
</details>

<details><summary>3. F08 doesn't crash. What's the first thing to check?</summary>

Whether a kernel debugger is enabled (`bcdedit` shows `debug Yes`). With a debugger attached, the DPC watchdog may not fire. S0 checks this.
</details>

<details><summary>4. What's the chain you walk in a hang dump, and what's at the end of it for F09?</summary>

Waiting thread → the IRP it waits for → the device stack holding it → the queue (or code) that owns it. For F09 that's `tgsensor`'s manual queue, holding one request that nothing ever retrieves.
</details>

<details><summary>5. Code 10 vs Code 43: which step failed in each, and what would you collect?</summary>

Code 10: start failed (the driver's start callback returned an error), so collect `ProblemStatus` (the exact status), Kernel-PnP events and the KMDF log. Code 43: the device was started and then reported as failed, so collect the driver's trace around the moment it happened and what the device did just before.
</details>

<details><summary>6. Without Verifier, F11 crashes in nt's timer code. Why is that the wrong place to look, and what does Verifier change?</summary>

The kernel was the victim: it walked a timer object that lived in memory someone freed. Verifier's pool tracking checks freed memory for active timers at the moment of the free, so the crash becomes `0xC4` / `0x15` with `tgsensor`'s free on the stack: the culprit.
</details>

<details><summary>7. H2 reports FAIL. How do you prove it's a test bug, not a product bug?</summary>

From the evidence: the readings (22.00–22.40 °C) match what the sensor should report, so the device behaved correctly, and the pass condition (≤ 21.0 °C) was wrong. Route it to the test's owner.
</details>

<details><summary>8. In the teardown, what does each of KeCancelTimer, KeFlushQueuedDpcs and WdfWorkItemFlush protect against?</summary>

Future expirations, a DPC already running on another CPU, and a work item that DPC already queued. Skipping any of them leaves a window where code touches memory about to be freed.
</details>

<details><summary>9. On ARM64, the faulting instruction is <code>ldr w8,[x8,#0x60]</code> and x8 = 0. What happened?</summary>

A read through a NULL pointer: the base register is 0, and 0x60 is the offset of the field being read. Find which structure has that field at that offset, and which code was supposed to set the pointer.
</details>

<details><summary>10. Why does the triage run on the VM instead of the controller?</summary>

`kd` and the matching symbols (the kernel's from the symbol server, the driver's PDBs) live there, and full dumps are large. The controller only needs the parsed result (stop code, module, bucket), copied back.
</details>

---

## 17. Verification status

| Part | Status |
|---|---|
| `tgsensor.c`, `tgbus.c` | **Syntax-checked only** (gcc against stub headers, with fault injection on and off). Never compiled with the WDK; S1 does that |
| `tgfault.c`, `tgplug.c`, `tgfind.c` | Compiled with MinGW, zero warnings. Not run on Windows yet |
| `TgLab.psm1` decision logic | 33 offline checks passing (`tests/TgLab.Tests.ps1`) |
| `TgLab.psm1` end to end | Run against a **simulated** VM (fake `ssh`/`scp`/`vmrun`): PASS, NOT_WORKING, CRASH (reboot detected) and HANG all classified correctly. That run caught one bug, now fixed: `Join-Path` can't build a `C:\` path on a Mac, so paths on the VM are joined as strings |
| DUT-side scripts | Parse-checked only |
| Stop codes in §7–§12 | **Expected**, from the documentation (sources below). Each is confirmed or corrected when its session runs, and the illustrative outputs get replaced |

---

## Sources

Checked 2026-12-20.

- Microsoft Learn: *Bug Check 0x133 DPC_WATCHDOG_VIOLATION*: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x133-dpc-watchdog-violation
- OSR community discussion of DPC watchdog limits and the watchdog with a debugger attached: https://community.osr.com/discussion/comment/291046/
- Microsoft Learn: *Bug Check 0xB8 ATTEMPTED_SWITCH_FROM_DPC* (a wait, attach or yield attempted from a DPC): https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xb8--attempted-switch-from-dpc
- Microsoft Learn: *Bug Check 0xC4 DRIVER_VERIFIER_DETECTED_VIOLATION* (parameter 0x15: freeing pool that contains an active timer): https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xc4--driver-verifier-detected-violation
- Microsoft Learn: *Bug Check 0xC7 TIMER_OR_DPC_INVALID* (a timer or DPC found in memory where it isn't allowed, usually not cancelled before a free): https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xc7--timer-or-dpc-invalid
- Microsoft Learn: *Bug Check 0x9F DRIVER_POWER_STATE_FAILURE*: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x9f--driver-power-state-failure
- Microsoft Learn: *Using KMDF Verifier* and *WDF Verification* (0x10D WDF_VIOLATION): https://learn.microsoft.com/windows-hardware/drivers/wdf/using-kmdf-verifier
- Microsoft Learn: `!wdfkd.wdflogdump`: https://learn.microsoft.com/windows-hardware/drivers/debuggercmds/-wdfkd-wdflogdump
- Microsoft Learn: *Driver Verifier options* (special pool, force IRQL checking, pool tracking): https://learn.microsoft.com/windows-hardware/drivers/devtest/driver-verifier-options
- Microsoft Learn: *Analyzing a kernel-mode dump file with KD*: https://learn.microsoft.com/windows-hardware/drivers/debugger/analyzing-a-kernel-mode-dump-file-with-kd
- Microsoft Learn: *Task Manager live memory dump*: https://learn.microsoft.com/windows-hardware/drivers/debugger/task-manager-live-dump
- Microsoft Learn: *Device Manager error messages* (Codes 10, 28, 43): https://learn.microsoft.com/windows-hardware/drivers/install/device-manager-error-messages
- Microsoft (archived NT Debugging blog): *Understanding pool corruption part 3: special pool for double frees*: https://learn.microsoft.com/archive/blogs/ntdebugging/understanding-pool-corruption-part-3-special-pool-for-double-frees
- VMware Fusion documentation: `vmrun` commands: https://docs.vmware.com/en/VMware-Fusion/13/com.vmware.fusion.using.doc/GUID-24F54E24-EFB0-4E94-8A07-2AD791F0E497.html
