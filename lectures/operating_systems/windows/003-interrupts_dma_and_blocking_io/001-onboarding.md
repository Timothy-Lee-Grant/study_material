2026_12_29_17_00-(Lab-003-Onboarding)

# 001: Lab 003 onboarding: what's new, how it fits, and the sessions

> **For:** Timothy · **Date:** 2026-12-29
> **Status:** built 2026-12-29, **not run yet.** The three drivers are syntax-checked against stub headers (warnings on, fault injection on and off) but not WDK-compiled. The tools compile with MinGW with zero warnings. The packet parser's 6 tests pass. Every "predicted" output below comes from `tools/touch_model.py`, a model of the drivers' logic, not from Windows.
> **Builds on:** lab 001 (the TG bus, PnP, device stacks) and lab 002 (KMDF timers, DPCs, work items, manual queues, faults, triage notes). Read this first, then the lecture [`002-interrupts_dma_and_the_device_chain.md`](002-interrupts_dma_and_the_device_chain.md).

---

## Core ideas (what this lab adds)

1. **An interrupt is a signal with a shape.** A *level* line stays asserted while the device needs service. An *edge* is a one-time transition. The shape decides what happens when a driver services the device only partly: a level line fires again, an edge line goes quiet forever.
2. **"Clearing the interrupt" means making the device stop asking:** write its acknowledge register (edu), or remove the reason it's asking (empty the touch controller's FIFO).
3. **A device behind a serial bus can't be serviced at DIRQL,** because reading it blocks. Windows runs such ISRs at PASSIVE_LEVEL, with the line masked until the ISR returns. Track A's bus models exactly that.
4. **A DPC can't block either:** it runs *at* DISPATCH_LEVEL. Blocking work belongs to PASSIVE_LEVEL (a work item, or a passive-level ISR).
5. **MMIO is the CPU reaching into the device. DMA is the device reaching into memory.** Both need addresses set up by the OS: a mapped BAR for MMIO, a device-visible ("logical") address within the device's address width for DMA.
6. **A blocking read is a request that waits in the driver,** not a thread spinning in a loop. The driver keeps a ring of data and a queue of waiting requests, and the hand-off between them must happen under one lock.
7. **A byte stream needs a parser with memory:** packets straddle reads and noise appears between them.

---

## Contents

1. [What stays the same](#1-what-stays-the-same)
2. [What's new](#2-whats-new)
3. [Two tracks, and where each runs](#3-two-tracks-and-where-each-runs)
4. [Track A in one picture](#4-track-a-in-one-picture)
5. [Track B in one picture](#5-track-b-in-one-picture)
6. [Install](#6-install)
7. [Track A sessions](#7-track-a-sessions)
8. [Track B sessions](#8-track-b-sessions)
9. [Fault catalog](#9-fault-catalog)
10. [Predicted results (from the model)](#10-predicted-results-from-the-model)
11. [Verification status](#11-verification-status)

---

## 1. What stays the same

You've spent time learning how labs 001 and 002 fit together, so lab 003 changes as little of that as possible.

| Piece | In lab 003 |
|---|---|
| `tgbus.sys`, the TG bus | **The same driver**, plus one more device model (3, the touch controller). Sensors (model 1) behave exactly as before. Same child list, same PDO queue, same `tgplug` |
| `tgsensor.sys` | Unchanged, rebuilt only because `tg_public.h` grew |
| `tg_public.h` | Sections 1–4 unchanged. Sections 5 (touch) and 6 (edu) appended |
| INF → driver store → service key → AddDevice | Same flow. The new INFs (`tgtouch.inf`, `tgedu.inf`) are copies of `tgsensor.inf` with different hardware IDs |
| Build, sign, install | Same as lab 002's lesson 1, including its two fixes (initialize pointers before use, `<Inf Include=...>` in the project) |
| KMDF patterns | Callbacks, `ExecutionLevel = Passive`, work items, manual queues (F09's parking lot, now used *on purpose*), `WdfIoTargetSend...Synchronously`, registry keys via `WdfDeviceOpenRegistryKey` |
| Triage | Same note template (`../002-device_failure_triage/triage_notes/TEMPLATE.md`), same "first five minutes" in a dump |

The bus and sensor INFs carry `DriverVer 3.0.0.0`, so installing them **replaces** lab 002's packages (same hardware IDs). To go back to lab 002, revert to its snapshot.

---

## 2. What's new

| New | Where | What you'll learn from it |
|---|---|---|
| **Model 3: touch controller** | `tgbus.c` (marked "003") | A device with a FIFO that fills in bursts, an interrupt line with a mode (level or edge), and the rule for when the line "fires" |
| **An interface between drivers** | `GUID_TGBUS_LINE_INTERFACE`: the bus offers `Connect`, `Disconnect`, `Complete` through `IRP_MN_QUERY_INTERFACE` | How one driver hands another a table of functions (real buses do this too) |
| **A passive-level ISR** | `tgtouch.c`: `TgTouchLineFired` (DISPATCH: schedule only) → `TgTouchIsr` work item (PASSIVE: blocking reads) → `Complete` | Why ISRs for I2C/SPI devices run at PASSIVE_LEVEL, and what "mask until the ISR returns" means |
| **Drain until empty** | `TgTouchIsr`'s loop | What "servicing" and "clearing" mean for a FIFO device, and why stopping early kills an edge line |
| **Packet parser** | `TgParseByte` (C) and `tools/serial_packet_parser.py` (Python, tested) | A state machine that survives split reads and noise |
| **Ring buffer + inverted call** | `TgTouchDeliverPacket`, `IOCTL_TGTOUCH_READ_PACKET` | How a blocking read is built, the lost-wakeup race, overflow policy |
| **App with timeout + cancel** | `tgtouch.exe read` | Overlapped I/O, `CancelIoEx`, and what the driver sees when the app gives up |
| **A real PCI device** | `tgedu.c` | Resources from `pci.sys`, `MmMapIoSpaceEx`, `READ/WRITE_REGISTER_ULONG`, `WdfInterruptCreate`, ISR rules at DIRQL |
| **MSI vs INTx** | `tgedu.inf` (`MSISupported` in the hardware key), `tgedu msi on|off` | Where the interrupt type comes from and how to read it from the resource flags |
| **DMA** | `WdfDmaEnablerCreate` with `AddressWidthOverride`, `WdfCommonBufferCreate` | Virtual vs physical vs device addresses, address width, "done" interrupts, ordering |

---

## 3. Two tracks, and where each runs

| | Track A: touch controller | Track B: QEMU `edu` |
|---|---|---|
| Hardware | Simulated by `tgbus.sys` | Emulated by QEMU, real to Windows: `pci.sys` finds it in config space |
| Runs on | **Any Windows VM.** Your VMware ARM64 VM from lab 002 works | **A QEMU VM only:** the Linux desktop (KVM, SVM on, Windows 10 x64), or UTM on the Mac (slow) |
| ISR | Modeled: the bus plays the kernel's part for a passive-level ISR | **Real:** the kernel calls `TgEduIsr` at DIRQL |
| What it can't show | A real interrupt controller, DIRQL, MMIO, DMA | An I2C-style blocking read, level vs edge on the *same* device |
| Start with | This one: it runs where you already are | When the QEMU VM is ready ([`hardware/README.md`](hardware/README.md)) |

---

## 4. Track A in one picture

```
 tgtouch.exe                       tgtouch.sys (FDO)                                      tgbus.sys (PDO = the "chip")
 ───────────                       ─────────────────                                      ────────────────────────────
 read ──IOCTL_TGTOUCH_READ_PACKET─► TgTouchEvtIoDeviceControl                              every 2 s: burst of 3 packets
                                     ring has a packet? ── yes ──► complete now              (sometimes 1 noise byte first)
                                     no ──► park request in WaitingReads (manual queue)     into a 64-byte FIFO
   (thread sleeps in                                                                         │ FIFO not empty
    WaitForSingleObject                                                                      ▼
    with a timeout)                 TgTouchLineFired  ◄──── callback at DISPATCH_LEVEL ──── line fires
                                     (schedule only)        (line now masked)                 level: while FIFO not empty
                                         │ WdfWorkItemEnqueue                                 edge:  on empty → not empty
                                         ▼
                                    TgTouchIsr (work item, PASSIVE)
                                     loop: IOCTL_TGBUS_INTERNAL_READ_FIFO (16 bytes) ───────► copies bytes out of the FIFO
                                           ◄───────────────────────────────────────────────── (empty FIFO = line released)
                                           parser ─► packet ─► TgTouchDeliverPacket
                                                               (a waiting request, or the ring)
                                     until a read returns 0 bytes
                                     Line.Complete ────────────────────────────────────────► unmask; level + still asserted
                                                                                               → fires again
```

---

## 5. Track B in one picture

```
 tgedu.exe                         tgedu.sys                                    edu device (QEMU)
 factorial 10 ──IOCTL──►  park request in InFlight            ┌──────────────────────────────────────────┐
                          write STATUS=0x80, FACTORIAL=10 ────►│ BAR 0 (MMIO): registers + 4 KB buffer   │
                                                               │ computes 10!                             │
                          TgEduIsr (DIRQL) ◄── INTx or MSI ────│ IRQ_STATUS |= 0x1, raise interrupt       │
                            read IRQ_STATUS (0x1): mine        │                                          │
                            write IRQ_ACK = 0x1 ──────────────►│ status cleared, INTx line lowered        │
                            queue DPC                          └──────────────────────────────────────────┘
                          TgEduDpc (DISPATCH)
                            read FACTORIAL → 3628800
                            complete the parked request  ──► "10! = 3628800"

 dma 256:  CPU fills common buffer[0..256) ─► device DMA: RAM → its buffer ─► interrupt ─► DPC starts
           DMA: its buffer → RAM [2048..) ─► interrupt ─► DPC compares the halves ─► "MATCH"
```

---

## 6. Install

**Track A** (elevated, in the folder with the built and signed packages):

```bat
pnputil /add-driver tgbus.inf /install
pnputil /add-driver tgsensor.inf /install
pnputil /add-driver tgtouch.inf /install
cd C:\lab\003\tools
tgplug in 3 3 level          & :: serial 3, model 3, level-triggered line
tgfind list                  & :: serial 3 should be OK with driver TgTouch
```

To switch a controller between level and edge, unplug it and plug it back in with the other mode: `tgplug out 3`, then `tgplug in 3 3 edge`. The mode is "firmware" information: it's fixed while the device exists.

**Track B:** add the device to the VM ([`hardware/README.md`](hardware/README.md)), boot, then `pnputil /add-driver tgedu.inf /install`. Device Manager → the device → **Resources** tab shows its memory range and its IRQ. An MSI shows as a large IRQ number such as 0xFFFFFFFE (`4294967294`).

---

## 7. Track A sessions

Every session: **predict first** (write it down), run, compare with §10, and write a triage note for every fault (the lab 002 template).

### A1: The healthy path, level line (~30 min)

```bat
tgplug in 3 3 level
tgtouch read 6
tgtouch stats
tgtouch watch 10
```

**Predict:** how many interrupts per burst? How many bytes are left in the FIFO after each one? **Expect:** 1 interrupt and 3 packets per 2-second burst, FIFO back to 0, `bytes skipped` growing by 1 every third burst (the noise byte). Read `TgTouchIsr` and say why one interrupt is enough: the loop runs until a read returns 0 bytes.

### A2: The healthy path, edge line (~15 min)

```bat
tgplug out 3
tgplug in 3 3 edge
tgtouch watch 10
```

**Expect:** the same numbers as A1. A correct driver can't tell level from edge when it always drains. **That's the point:** the line type only matters when something goes wrong.

### A3: T1, "the touchscreen stops until a hard reset" (~45 min, the core session)

```bat
tgtouch fault T1                 & :: one packet per interrupt instead of "until empty"
tgtouch watch 12                 & :: with the EDGE controller from A2
tgtouch stats
tgtouch read 3 5                 & :: times out: no packets ever arrive
tgtouch fault none
tgtouch watch 6                  & :: still dead! Fixing the driver doesn't help
tgtouch reset                    & :: "hard reset": the FIFO empties, the line is released
tgtouch watch 6                  & :: alive again
```

Then repeat on a **level** controller (`tgplug out 3`, `tgplug in 3 3 level`, `tgtouch fault T1`).

**Predict before running:** what happens to `asserted`, `fifo` and `overflow` on the edge controller? Why doesn't `fault none` fix it? Why does the level controller keep working? **Expect (§10):** edge: one interrupt, one packet, then interrupts stop, the line stays asserted, the FIFO fills to 64, overflow climbs, and only `reset` recovers. Level: 3–4 interrupts per burst, every packet delivered.

Write the triage note as if you'd never seen the code. The evidence is: interrupts stopped, line asserted, FIFO full, a reset recovers it. The lecture's §6 turns that evidence into a diagnosis.

### A4: T2, servicing without clearing (~20 min)

```bat
tgtouch fault T2
tgtouch watch 5                  & :: on a LEVEL controller
tgtouch fault none
```

**Expect:** level: `isr runs/s` in the thousands, one worker thread busy, no packets: a **soft interrupt storm**. The line is never released, so it fires again the moment each ISR returns. (With a passive-level ISR the system survives. At DIRQL the same mistake hangs the machine: that's Track B's E1.) On an edge controller, T2 just goes silent after the first interrupt.

### A5: T3, a parser without memory (~20 min)

```bat
tgtouch fault T3
tgtouch watch 10
tgtouch stats
```

**Expect:** about 2 packets per burst instead of 3, `bytes skipped` jumping by around 6 per burst, and **no** checksum errors. The packet that straddles two 16-byte reads is lost silently. Then run `python3 tools/serial_packet_parser.py` and read `test_parser_that_forgets_state_loses_split_packets`.

### A6: Overflow policy and the inverted call (~20 min)

```bat
tgtouch fault none
timeout /t 40                    & :: don't read for 40 s: 20 bursts = 60 packets into a 16-packet ring
tgtouch stats                    & :: dropped > 0, queued = 16
tgtouch read 16 1                & :: the 16 NEWEST packets come out at once (sequence numbers show the gap)
tgtouch read 1 3                 & :: now the ring is empty: this read waits for the next burst
```

Read `TgTouchDeliverPacket` and `IOCTL_TGTOUCH_READ_PACKET`. Explain why both decide "queue it or hand it over" under `RingLock`, and what would go wrong without it (the lecture's §7.4).

### A7: Why the driver "looks once" at start (~15 min)

Make an **edge** controller's line go low and stay low, then restart the driver:

```bat
tgtouch fault T2                 & :: on an EDGE controller: one interrupt, nothing drained
timeout /t 8                     & :: the FIFO fills (asserted YES, fifo 64)
tgtouch fault none
tgtouch watch 4                  & :: still dead: no new edge can happen
tgfault restart 3                & :: restart the device: tgtouch.sys stops and starts again
tgtouch watch 6
```

**Expect:** after the restart it works, because `TgTouchEvtD0Entry` queues one ISR run right after connecting, and that run empties the FIFO. Now delete that one `WdfWorkItemEnqueue` line, rebuild, and repeat: the device stays dead after the restart. An edge line that's already low never gives another edge, so a driver that only waits for interrupts waits forever.

### A8: T4, blocking at DISPATCH_LEVEL (~30 min, crashes the VM)

Take a snapshot first.

```bat
tgtouch fault T4
:: within 2 seconds: bug check
```

**Predict:** which stop code, and what's on the stack? **Expect:** `TgTouchLineFired` → `TgTouchReadFifo` → `WdfIoTargetSendInternalIoctlSynchronously` → a wait at DISPATCH_LEVEL. With KMDF Verifier on (lab 002's Verifier snapshot), expect `0x10D WDF_VIOLATION` reporting an IRQL problem. Without it, the wait itself trips the kernel (lab 002's F07 gave `0xB8`). Record what you actually get. This is the mistake of putting a blocking read in a DPC.

---

## 8. Track B sessions

### B1: What did `pci.sys` give us? (~20 min)

```bat
tgedu info
```

**Expect:** ID `0x010000ED` (version 1.0), liveness OK, BAR 0 = a 1 MB physical range, interrupt **MSI** (the INF asked for it), DMA 28 bits, and a common-buffer device address below `0x10000000`. Compare with Device Manager's Resources tab and with the driver's `PrepareHardware` trace in DebugView.

### B2: An interrupt, end to end (~20 min)

```bat
tgedu factorial 10
tgedu info                       & :: interrupts claimed: +1
```

Read `IOCTL_TGEDU_FACTORIAL` and `TgEduDpc`. Why does the driver park the request **before** writing the factorial register? (Comment in the code. Lecture §4.5.)

### B3: INTx, a level line (~20 min)

```bat
tgedu msi off
tgedu restart
tgedu info                       & :: interrupt: line, level-sensitive (PCI INTx)
tgedu factorial 8
```

**Predict:** does anything change for the user? (No. The ISR acknowledges either way.)

### B4: E1, forgetting to acknowledge (~30 min, hangs or crashes the VM: snapshot first)

```bat
tgedu fault E1
tgedu factorial 5                & :: with INTx (from B3)
```

**Expect with INTx:** the line stays asserted after the ISR returns, so the CPU re-enters the ISR forever. That's an **interrupt storm**: the VM hangs, and Windows may stop it with bug check `0xF2 HARDWARE_INTERRUPT_STORM` (parameter 1 = the ISR's address) or a watchdog (`0x133`/`0x101`). Then revert, `tgedu msi on`, restart, and repeat E1 with **MSI**: no storm (a message is sent once per event, not held). The factorial completes, but `IRQ_STATUS` is never cleared. Explain why the same bug is fatal on one interrupt type and nearly invisible on the other.

### B5: DMA (~30 min)

```bat
tgedu dma 256
tgedu dma 2048 7
tgedu fault E2
tgedu dma 256                    & :: MISMATCH at byte 0: compared before "done"
tgedu fault none
```

Read `TgEduStartDma` and stage 1 → stage 2 in `TgEduDpc`. Each stage takes the device about 100 ms. The "done" interrupt is the only safe signal that the data is there.

### B6: E3, a DMA address the device can't reach (~30 min, may corrupt the VM: snapshot first)

```bat
tgedu dmabits 32                 & :: tell Windows the device can drive 32 address bits (it can drive 28)
tgedu restart
tgedu info                       & :: is the buffer's device address above 0x0FFFFFFF now? (likely, with 6 GB of RAM)
tgedu dma 256
```

**Expect:** if the buffer landed above 256 MB, the device silently truncates the address, writes **somewhere else in guest memory**, and the round trip mismatches. QEMU logs `EDU: clamping DMA ...` in the host's `/var/log/libvirt/qemu/<vm>.log`. Whatever was at the truncated address is now corrupted, so a crash in an unrelated place may follow (lab 002's corruption lesson). Fix it: `tgedu dmabits default`, or give the device a 32-bit mask (`-device edu,dma_mask=0xffffffff`), which makes 32 the truth.

---

## 9. Fault catalog

| ID | Where | What's wrong | Shape | Lesson |
|---|---|---|---|---|
| T1 | tgtouch | One packet per interrupt, not "until empty" | Edge: dead until reset. Level: works, more interrupts | Partial service + edge = lost interrupt |
| T2 | tgtouch | ISR never drains | Level: soft storm. Edge: dead | "Servicing" must clear the cause |
| T3 | tgtouch | Parser forgets state between reads | Silent data loss | Parsers need memory across reads |
| T4 | tgtouch | Blocking read in the DISPATCH-level callback | Crash | DPCs can't block |
| E1 | tgedu | ISR doesn't write IRQ_ACK | INTx: storm (hang / `0xF2`). MSI: mostly fine | Level lines need device-side clearing |
| E2 | tgedu | Compares DMA data before "done" | Wrong data | Completion is signaled, not assumed |
| E3 | registry | DMA width wider than the device supports | Corruption | Address width is a contract |

---

## 10. Predicted results (from the model)

From `python3 tools/touch_model.py` (20 simulated seconds, one burst per 2 s, the drivers' logic step for step):

| Line | Fault | Interrupts per burst | Packets per burst | FIFO after 20 s | Asserted | Overflow bytes |
|---|---|---|---|---|---|---|
| level | none | 1 | 3 | 0 | no | 0 |
| level | T1 | 3–4 | 3 | 0 | no | 0 |
| level | T2 | storm (thousands per second) | 0 | 64 | YES | 149 |
| level | T3 | 1 | 2 | 0 | no | 0 |
| edge | none | 1 | 3 | 0 | no | 0 |
| edge | T1 | 1, then **0 forever** | 1, then 0 | 64 | YES | 142 |
| edge | T2 | 1, then 0 forever | 0 | 64 | YES | 149 |
| edge | T3 | 1 | 2 | 0 | no | 0 |

T3 totals: 20 packets out of 30, 56 bytes skipped, 0 checksum errors.

Run `python3 tools/touch_model.py edge T1 30` to see any single case second by second, and change the code to try ideas without a VM.

---

## 11. Verification status

| Part | Status |
|---|---|
| `tgbus.c`, `tgtouch.c`, `tgedu.c` | Syntax-checked with gcc against stub WDK headers, `-Wall -Wextra`, fault injection on and off: clean. **Not WDK-compiled.** Expect a few compile fixes, as in lab 002 |
| `tgplug.c`, `tgtouch.c`, `tgedu.c` (tools) | Compiled with MinGW-w64, `-Wall -Wextra`: zero warnings. Not run on Windows |
| `serial_packet_parser.py` | 6 tests pass |
| `touch_model.py` | Runs. Its rules are copied from the C code, but it's a model, not the drivers |
| QEMU edu facts | From QEMU's `docs/specs/edu.rst` and `hw/misc/edu.c` (register map, INTx/MSI behavior, 28-bit default mask, address clamping, 100 ms DMA timer) |
| Stop codes in A8 and B4 | Expected, not observed. Record the real ones |
