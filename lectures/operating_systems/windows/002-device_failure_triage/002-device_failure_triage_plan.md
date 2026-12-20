# OS-Win 002 — Lab Plan: Device Failure Triage

> **Status:** plan, written 2026-12-20. **The lab is now built (not run yet):** see [`002-device_failure_triage.md`](002-device_failure_triage.md) and [`README.md`](README.md). Where the lecture's expected symptoms differ from §4 here (F07: `0xB8`; F11 with Verifier: `0xC4`/`0x15` at the free), the lecture is current.
> **Builds on:** [`001-device_enumeration`](../001-device_enumeration/). Its TG bus driver, TG sensor driver and tools are the starting code.
> **Environment:** the same Windows 11 VM used for 001 (ARM64 here; x64 behaves the same for everything in this lab), plus the host machine acting as a test controller.
> **Budget:** about 21 hours for the core path (9 sessions), about 15 hours for the minimum path, and about 7–8 hours more for the optional sessions.

---

## The question

001 answered: *how does Windows find a device, configure it, choose its driver, start it, and let an app open it?*

002 answers the question that comes after it:

> **A device, a driver or a test failed. Which layer failed, whose code is it, and what evidence proves it? And how do you get a machine to collect that evidence and sort the failures for you?**

When an operating system is being brought up and validated on new hardware, that question is the daily work. Most failures aren't fixed by the person who finds them. They get **routed**: to a driver's owner, a firmware owner, a test's owner, or the lab itself. A failure can only be routed well if it arrives with evidence.

This lab practices exactly that loop. You cause failures you understand completely, then find them again **from the evidence alone**: by hand first, then automatically. Because you armed every fault yourself, the code tells you whether your triage was right.

## Core ideas (what the finished lab's lecture will teach)

1. **Every failure has a shape before it has a cause:** not working, crash, watchdog, hang, or corruption. The shape decides the first tool (§2).
2. **A bug check is the kernel refusing to continue after a rule was broken.** The stop code names the rule, the four parameters give details, and `!analyze -v` is a first guess to check, not a verdict.
3. **No matching symbols, no triage.** Symbols must match the exact build of every module on the stack.
4. **Most driver crashes are broken execution-context rules.** At `DISPATCH_LEVEL`, code may not wait, may not touch pageable memory, and must finish quickly.
5. **Watchdogs turn "too slow" into evidence.** The dump shows what was still *running* (a DPC) or still *pending* (a power request), not a bad instruction.
6. **A hang writes no dump; you have to take one.** Then the question is *who is waiting on whom*: threads, requests, locks.
7. **Corruption crashes the victim, not the culprit.** Verifier options (special pool, forced IRQL checking) move the crash to the culprit and turn intermittent bugs into repeatable ones.
8. **"Not working" is a question about layers:** did install fail (Code 28), start fail (Code 10), or did the device fail after starting (Code 43)? Each has a different owner and a different log.
9. **Frameworks and drivers keep their own records.** KMDF's in-flight recorder and a driver's own trace events explain the last steps before a failure.
10. **Capture evidence before recovering.** A reboot, a re-image or a snapshot revert destroys it.
11. **A test lab needs a controller that survives the device under test**, and a red result isn't a bug until it's classified: product bug, test bug, infrastructure failure, or flaky.
12. **The output is a triage note someone else can act on:** symptom, repro rate, evidence, layer, owner (labeled as a guess), and what was ruled out.

## Contents

- [1. Analysis: what's worth learning next](#1-analysis-whats-worth-learning-next)
- [2. The five failure shapes](#2-the-five-failure-shapes)
- [3. The lab in one picture](#3-the-lab-in-one-picture)
- [4. The fault catalog](#4-the-fault-catalog)
- [5. What gets built](#5-what-gets-built)
- [6. Sessions](#6-sessions)
- [7. The triage note and the first five minutes](#7-the-triage-note-and-the-first-five-minutes)
- [8. Done when](#8-done-when)
- [9. Deliberately left out, and where it goes](#9-deliberately-left-out-and-where-it-goes)
- [10. Risks](#10-risks)
- [Sources](#sources)

---

## 1. Analysis: what's worth learning next

### 1.1 What 001 already covers

- **Hardware side of discovery:** configuration space, BAR sizing and assignment, bridges, MMIO. Simulated in C and run.
- **Windows side:** bus driver → PDO → hardware IDs → INF ranking → function driver → START → device interface → app. Real KMDF code, not compiled yet.
- **The object model:** driver objects, device objects, devnodes, device stacks, IRPs and stack locations (worked through in `001-device_enumeration/questions.md`).

What 001 doesn't touch: anything that happens **after** a device works. In particular, what happens when it stops working.

### 1.2 Candidate topics, weighed

Each candidate was weighed on four things: how often it shows up in bring-up and validation work (**Use**), how big the gap is today (**Gap**), whether it can be practiced in the VM that already exists (**Lab**), and the cost.

| Candidate | Use | Gap | Lab in the existing VM? | Decision |
|---|---|---|---|---|
| Crash dumps and WinDbg triage | Constant | Large: read about, never practiced | Yes | **Core** |
| Execution contexts: IRQL, DPCs, work items, locks | Behind most driver stop codes | Partial | Yes for DPCs and work items. A real ISR needs a real interrupt (see §9) | **Core** |
| Hangs and live dumps | Frequent | Never practiced | Yes | **Core** |
| "Not working" without a crash (problem codes 10, 28, 43) | Constant | Partial (Code 28 in 001) | Yes | **Core** |
| Driver Verifier and KMDF Verifier | The standard way to make driver bugs show themselves | Never practiced | Yes | **Core**, used inside other scenarios |
| Device power transitions (D0 ↔ D3, power requests) | Frequent (sleep/resume and idle failures) | Concepts only | Device idle: yes. System sleep: depends on what the VM supports | **Core**, scoped to device idle |
| Test automation: controller, evidence collection, classification, results | Daily | Partial (CI pipeline experience) | Yes | **Core** |
| Reading ARM64 at the crash site (registers, a few instructions) | Every dump from an ARM64 device | Small | Yes, the VM is ARM64 | **Folded into triage** |
| Tracing with ETW (a driver's own events; DPC timing in WPA) | Frequent | Concepts only | Yes | **Optional session** |
| Described vs discovered devices on a real machine (ACPI vs PCI vs USB) | Bring-up | Partial (001) | Yes, cheap | **Optional session** |
| A driver that crashes during boot, and recovery | Bring-up | Concepts only | Yes, with snapshots | **Optional session** |
| CI pipeline on a self-hosted agent | Daily | Some | Yes | **Optional session** |
| Real interrupts (ISR, MSI), DMA, IOMMU | Mostly read rather than written in validation work | Concepts only | **No:** needs a real (emulated) PCIe device, so a new VM | **Deferred** to a later module (§9) |
| Boot chain, UEFI, ACPI tables in depth | High for bring-up | Partial | Mostly reading | **Deferred** (§9) |
| Image deployment (WIM/FFU, DISM, WinPE) | Common in device labs | Small | Partly | **Deferred.** Snapshot revert stands in for re-imaging here |
| Test frameworks and hardware certification kits | Daily | Concepts only | Partly | **Deferred.** The harness has the same shape (test code, runner, results) |

**The decision:** one lab whose backbone is the triage loop: *cause → observe → collect → triage → classify → write it up*. Seven topics fold into that loop as scenarios, four become optional sessions, and five wait for later modules.

**Why not ten separate lectures?** Because reading about failures and handling them are different skills, and the second is the one that's missing. Most of the theory (debugger basics, stop codes, IRQL, power) already exists as reading material in this repo. What doesn't exist yet is the experience of facing a dump you didn't expect and getting to an answer.

### 1.3 Why reuse 001's drivers instead of a new device

- **No new environment.** The VM, the toolchain and the test-signing setup already exist. Time goes into failures, not setup.
- **You can draw every stack involved.** When the sensor's FDO hangs a PnP request, you already know which object is above and below it.
- **It's KMDF**, the framework most production drivers use, so the framework's own diagnostics (KMDF Verifier, the in-flight recorder) are part of the practice.
- **Ground truth.** Every fault is a code path you can read, so each triage note can be graded against the code.
- **Honest limit:** the software bus has no interrupt line and no DMA. Those stay on the list for a later module (§9).

---

## 2. The five failure shapes

This table is the organizing idea for the whole lab. Every scenario belongs to one row, and the first question of every triage is *which row am I in?*

| Shape | What you see | Is there a dump? | The first question | First tools |
|---|---|---|---|---|
| **Not working** | Device present but has a problem code. Nothing crashed | No | Which step failed: install, start, or after start? | `Get-PnpDevice`, the device's `ProblemStatus`, `setupapi.dev.log`, Kernel-PnP event log |
| **Crash** | Bug check, reboot | Yes | Which rule broke, in whose code? | `!analyze -v`, `k`, `lm`, `!irql`, `.trap` |
| **Watchdog** | A bug check because something didn't finish in time | Yes | What was still running, or still pending? | `!analyze -v`, `!dpcwatchdog`, `!irp`, `!poaction` |
| **Hang** | Nothing crashes; something never finishes | Only if you take one | Who is waiting on whom? | Live kernel dump, `!process`, `!thread`, `!irp`, `!stacks` |
| **Corruption** | Crash in a component that did nothing wrong | Yes, but it points at the victim | Who wrote memory they didn't own? | Driver Verifier (special pool), `!pool`, rerun |

---

## 3. The lab in one picture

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
 │                                    │                   │             PnP state, trace files         │
 └────────────────────────────────────┘                   └────────────────────────────────────────────┘
```

Two ideas carry over directly to any real device lab:

- **The controller isn't the device under test.** The device under test is *supposed* to crash and hang, so the thing that runs the tests, waits, collects evidence and records results has to live somewhere else. Here that's the host, controlling the VM over SSH and through the hypervisor's command line (the stand-in for a lab's remote power and re-flash hardware).
- **Steps 5 and 6 come before step 1 of the next scenario.** Reverting the snapshot is the "re-flash", and it destroys the evidence. So evidence is collected first, every time.

---

## 4. The fault catalog

Each fault is a lab-only code path in the drivers. It's off by default and compiled only into a lab build (`TG_FAULT_INJECTION`). Runtime faults are armed by `tgfault.exe` through an IOCTL. Start-time faults (F02, F12) are armed through a registry value in the device's hardware key, because they have to exist before the driver starts.

The "expected symptom" column is what the plan aims for. Each one gets confirmed, and corrected if needed, when the scenario is built and run.

| ID | Shape | What the driver does wrong | Expected symptom | Main evidence | Teaches |
|---|---|---|---|---|---|
| F01 | Not working | Nothing: a model no INF matches is plugged in | Code 28 | Hardware IDs vs the INF's models | Driver selection (001 recap) |
| F02 | Not working | `PrepareHardware` returns an error | Code 10 | `ProblemStatus`, Kernel-PnP events, KMDF log | Start is its own step with its own failure |
| F03 | Not working | Reports a failure after N reads (`WdfDeviceSetFailed`) | Code 43 | Problem code, driver trace | The device stack can declare itself failed |
| F04 | Crash | Dereferences an invalid pointer in the IOCTL path | Bug check, with `tgsensor` on the stack | Faulting instruction, trap frame, stack | The easy case: culprit on the stack |
| F05 | Crash | Touches a request after completing it | With KMDF Verifier: `0x10D WDF_VIOLATION` naming the rule. Without: unpredictable | Stop code + KMDF log (`!wdfkd.wdflogdump`) | Frameworks check their own rules |
| F06 | Crash | Timer DPC calls code placed in a pageable section | Rarely fails without Verifier. With forced IRQL checking, every time | IRQL at the crash, the paged address | IRQL rules; Verifier makes the bug repeatable |
| F07 | Crash | Timer DPC waits on an event | Bug check for waiting at `DISPATCH_LEVEL` (record which code) | Wait call on the stack, IRQL | No waiting in a DPC |
| F08 | Watchdog | Timer DPC spins for 30 seconds | `0x133 DPC_WATCHDOG_VIOLATION`, parameter 1 = 0 (single DPC over its limit) | The DPC on the stack, `!dpcwatchdog` | Watchdogs and the DPC time budget |
| F09 | Hang | An IOCTL is parked in a queue and never completed | `tgfind` hangs; the system is fine | Live dump → waiting thread → IRP → owning queue | Who waits on whom |
| F10 | Hang | `EvtDeviceD0Exit` (power-down) never returns | Disable/unplug/idle never finishes. During a system sleep it would be `0x9F` | Live dump → blocked PnP/power thread, `!irp`, `!devstack` | Power and PnP requests must complete |
| F11 | Corruption | After surprise removal, a timer still writes the freed context | Crash elsewhere (or nothing). With special pool: crash at the culprit | Victim stack vs culprit stack, `!pool` | Detector vs culprit |
| F12 | Crash at boot (optional) | F04, armed so it fires while the boot-time sensor starts | Boot loop | Dump after recovery, automatic repair | Evidence when a machine can't boot |
| H1 | Harness | The controller can't reach the device (SSH service stopped) | Must be classified **infrastructure**, not product | Connectivity check | Failure taxonomy |
| H2 | Harness | The scenario's expected result is wrong | Red result; evidence shows the device behaved correctly | Expected vs evidence | Not every red result is a product bug |
| H3 | Harness | A fault armed with a 30% chance per run | Passes sometimes | Repro rate over N runs | Repro rate is part of the bug |

---

## 5. What gets built

```
002-device_failure_triage/
├── 002-device_failure_triage_plan.md   ← this plan
├── 002-device_failure_triage.md        ← THE LECTURE: one self-contained document, built up session by session,
│                                          using the real outputs (dumps, problem codes, harness results)
├── README.md                           ← file map + build/run commands
├── driver/
│   ├── include/tg_public.h             ← 001's contract + fault IDs + the ARM_FAULT IOCTL
│   ├── tgbus/                          ← 001's bus driver, copied; changed only where a fault needs it
│   └── tgsensor/                       ← 001's function driver, extended (see below)
├── tools/tgfault.c                     ← arms a fault (plus 001's tgplug and tgfind, unchanged)
├── harness/
│   ├── TgLab.psm1                      ← controller side: revert, arm, run, watch, collect, triage, classify
│   ├── dut/Collect-Evidence.ps1        ← device side: gathers dumps, logs, PnP state into one folder
│   ├── scenarios.psd1                  ← the catalog as data: fault, workload, expected outcome
│   └── results/                        ← JUnit-style XML + a markdown summary per test pass
└── triage_notes/
    ├── TEMPLATE.md
    └── F04-bad-pointer.md …            ← one note per scenario you ran
```

What changes in `tgsensor` compared to 001:

1. **A sampling engine with real execution contexts:** a periodic timer whose callback runs at `DISPATCH_LEVEL` (a real DPC), and a work item that runs at `PASSIVE_LEVEL`. The timer's DPC stands in for the DPC half of the interrupt path (ISR → DPC → work item); the ISR half needs a real interrupt (§9). Build note: 001 sets the device's callbacks to passive level, so the timer must explicitly ask to run at dispatch level.
2. **Device idle power-down:** after a few seconds without I/O, the device goes to D3 and back, so the power callbacks (`D0Exit`, `D0Entry`) actually run during tests.
3. **Fault knobs:** the catalog's code paths, armed by IOCTL or registry value, never compiled into a normal build.
4. **Trace events (optional session):** TraceLogging events at each callback, so a trace file can show the driver's last steps.

The lecture grows with the lab. Each session adds its section, using the outputs from that session's real run, and when the lab is done it's one self-contained document.

---

## 6. Sessions

The sessions are in priority order. If time runs short, **cut from the end**: what's left is still the most valuable part.

| # | Session | What happens | Scenarios | Output | Hours |
|---|---|---|---|---|---|
| S0 | **Environment check** | Kernel symbols resolve for the VM's exact build (`symchk` on `ntoskrnl.exe`). Automatic restart on; dump type = kernel memory dump; page file big enough. Kernel debugging **off** (it can suppress watchdogs). `kd.exe` installed. Test signing on. OpenSSH server + PowerShell 7 in the VM. The host can list and revert snapshots from the command line. Snapshot: `lab002-baseline` | — | `env_check.md` (10 lines) | 1–2 |
| S1 | **Finish 001** | Build 001's KMDF drivers for the first time, install, run `tgplug`/`tgfind`, swap 001's illustrative outputs for real ones | — | 001 verified | 2–3 |
| S2 | **First crashes** | Lab build v1 of `tgsensor` (fault knobs + KMDF Verifier). Crash twice. Learn the first-five-minutes routine (§7) | F04, F05 | Notes 1–2 | 2–3 |
| S3 | **Execution contexts** | Add the timer DPC and the work item. Driver Verifier with IRQL checking. The DPC watchdog | F06, F07, F08 | Notes 3–5 | 3 |
| S4 | **Hangs** | Live kernel dumps. Who waits on whom. Device idle power-down | F09, F10 | Notes 6–7 | 2–3 |
| S5 | **Automate** | Harness v1 on the controller: revert → arm → run → watch → collect → `kd` triage → results XML, for one crash, one hang and one not-working scenario | F04, F09, F02 | First unattended run | 3 |
| S6 | **Not working, no crash** | Problem codes 28/10/43, `ProblemStatus`, Kernel-PnP events, the KMDF log | F01, F02, F03 | Notes 8–10 (short) | 1.5–2 |
| S7 | **Corruption** | Use-after-remove; special pool moves the crash to the culprit | F11 | Note 11 | 2 |
| S8 | **Classify + blind triage** | Harness v2: planted infrastructure/test/flaky failures, reruns, grouping crashes by `!analyze`'s failure bucket. Then a **blind pass:** the harness arms random faults, you triage without knowing which, then compare with the ground truth | H1–H3, random | Test-pass report + 3 blind notes | 2–3 |

**Minimum path:** S0 → S5 (about 15 hours). It covers the top skill (dump triage), the rules behind most stop codes, hangs, and one working automation loop.

**Optional sessions,** after the core path:

| # | Session | What happens | Hours |
|---|---|---|---|
| S9 | **Tracing** | TraceLogging events in both drivers, captured with WPR and read next to a dump. Also look at DPC durations in WPA: a 5 ms DPC is a latency problem long before a 20 s one is a bug check | 2 |
| S10 | **Described vs discovered, on a real machine** | Group the VM's devnodes by enumerator (ACPI, PCI, USB, ROOT, SWD, TGBUS). Find the ACPI-described devices and compare with 001's PCI scan | 1.5 |
| S11 | **Crash at boot** | F12, then recovery (automatic repair, Safe Mode, snapshot revert) | 2 |
| S12 | **Pipeline** | Run the harness from a CI pipeline on a self-hosted agent (the controller becomes the agent) | 2 |

**Per-session routine:** the session's code and lecture section are written before the session. In the session: snapshot first, run, write the triage notes. At the end: one line in a progress log, and a snapshot if the state is worth keeping.

---

## 7. The triage note and the first five minutes

### 7.1 The note

Each note should be readable by someone who wasn't there.

```markdown
# F04 — <one-line title: symptom, component, build>

**Shape:** crash | watchdog | hang | not working | corruption
**Repro:** <steps>; happened k of n runs
**Expected / actual:** <one line each>
**Evidence:** <dump file>; stop code <code> = <meaning in plain words>; parameters <what each means here>;
              IRQL <n>; top of stack <module!function>; framework log / trace says <...>
**Layer and owner (guess):** <layer> → <owner>, because <evidence>
**Ruled out:** <what, and how>
**Next capture if this were still open:** <what you'd collect next>
```

### 7.2 The first five minutes of any dump

1. `!analyze -v`: the stop code, parameters, the faulting stack, and a guess at the failure bucket.
2. `k`: the stack. Whose code is on top? Is it the culprit or just where the problem was noticed?
3. `lm`: whose module is it, and are its symbols loaded? (No symbols means no names, and no triage.)
4. `!irql` and `!thread`: what context was running, and on which thread?
5. Then the commands specific to the shape:
   - Crash: `.trap` / `.cxr`, `r`, `u`
   - Watchdog: `!dpcwatchdog`, `!irp`, `!poaction`
   - Hang: `!process 0 7 <app>`, `!irp`, `!stacks`
   - Corruption: `!pool`, `!verifier`
   - Any KMDF driver: `!wdfkd.wdflogdump`, `!devstack`

On an ARM64 machine, also read the registers at the faulting instruction (`r`, then `u` around the program counter). The faulting load and the register holding the bad address are often the whole answer.

---

## 8. Done when

- **Notes:** at least 10 triage notes (core path) that someone else could act on without a conversation.
- **Blind triage:** for 3 faults the harness picked at random, you named the shape, the stop code in words, the layer and the module, in under 15 minutes each, and the ground truth agreed.
- **Harness:** it runs the core scenarios unattended in one pass, survives the crashes and reboots, and classifies every result correctly, including the three planted non-product failures (H1–H3).
- **Out loud, two minutes each:** the five failure shapes; why the controller can't be the device under test; the four result classes.

---

## 9. Deliberately left out, and where it goes

| Left out | Why not now | Where it goes |
|---|---|---|
| Real interrupts (ISR at device IRQL, MSI), DMA, IOMMU | The software bus has neither. Practicing them needs a real PCIe device, which means a new VM. In validation work these are read in dumps far more often than written | A later module: a driver for an **emulated** PCIe teaching device (QEMU's `edu` device has a BAR, MSI interrupts and DMA). It's 001's simulated PCI device, made real |
| Boot chain, UEFI, ACPI tables in depth | Mostly reading, and a VM hides the interesting parts | Optional S10 and S11 here. A full module later, paired with the Linux boot path |
| Image deployment (WIM/FFU, DISM, WinPE, driver injection) | Important in device labs, but a separate toolchain | Later. Snapshot revert stands in for re-imaging in this lab |
| Test frameworks and hardware certification kits | Large frameworks better learned with their real test content | Later. The harness here has the same parts (test code, runner, selection, results), so the shape will be familiar. The public hardware certification kit's "device fundamentals" tests (disable/enable, surprise removal, sleep with I/O) are close relatives of this lab's scenarios |
| Writing production-quality drivers | Not the goal | — The drivers here exist to fail on purpose |

---

## 10. Risks

| Risk | What it would cost | How the plan handles it |
|---|---|---|
| Kernel symbols missing for the VM's build (preview builds can be ahead of the public symbol server) | No function names: triage is blind | S0 checks with `symchk` before anything else. Fix: restore a snapshot of a build that has symbols, or install a released build; then pause updates |
| Watchdogs suppressed while a kernel debugger is attached | F08 never fires | Kernel debugging off for watchdog scenarios (S0 checks it) |
| The VM doesn't support system sleep | No `0x9F` from F10 | F10 uses device idle power-down instead. `powercfg /a` in S0 records what the VM supports |
| 001's KMDF code has never been compiled | Compile errors eat a session | S1 builds 001 first. Each 002 session adds a small, separate change |
| A crash at boot loops forever | The VM is unusable | Snapshot before every crash session. Revert from the host. F12 is optional and comes last |
| No dump written (dumps disabled, page file too small, disk full) | No evidence | S0 checks the dump settings. The harness checks that a dump exists and is newer than the scenario's start |
| Time | Lab unfinished | Priority order plus the minimum path |

---

## Sources

All checked 2026-12-20.

- Microsoft Learn: *Bug Check 0x133 DPC_WATCHDOG_VIOLATION* (parameter 1 = 0 single DPC, 1 cumulative): https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x133-dpc-watchdog-violation
- OSR community discussion on DPC watchdog limits (20 s single, 120 s cumulative, seen with `!dpcwatchdog`) and on the watchdog appearing disabled with a debugger attached: https://community.osr.com/discussion/comment/291046/ and https://community.osr.com/discussion/comment/291041/
- Microsoft Learn: *Bug Check 0x9F DRIVER_POWER_STATE_FAILURE*: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x9f--driver-power-state-failure
- Microsoft Learn: *Using KMDF Verifier* (enabled automatically by Driver Verifier's standard settings): https://learn.microsoft.com/windows-hardware/drivers/wdf/using-kmdf-verifier
- Microsoft Learn: *WDF Verification* (failures cause bug check 0x10D WDF_VIOLATION): https://learn.microsoft.com/windows-hardware/drivers/devtest/wdf-verification
- Microsoft Learn: `!wdfkd.wdflogdump` (the KMDF in-flight recorder log, usable on kernel dumps): https://learn.microsoft.com/windows-hardware/drivers/debuggercmds/-wdfkd-wdflogdump
- Microsoft Learn: *Driver Verifier options* (special pool; force IRQL checking): https://learn.microsoft.com/windows-hardware/drivers/devtest/driver-verifier-options
- Microsoft Learn: *Analyzing a kernel-mode dump file with KD* and *KD command-line options* (`-z`, `-c`): https://learn.microsoft.com/windows-hardware/drivers/debugger/analyzing-a-kernel-mode-dump-file-with-kd
- Microsoft Learn: *Task Manager live memory dump*: https://learn.microsoft.com/windows-hardware/drivers/debugger/task-manager-live-dump
- Microsoft Learn: *Code 10*, *Code 43*, and *Device Manager error messages*: https://learn.microsoft.com/windows-hardware/drivers/install/device-manager-error-messages
- Microsoft Learn: *Using Device Fundamentals tests to reproduce Device Manager problem codes*: https://learn.microsoft.com/windows-hardware/test/hlk/testref/using-device-fundamentals-tests-to-reproduce-device-manager-problem-codes
- VMware Fusion documentation: `vmrun` power and snapshot commands (`reset hard`, `revertToSnapshot`): https://docs.vmware.com/en/VMware-Fusion/13/com.vmware.fusion.using.doc/GUID-24F54E24-EFB0-4E94-8A07-2AD791F0E497.html
- QEMU documentation: *EDU device* (PCI `1234:11e8`, MMIO BAR, INTx/MSI, DMA): https://qemu.readthedocs.io/en/master/specs/edu.html
