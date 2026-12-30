2026_12_22_14_00-(Device-Failure-Triage-Walkthrough)

# Walkthrough — Lab 002, Device Failure Triage: the whole lab, simulated

> **For:** Timothy · **Date:** 2026-12-22
> **Type:** walkthrough. You don't run anything. Every session of lab 002 is played out here in order: what gets done, a prediction to make, the command, the output, how to read it line by line, and what it changes about the next step.
> **Every output in this document is SIMULATED.** The commands, output formats and debugger extensions are real. The values (addresses, build numbers, timestamps, offsets, counts) were made up to be consistent with the lab's code and with each other. They show what you should expect, not what a real run printed. Each simulated block is labeled. When a value is the one most likely to differ in a real run, the text says so.
> **Prerequisites:** none. Every piece of driver code, harness code and debugger output used here is shown here. The lecture (`002-device_failure_triage.md`) teaches the concepts. This document shows them happening.
> **Why this document:** the VM doesn't fit in this Mac's memory, so the lab can't run right now. Reading a full run with its outputs still builds most of the skill the lab is for: reading evidence and routing a failure to its layer.

---

## Core ideas (the answer key)

1. **Before you crash anything, prove the evidence will exist.** Kernel symbols, dump settings, automatic restart and test signing are checked first (Part A).
2. **The driver's own trace lines tell the lifecycle story:** AddDevice → PrepareHardware → D0Entry → (idle) D0Exit → (next request) D0Entry. Most faults break one step of that story (Part B).
3. **A small faulting address means NULL plus a field offset.** `0xa4` is `Ring[3]` inside `TG_SAMPLER`. Register + offset + structure layout names the bad field (F04).
4. **The stop code depends on where the bad code ran, not just on the bug.** The same NULL read is `0x3B` in a system call and would be `0xD1` or `0x7E` elsewhere.
5. **"It passed" is not "it's correct."** F06 passes on the baseline snapshot and crashes every time under Verifier (Part D).
6. **Look below the boundary.** In `0x133` and `0xB8`, the top of the stack is the machinery that noticed (the clock interrupt, the scheduler). The culprit sits just below the interrupt or wait boundary.
7. **A hang is a chain of waits.** Thread → IRP → queue → whatever the queue is waiting for. The note names the last link (Part E).
8. **"Not working" splits by step:** Code 28 = no driver matched, Code 10 = start returned an error (`ProblemStatus` says which), Code 43 = the driver declared failure after starting (Part G).
9. **Corruption gives a spread of different crashes.** Verifier turns the spread into one repeatable crash at the culprit (Part H).
10. **The harness classifies from outside, and a person triages from inside.** The harness says CRASH; only the dump says watchdog, corruption or IRQL bug. A red result still needs to be classified: product, test, infrastructure or flaky (Parts F and I).

---

## Table of contents

0. [How to read this document](#0-how-to-read-this-document)
1. [The setup](#1-the-setup)
2. [Part A — S0: is the evidence going to exist?](#part-a--s0-is-the-evidence-going-to-exist)
3. [Part B — S1: build, install, and watch the lifecycle](#part-b--s1-build-install-and-watch-the-lifecycle)
4. [Part C — S2: the first crashes (F04, F05)](#part-c--s2-the-first-crashes-f04-f05)
5. [Part D — S3: execution contexts (F06, F07, F08)](#part-d--s3-execution-contexts-f06-f07-f08)
6. [Part E — S4: hangs (F09, F10)](#part-e--s4-hangs-f09-f10)
7. [Part F — S5: the harness runs it unattended](#part-f--s5-the-harness-runs-it-unattended)
8. [Part G — S6: not working, no crash (F01, F02, F03)](#part-g--s6-not-working-no-crash-f01-f02-f03)
9. [Part H — S7: corruption (F11)](#part-h--s7-corruption-f11)
10. [Part I — S8: classify, then triage blind](#part-i--s8-classify-then-triage-blind)
11. [Patterns across the whole lab](#11-patterns-across-the-whole-lab)
12. [Misconceptions](#12-misconceptions)
13. [Self-check](#13-self-check)
14. [When you can run it for real](#14-when-you-can-run-it-for-real)
15. [Sources](#sources)

---

## 0. How to read this document

Each step has the same parts:

| Part | What it is |
|---|---|
| **Goal** | What this step is trying to learn |
| **Predict** | A question to answer *before* reading the output. Even a wrong guess makes the output easier to remember |
| `▶` command | What would be typed, and where (`VM>` = the Windows VM, `Mac$` = the controller, `kd>` = the debugger) |
| **Simulated output** | The output, labeled |
| **Reading it** | The output explained, piece by piece |
| **So** | What it proves, and what it changes about the next step |

Every fault ends with a **triage note** in the lab's template format. Those notes are the lab's real output.

---

## 1. The setup

```
 CONTROLLER: the Mac (PowerShell 7)                 DEVICE UNDER TEST: Windows 11 ARM64 VM
 ┌──────────────────────────────┐   vmrun (revert,  ┌──────────────────────────────────────────────┐
 │ harness/Invoke-TestPass.ps1  │   reset, start)   │ tools:   tgfault.exe  tgplug.exe  tgfind.exe │
 │ harness/TgLab.psm1           │ ────────────────► │                                              │
 │ harness/scenarios.psd1       │   ssh / scp       │ kernel:  tgsensor.sys  (function driver)     │
 │                              │ ◄───────────────► │          tgbus.sys     (bus driver)          │
 └──────────────────────────────┘                   └──────────────────────────────────────────────┘
```

The device stack for one sensor (from lab 001):

```
   ┌───────────────────────────────┐
   │ FDO  created by tgsensor.sys  │  ← requests from apps enter here
   ├───────────────────────────────┤
   │ PDO  created by tgbus.sys     │  ← "registers" of the pretend device live here
   └───────────────────────────────┘
   devnode: TGBUS\VID_7467&PID_0001\...00000002     (serial 2)
```

The parts of `tgsensor.sys` this walkthrough keeps coming back to:

```c
typedef struct _TG_SAMPLER {          // allocated by the driver from non-paged pool, tag 'pmSG'
    KTIMER      Timer;                // kernel timer: while set, the kernel's timer table points HERE
    KDPC        Dpc;                  // queued by the kernel when the timer expires
    KSPIN_LOCK  Lock;                 // protects Ring/Next
    WDFDEVICE   Device;
    WDFWORKITEM WorkItem;
    LONG        Ring[16];             // last samples, hundredths of a degree C
    ULONG       Next;
    ULONG       Ticks;
    KEVENT      NeverSignaled;        // F07/F10 wait on this; nothing ever sets it
} TG_SAMPLER, *PTG_SAMPLER;
```

| Callback | Runs at | When |
|---|---|---|
| `TgSensorEvtPrepareHardware` | PASSIVE | Start: checks the ID register, allocates the sampler |
| `TgSensorEvtD0Entry` | PASSIVE | Each time the device powers up: starts the 1-second timer |
| `TgSensorEvtD0Exit` | PASSIVE | Each time it powers down (idle after 5 s, or removal): stops the timer |
| `TgSensorEvtReleaseHardware` | PASSIVE | Stop/remove: frees the sampler |
| `TgSampleDpc` | **DISPATCH** | Every second, from the timer |
| `TgSampleWorkItem` | PASSIVE | Queued by the DPC: does the actual register read |
| `TgSensorEvtIoDeviceControl` | PASSIVE | An app's `DeviceIoControl` (read, arm a fault) |

---

## Part A — S0: is the evidence going to exist?

**Goal:** find out, before crashing anything, whether a crash will leave a readable dump.

**Predict:** this VM ran a preview build for weeks and kernel debugging was turned on for the old driver lab. Which lines will fail?

```
▶ VM> pwsh C:\lab\002\env\Test-LabEnvironment.ps1
```

**Simulated output:**

```
Status Check                                Found                                         Fix
------ -----                                -----                                         ---
INFO   Windows build                        26100.2894 (24H2, ARM64)
PASS   kd.exe present                       C:\Program Files (x86)\Windows Kits\10\Debuggers\arm64
PASS   ntoskrnl.exe symbols                 resolved from the public symbol server
PASS   Dump type                            automatic
PASS   Automatic restart after a bug check  on
INFO   Dump file                            C:\Windows\MEMORY.DMP
PASS   Page file                            C:\pagefile.sys 4096 MB
PASS   Free space on C:                     23.4 GB
PASS   Test signing                         on
WARN   Kernel debugging                     ON                                            bcdedit /debug off, then reboot: with a debugger
                                                                                          attached the DPC watchdog (F08) may never fire
PASS   Driver Verifier                      off (the baseline snapshot must have it off)
INFO   System sleep states (powercfg /a)    Standby (S0 Low Power Idle) Network Connected; Hibernate
PASS   Live dump path (storage subsystem)   Windows Storage on TGLAB-VM
PASS   OpenSSH server                       running, starts automatically
PASS   PowerShell 7                         C:\Program Files\PowerShell\7\pwsh.exe
WARN   lab: symbols                         missing                                       See README.md, "Install on the VM"
INFO   TG devices
0 FAIL line(s). Written to C:\lab\002\env_check.md
```

**Reading it:**

- **Build `26100.2894`, symbols resolved.** This simulation assumes you already moved off the preview build. That's the fix the plan calls for, and the one check that blocks everything else. `symchk` downloaded the matching `ntoskrnl.pdb`, so `!analyze` will be able to name kernel functions.
- **`Kernel debugging ON` is a WARN, not a FAIL,** but it matters for exactly one fault: F08. When the kernel thinks a debugger may be attached, the DPC watchdog can stay quiet, because a person stopped at a breakpoint would otherwise trip it. Fix: `bcdedit /debug off`, then reboot.
- **`lab: symbols missing`** is expected at this point: the folder for *your* drivers' PDBs gets filled in S1. Without it, the stack would show `tgsensor+0x11c4` instead of `tgsensor!TgSensorEvtIoDeviceControl+0x1c4`.
- **`TG devices` is empty:** nothing is installed yet.
- **The sleep states** say the VM supports "S0 Low Power Idle" (modern standby) but no S3. That's why F10 uses *device* idle (the sensor powering down on its own) and not system sleep.

```
▶ VM> bcdedit /debug off
▶ VM> shutdown /r /t 0
```

**So:** after the reboot the check comes back clean except for the symbols folder. Then the `lab002-baseline` snapshot gets taken (after S1, once the drivers work).

---

## Part B — S1: build, install, and watch the lifecycle

### B.1 Build

**Goal:** the first-ever compile of the drivers, separate from any fault work.

**Simulated output** (Visual Studio, `tgsensor` project, ARM64 Debug):

```
1>------ Build started: Project: tgsensor, Configuration: Debug ARM64 ------
1>tgsensor.c
1>C:\lab\src\driver\tgsensor\tgsensor.c(371,5): warning C4189: 'ctx': local variable is initialized but not referenced
1>    (compiling with TG_FAULT_INJECTION=0)
1>Inf2Cat task was skipped as there were no inf changes since the last build
1>tgsensor.vcxproj -> C:\lab\src\driver\ARM64\Debug\tgsensor\tgsensor.sys
1>Driver is test-signed with "WDKTestCert lab,133781234567890123"
========== Build: 1 succeeded, 0 failed ==========
```

**Reading it:** the one warning shows up only in a *clean* build (`TG_FAULT_INJECTION=0`), where every fault path that uses `ctx` in the DPC compiles away. It's harmless. The lab build (the default, `TG_FAULT_INJECTION=1`) builds without it. A real first build would likely have a few more warnings or errors. That's why S1 is its own session.

### B.2 Install

```
▶ VM> devcon install tgbus.inf Root\TgBus
▶ VM> pnputil /add-driver tgsensor.inf /install
▶ VM> copy ARM64\Debug\tgsensor\tgsensor.pdb C:\lab\002\symbols\  (and tgbus.pdb)
```

**Simulated output:**

```
Device node created. Install is complete when drivers are installed...
Updating drivers for Root\TgBus from C:\lab\src\driver\ARM64\Debug\tgbus\tgbus.inf.
Drivers installed successfully.

Microsoft PnP Utility
Adding driver package:  tgsensor.inf
Driver package added successfully. (Already exists in the system)
Published Name:         oem14.inf
Driver package installed on matching devices.
Total driver packages:  1
Added driver packages:  1
```

**Reading it:** `devcon install` does two things. It creates a *root-enumerated* devnode with the hardware ID `Root\TgBus` (there's no real bus to discover it on), then installs `tgbus.inf` on it. `pnputil` stages `tgsensor.inf` in the driver store as `oem14.inf`. "Installed on matching devices" means: the moment the bus reports a child with a matching hardware ID, Windows already has the driver.

### B.3 Watch the lifecycle

**Goal:** see the order the callbacks really run in, using the driver's own trace lines. Every `TG_TRACE` in the driver is a `DbgPrintEx`, which a tool like DebugView (Sysinternals, "Capture Kernel" enabled) can show.

**Predict:** the sensor is plugged in, read three times, then left alone for 10 seconds. What lines appear, in what order?

```
▶ VM> tgplug in 2
▶ VM> tgfault read 2 3 200
▶ (wait 10 seconds)
▶ VM> tgfault read 2 1
```

**Simulated output** (DebugView, kernel capture, times in seconds):

```
 0.000  tgsensor: DriverEntry (fault injection COMPILED IN)
 0.004  tgsensor: PrepareHardware: serial 1 ready, sampler at FFFFD70C5E1F2A40
 0.005  tgsensor: D0Entry (previous WDF power state 5): sampling every 1000 ms
 ...                                                              (serial 1: the bus's boot-time sensor)
12.310  tgsensor: PrepareHardware: serial 2 ready, sampler at FFFFD70C5E3B0C80
12.311  tgsensor: D0Entry (previous WDF power state 5): sampling every 1000 ms
13.120  (tgfault read x3, 200 ms apart)
18.125  tgsensor: D0Exit (target WDF power state 4: 4 = D3 idle, 5 = D3Final removal)
28.402  tgsensor: D0Entry (previous WDF power state 4): sampling every 1000 ms
28.403  (tgfault read x1)
33.410  tgsensor: D0Exit (target WDF power state 4: 4 = D3 idle, 5 = D3Final removal)
```

And in the app's window:

```
read 1: serial 2 22.00 C
read 2: serial 2 22.10 C
read 3: serial 2 22.10 C
read 1: serial 2 22.20 C
```

**Reading it, line by line:**

1. `DriverEntry` runs **once**, when `tgsensor.sys` is loaded for the first device that needs it (serial 1, at boot). It doesn't run again for serial 2: one driver, one `DRIVER_OBJECT`, many devices.
2. For serial 2: `PrepareHardware` (start: ID check, sampler allocated), then `D0Entry` with **previous state 5**. Coming from "D3Final" means the device had never been powered before.
3. The reads at 13.1 s keep the device busy. At **18.1 s**, five seconds after the last read, KMDF's idle timer powers it down: `D0Exit` with **target 4** (D3, idle). The timer stops, so no DPCs run while it's idle.
4. At **28.4 s** the new read arrives. The default queue is power-managed, so KMDF holds the request, brings the device back up (`D0Entry`, **previous 4**), and *then* hands the request to the driver.
5. Five seconds later it idles down again.

**So:** this trace is the "normal story" every fault is compared against. F10 breaks step 3 (the power-down never finishes), F11 breaks the teardown, and F02 breaks step 2. When a real run's trace stops at an unexpected line, that's usually the most important clue there is.

```
▶ VM> tgfault list
```

**Simulated output:**

```
serial  model  state          driver
     1  0001   started        tgsensor.inf (oem14.inf)
     2  0001   started        tgsensor.inf (oem14.inf)
```

Now the baseline snapshot is taken: `lab002-baseline`. Then `verifier /standard /driver tgsensor.sys`, a reboot, and the second snapshot: `lab002-verifier`.

---

## Part C — S2: the first crashes (F04, F05)

### C.1 F04 — a NULL pointer in the IOCTL path

The fault's code (the answer key, shown here for completeness; in real triage you'd read it *after* writing the note):

```c
if (NT_SUCCESS(status) && TgFaultFires(ctx, TG_FAULT_BAD_POINTER)) {
    reading->CentiCelsius = g_MissingSampler->Ring[3];     // g_MissingSampler is NULL
}
```

**Predict:** which process name will `!analyze` report? Which module? Will the faulting address be exactly 0?

```
▶ VM> tgfault arm 2 F04
▶ VM> tgfault read 2 1
```

**Simulated output:**

```
F04 armed on serial 2.
```

The VM shows a blue screen with `Stop code: SYSTEM SERVICE EXCEPTION`, `What failed: tgsensor.sys`, writes the dump at 100 %, and restarts. The read printed nothing. After the reboot:

```
▶ VM> kd -z C:\Windows\MEMORY.DMP -y "srv*C:\symbols*https://msdl.microsoft.com/download/symbols;C:\lab\002\symbols"
▶ kd> !analyze -v
```

**Simulated output:**

```
*******************************************************************************
*                        Bugcheck Analysis                                    *
*******************************************************************************

SYSTEM_SERVICE_EXCEPTION (3b)
An exception happened while executing a system service routine.
Arguments:
Arg1: 00000000c0000005, Exception code that caused the BugCheck
Arg2: fffff806'4a3112c4, Address of the instruction which caused the BugCheck
Arg3: ffffb88f'2c96e5f0, Address of the context record for the exception that caused the BugCheck
Arg4: 0000000000000000, zero.

BUGCHECK_CODE:  3b
BUGCHECK_P1: c0000005
BUGCHECK_P2: fffff8064a3112c4
BUGCHECK_P3: ffffb88f2c96e5f0
BUGCHECK_P4: 0

CONTEXT:  ffffb88f2c96e5f0 -- (.cxr 0xffffb88f2c96e5f0)
PROCESS_NAME:  tgfault.exe

STACK_TEXT:
ffffb88f'2c96ec10 fffff806'4a311290 tgsensor!TgSensorEvtIoDeviceControl+0x1c4
ffffb88f'2c96ec60 fffff806'47a2d4b8 Wdf01000!FxIoQueueIoDeviceControl::Invoke+0x48
ffffb88f'2c96eca0 fffff806'47a2b1f0 Wdf01000!FxIoQueue::DispatchRequestToDriver+0x1d8
ffffb88f'2c96ed40 fffff806'47a2a9c4 Wdf01000!FxIoQueue::DispatchEvents+0x3b4
ffffb88f'2c96ee00 fffff806'47a1f630 Wdf01000!FxPkgIo::DispatchStep1+0x5a0
ffffb88f'2c96eec0 fffff806'47a1e2bc Wdf01000!FxDevice::DispatchWithLock+0x15c
ffffb88f'2c96ef20 fffff806'a9e4c1d0 nt!IofCallDriver+0x60
ffffb88f'2c96ef60 fffff806'aa3b2a10 nt!IopSynchronousServiceTail+0x1a0
ffffb88f'2c96f000 fffff806'aa3b1e88 nt!IopXxxControlFile+0xc10
ffffb88f'2c96f1c0 fffff806'aa3b1250 nt!NtDeviceIoControlFile+0x60
ffffb88f'2c96f220 fffff806'aa0a5f8c nt!KiSystemServiceHandler+0x10c
ffffb88f'2c96f2a0 00007ff9'd31c4a14 nt!KiSystemService+0x...
...                                 ntdll!NtDeviceIoControlFile+0x4

SYMBOL_NAME:  tgsensor!TgSensorEvtIoDeviceControl+1c4
MODULE_NAME: tgsensor
IMAGE_NAME:  tgsensor.sys
FAILURE_BUCKET_ID:  AV_tgsensor!TgSensorEvtIoDeviceControl
```

**Reading it:**

- **`3b` = an exception in a system service.** The bad instruction ran inside a system call: an app called `NtDeviceIoControlFile`, and the kernel carried the request down the stack *on the app's own thread*.
- **`c0000005` = access violation:** a read or write to an address with nothing mapped there.
- **Read the stack bottom to top.** It's the request's journey: `ntdll` (user mode) → `nt!NtDeviceIoControlFile` (system call) → `nt!IofCallDriver` (into the device stack) → `Wdf01000` (KMDF's queue dispatching the request) → `tgsensor!TgSensorEvtIoDeviceControl` (our callback). The top frame is where it died.
- **`PROCESS_NAME: tgfault.exe`** names whose thread was in the kernel, not who has the bug. The app sent a legitimate request.
- **`FAILURE_BUCKET_ID: AV_tgsensor!...`:** "AV" (access violation) in that function. Every repeat of this bug should land in the same bucket.

Now confirm the details. `!analyze` gives a guess, and the next commands check it:

```
▶ kd> lm m tg*
```

```
start             end                 module name
fffff806'4a300000 fffff806'4a31a000   tgsensor   (private pdb symbols)  C:\lab\002\symbols\tgsensor.pdb
fffff806'4a320000 fffff806'4a32c000   tgbus      (deferred)
```

**Reading it:** `(private pdb symbols)` means our own PDB was found. Function names and structure layouts are available. If this said `(no symbols)` or `(export symbols)`, the names in the stack above would be guesses.

```
▶ kd> .cxr ffffb88f'2c96e5f0
▶ kd> r
```

```
 x0=ffffd70c'5e44b100   x1=ffffd70c'5e44b0f0   x2=0000000000000008   x3=0000000000000000
 x4=0000000000000000   x5=0000000000000000   x6=0000000000000000   x7=0000000000000000
 x8=0000000000000000   x9=fffff806'4a316000  x10=0000000000000000  x11=0000000000000000
 ...
 x19=ffffd70c'5e44b0f0  x20=ffffd70c'5e44b100  x21=0000000000000000  x22=0000000000000000
 fp=ffffb88f'2c96ec10   lr=fffff806'4a311290   sp=ffffb88f'2c96ebe0   pc=fffff806'4a3112c4
```

```
▶ kd> ub @pc L3 ; u @pc L1
```

```
tgsensor!TgSensorEvtIoDeviceControl+0x1b8:
fffff806'4a3112b8 b0000029  adrp  x9,tgsensor!g_MissingSampler (fffff806'4a316000)
fffff806'4a3112bc f9400128  ldr   x8,[x9]                ; x8 = g_MissingSampler
fffff806'4a3112c0 d503201f  nop
tgsensor!TgSensorEvtIoDeviceControl+0x1c4:
fffff806'4a3112c4 b940a508  ldr   w8,[x8,#0xA4]          ; ← faulted here
```

**Reading it, step by step:**

1. `adrp x9, g_MissingSampler` puts the address of the *global variable* into `x9`.
2. `ldr x8,[x9]` loads the variable's *value*, the pointer, into `x8`. The register dump shows `x8 = 0`.
3. `ldr w8,[x8,#0xA4]` reads 32 bits from `x8 + 0xA4` = `0 + 0xA4` = address `0xA4`. Nothing is mapped at address `0xA4`, so the CPU faults.
4. **Which field is at `0xA4`?** Ask the debugger for the structure layout:

```
▶ kd> dt tgsensor!TG_SAMPLER
```

```
   +0x000 Timer            : _KTIMER
   +0x040 Dpc              : _KDPC
   +0x080 Lock             : Uint8B
   +0x088 Device           : Ptr64 WDFDEVICE__
   +0x090 WorkItem         : Ptr64 WDFWORKITEM__
   +0x098 Ring             : [16] Int4B
   +0x0d8 Next             : Uint4B
   +0x0dc Ticks            : Uint4B
   +0x0e0 NeverSignaled    : _KEVENT
```

`Ring` starts at `0x98`. Each entry is 4 bytes, so `Ring[3]` = `0x98 + 3 × 4` = **`0xA4`**. The faulting address isn't 0: it's NULL plus the offset of the field being read. (The lecture's §7.3 used `0x60` as a placeholder. `0xA4` is the offset the real layout gives on a 64-bit build: `KTIMER` and `KDPC` are 0x40 bytes each.)

**So:** this is the easy case. The culprit is on top of the stack, in our own module, with private symbols. The registers name the NULL pointer, and the layout names the field.

> **Triage note: F04 — access violation reading a NULL sampler pointer in tgsensor's read path (lab build)**
> **Shape:** crash · **Repro:** `tgfault arm 2 F04; tgfault read 2 1`, 1 of 1 runs
> **Evidence:** `MEMORY.DMP`; stop `0x3B` = exception inside a system service; P1 `c0000005` = access violation; faulting instruction `ldr w8,[x8,#0xA4]` at `tgsensor!TgSensorEvtIoDeviceControl+0x1c4`, with `x8 = 0` loaded from `tgsensor!g_MissingSampler`; offset `0xA4` = `TG_SAMPLER.Ring[3]`; IRQL 0, app thread in `NtDeviceIoControlFile`.
> **Layer and owner (guess):** function driver (`tgsensor.sys`) → its owner: the global pointer is read without ever being set.
> **Ruled out:** the app (legitimate IOCTL, valid buffers); KMDF (it dispatched normally, and the fault is inside our callback); the bus driver (not on the stack).
> **Next capture if still open:** none needed. Fix: use the per-device `ctx->Sampler`, and check for NULL.

### C.2 F05 — completing a request twice

```c
if (TgFaultFires(ctx, TG_FAULT_DOUBLE_COMPLETE)) {
    WdfRequestCompleteWithInformation(Request, status, bytes);   // first completion
}
...
WdfRequestCompleteWithInformation(Request, status, bytes);       // second completion
```

**Predict:** on the *baseline* snapshot, what happens? On the *Verifier* snapshot?

On the baseline snapshot the simulated run shows **nothing visible**: the read returns a value and the system stays up. After the first completion, KMDF frees the request object, and the second call reads memory that, by luck, still looks valid. **No crash isn't the same as no bug.** It's corruption waiting to happen.

On the Verifier snapshot (Driver Verifier `/standard` also turns on **KMDF Verifier** for the driver):

```
▶ kd> !analyze -v
```

**Simulated output:**

```
WDF_VIOLATION (10d)
The Kernel-Mode Driver Framework was notified that Windows detected an error
in a framework-based driver.
Arguments:
Arg1: 0000000000000005, A framework object handle of the incorrect type was passed to
	a framework object method.
Arg2: ffff8b0f'3d2a91c8, The handle value passed in.
Arg3: 0000000000001200, Reserved.
Arg4: ffff8b0f'3c0a4e50, Reserved.

STACK_TEXT:
... nt!KeBugCheckEx
... Wdf01000!FxVerifierBugCheckWorker+0x24
... Wdf01000!FxObjectHandleGetPtrQI+0x1e8
... Wdf01000!imp_WdfRequestCompleteWithInformation+0x38
... tgsensor!TgSensorEvtIoDeviceControl+0x2f0
... Wdf01000!FxIoQueueIoDeviceControl::Invoke+0x48
...

MODULE_NAME: tgsensor
FAILURE_BUCKET_ID:  0x10D_5_tgsensor!TgSensorEvtIoDeviceControl
```

**Reading it:**

- **`10d` = a framework rule was broken.** The framework, not the hardware, stopped the machine.
- **Parameter 1 says which rule.** Here, `5`: "a handle of the incorrect type." It's plausible because after the first completion the handle no longer refers to a live request object. *This parameter is the value most likely to differ in a real run.* The documentation's table has no entry named "completed twice", so the real dump may show a different code. Whichever code appears, the stack and the framework log below decide the triage.
- **Stack:** `tgsensor!TgSensorEvtIoDeviceControl` → `WdfRequestCompleteWithInformation` → KMDF's handle check → the bug check. The culprit is our function, caught *at its second call*, not later when the corruption would have done damage.

```
▶ kd> !wdfkd.wdflogdump tgsensor
```

**Simulated output (last lines):**

```
2441: FxIoQueue::DispatchRequestToDriver - Dispatching WDFREQUEST 0x00007470C2D56E38 to the driver
2442: FxRequest::CompleteInternal - Completing WDFREQUEST 0x00007470C2D56E38 for IRP 0xFFFF8B0F3D2A8010
      with status STATUS_SUCCESS, information 0x8
2443: FxRequest::CompleteInternal - WDFREQUEST 0x00007470C2D56E38 completed, object released
2444: FxObjectHandleGetPtrQI - handle 0x00007470C2D56E38 is not a valid WDFREQUEST
      (object already deleted or wrong type)
```

**Reading it:** the in-flight recorder keeps KMDF's last few hundred decisions, and it's readable even from a crash dump. The sequence is the whole story: dispatched → completed → released → the same handle used again. The request was completed by the driver, released by the framework, then touched by the driver again.

> **Triage note: F05 — tgsensor completes a read request twice (lab build)**
> **Shape:** crash (with KMDF Verifier). No visible symptom without it
> **Evidence:** `0x10D` WDF_VIOLATION, P1 `5` (invalid handle type: the handle no longer names a live request); stack: `TgSensorEvtIoDeviceControl+0x2f0` → `WdfRequestCompleteWithInformation`; KMDF log: request completed and released, then the same handle used again.
> **Layer and owner (guess):** function driver → its owner: completion on two paths through the same callback.
> **Ruled out:** KMDF itself (it detected the misuse, it didn't cause it).
> **Next capture:** none. Fix: complete exactly once, on one path.

---

## Part D — S3: execution contexts (F06, F07, F08)

All three faults are in `TgSampleDpc`, which the kernel runs once a second at **DISPATCH_LEVEL**:

```c
VOID TgSampleDpc(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2)
{
    PTG_SAMPLER s = (PTG_SAMPLER)DeferredContext;
    ...
    KeAcquireSpinLock(&s->Lock, &oldIrql);            // already at DISPATCH; takes the lock
    latest = s->Ring[(s->Next + 15) % 16];
    if (TgFaultFires(ctx, TG_FAULT_PAGED_AT_DISPATCH))
        latest = TgRoundSamplePaged(latest);          // F06: a function placed in the PAGE section
    KeReleaseSpinLock(&s->Lock, oldIrql);

    if (TgFaultFires(ctx, TG_FAULT_WAIT_AT_DISPATCH))
        KeWaitForSingleObject(&s->NeverSignaled, Executive, KernelMode, FALSE, &timeout_100ms);  // F07
    if (TgFaultFires(ctx, TG_FAULT_LONG_DPC))
        while (/* less than 30 s have passed */) KeStallExecutionProcessor(50);                    // F08

    WdfWorkItemEnqueue(s->WorkItem);
}
```

### D.1 F06 on the baseline snapshot — the run that passes

**Predict:** pageable code is called from a DPC while holding a spin lock. Crash or not?

```
▶ VM> tgfault arm 2 F06
▶ VM> tgfault read 2 40 1000
```

**Simulated output:**

```
F06 armed on serial 2.
read 1: serial 2 22.00 C
read 2: serial 2 22.10 C
...
read 40: serial 2 22.20 C
```

DebugView:

```
41.002  tgsensor: F06: calling pageable code under a spin lock
```

**Reading it:** the fault **fired** (the trace line proves the call happened), and **nothing went wrong**. The `PAGE` section holding `TgRoundSamplePaged` was in RAM, as it almost always is on a machine with free memory, so the CPU just ran the function. The rule "no pageable code at DISPATCH_LEVEL" was broken, and nothing noticed.

**So:** this is the most important result of the session. A bug like this can ship and pass every test until the day the system is short on memory, the page gets evicted, and the DPC runs at the wrong moment.

### D.2 F06 on the Verifier snapshot

```
▶ VM> verifier /querysettings
```

**Simulated output (excerpt):**

```
Special pool: Enabled
Force IRQL checking: Enabled
Pool tracking: Enabled
I/O verification: Enabled
...
Verified drivers:
tgsensor.sys
```

**Reading it:** `/standard` includes **force IRQL checking**. Each time a verified driver takes a spin lock or raises IRQL, Verifier evicts that driver's pageable code and data from memory first. The lucky case from D.1 can't happen anymore.

Same commands. The VM bug checks within a second of arming.

```
▶ kd> !analyze -v
```

**Simulated output:**

```
DRIVER_IRQL_NOT_LESS_OR_EQUAL (d1)
An attempt was made to access a pageable (or completely invalid) address at an
interrupt request level (IRQL) that is too high.
Arguments:
Arg1: fffff806'4a318010, memory referenced
Arg2: 0000000000000002, IRQL
Arg3: 0000000000000008, value 0 = read operation, 1 = write operation, 8 = execute operation
Arg4: fffff806'4a318010, address which referenced memory

STACK_TEXT:
... nt!KeBugCheckEx
... nt!KiPageFault...
... tgsensor!TgRoundSamplePaged
... tgsensor!TgSampleDpc+0x74
... nt!KiExecuteAllDpcs+0x2c8
... nt!KiRetireDpcList+0x1b4
... nt!KiIdleLoop+0x9c

PROCESS_NAME:  System
SYMBOL_NAME:  tgsensor!TgRoundSamplePaged+0
FAILURE_BUCKET_ID:  0xD1_VRF_EXEC_tgsensor!TgRoundSamplePaged
```

**Reading it:**

- **P2 = 2:** the CPU was at DISPATCH_LEVEL.
- **P3 = 8 (execute) and P1 == P4:** the "memory referenced" *is* the instruction address. The CPU tried to *execute* an instruction on a page that wasn't present. (The documentation lists execute as a P3 value. Check the meaning against the real dump when it arrives.)
- **Bottom of the stack:** `KiIdleLoop` → `KiRetireDpcList` → `KiExecuteAllDpcs` → `TgSampleDpc`. The CPU was idle, drained its DPC queue, and ran ours. That's why `PROCESS_NAME` is `System`: a DPC borrows whatever was running, here the idle thread. It says nothing about who's at fault.
- **`VRF` in the bucket:** Verifier was active. The bucket name tells anyone looking at a list of crashes that this was found by Verifier.

Confirm that the address really is in a pageable section:

```
▶ kd> !dh tgsensor -s
```

```
SECTION HEADER #1
   .text name
    5A10 virtual size
    1000 virtual address        → fffff806'4a301000 .. fffff806'4a306a10   (non-pageable)
SECTION HEADER #4
    PAGE name
     180 virtual size
   18000 virtual address        → fffff806'4a318000 .. fffff806'4a318180   (pageable)
```

`fffff806'4a318010` is inside `PAGE`. **The address is in a section the driver itself marked pageable, and it was called at DISPATCH_LEVEL.** That's the whole finding.

> **Triage note: F06 — tgsensor's sampling DPC calls a pageable function under a spin lock**
> **Shape:** crash under Verifier; passes without it · **Repro:** baseline 0 of 1 (fault fired, no symptom), Verifier 1 of 1
> **Evidence:** `0xD1`, IRQL 2, execute access to `fffff806'4a318010`, inside tgsensor's `PAGE` section (`!dh`); stack `TgSampleDpc+0x74` → `TgRoundSamplePaged`, running as a DPC from the idle loop.
> **Layer and owner (guess):** function driver → its owner: `#pragma alloc_text(PAGE, TgRoundSamplePaged)` on a function used at DISPATCH.
> **Ruled out:** the kernel (the page was evicted by Verifier, as designed); memory pressure as a cause (it only changes how often the bug shows).
> **Next capture:** none. Fix: move the function out of `PAGE`. A `PAGED_CODE()` assertion at its top would have caught this in a debug build.

### D.3 F07 — waiting inside a DPC

**Predict:** the wait has only a 100 ms timeout. Does "short" make it legal?

```
▶ VM> tgfault arm 2 F07
▶ VM> tgfault read 2 40 1000
```

**Simulated `!analyze -v`:**

```
ATTEMPTED_SWITCH_FROM_DPC (b8)
A wait operation, attach process, or yield was attempted from a DPC routine.
This is an illegal operation and the stack track will lead to the offending
code and original DPC routine.
Arguments:
Arg1: ffffc60a'1b2c4080, Original thread which is the cause of the failure
Arg2: ffffc60a'1d91e080, New thread
Arg3: fffff806'4f1a2c40, Stack address of the original thread
Arg4: 0000000000000000

STACK_TEXT:
... nt!KeBugCheckEx
... nt!KiSwapThread+0x...
... nt!KiCommitThreadWait+0x...
... nt!KeWaitForSingleObject+0x2a4
... tgsensor!TgSampleDpc+0xb8
... nt!KiExecuteAllDpcs+0x2c8
... nt!KiRetireDpcList+0x1b4
... nt!KiDispatchInterrupt...

FAILURE_BUCKET_ID:  0xB8_tgsensor!TgSampleDpc
```

**Reading it:**

- **Read top-down to the boundary.** `KeBugCheckEx` ← `KiSwapThread` (the scheduler, trying to switch threads) ← `KiCommitThreadWait` ← `KeWaitForSingleObject` (the wait) ← **`tgsensor!TgSampleDpc`** ← the DPC machinery. Everything above our frame is the kernel noticing. Our frame is the first one that isn't the kernel.
- **Why it's fatal even at 100 ms:** a wait with a non-zero timeout means "the scheduler may run something else meanwhile". A DPC isn't a thread, though. It borrowed whatever thread was running, at an IRQL where the scheduler can't switch. P1 (original thread) and P2 (the thread it tried to switch to) record exactly that attempt.
- A timeout of **zero** would have been legal: it's just "is the event set right now?" and never blocks.

> **Triage note: F07 — tgsensor's sampling DPC waits on an event**
> **Shape:** crash · **Evidence:** `0xB8`; stack: `TgSampleDpc+0xb8` → `KeWaitForSingleObject` → the scheduler's switch attempt; running as a DPC.
> **Layer and owner (guess):** function driver → its owner. **Fix:** move the wait into the work item (PASSIVE), or don't wait at all.

### D.4 F08 — a DPC that runs for 30 seconds

**Predict:** this code is legal: no waits, no pageable memory. What stops it? After how long?

```
▶ VM> tgfault arm 2 F08
▶ VM> tgfault read 2 40 1000
```

The simulated run: the read output stops at `read 2`. The VM's mouse pointer stutters for about 20 seconds (one of the VM's four CPUs is gone), then the blue screen appears with `DPC_WATCHDOG_VIOLATION`.

```
▶ kd> !analyze -v
```

**Simulated output:**

```
DPC_WATCHDOG_VIOLATION (133)
The DPC watchdog detected a prolonged run time at an IRQL of DISPATCH_LEVEL
or above.
Arguments:
Arg1: 0000000000000000, A single DPC or ISR exceeded its time allotment. The offending
	component can usually be identified with a stack trace.
Arg2: 0000000000000501, The DPC time count (in ticks).
Arg3: 0000000000000500, The DPC time allotment (in ticks).
Arg4: fffff806'aa71e340, cast to nt!DPC_WATCHDOG_GLOBAL_TRIAGE_BLOCK, which contains
	additional information regarding this single DPC timeout

STACK_TEXT:
... nt!KeBugCheckEx
... nt!KeAccumulateTicks+0x1c8
... nt!KeClockInterruptNotify+0x...
... hal!HalpTimerClockInterrupt+0x...
... nt!KiCallInterruptServiceRoutine+0x...
... nt!KiInterruptExceptionDispatch+0x...      ← interrupt boundary
... nt!KeStallExecutionProcessor+0x40
... tgsensor!TgSampleDpc+0x12c
... nt!KiExecuteAllDpcs+0x2c8
... nt!KiRetireDpcList+0x1b4
... nt!KiIdleLoop+0x9c

FAILURE_BUCKET_ID:  0x133_DPC_tgsensor!TgSampleDpc
```

**Reading it:**

- **P1 = 0:** *one* DPC exceeded its own limit. (P1 = 1 would mean too much total time at DISPATCH across many DPCs, a different problem with a different fix.)
- **P2 / P3:** `0x501` ticks used against `0x500` allowed. `0x500` = 1280 clock ticks. At the default 15.6 ms per tick, that's about 20 seconds. The time count went one tick over the limit, and the watchdog fired.
- **The stack has two halves.** Above the interrupt boundary is the **clock interrupt** (`HalpTimerClockInterrupt` → `KeClockInterruptNotify` → `KeAccumulateTicks`): the watchdog's own check, which runs on every tick, found the count over budget. Below the boundary is the code the interrupt *interrupted*: `KeStallExecutionProcessor` called from **`tgsensor!TgSampleDpc`**. The top half is the detector. The bottom half is the culprit.

```
▶ kd> !dpcwatchdog
```

**Simulated output:**

```
All durations are in seconds (1 System tick = 15.625000 milliseconds)

Circular Kernel Context Logger history: !logdump 0x2
DPC and ISR stack history: !dpcwatchdog 0x1
DPC Watchdog Captures Analysis for CPU #2: !dpcwatchdog 0x5

Current DPC: tgsensor!TgSampleDpc (Normal DPC)
Debugger Saved IRQL: 13
Cumulative DPC Time Limit: 120.000 seconds
Current Cumulative DPC Time: 20.015 seconds
Single DPC Time Limit: 20.000 seconds
Current Single DPC Time: 20.015 seconds
```

**Reading it:** the watchdog's own bookkeeping confirms it: one DPC, `TgSampleDpc`, on CPU 2, ran for 20.015 s against a 20 s single limit. The cumulative limit (120 s) wasn't the trigger. ("Saved IRQL 13" is the clock interrupt's level at the moment of the check, not the DPC's.)

> **Triage note: F08 — tgsensor's sampling DPC busy-waits for 30 s; DPC watchdog fires at 20 s**
> **Shape:** watchdog · **Evidence:** `0x133`, P1 0 (single DPC), 0x501/0x500 ticks (about 20 s); `!dpcwatchdog`: current DPC `tgsensor!TgSampleDpc`, 20.015 s; below the clock-interrupt boundary: `TgSampleDpc+0x12c` → `KeStallExecutionProcessor`.
> **Layer and owner (guess):** function driver → its owner: a busy-wait loop in a DPC.
> **Ruled out:** a hung device (no I/O was involved); other DPCs (the cumulative limit wasn't the trigger).
> **Next capture:** none. In a real lab, a WPA trace of DPC durations would have shown this DPC growing long before it hit 20 s.

---

## Part E — S4: hangs (F09, F10)

### E.1 F09 — a request nobody completes

```c
if (TgFaultFires(ctx, TG_FAULT_LOST_REQUEST)) {
    WdfRequestForwardToIoQueue(Request, ctx->ParkQueue);   // a manual queue nothing ever reads
    return;                                                 // and never completes the request
}
```

**Predict:** does the VM crash? Does Task Manager still open? Does `tgfault list` still work in a second window?

```
▶ VM> tgfault arm 2 F09
▶ VM> tgfault read 2 5 200
```

**Simulated output:**

```
F09 armed on serial 2.
                      ← nothing more; the cursor sits here
```

In a second window, `tgfault list` works fine, and so does the rest of the system. **One app's request is stuck, and nothing else is.** No dump gets written, because nothing crashed. So take one, *before* pressing Ctrl+C:

```
▶ VM> Get-StorageDiagnosticInfo -StorageSubSystemFriendlyName "Windows Storage on TGLAB-VM" `
          -IncludeLiveDump -DestinationPath C:\lab\002\evidence\f09
▶ VM> kd -z C:\lab\002\evidence\f09\...\LiveDump.dmp -y "..."
```

Now follow the waits. **Link 1: the waiting thread.**

```
▶ kd> !process 0 7 tgfault.exe
```

**Simulated output (excerpt):**

```
PROCESS ffffc60a'1e7a2080
    SessionId: 1  Cid: 1a3c    Peb: 7ff6c2b0e000  ParentCid: 0f28
    Image: tgfault.exe

        THREAD ffffc60a'1e9b5080  Cid 1a3c.1b04  Teb: 00000088'3a5d6000 Win32Thread: 0000000000000000 WAIT: (Executive) KernelMode Non-Alertable
            ffffc60a'1e7c41e8  SynchronizationEvent
        IRP List:
            ffffc60a'1d6f0a10: (0006,0118) Flags: 00060070  Mdl: 00000000
        Wait Start TickCount      94113          Ticks: 1922 (0:00:00:30.031)
        ...
        Call stack:
            nt!KiSwapContext+0x...
            nt!KiSwapThread+0x...
            nt!KiCommitThreadWait+0x...
            nt!KeWaitForSingleObject+0x...
            nt!IopWaitForSynchronousIoEvent+0x...
            nt!IopSynchronousServiceTail+0x...
            nt!IopXxxControlFile+0x...
            nt!NtDeviceIoControlFile+0x60
            ...
            ntdll!NtDeviceIoControlFile+0x4
            tgfault!cmd_read+0x9c
```

**Reading it:**

- **`WAIT: (Executive) KernelMode Non-Alertable`** on an event: the thread is asleep in the kernel, waiting for an I/O to finish.
- **Ticks: 1922 (30 seconds):** it's been waiting since the read was sent.
- **The stack:** `tgfault!cmd_read` → `NtDeviceIoControlFile` → `IopWaitForSynchronousIoEvent`. A synchronous `DeviceIoControl` sleeps until the IRP is completed.
- **`IRP List`:** exactly one IRP belongs to this thread, `ffffc60a'1d6f0a10`. That's the next link.

**Link 2: the IRP.**

```
▶ kd> !irp ffffc60a'1d6f0a10
```

**Simulated output:**

```
Irp is active with 2 stacks 2 is current (= 0xffffc60a1d6f0b28)
 No Mdl: System buffer=ffffc60a1d4c3e40: Thread ffffc60a1e9b5080:  Irp stack trace.
     cmd  flg cl Device   File     Completion-Context
 [N/A(0), N/A(0)]
            0  0 00000000 00000000 00000000-00000000

			Args: 00000000 00000000 00000000 00000000
>[IRP_MJ_DEVICE_CONTROL(e), N/A(0)]
            5  1 ffffc60a1d2e4c20 ffffc60a1e7c4130 00000000-00000000    pending
	       \Driver\tgsensor
			Args: 00000008 00000000 0x226400 00000000
```

**Reading it:**

- **`>` marks the current stack location:** `IRP_MJ_DEVICE_CONTROL`, owned by **`\Driver\tgsensor`**, marked **`pending`**. The IRP reached the sensor's FDO and stopped there. It never went down to the bus driver (that would be stack location 1), and it was never completed.
- **IOCTL `0x226400`** decodes as device type `0x22` (FILE_DEVICE_UNKNOWN), required access 1 (read), function `0x900`: `IOCTL_TGSENSOR_READ`. Output buffer length 8 = `sizeof(TG_SENSOR_READING)`.

**Link 3: where in tgsensor?** The driver is KMDF, so ask KMDF which queue holds the request:

```
▶ kd> !wdfkd.wdfdriverinfo tgsensor 0x10
▶ kd> !wdfkd.wdfdevicequeues 0x00007470c2d1b6f8
```

**Simulated output:**

```
Treating handle as a KMDF handle!

Dumping queues of WDFDEVICE 0x00007470c2d1b6f8
=====================================
Number of queues: 2
----------------------------------
Queue: 1 !wdfqueue  0x00007470c2d3a018
    Sequential, Default, Power-managed, PowerOn, Can accept, Can dispatch, ExecutionLevelPassive, SynchronizationScopeNone
    Number of driver owned requests: 0
    Number of waiting requests: 0

    EvtIoDeviceControl: (0xfffff8064a311100) tgsensor!TgSensorEvtIoDeviceControl
----------------------------------
Queue: 2 !wdfqueue  0x00007470c2d3c4a8
    Manual, Not power-managed, Can accept, Can dispatch, ExecutionLevelPassive, SynchronizationScopeNone
    Number of driver owned requests: 0
    Number of waiting requests: 1
        !wdfrequest 0x00007470c2d56e38  !irp 0xffffc60a1d6f0a10
```

**Reading it:** the default queue (the one the app talks to) is empty and healthy. **Queue 2, a Manual queue, holds one waiting request, and it's our IRP.** A manual queue never calls the driver back. Requests sit there until the driver's own code retrieves them. Nothing in `tgsensor` ever calls `WdfIoQueueRetrieveNextRequest` on it.

**The full chain:**

```
 tgfault.exe thread  ──waits on──►  IRP ffffc60a'1d6f0a10  ──held by──►  tgsensor manual queue 0x...c4a8
 (30 s, NtDeviceIoControlFile)       (current: \Driver\tgsensor,           (1 waiting request; no code
                                      pending)                              ever retrieves from it)
```

Then the experiment that confirms it: **Ctrl+C** in the hung window. The app exits immediately. When the process ends, the I/O manager cancels its outstanding IRPs, and KMDF completes a queued request when it's cancelled. So the hang was "waiting for a completion that never comes", not a deadlock inside the kernel.

> **Triage note: F09 — tgsensor parks read requests in a manual queue that is never serviced; caller hangs**
> **Shape:** hang (one app; system healthy) · **Repro:** 1 of 1
> **Evidence:** live dump; `tgfault.exe` thread waiting 30 s in `NtDeviceIoControlFile`; its IRP is pending at `\Driver\tgsensor` (IOCTL `0x226400`, read); `!wdfdevicequeues`: request held in tgsensor's manual, non-power-managed queue with 1 waiting request; cancellation by process exit releases it.
> **Layer and owner (guess):** function driver → its owner: a request forwarded to a queue no code path retrieves from.
> **Ruled out:** the bus driver (the IRP never reached the PDO); power (the default queue is PowerOn and dispatching); a kernel deadlock (cancellation completes it immediately).

### E.2 F10 — a power-down that never finishes

```c
NTSTATUS TgSensorEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    if (TgFaultFires(ctx, TG_FAULT_STUCK_POWER_DOWN) && s != NULL)
        KeWaitForSingleObject(&s->NeverSignaled, Executive, KernelMode, FALSE, NULL);   // forever
    ...
}
```

**Predict:** the scenario's test reads once, sleeps 12 s, and reads again. Which read hangs? Is it the same kind of hang as F09?

```
▶ VM> tgfault arm 2 F10
▶ VM> tgfault read 2 1 ; Start-Sleep 12 ; tgfault read 2 3 200
```

**Simulated output:**

```
F10 armed on serial 2.
read 1: serial 2 22.10 C
                      ← the second command prints nothing and never returns
```

DebugView:

```
71.204  tgsensor: D0Exit (target WDF power state 4: 4 = D3 idle, 5 = D3Final removal)
71.204  tgsensor: F10: D0Exit now waits forever
```

**Reading it:** compare with the normal story in Part B. `D0Exit` started (target 4, idle power-down), and the next expected line, a `D0Entry` when the second read arrives, never comes. The trace stops *inside* the power-down.

A live dump, and the chain again:

```
▶ kd> !stacks 2 tgsensor
```

**Simulated output:**

```
Proc.Thread  .Thread  Ticks   ThreadState Blocker
                            [ffffc60a'18e8f040 System]
   4.0001d8  ffffc60a'1c1a5080 0001f40 Blocked    nt!KiSwapContext+0x...
                                        nt!KiSwapThread+0x...
                                        nt!KiCommitThreadWait+0x...
                                        nt!KeWaitForSingleObject+0x...
                                        tgsensor!TgSensorEvtD0Exit+0x88
                                        Wdf01000!FxPnpDeviceD0Exit::Invoke+0x...
                                        Wdf01000!FxPkgPnp::PowerGotoDxIoStopped+0x...
                                        Wdf01000!FxPkgPnp::PowerEnterNewState+0x...
                                        Wdf01000!FxPkgPnp::PowerProcessEventInner+0x...
                                        Wdf01000!FxPkgPnp::_PowerProcessEventInner+0x...
                                        Wdf01000!FxEventQueue::EventQueueWorker+0x...
                                        nt!IopProcessWorkItem+0x...
                                        nt!ExpWorkerThread+0x...
                            [ffffc60a'1e7a2080 tgfault.exe]
1d40.1d44  ffffc60a'1e9c2080 0000c35 Blocked    ...
                                        nt!IopWaitForSynchronousIoEvent+0x...
                                        nt!NtDeviceIoControlFile+0x60
                                        ...
                                        tgfault!cmd_read+0x9c
```

**Reading it:** `!stacks 2 tgsensor` lists every thread with `tgsensor` anywhere on its stack. Two threads:

1. **A system worker thread** running KMDF's power state machine (`PowerGotoDxIoStopped` → `FxPnpDeviceD0Exit::Invoke`) is blocked inside **`tgsensor!TgSensorEvtD0Exit+0x88`** in `KeWaitForSingleObject`. That's the power-down, stuck.
2. **The app thread,** waiting on its read IRP, as in F09.

What's the read waiting on? Ask KMDF for the device's state and queues:

```
▶ kd> !wdfkd.wdfdevice 0x00007470c2d1b6f8 ff
▶ kd> !wdfkd.wdfdevicequeues 0x00007470c2d1b6f8
```

**Simulated output (excerpt):**

```
Pnp state:  119 ( WdfDevStatePnpStarted )
Power state:  33f ( WdfDevStatePowerGotoDxIoStopped )
Power Pol state:  56a ( WdfDevStatePwrPolTimerExpiredNoWake... )  ← idle timer expired
...
Queue: 1 !wdfqueue  0x00007470c2d3a018
    Sequential, Default, Power-managed, PowerOff, Can accept, Cannot dispatch, ...
    Number of waiting requests: 1
        !wdfrequest 0x00007470c2d61a20  !irp 0xffffc60a1d7b2e10
```

**Reading it:**

- **Power state `GotoDxIoStopped`:** KMDF is in the middle of taking the device out of D0. It called our `D0Exit` and is waiting for it to return.
- **The default queue is `PowerOff, Cannot dispatch`** and holds the new read. A power-managed queue won't hand requests to the driver until the device is back in D0. Getting back to D0 requires the power-down to *finish* first, and it never will.

**The chain:**

```
 tgfault.exe ─waits on─► read IRP ─held in─► default queue (power-managed, PowerOff)
                                               │ waiting for D0, which needs the D0→D3 transition to finish
                                               ▼
                                 worker thread in tgsensor!TgSensorEvtD0Exit
                                   ─waits on─► sampler->NeverSignaled (no code sets it)
```

**F09 vs F10:** F09 ends at a queue nobody serves. F10 ends at a *callback that never returns*, inside a power transition. During a system sleep, the same bug would stop the whole machine's transition and become `0x9F DRIVER_POWER_STATE_FAILURE` when the power watchdog's timer runs out. Here, because it's *device* idle, only this device is stuck. Ctrl+C does **not** recover it: the app exits, but the worker thread stays stuck in `D0Exit`. Only a reboot (or the snapshot revert) clears it.

> **Triage note: F10 — tgsensor's D0Exit blocks forever during idle power-down; device unusable**
> **Shape:** hang (device-wide; one worker thread stuck) · **Repro:** 1 of 1
> **Evidence:** trace stops after "D0Exit (target 4)"; live dump: system worker thread in KMDF's power state machine, blocked in `tgsensor!TgSensorEvtD0Exit+0x88` → `KeWaitForSingleObject` on an event nothing signals; device power state `WdfDevStatePowerGotoDxIoStopped`; default queue PowerOff holding the app's read.
> **Layer and owner (guess):** function driver → its owner: an unbounded wait in a power callback.
> **Ruled out:** the bus driver (no request reached it); the app (cancelling it doesn't unstick the device).
> **Next capture if still open:** a system-sleep repro would confirm the `0x9F` variant.

---

## Part F — S5: the harness runs it unattended

Everything above was done by hand. Now the controller does it: revert, arm, run, watch, collect, triage, classify. The catalog is data. One entry:

```powershell
@{ Id = 'F04'; Fault = 'bad pointer'; Snapshot = 'Baseline'; ExpectedShape = 'CRASH'; Test = 'read'
   Setup = @('.\tgplug.exe in {serial}', 'Start-Sleep -Seconds 3', '.\tgfault.exe arm {serial} F04') }
```

**Predict:** the Smoke set is BASE, F02, F04 and F09. What verdict should each get, and which ones get an evidence folder?

```
▶ Mac$ cd harness
▶ Mac$ pwsh ./Invoke-TestPass.ps1 -Set Smoke
```

**Simulated output** (the harness's own console format):

```
Test pass: Smoke (4 scenarios) -> results/pass-20261222-141502

[BASE] revert to 'lab002-baseline'
  setup: .\tgplug.exe in 2
  setup: Start-Sleep -Seconds 3
[BASE] test 'soak'
  -> PASS: all checks passed
[F02] revert to 'lab002-baseline'
  setup: .\tgplug.exe in 2
  setup: Start-Sleep -Seconds 3
  setup: .\tgfault.exe start 2 F02
  setup: .\tgfault.exe restart 2
  setup: Start-Sleep -Seconds 3
[F02] test 'read'
  -> NOT_WORKING: device has problem code 10
  collecting evidence -> C:\lab\002\evidence\F02-20261222-141714
[F04] revert to 'lab002-baseline'
  setup: .\tgplug.exe in 2
  setup: Start-Sleep -Seconds 3
  setup: .\tgfault.exe arm 2 F04
[F04] test 'read'
  DUT not answering; waiting for it to come back...
  -> CRASH: DUT rebooted during the test
  collecting evidence -> C:\lab\002\evidence\F04-20261222-141902
[F09] revert to 'lab002-baseline'
  setup: .\tgplug.exe in 2
  setup: Start-Sleep -Seconds 3
  setup: .\tgfault.exe arm 2 F09
[F09] test 'read'
  -> HANG: test did not finish within 30 s; DUT still up
  collecting evidence -> C:\lab\002\evidence\F09-20261222-142133

Failure buckets:
  AV_tgsensor!TgSensorEvtIoDeviceControl   1 run(s): F04

4 runs: 1 PASS, 3 red. results.xml, summary.md, results.json written.
```

**Reading it, the important moments:**

- **Every scenario starts with a revert.** Each one starts from the same known state, whatever the previous scenario did to the VM. That's the harness's stand-in for re-flashing a device.
- **F04: "DUT not answering; waiting..."** The SSH session died mid-test. The harness doesn't know yet whether that's a crash, a hard hang or a network problem. It waits for the VM to answer again, then compares the **last boot time** with the one recorded before the test. It changed, so the verdict is CRASH. A changed boot time is the strongest crash signal available from outside, because it needs nothing from the machine at the moment it crashed.
- **F09: "DUT still up"** turns a timeout into HANG rather than INFRA: the machine answered SSH after the test's timeout, so the machine was fine and the *test* never finished. Collection then took a live dump before the next revert destroyed the state.
- **"collecting evidence" always comes before the next "revert".** Reverting first would destroy everything.
- **Failure buckets:** only F04 produced a dump with a bucket. F02 and F09 have none: not-working and hangs don't produce bug-check dumps (F09's live dump has no bug check to bucket).

**Simulated `summary.md`:**

```
| Run  | Fault                   | Test | Verdict     | Expected shape | Match | Stop code                     | Failure bucket                          | Evidence             |
|------|-------------------------|------|-------------|----------------|-------|-------------------------------|-----------------------------------------|----------------------|
| BASE | none                    | soak | PASS        | PASS           | yes   |                               |                                         |                      |
| F02  | start fails             | read | NOT_WORKING | NOT_WORKING    | yes   |                               |                                         | F02-20261222-141714  |
| F04  | bad pointer             | read | CRASH       | CRASH          | yes   | 0x3b SYSTEM_SERVICE_EXCEPTION | AV_tgsensor!TgSensorEvtIoDeviceControl  | F04-20261222-141902  |
| F09  | request never completed | read | HANG        | HANG           | yes   |                               |                                         | F09-20261222-142133  |
```

**Simulated `results.xml` excerpt** (JUnit: what a CI system's "publish test results" step reads):

```xml
<testsuite name="lab002" tests="4" failures="3" time="676">
  <testcase classname="lab002.Smoke" name="BASE" time="102"/>
  <testcase classname="lab002.Smoke" name="F04" time="221">
    <failure message="CRASH: DUT rebooted during the test">0x3b SYSTEM_SERVICE_EXCEPTION; bucket AV_tgsensor!TgSensorEvtIoDeviceControl; evidence F04-20261222-141902</failure>
  </testcase>
  ...
</testsuite>
```

**So:** four scenarios, four correct verdicts, no hands on the VM. The JUnit file is what lets a CI system draw its red/green table. The evidence folders are what lets a person triage afterwards.

---

## Part G — S6: not working, no crash (F01, F02, F03)

Three faults, one shape, three different failed steps.

### G.1 F01 — no driver matches (Code 28)

```
▶ VM> tgplug in 2 2          (model 0002: no INF lists it)
▶ VM> Get-PnpDevice | Where-Object InstanceId -like 'TGBUS\*' | Format-Table Status, Problem, FriendlyName, InstanceId
```

**Simulated output:**

```
Status  Problem                 FriendlyName              InstanceId
------  -------                 ------------              ----------
OK      CM_PROB_NONE            TG Temperature Sensor     TGBUS\VID_7467&PID_0001\2&1A2B3C4D&0&00000001
Error   CM_PROB_FAILED_INSTALL                            TGBUS\VID_7467&PID_0002\2&1A2B3C4D&0&00000002
```

```
▶ VM> Get-PnpDeviceProperty -InstanceId 'TGBUS\VID_7467&PID_0002\2&1A2B3C4D&0&00000002' -KeyName DEVPKEY_Device_HardwareIds
▶ VM> Get-Content C:\Windows\INF\setupapi.dev.log -Tail 12
```

```
Data: {TGBUS\VID_7467&PID_0002, TGBUS\CLASS_SENSOR}

>>>  [Device Install (Hardware initiated) - TGBUS\VID_7467&PID_0002\2&1a2b3c4d&0&00000002]
>>>  Section start 2026/12/22 14:32:07.118
     ump: Creating Install Process: DrvInst.exe 14:32:07.121
     ndv: Retrieving device info...
     ndv: Setting device parameters...
     ndv: Building driver list...
     dvi: {Build Driver List} 14:32:07.180
     dvi: {Build Driver List - exit(0x00000000)} 14:32:07.243
     ndv: Selecting best match from Driver Store (including Device Path)...
!    ndv: No driver found for device; setting problem code 28.
<<<  Section end 2026/12/22 14:32:07.260
<<<  [Exit status: SUCCESS]
```

**Reading it:** the hardware IDs (`PID_0002`, then the compatible ID `CLASS_SENSOR`) were matched against every INF in the driver store. `tgsensor.inf` lists only `PID_0001` (its `CLASS_SENSOR` line is commented out), so the list came back empty. Notice **`Exit status: SUCCESS`**: the *installer* did its job correctly. The answer was "no driver exists for this ID". Owner: whoever owns the driver package. The device and the bus driver are fine.

### G.2 F02 — start fails (Code 10)

```
▶ VM> tgfault start 2 F02
▶ VM> tgfault restart 2
▶ VM> tgfault list
```

**Simulated output:**

```
Start-time fault F02 set for serial 2 (FaultOnStart = 2).
Restarting TGBUS\VID_7467&PID_0001\2&1A2B3C4D&0&00000002 ... done.
serial  model  state                 driver
     1  0001   started               tgsensor.inf (oem14.inf)
     2  0001   problem 10            tgsensor.inf (oem14.inf)
```

```
▶ VM> Get-PnpDeviceProperty -InstanceId 'TGBUS\VID_7467&PID_0001\2&1A2B3C4D&0&00000002' -KeyName DEVPKEY_Device_ProblemStatus | Select Data
▶ VM> Get-WinEvent -LogName Microsoft-Windows-Kernel-PnP/Configuration -MaxEvents 3 | Format-List TimeCreated, Id, Message
```

```
Data
----
-1073740669

TimeCreated : 12/22/2026 2:35:41 PM
Id          : 411
Message     : Device TGBUS\VID_7467&PID_0001\2&1a2b3c4d&0&00000002 had a problem starting.
              Driver Name: oem14.inf
              Class Guid: {...}
              Service: tgsensor
              Problem: 0xA
              Problem Status: 0xC0000483
```

**Reading it:**

- **Code 10, the driver is assigned:** install worked (unlike F01). What failed was **start**.
- **`ProblemStatus` = -1073740669:** a signed 32-bit number. As hex it's **`0xC0000483`**, which the event log also shows. Decode it: `!error c0000483` in kd (or any NTSTATUS lookup) gives **`STATUS_DEVICE_HARDWARE_ERROR`**, exactly what `PrepareHardware` returned:

```c
if (startFault == TG_FAULT_START_FAILS)
    return STATUS_DEVICE_HARDWARE_ERROR;                 // -> Device Manager Code 10
```

- **The lesson:** "Code 10" says which step failed. `ProblemStatus` says what the driver said when it failed. A note that gives the status code is far more useful to the driver's owner than "device won't start".

### G.3 F03 — failed after start (Code 43)

```
▶ VM> tgfault start 2 none ; tgfault restart 2
▶ VM> tgfault arm 2 F03
▶ VM> tgfault read 2 5 200
```

**Simulated output:**

```
read 1: serial 2 22.10 C
read 2: serial 2 22.10 C
read 3: FAILED, error 483
read 4: FAILED, error 1167
read 5: FAILED, error 1167
```

DebugView:

```
95.630  tgsensor: F03: reporting the device as failed
95.642  tgsensor: D0Exit (target WDF power state 5: 4 = D3 idle, 5 = D3Final removal)
95.650  tgsensor: ReleaseHardware: sampler FFFFD70C5E3B0C80 freed
```

`tgfault list` then shows `problem 43` for serial 2.

**Reading it:**

- **Reads 1–2 worked:** start succeeded. This isn't a start failure.
- **Read 3 → error 483:** Win32 `ERROR_DEVICE_HARDWARE_ERROR`, the user-mode form of the `STATUS_DEVICE_HARDWARE_ERROR` the driver completed this request with.
- **Then the trace:** "reporting the device as failed" → `D0Exit` with target **5** (D3Final: leaving for good) → `ReleaseHardware`. After `WdfDeviceSetFailed`, KMDF reported the device as failed to the PnP manager, which **stopped and removed** it. That's Code 43, `CM_PROB_FAILED_POST_START`.
- **Reads 4–5 → error 1167** (`ERROR_DEVICE_NOT_CONNECTED`): the handle points at a device that's gone.

| | F01 | F02 | F03 |
|---|---|---|---|
| Code | 28 | 10 | 43 |
| Step that failed | Install: no match | Start: callback returned an error | After start: the driver declared failure |
| Driver ever ran for this device? | No | Yes, start only | Yes, worked, then quit |
| Key evidence | Hardware IDs vs INF; setupapi.dev.log | `ProblemStatus` `0xC0000483`; event 411 | The driver's trace: last good read, then "reporting failed" |
| Likely owner | Driver package | Driver (or the hardware it checks) | Driver or device: depends on *why* it declared failure |

---

## Part H — S7: corruption (F11)

```c
// D0Exit, when F11 fires: "forget" to stop the timer
ctx->TimerLeaked = TRUE;            // skips KeCancelTimer / KeFlushQueuedDpcs / WdfWorkItemFlush
...
// ReleaseHardware:
ExFreePoolWithTag(s, TG_SAMPLER_TAG);   // the KTIMER inside s is still in the kernel's timer table
```

The `unplug` test reads, pulls the sensor out (`tgplug out 2`, a surprise removal), waits 10 s, then lists devices.

**Predict:** run three times on the baseline snapshot. Same result every time?

### H.1 Baseline: three runs, three different stories

**Simulated results:**

| Run | What happened | Stop code | Top of the faulting stack |
|---|---|---|---|
| 1 | Nothing visible. `tgfind list` showed serial 2 gone, system fine | — | — |
| 2 | Crash 1 s after the unplug | `0x139 KERNEL_SECURITY_CHECK_FAILURE`, P1 = 3 (a corrupted LIST_ENTRY) | `nt!KiTimerExpiration` → `nt!KiTimerListExpire` |
| 3 | Crash 1 s after the unplug | `0xD1`, IRQL 2, read of a freed address | `Wdf01000!FxObjectHandleGetPtr` ← `tgsensor!TgSampleDpc+0x1c` |

**Reading it, run by run:**

- **Run 1:** the freed memory was reused by something whose bytes happened to make the timer entry harmless (or it wasn't reused yet, and the stale timer fired a DPC into memory that still looked intact). Nothing crashed. **The bug was there, and the test passed.**
- **Run 2:** the freed block was reused, and the new owner overwrote the timer's list links. When the kernel next walked its timer list (`KiTimerExpiration`), it found broken links, and its list-integrity check stopped the machine. **Our driver isn't on the stack at all.** The victim was `nt`.
- **Run 3:** the memory still held the old `KDPC`, so the kernel ran `TgSampleDpc` against freed data. `s->Device` was a stale handle, and KMDF faulted looking it up. `tgsensor` is on the stack, but the fault is "in" `Wdf01000`, and a quick read would blame the framework.

**So:** three runs, three outcomes, crashes in two different modules, none of them at the line with the bug. **The spread of results is itself the clue:** different crash locations from the same repro point to memory corruption, not a logic bug in any one function.

### H.2 Verifier: one crash, at the culprit

Same scenario, Verifier snapshot. **Simulated, 3 of 3 runs identical:**

```
▶ kd> !analyze -v
```

```
DRIVER_VERIFIER_DETECTED_VIOLATION (c4)
A device driver attempting to corrupt the system has been caught.  This is
because the driver was specified in the registry as being suspect (by the
administrator) and the kernel has enabled substantial checking of this driver.
Arguments:
Arg1: 0000000000000015, Attempt to free pool which contains an active timer.
Arg2: ffffd70c'61e0bf08, Timer entry.
Arg3: 0000000000000200, Pool type.
Arg4: ffffd70c'61e0bf08, Pool address being freed.

STACK_TEXT:
... nt!KeBugCheckEx
... nt!VerifierBugCheckIfAppropriate+0x...
... nt!VfCheckPoolForActiveTimers...  (simulated frame name)
... nt!VerifierExFreePoolWithTag+0x...
... tgsensor!TgSensorEvtReleaseHardware+0x5c
... Wdf01000!FxPnpDeviceReleaseHardware::Invoke+0x...
... Wdf01000!FxPkgPnp::PnpReleaseHardware+0x...
... Wdf01000!FxPkgPnp::PnpEventSurpriseRemovePendingOverload+0x...
...
... nt!PnpSurpriseRemoveLockedDeviceNode+0x...

FAILURE_BUCKET_ID:  0xc4_15_VRF_tgsensor!TgSensorEvtReleaseHardware
```

**Reading it:**

- **P1 = `0x15`:** "the pool the caller is trying to free contains an active timer." Pool tracking checked the block *at the moment of the free* and found a `KTIMER` still in the kernel's timer table.
- **P2 == P4:** the timer's address *is* the block's address. That fits the layout: `Timer` is the first field of `TG_SAMPLER` (offset `0x000`, from the `dt` output in Part C).
- **P3 = `0x200`:** NonPagedPoolNx, as allocated with `POOL_FLAG_NON_PAGED`.
- **Stack:** surprise removal → KMDF's release-hardware step → **`tgsensor!TgSensorEvtReleaseHardware`** → the free. The culprit, caught in the act, every time.

```
▶ kd> !pool ffffd70c'61e0bf08
```

```
Pool page ffffd70c61e0bf08 region is Special pool
*ffffd70c61e0bf00 size:  100 data: ffffd70c61e0bf08 (NonPaged) *GSmp
		Pooltag GSmp : *** No tag description ***
		Owning component : Unknown (update pooltag.txt)
```

**Reading it:** the tag is `GSmp`, which is the driver's `'pmSG'` read back to front. A multi-character constant is stored in memory with its bytes reversed (little-endian), so tags in source and in the debugger look reversed. *Special pool* means Verifier gave this allocation its own page, so any access after the free would also have faulted immediately.

> **Triage note: F11 — tgsensor frees its sampler with the sample timer still active on surprise removal**
> **Shape:** corruption · **Repro:** baseline: 3 runs → none / `0x139` in nt timer code / `0xD1` in Wdf01000 via `TgSampleDpc`; Verifier: `0xC4`/`0x15` 3 of 3
> **Evidence:** Verifier dump: `0xC4`, P1 `0x15` (freeing pool that contains an active timer), timer address == block address (`TG_SAMPLER.Timer` at offset 0), pool tag `GSmp`; stack: surprise removal → `TgSensorEvtReleaseHardware+0x5c` → `ExFreePoolWithTag`.
> **Layer and owner (guess):** function driver → its owner: D0Exit skipped `KeCancelTimer` / `KeFlushQueuedDpcs` before ReleaseHardware freed the memory.
> **Ruled out:** nt and Wdf01000, the modules on top in the baseline crashes (victims: they touched memory tgsensor freed).
> **Next capture:** none. Fix: cancel the timer, flush DPCs, flush the work item, then free.

---

## Part I — S8: classify, then triage blind

### I.1 The full catalog, including three failures that aren't product bugs

```
▶ Mac$ pwsh ./Invoke-TestPass.ps1 -Set Core
```

**Simulated `summary.md`:**

```
| Run       | Fault                              | Test        | Verdict                      | Expected shape | Match          | Stop code                            |
|-----------|------------------------------------|-------------|------------------------------|----------------|----------------|--------------------------------------|
| BASE      | none                               | soak        | PASS                         | PASS           | yes            |                                      |
| F01       | model no INF matches               | read        | NOT_WORKING                  | NOT_WORKING    | yes            |                                      |
| F02       | start fails                        | read        | NOT_WORKING                  | NOT_WORKING    | yes            |                                      |
| F03       | fails after start                  | read        | NOT_WORKING                  | NOT_WORKING    | yes            |                                      |
| F04       | bad pointer                        | read        | CRASH                        | CRASH          | yes            | 0x3b SYSTEM_SERVICE_EXCEPTION        |
| F05       | request completed twice            | read        | CRASH                        | CRASH          | yes            | 0x10d WDF_VIOLATION                  |
| F06       | pageable code at DISPATCH_LEVEL    | soak        | CRASH                        | CRASH          | yes            | 0xd1 DRIVER_IRQL_NOT_LESS_OR_EQUAL   |
| F07       | wait at DISPATCH_LEVEL             | soak        | CRASH                        | CRASH          | yes            | 0xb8 ATTEMPTED_SWITCH_FROM_DPC       |
| F08       | 30-second DPC                      | soak        | CRASH                        | CRASH          | yes            | 0x133 DPC_WATCHDOG_VIOLATION         |
| F09       | request never completed            | read        | HANG                         | HANG           | yes            |                                      |
| F10       | power-down never finishes          | idle-read   | HANG                         | HANG           | yes            |                                      |
| F11       | timer left running in freed memory | unplug      | CRASH                        | CRASH          | yes            | 0xc4 DRIVER_VERIFIER_DETECTED_VIOLATION |
| H1        | lab: ssh service stopped           | read        | INFRA                        | INFRA          | yes            |                                      |
| H2        | test: wrong pass condition         | read-strict | FAIL                         | FAIL           | yes            |                                      |
| H3        | F04 at a 30% chance                | read        | FLAKY (2 of 5: CRASH x2, PASS x3) | FLAKY     | yes            |                                      |
```

**Reading the last three rows:**

- **H1 → INFRA.** The setup step stopped the VM's SSH service. Before the test, the controller couldn't reach the VM at all (rule 1: "not reachable before the test → INFRA"). Nothing about the *product* was tested. Owner: the lab. A test pass that called this a product failure would send a driver owner chasing a network problem.
- **H2 → FAIL, and the device was fine.** The evidence folder has the test's output:

  ```
  read 1: serial 2 22.00 C
  read 2: serial 2 22.10 C
  read 3: serial 2 22.10 C
  read 4: serial 2 22.20 C
  read 5: serial 2 22.10 C
  ```

  Every reading is what this sensor should report (22.00–22.40 °C). The test's limit was `MaxC = 21.0`. **The device behaved correctly, and the pass condition was wrong.** Nothing in the verdict itself says so: only reading the evidence does. Owner: the test.
- **H3 → FLAKY (2 of 5).** The same scenario ran five times. The fault armed with a 30 % chance per run and fired twice. A note that said "F04 crashes" would mislead. The repro rate (*2 of 5*) is part of the bug report: it tells the owner how many runs a fix needs before "it didn't crash" means anything.

**Failure buckets** at the end of the pass (simulated):

```
Failure buckets:
  AV_tgsensor!TgSensorEvtIoDeviceControl            3 run(s): F04, H3 run 2, H3 run 4
  0x10D_5_tgsensor!TgSensorEvtIoDeviceControl       1 run(s): F05
  0xD1_VRF_EXEC_tgsensor!TgRoundSamplePaged         1 run(s): F06
  0xB8_tgsensor!TgSampleDpc                         1 run(s): F07
  0x133_DPC_tgsensor!TgSampleDpc                    1 run(s): F08
  0xc4_15_VRF_tgsensor!TgSensorEvtReleaseHardware   1 run(s): F11
```

**Reading it:** F04 and both crashing runs of H3 land in **one bucket**, because they're the same bug. That's the bucket's job. In a lab with thousands of crashes, buckets turn them into a short list of distinct problems. Notice also that F07 and F08 both name `TgSampleDpc` but land in **different buckets**: same function, different rule broken.

### I.2 The blind pass

```
▶ Mac$ pwsh ./Invoke-TestPass.ps1 -Blind -Count 3
```

The harness picked three faults at random and labeled them B1–B3. Below is only the evidence the blind summary shows. **Try each one before opening the answer.** Name the shape, the stop code in words, the layer, and the module.

**B1.** Verdict: CRASH. Triage excerpt:

```
ATTEMPTED_SWITCH_FROM_DPC (b8)
STACK_TEXT:
nt!KeBugCheckEx
nt!KiSwapThread+0x...
nt!KiCommitThreadWait+0x...
nt!KeWaitForSingleObject+0x2a4
tgsensor!TgSampleDpc+0xb8
nt!KiExecuteAllDpcs+0x2c8
```

<details><summary>B1: triage and ground truth</summary>

**Note:** crash. Stop `0xB8`: a wait was attempted from a DPC. The first non-kernel frame below the wait is `tgsensor!TgSampleDpc+0xb8`. Layer: function driver, its sampling DPC. Owner: tgsensor. Fix: no blocking waits in a DPC (move the wait to the work item).
**Ground truth (`answers.md`):** B1 = F07. ✅
</details>

**B2.** Verdict: HANG. Test: `idle-read`. Evidence: `test_output.txt` shows `read 1: serial 2 22.10 C` and nothing more. `triage.txt` (from the live dump, with `!stacks 2 tgsensor` added):

```
tgsensor!TgSensorEvtD0Exit+0x88
Wdf01000!FxPnpDeviceD0Exit::Invoke+0x...
Wdf01000!FxPkgPnp::PowerGotoDxIoStopped+0x...
...
nt!ExpWorkerThread+0x...
```

<details><summary>B2: triage and ground truth</summary>

**Note:** hang. The device is stuck mid power-down: a worker thread in KMDF's power state machine is blocked inside `tgsensor!TgSensorEvtD0Exit`. The test's second read waits in the power-managed queue for a D0 that can't come. Layer: function driver, power callback. Owner: tgsensor. Next capture if open: the wait object `D0Exit` is blocked on, and who should signal it.
**Ground truth:** B2 = F10. ✅
</details>

**B3.** Verdict: NOT_WORKING. `tg_devices.txt`: serial 2 `problem 43`. `test_output.txt`:

```
read 1: serial 2 22.10 C
read 2: serial 2 22.10 C
read 3: FAILED, error 483
read 4: FAILED, error 1167
read 5: FAILED, error 1167
```

<details><summary>B3: triage and ground truth</summary>

**Note:** not working, Code 43: the device started and worked (two good reads), then was reported failed by its own stack. Read 3 failed with a hardware-error status, then the device was removed (1167 = not connected). Layer: function driver (the KMDF driver called a failure on its device). Next: the driver's trace around read 3, to see *why* it declared the hardware failed. If the reason were a real register value, the owner might be the device instead.
**Ground truth:** B3 = F03. ✅
</details>

**Finish line:** three blind notes, each naming the shape, the stop code in words, the layer and the module, in under 15 minutes, with the ground truth agreeing. That's the lab's "done".

---

## 11. Patterns across the whole lab

| Pattern | Where it showed up |
|---|---|
| **The top of the stack is the detector, not the culprit** | F07 (scheduler on top), F08 (clock interrupt on top), F11 baseline (nt timer code on top) |
| **Process name ≠ owner** | F04 (`tgfault.exe`), F06/F08 (`System`: the idle loop borrowed by a DPC) |
| **A small address = NULL + field offset** | F04: `0xA4` = `Ring[3]` |
| **Verifier turns "sometimes" into "every time", at the culprit** | F05 (KMDF Verifier), F06 (force IRQL checking), F11 (pool tracking) |
| **A hang is a chain of waits; name the last link** | F09 (a manual queue nobody serves), F10 (a callback that never returns) |
| **"Not working" = which step** | F01 install, F02 start, F03 after start |
| **The driver's own trace shows where the normal story broke off** | F10 (stops after D0Exit), F03 (failed → D3Final → released) |
| **From outside, only four things are visible** | The harness saw CRASH / HANG / NOT_WORKING / FAIL. Watchdog, IRQL and corruption needed the dump |
| **Red results get classified** | H1 infrastructure, H2 test bug, H3 flaky with a rate |

---

## 12. Misconceptions

| You might think | Actually |
|---|---|
| The faulting address in F04 should be 0 | It's 0 + the field's offset (`0xA4`). A small non-zero address is the classic NULL signature |
| "Ticks 0x501 / 0x500" are milliseconds | They're clock ticks (15.6 ms each by default): 0x500 ≈ 20 s |
| F06 passing on the baseline means the code is safe | It means the page happened to be resident. Verifier proves it's wrong |
| F09 and F10 are the same hang | F09 ends at a queue nobody serves (Ctrl+C recovers it). F10 ends at a stuck power callback (only a reboot recovers) |
| A crash in `nt` or `Wdf01000` means a Windows bug | In F11 baseline, both were victims of memory tgsensor freed |
| FAIL means the device is broken | H2 failed with a perfectly healthy device |
| A flaky crash is "not reproducible" | It's reproducible at a rate (2 of 5). The rate goes in the note |
| `PROCESS_NAME: System` means a system component is at fault | It means a DPC or system thread was running, often the idle loop |

---

## 13. Self-check

<details><summary>1. In F04, which instruction faulted, what was in the base register, and how do you get from "0xA4" to a field name?</summary>

`ldr w8,[x8,#0xA4]` with `x8 = 0` (just loaded from `g_MissingSampler`). `dt tgsensor!TG_SAMPLER` shows `Ring` at `0x98`. `0x98 + 3 × 4 = 0xA4`, so `Ring[3]`.
</details>

<details><summary>2. Why did the F04 stop code come out as 0x3B and not 0xD1?</summary>

The bad read ran at PASSIVE_LEVEL, inside the app's system call (`NtDeviceIoControlFile`). An access violation in a system service gives `0x3B`. `0xD1` is for bad or pageable addresses touched at DISPATCH_LEVEL or above.
</details>

<details><summary>3. In the 0x133 stack, which frames are the detector and which is the culprit?</summary>

Above the interrupt boundary: `HalpTimerClockInterrupt` → `KeClockInterruptNotify` → `KeAccumulateTicks` (the watchdog check that runs every tick). Below it: `KeStallExecutionProcessor` called from `tgsensor!TgSampleDpc`, the culprit.
</details>

<details><summary>4. Give the full wait chain for F09.</summary>

`tgfault.exe` thread (waiting in `NtDeviceIoControlFile`) → IRP pending at `\Driver\tgsensor` → held in tgsensor's manual queue → no code retrieves from that queue.
</details>

<details><summary>5. Why does Ctrl+C fix F09 but not F10?</summary>

In F09 the only stuck thing is a queued request, and process exit cancels it. In F10 a system worker thread is blocked inside `D0Exit`. Killing the app doesn't unblock that thread, so the device stays mid-transition.
</details>

<details><summary>6. F02's ProblemStatus came back as -1073740669. What do you do with that number?</summary>

Convert it to hex (`0xC0000483`) and decode it as an NTSTATUS: `STATUS_DEVICE_HARDWARE_ERROR`. It's the exact status the start callback returned.
</details>

<details><summary>7. Three F11 baseline runs gave nothing / 0x139 in nt / 0xD1 in Wdf01000. What does the spread tell you before you've read any code?</summary>

Different crashes in different modules from one repro point to memory corruption: someone is using memory after it's freed. Next: rerun under Verifier to move the crash to the culprit.
</details>

<details><summary>8. In the F11 Verifier dump, P2 equals P4. Why?</summary>

P2 is the active timer's address and P4 is the block being freed. `Timer` is the first field of `TG_SAMPLER` (offset 0), so they're the same address.
</details>

<details><summary>9. H2 says FAIL. What evidence makes it a test bug?</summary>

The readings (22.00–22.20 °C) are correct for this sensor. The test's limit (21.0 °C) is wrong, so route it to the test's owner, not the driver's.
</details>

<details><summary>10. Why do F07 and F08 land in different failure buckets even though both name TgSampleDpc?</summary>

Buckets combine the stop code (which rule broke) with the location. F07 is `0xB8` (waiting in a DPC), F08 is `0x133` (a DPC running too long): same function, two different bugs.
</details>

---

## 14. When you can run it for real

The simulated values to check first when real dumps arrive: **F05's 0x10D parameter 1**, F07 and F08's exact stack frames, and **F11's baseline outcomes** (they're random by nature, so yours will differ). Replace this document's simulated blocks with the real ones and keep the readings that still hold.

On the memory problem: a Windows 11 ARM VM needs at least 4 GB of its own to be usable, plus what macOS needs. If the Mac can't spare that, the Windows half of the lab (S0–S4, S6–S7) runs on any Windows 11 machine, x64 or ARM64, physical or a cloud VM. Nothing in the drivers or tools is ARM-specific. The harness (S5, S8) is the only part tied to VMware's `vmrun` for reverting snapshots, and that is one function (`Restore-TgBaseline`) to swap for another hypervisor's equivalent.

---

## Sources

Checked 2026-12-20 / 2026-12-22.

- Microsoft Learn: Bug Check 0x3B SYSTEM_SERVICE_EXCEPTION: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x3b--system-service-exception
- Microsoft Learn: Bug Check 0x10D WDF_VIOLATION (parameter 1 table): https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x10d---wdf-violation
- Microsoft Learn: Bug Check 0xD1 DRIVER_IRQL_NOT_LESS_OR_EQUAL: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xd1--driver-irql-not-less-or-equal
- Microsoft Learn: Bug Check 0xB8 ATTEMPTED_SWITCH_FROM_DPC: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xb8--attempted-switch-from-dpc
- Microsoft Learn: Bug Check 0x133 DPC_WATCHDOG_VIOLATION: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x133-dpc-watchdog-violation
- Microsoft Learn: Bug Check 0xC4 DRIVER_VERIFIER_DETECTED_VIOLATION (parameter 0x15): https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xc4--driver-verifier-detected-violation
- Microsoft Learn: Bug Check 0x139 KERNEL_SECURITY_CHECK_FAILURE: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x139--kernel-security-check-failure
- Microsoft Learn: Driver Verifier options (special pool, force IRQL checking, pool tracking): https://learn.microsoft.com/windows-hardware/drivers/devtest/driver-verifier-options
- Microsoft Learn: Using KMDF Verifier: https://learn.microsoft.com/windows-hardware/drivers/wdf/using-kmdf-verifier
- Microsoft Learn: `!wdfkd.wdflogdump`, `!wdfkd.wdfdevicequeues`, `!stacks`, `!dpcwatchdog`, `!irp`, `!pool` (debugger command reference): https://learn.microsoft.com/windows-hardware/drivers/debuggercmds/
- Microsoft Learn: Device Manager error messages (Codes 10, 28, 43): https://learn.microsoft.com/windows-hardware/drivers/install/device-manager-error-messages
- Microsoft Learn: Task Manager live memory dump: https://learn.microsoft.com/windows-hardware/drivers/debugger/task-manager-live-dump
