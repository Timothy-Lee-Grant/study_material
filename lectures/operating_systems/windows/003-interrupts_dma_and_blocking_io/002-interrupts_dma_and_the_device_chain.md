2026_12_29_18_00-(Interrupts-DMA-And-The-Device-Chain)

# 002: Interrupts, MMIO, DMA, and the device chain, from power-on to a blocking read

> **For:** Timothy · **Date:** 2026-12-29
> **Prerequisites:** none. Every structure, driver excerpt and output is shown here. Code comes from this lab (`tgbus.c`, `tgtouch.c`, `tgedu.c`, `serial_packet_parser.py`), quoted where it's used. Outputs marked **simulated** are made up to show the format. Outputs marked **from the model** come from `tools/touch_model.py`.
> **Why this lecture:** you listed a set of things you want to understand: how MMIO and DMA are actually performed and how they differ; how an interrupt reaches an ISR, and what level vs edge triggering and "clearing" an interrupt mean; how to debug an I2C touchscreen that stops working; how to design a device read that blocks, with its buffers; how drivers are found and loaded (INF, hardware IDs, GUIDs, registry); what a file system is and how storage is found at boot; where settings and logs live; and how a program becomes an executable that Windows loads. They connect into one picture, and this lecture follows it from the hardware upward.

---

## Core ideas (the answer key)

1. **The CPU and a device talk three ways.** *MMIO:* the CPU reads and writes device registers mapped into its address space. *DMA:* the device reads and writes RAM itself. *Interrupts:* the device signals "look at me". MMIO is for control, DMA for bulk data, interrupts for timing.
2. **An address means different things to different parties.** A driver uses virtual addresses, RAM and BARs live at physical addresses, and a DMA device uses *device (logical) addresses*, which Windows hands out within the device's address width.
3. **An interrupt line is level- or edge-triggered.** A level line stays asserted while the device needs service, so partial service just makes it fire again. An edge fires once, so partial service can leave the device waiting forever.
4. **"Clearing" an interrupt means making the device stop asserting it:** write its acknowledge register, or remove the condition (empty its FIFO). An unclear level line re-fires immediately: an interrupt storm.
5. **An ISR at DIRQL may not block. Neither may a DPC, which runs *at* DISPATCH_LEVEL.** Devices behind I2C or SPI need blocking reads, so Windows runs their ISRs at PASSIVE_LEVEL, with the line masked until the ISR returns.
6. **A blocking read is a request parked in the driver.** It's completed when data arrives (the inverted call). The driver's ring buffer absorbs bursts, and the decision "queue the data or hand it to a waiting reader" must happen under one lock.
7. **Drivers are found by matching IDs.** The bus reports hardware and compatible IDs, the PnP manager finds an INF in the driver store that names one, installing it writes registry keys, and the service key says which `.sys` to load. GUIDs name *classes of things* so that unrelated code can find each other.
8. **Before Windows has drivers, the firmware does:** UEFI contains its own USB, storage, graphics and FAT drivers. The boot loader uses them to read the files Windows needs, then the firmware hands over.
9. **A file system is an on-disk format plus a driver that understands it.** It isn't a function driver in the disk's device stack: it *mounts* on a volume and builds its own device object, linked by the VPB.
10. **Executables and drivers are PE files.** The loader maps their sections and resolves their imports. The PDB GUID in the file is how a debugger matches symbols.
11. **Two processes share memory through a named section object** (different virtual addresses, same physical pages), and synchronize with named kernel objects. Locks *can* cross processes when they're kernel objects.
12. **Debugging a device that stops is a walk down the chain:** are interrupts arriving? Is the line asserted? Do bus transfers succeed? Does the data reach the app? Each answer moves the fault to one layer.

---

## Contents

**Part I. Talking to hardware**
1. [Three channels between CPU and device](#1-three-channels-between-cpu-and-device)
2. [MMIO, performed: BARs, mapping, register access](#2-mmio-performed-bars-mapping-register-access)
3. [DMA, performed: device addresses, address width, buffers](#3-dma-performed-device-addresses-address-width-buffers)

**Part II. Interrupts**

4. [From a wire to an ISR](#4-from-a-wire-to-an-isr)
5. [Level vs edge, clearing, storms, lost edges](#5-level-vs-edge-clearing-storms-lost-edges)

**Part III. The two scenarios**

6. [Debugging an I2C touchscreen that stops until a hard reset](#6-debugging-an-i2c-touchscreen-that-stops-until-a-hard-reset)
7. [Designing a blocking ReadBuffer device driver](#7-designing-a-blocking-readbuffer-device-driver)
8. [The serial packet parser](#8-the-serial-packet-parser)
9. [Two processes, one piece of memory](#9-two-processes-one-piece-of-memory)

**Part IV. How it all gets loaded**

10. [Power-on to desktop: firmware, boot loader, kernel](#10-power-on-to-desktop-firmware-boot-loader-kernel)
11. [Finding and loading a driver: IDs, INF, registry, GUIDs](#11-finding-and-loading-a-driver-ids-inf-registry-guids)
12. [Storage and file systems](#12-storage-and-file-systems)
13. [From source code to a running program](#13-from-source-code-to-a-running-program)
14. [Where settings come from](#14-where-settings-come-from)
15. [Logs: where the evidence is](#15-logs-where-the-evidence-is)

**Wrap-up**

16. [Misconceptions](#16-misconceptions)
17. [Self-check](#17-self-check)
18. [Sources](#sources)

---

# Part I. Talking to hardware

## 1. Three channels between CPU and device

| Channel | Who starts it | What moves | Typical use | In this lab |
|---|---|---|---|---|
| **Port I/O** (x86 only) | CPU, with special `IN`/`OUT` instructions | One register value | Legacy devices | — |
| **MMIO** (memory-mapped I/O) | CPU, with ordinary load/store instructions to special addresses | One register value per access | Control and status: "start", "what happened?" | edu's registers (Track B) |
| **DMA** (direct memory access) | **The device**, after the CPU tells it where | Blocks of bytes, RAM ↔ device | Bulk data: disk sectors, network packets, frames | edu's DMA engine (Track B) |
| **Interrupt** | **The device** | A signal, no data | "I finished" / "I have data" | Both tracks |
| **Serial bus transfer** (I2C, SPI, UART) | CPU, through a bus controller driver | A few bytes, slowly, **blocking** | Sensors, touch controllers, small chips | The touch controller's FIFO (Track A) |

The pattern almost every device follows: **MMIO to command, DMA to move data, an interrupt to say "done".** Track B's DMA round trip is exactly that:

```c
// tgedu.c — command (MMIO), the device then moves the data (DMA), then signals (interrupt)
static VOID TgEduStartDma(PTGEDU_CONTEXT ctx, ULONG Source, ULONG Destination, ULONG Command)
{
    EduWrite(ctx, EDU_REG_DMA_SRC,   Source);                       // MMIO: where from
    EduWrite(ctx, EDU_REG_DMA_DST,   Destination);                  // MMIO: where to
    EduWrite(ctx, EDU_REG_DMA_COUNT, ctx->DmaLength);               // MMIO: how much
    EduWrite(ctx, EDU_REG_DMA_CMD,   Command | EDU_DMA_CMD_START);  // MMIO: go (last: this starts it)
}
// ...about 100 ms later the device raises interrupt 0x100 → TgEduIsr → TgEduDpc
```

---

## 2. MMIO, performed: BARs, mapping, register access

### 2.1 Where the device's registers come from

A PCI device's configuration space (lab 001's simulation) contains **Base Address Registers (BARs)**. At boot, the firmware or `pci.sys` *sizes* each BAR (writes all ones, reads back which bits stuck) and assigns it a range of **physical addresses**. From then on, the PCI host bridge routes any CPU access to that range to the device instead of to RAM.

```
 physical address space                       what answers
 ┌──────────────────────────────┐
 │ 0x0000_0000 ... RAM          │ ◄── memory controller
 │ ...                          │
 │ 0xFE00_0000 ... BAR 0 (1 MB) │ ◄── the edu device (the PCI bridge forwards these accesses)
 │ ...                          │
 └──────────────────────────────┘
```

`pci.sys` reports that range to the PnP manager as the device's **memory resource**. The function driver receives it in `EvtDevicePrepareHardware`, in two lists: *raw* (as the bus sees it) and *translated* (as the CPU sees it). Drivers use the translated one.

### 2.2 Mapping it

The CPU executes with virtual addresses, so the driver asks the memory manager for a virtual mapping of that physical range:

```c
// tgedu.c — TgEduEvtPrepareHardware
case CmResourceTypeMemory:
    if (ctx->Regs == NULL) {
        ctx->BarPhysical = d->u.Memory.Start;
        ctx->RegsLength  = d->u.Memory.Length;
        ctx->Regs = (PUCHAR)MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length,
                                           PAGE_READWRITE | PAGE_NOCACHE);
    }
    break;
```

**`PAGE_NOCACHE` matters.** RAM can be cached, because reading the same address twice gives the same answer. A device register can't be: reading `IRQ_STATUS` twice can give two answers (the device changed it), writing `DMA_CMD` has a *side effect*, and a cached write might sit in the CPU's cache and never reach the device. Register mappings are uncached.

### 2.3 Accessing it

```c
static ULONG EduRead(PTGEDU_CONTEXT ctx, ULONG Offset)
{   return READ_REGISTER_ULONG((volatile ULONG *)(ctx->Regs + Offset)); }
static VOID EduWrite(PTGEDU_CONTEXT ctx, ULONG Offset, ULONG Value)
{   WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->Regs + Offset), Value); }
```

What `READ_REGISTER_ULONG` gives that a plain `*p` doesn't:

| Guarantee | Why it matters |
|---|---|
| **Exactly one access of exactly this size** | The compiler won't merge, split, repeat or remove it. edu requires 32-bit accesses below offset 0x80 |
| **A barrier** | Accesses reach the device in program order. "Write DMA_SRC, DST, COUNT, then CMD" must arrive in that order, or the device starts with a stale address |

**One more ordering fact: PCIe writes are posted.** The CPU doesn't wait for a write to reach the device. A *read* from the same device forces earlier writes to arrive first. That's why drivers sometimes read a register back right after writing it (for example, after acknowledging an interrupt) when they need the write to have taken effect *now*.

### 2.4 MMIO in one sentence

**MMIO is the CPU reaching into the device:** a load or store, uncached and ordered, to a physical address range that the PCI fabric routes to the device's registers.

---

## 3. DMA, performed: device addresses, address width, buffers

### 3.1 Why DMA exists

Copying 4 KB through MMIO would take a thousand 32-bit register accesses, each a full bus round trip, with the CPU doing nothing else. With DMA, the CPU writes four registers and goes on with other work. The device's DMA engine moves the bytes and interrupts when it's done.

### 3.2 Three kinds of address

```
 driver code ── virtual ──► MMU ── physical ──► RAM
                                       ▲
 device ── device ("logical") address ─┘ through the DMA adapter / IOMMU (if any)
```

| Address | Who uses it | Where it comes from |
|---|---|---|
| Virtual | The CPU, in the driver's code | `WdfCommonBufferGetAlignedVirtualAddress` |
| Physical | RAM's real location | The memory manager. **Not** what you give a device |
| **Device (logical)** | **The device's DMA engine** | `WdfCommonBufferGetAlignedLogicalAddress`, through the DMA adapter |

On a simple PC with no IOMMU, the logical address often *equals* the physical address. On a system with an IOMMU (DMA remapping), it doesn't: the IOMMU translates device addresses and blocks devices from memory they weren't given. A driver must always use what the DMA APIs return, never `MmGetPhysicalAddress`.

### 3.3 Address width: a contract

The edu device has 28 address bits by default: it can reach only the low 256 MB. If it's given a higher address, QEMU *truncates* it (`addr & dma_mask`) and the DMA lands somewhere else. So the driver must declare the width:

```c
// tgedu.c — TgEduEvtPrepareHardware
ctx->DmaBits = TgEduReadDmaBits(Device);                 // registry, default 28
WDF_DMA_ENABLER_CONFIG_INIT(&dmaConfig, WdfDmaProfilePacket, EDU_DMA_BUFFER_SIZE);
dmaConfig.AddressWidthOverride = ctx->DmaBits;           // KMDF 1.11+, Windows 8+; <= 32 for this profile
status = WdfDmaEnablerCreate(Device, &dmaConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->DmaEnabler);
```

Windows then allocates DMA buffers the device can reach, or bounces the data through such buffers. **Declare more bits than the device has (lab fault E3), and the device writes to the wrong place: memory corruption that crashes something unrelated.** That's the same "victim, not culprit" pattern as lab 002's F11.

### 3.4 Common buffer vs per-transfer buffers

| | Common buffer | Packet / scatter-gather transfer |
|---|---|---|
| Lifetime | Allocated once (at start), used for the device's lifetime | Set up per request, around the caller's own buffer |
| Typical use | Descriptor rings, small fixed buffers, both sides read and write it | Bulk data: a 1 MB disk read straight into the app's buffer |
| KMDF | `WdfCommonBufferCreate` | `WdfDmaTransactionCreate` + `Initialize` + `Execute` |
| This lab | Yes: 4 KB, halves for "sent" and "received" | No (one model is enough to learn) |

### 3.5 Ordering and "done"

```c
for (i = 0; i < length; i++) ctx->CommonVa[i] = (UCHAR)(seed * 31 + i * 7 + (i >> 8));
RtlZeroMemory(ctx->CommonVa + TGEDU_HALF, length);
KeMemoryBarrier();                        // the buffer contents are written before the device starts
...
TgEduStartDma(ctx, ctx->CommonDevice.LowPart, EDU_DMA_BUFFER, EDU_DMA_CMD_IRQ);
```

The CPU's writes to the buffer must be visible before the device starts reading. Afterwards, the driver must not read the result until the device says it's done. Lab fault E2 compares right after starting and reads zeros: **completion is signaled, not assumed.** (On x86 and most ARM64 server platforms, device DMA is cache-coherent. On platforms where it isn't, the DMA APIs also flush or invalidate caches. That's another reason to use them.)

### 3.6 MMIO vs DMA

| | MMIO | DMA |
|---|---|---|
| Who moves the data | The CPU, one register at a time | The device, in blocks |
| Address used | Physical range (BAR), mapped to virtual for the CPU | Device address in RAM, within the device's width |
| Setup | `MmMapIoSpaceEx` on the BAR | DMA enabler + buffer (common or per transfer) |
| Cost | A bus round trip per access, CPU busy | A few register writes, then the CPU is free |
| Typical failure | Wrong offset or size, a missing barrier, cached mapping | Wrong address or width (corruption), reading before "done" |

---

# Part II. Interrupts

## 4. From a wire to an ISR

### 4.1 The path

```
 device ──► interrupt line or message ──► interrupt controller ──► CPU ──► kernel ──► your ISR
            (INTx pin, GPIO pin,          (IOAPIC/APIC on x86,       │        (trap handler:
             or an MSI memory write)       GIC on ARM64,              │         IDT entry → vector →
                                           GPIO controller for        │         list of ISRs)
                                           GPIO pins)                 ▼
                                                                  stops what it's doing, raises
                                                                  IRQL to the interrupt's DIRQL
```

| Kind | How it signals | Shared? | Shape |
|---|---|---|---|
| **PCI INTx** | A wire per device function (A–D), routed through the interrupt controller | Often | **Level**, active low |
| **MSI / MSI-X** | The device *writes a message* (a value to a special address). The write itself is the interrupt | Never | Edge-like: one message per event, nothing held |
| **GPIO interrupt** | A device's interrupt pin wired to a GPIO controller pin, which interrupts the CPU | Rarely | **Configured:** level or edge, high or low, as the platform firmware describes |

### 4.2 Connecting an ISR (KMDF)

```c
// tgedu.c — TgEduEvtDeviceAdd
WDF_INTERRUPT_CONFIG_INIT(&interruptConfig, TgEduIsr, TgEduDpc);
status = WdfInterruptCreate(device, &interruptConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
```

That's all a KMDF driver writes. When the device starts, KMDF takes the **interrupt resource** from the resource list and connects the ISR to that vector (`IoConnectInterruptEx` underneath). When the device stops, KMDF disconnects it.

### 4.3 What an ISR must do, and nothing more

```c
// tgedu.c — runs at DIRQL: this CPU accepts no interrupt of this level or lower until it returns
BOOLEAN TgEduIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    PTGEDU_CONTEXT ctx = TgEduGetContext(WdfInterruptGetDevice(Interrupt));
    ULONG status = EduRead(ctx, EDU_REG_IRQ_STATUS);           // 1. is it mine?
    if (status == 0) {
        InterlockedIncrement(&ctx->NotOurs);
        return FALSE;                                          //    no: let the next ISR on this line look
    }
    EduWrite(ctx, EDU_REG_IRQ_ACK, status);                    // 2. make the device stop asserting
    InterlockedOr(&ctx->PendingStatus, (LONG)status);          // 3. remember what happened
    InterlockedIncrement(&ctx->Interrupts);
    WdfInterruptQueueDpcForIsr(Interrupt);                     // 4. everything else: later
    return TRUE;
}
```

| Step | Why |
|---|---|
| 1. Check "is it mine?" | On a shared INTx line, every device's ISR is called. Returning `TRUE` for someone else's interrupt steals it, and their line stays asserted |
| 2. Acknowledge at the device | For a **level** line, this is what releases the line. Without it, the CPU re-enters the ISR the moment it returns (§5.3) |
| 3. Save state | The DPC needs to know what happened. The ISR runs at a higher IRQL than the DPC, so they share data through interlocked operations (or `WdfInterruptAcquireLock`) |
| 4. Queue the DPC | At DIRQL nothing may wait, allocate, touch pageable memory, or take long. Other interrupts of this level and lower are blocked on this CPU while the ISR runs |

### 4.4 The DPC, and why it can't block either

```c
// tgedu.c — DISPATCH_LEVEL: device interrupts are enabled again; the scheduler is not
VOID TgEduDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
    LONG bits = InterlockedExchange(&ctx->PendingStatus, 0);
    if ((bits & EDU_IRQ_FACT) && ctx->Op == TGEDU_OP_FACTORIAL) {
        ULONG result = EduRead(ctx, EDU_REG_FACTORIAL);
        ... WdfIoQueueRetrieveNextRequest(ctx->InFlight, &request) ... complete it ...
    }
    ...
}
```

A DPC runs **at** DISPATCH_LEVEL, the level the scheduler itself runs at, so it can't wait for anything (lab 002, F07: `0xB8`). The full ladder:

| Code | IRQL | May block? | Use for |
|---|---|---|---|
| ISR | DIRQL | No | Acknowledge, save state, queue a DPC |
| DPC | DISPATCH | **No** | Non-blocking follow-up: read results over MMIO, start the next DMA stage, complete requests |
| Work item / passive-level ISR | PASSIVE | **Yes** | Anything that waits: bus transfers to I2C/SPI devices, synchronous I/O, waiting on events |

> **A correction for the design question in §7:** a "DSP" there was a **DPC**, a *Deferred Procedure Call*. It doesn't run *below* DISPATCH_LEVEL: it runs *at* DISPATCH_LEVEL. So a blocking `ReadByte()` can't go in a DPC. It needs PASSIVE_LEVEL: a work item, or (on Windows 8 and later) a passive-level ISR.

### 4.5 Ordering: park the request before starting the device

```c
// tgedu.c — IOCTL_TGEDU_FACTORIAL
ctx->Op = TGEDU_OP_FACTORIAL;
status = WdfRequestForwardToIoQueue(Request, ctx->InFlight);  // 1. park the request
if (!NT_SUCCESS(status)) { ctx->Op = TGEDU_OP_NONE; break; }
EduWrite(ctx, EDU_REG_STATUS, EDU_STATUS_IRQ_FACT);           // 2. then start the device
EduWrite(ctx, EDU_REG_FACTORIAL, n);
return;
```

Swap steps 1 and 2, and on a fast device the interrupt and DPC can run *before* the request is parked. The DPC finds no request, throws the result away, and the request then waits forever. That's a **lost wakeup**: the same family as F09 and F10, and the reason §7.4 has a lock.

### 4.6 Passive-level ISRs: for devices you can't read at DIRQL

An I2C touch controller's registers aren't memory-mapped. Reading them means sending an I2C transfer through the I2C controller's driver and **waiting** for it. That's impossible at DIRQL. Windows (8 and later) solves this with **passive-level interrupt handling**:

```c
WDF_INTERRUPT_CONFIG_INIT(&config, OnInterruptIsr, NULL);
config.PassiveHandling = TRUE;          // the ISR runs at PASSIVE_LEVEL
```

What the kernel does for such an interrupt:

| Line type | Kernel's trap handler (DIRQL) | Then |
|---|---|---|
| **Level** | **Masks** the line at the GPIO pin, schedules the ISR at PASSIVE_LEVEL | The ISR does blocking reads until the device releases the line. When the ISR returns, the kernel **unmasks** the pin. Still asserted? It fires again |
| **Edge** | **Clears** the latched edge at the GPIO pin, schedules the ISR | One ISR run per edge. An edge that arrives during the ISR is latched and fires afterwards |

**Track A's bus does exactly this.** `TgTouchLineFired` is called at DISPATCH and only schedules. `TgTouchIsr` runs at PASSIVE and drains. `Line.Complete` is the "ISR returned, unmask":

```c
// tgbus.c — TgLineComplete: "the ISR returned"
ctx->InService = FALSE;                                   // unmask
if (ctx->LineMode == TG_LINE_LEVEL_LOW) {
    deliver = TgTouchDecideLocked(ctx, FALSE);            // still asserted? fires again at once
} else if (ctx->PendingEdge && ctx->Connected) {
    ctx->PendingEdge = FALSE;                             // an edge latched during the ISR
    ctx->InService   = TRUE;
    ctx->Stats.Deliveries++;
    deliver = TRUE;
}
```

On Linux, the same idea is a **threaded IRQ** with `IRQF_ONESHOT`: the line stays masked until the threaded handler finishes.

### 4.7 How to find out what kind of interrupt a device has

This is the "how would you figure out the interrupt type?" question. The answer comes from different places depending on the layer you're looking at:

| Where | What you see | Example |
|---|---|---|
| **Platform firmware (ACPI)** | The device's `_CRS` resources in the DSDT/SSDT tables | `GpioInt(Level, ActiveLow, Exclusive, PullUp, 0, "\\_SB.GPI0") {0x0012}`, or `Interrupt(ResourceConsumer, Edge, ActiveHigh, Exclusive) {...}` |
| **The resource the driver receives** | `CM_PARTIAL_RESOURCE_DESCRIPTOR.Flags` of the interrupt resource | `CM_RESOURCE_INTERRUPT_LATCHED` = edge, absent = level, `CM_RESOURCE_INTERRUPT_MESSAGE` = MSI (`tgedu.c` reads exactly these) |
| **The device's datasheet** | "INT is an open-drain, active-low output, asserted while data is available" (that's level) | The source of truth the firmware *should* match |
| **Device Manager** | Resources tab: IRQ number. MSI shows as a large number like `4294967294` | Quick check, no tools |
| **The debugger** | `!idt` (ISRs per vector), `!wdfkd.wdfinterrupt` (a KMDF interrupt object's state), the device's resource list | In a dump or live |
| **Linux** | `/proc/interrupts`: per-IRQ counts, and the type (`IO-APIC ... fasteoi` is level, `... edge` is edge) | Your `dmesg` instinct, one file further |

```c
// tgedu.c — reading the shape from the resource
if (d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE) {
    ctx->InterruptKind = TGEDU_INTERRUPT_MESSAGE;                   // MSI: a memory write
} else {
    ctx->InterruptKind = (d->Flags & CM_RESOURCE_INTERRUPT_LATCHED)
                         ? TGEDU_INTERRUPT_LINE_LATCHED                 // edge
                         : TGEDU_INTERRUPT_LINE_LEVEL;                  // level (PCI INTx)
}
```

**A classic bring-up bug:** the firmware says *edge* but the device behaves *level* (or the reverse). Everything works in light use and fails under load: the exact shape of §6.

---

## 5. Level vs edge, clearing, storms, lost edges

### 5.1 The two shapes on a wire

An active-low line (common for I2C interrupt pins: open drain, pulled up, the device pulls it low):

```
 FIFO count     0   0   3   3   1   0   0   2   0
 LEVEL line   ‾‾‾‾‾‾‾‾\_____________/‾‾‾‾‾\_____/‾‾‾   low (asserted) for as long as there's data
 EDGE (falling)        ↓                  ↓            one event each time 0 → not 0
```

### 5.2 What "clearing" means

**Clearing = making the device stop asking.** That depends on the device:

| Device | How it's cleared |
|---|---|
| edu | Write the bits to `IRQ_ACK` (0x64). When `IRQ_STATUS` reaches 0, the device lowers INTx |
| Touch controller (Track A), and HID-over-I2C devices generally | Read out the data until there's none: an empty FIFO *is* the deasserted line |
| Many SoC peripherals | Write 1 to the bit in an interrupt-status register ("write 1 to clear") |
| GPIO edge | The *controller* latched the edge, so it's cleared there (the kernel does this for passive-level ISRs) |

### 5.3 Level: forgiving, until it storms

| Situation | Level line |
|---|---|
| ISR services *part* of the work | Still asserted → fires again → the rest gets serviced. **Nothing lost** (T1 on a level controller: 3–4 interrupts per burst, every packet delivered) |
| ISR never clears the condition | Fires again **immediately and forever**: an **interrupt storm**. At DIRQL, the CPU never gets out of interrupt handling: a hang, which Windows may turn into `0xF2 HARDWARE_INTERRUPT_STORM` (edu E1 with INTx). With a passive-level ISR: a thread at 100 % running the ISR thousands of times a second (T2 on a level controller) |
| Two devices share the line | Works: the line is asserted while *either* asserts, and each ISR checks "is it mine?" |

Microsoft's description of the storm bug check lists the causes: a device that doesn't release its line after being told to, a driver that doesn't tell its device to release it because it doesn't believe the interrupt was its own, and edge- and level-triggered devices sharing a line.

### 5.4 Edge: efficient, until an edge is lost

| Situation | Edge line |
|---|---|
| ISR services part of the work | Data left over → the line stays low → **no new edge, ever**. The device waits for service, and the host waits for an interrupt. **Dead until something empties it: a reset** (T1 on an edge controller) |
| Data arrives while the ISR runs | The controller latches **one** pending edge, so it's serviced afterwards. Two arrivals during one ISR still make one edge, which is why the ISR must drain *everything*, not "one item per interrupt" |
| Driver starts while data is already pending | The line is already low, so no edge comes. The driver must **look once at start** (`TgTouchEvtD0Entry` does) |
| Sharing | Unsafe: one device's edge can hide another's |

**The rule that makes edge lines safe: on every interrupt, service until the device has nothing more.** Then every new piece of data produces a new edge.

From the model, an edge controller with T1:

```
=== line EDGE, fault T1 ===                     (from the model: tools/touch_model.py)
  t(s)  interrupts  packets  fifo  asserted  overflow
     2           1        1    14       YES         0
     4           0        0    35       YES         0
     6           0        0    57       YES         0
     8           0        0    64       YES        14
    10           0        0    64       YES        35
```

One interrupt, one packet, then silence: the line stuck low, the FIFO full, bytes falling on the floor. That table is the symptom in §6.

---

# Part III. The two scenarios

## 6. Debugging an I2C touchscreen that stops until a hard reset

**The scenario:** a laptop's touchscreen works, then stops after some time and stays dead until a hard reset (power cycle). What's the chain, and how do you find the broken link?

### 6.1 The chain, on a typical Windows device

```
 finger
   │
 touch controller IC ── I2C bus (SDA/SCL) ─────────► I2C controller (in the SoC)      driver: I2C controller driver (SpbCx)
   │  holds an input report;                         memory-mapped, DMA maybe
   │  INT pin low while it has reports
   └── INT wire ────────────────────────────────────► GPIO controller pin               driver: GPIO controller driver (GpioClx)
                                                         │ interrupt to the CPU
                                                         ▼
 ACPI (firmware) describes the device:                kernel: masks the pin, schedules a passive-level ISR
   _HID (vendor ID), _CID "PNP0C50" (HID over I2C),
   I2cSerialBusV2(address, speed, controller),        hidi2c.sys  (in-box HID-over-I2C driver, matched by PNP0C50)
   GpioInt(Level, ActiveLow, ..., pin)                  passive ISR: I2C read of the input report (blocking),
                                                         until INT is released; then returns (unmask)
                                                         │ HID input report
                                                         ▼
                                                      HID class driver ─► touch/pointer input stack ─► window manager ─► app
```

It's the same chain as Track A: chip with data, a line, a passive ISR doing blocking bus reads until the line is released, a buffer, delivery upward. The HID-over-I2C protocol works like the level line in §5: the device holds INT asserted while it has input reports, and releases it when the host has read them.

### 6.2 What "stays dead until a hard reset" already tells you

| Observation | What it suggests |
|---|---|
| Works at first | Enumeration, driver load, resources and basic protocol are fine. Rules out INF, ID and install problems |
| Fails **after some time** | Something accumulates or a rare event happens: a race, an overflow, a missed edge under load, a power transition, a firmware fault |
| **Doesn't recover by itself** | The failure leaves *state stuck*: a line held low, a bus held low, a device firmware hang, a driver waiting forever |
| **A hard reset fixes it** | The stuck state lives in the **device, its line or its bus**, or the reset path reinitializes what the driver can't. Then ask: does a *driver restart* (`pnputil /restart-device`, or disable/enable) also fix it? If yes, the state is reachable from the OS side (driver or its init sequence). If only a power cycle helps, it's in the hardware or its firmware |

### 6.3 Hypotheses, each with the evidence that separates it

| # | Hypothesis | Mechanism | Evidence for it | Evidence against it |
|---|---|---|---|---|
| H1 | **Missed edge** | Interrupt configured edge (firmware) but the device needs level semantics, or the ISR stops before draining → line stays low, no new edge | Interrupt count **stops**. INT measured **low** (logic analyzer, or GPIO state). A driver restart that does an initial read revives it | Interrupts still arriving |
| H2 | **Interrupt storm, OS masks it** | Level line stuck asserted (device or driver not clearing). Interrupts at a huge rate, then the line is disabled | Interrupt count **spikes**, then stops. CPU time in the ISR thread. Event log entries | Normal interrupt rate before failure |
| H3 | **I2C bus hang** | A transfer interrupted mid-byte (reset, power glitch). A device holds SDA low, so every later transfer times out | I2C errors and timeouts in the driver's trace. SDA low on the analyzer. Other devices on the same bus also fail | Transfers still succeed |
| H4 | **Controller firmware hang** | The touch IC's own firmware crashed or wedged. It stops producing reports and may stop answering I2C | Transfers NACK or return garbage. INT never asserts on touch. Only a power cycle helps | Device answers I2C normally |
| H5 | **Power management** | Device idled to low power and wasn't woken, or a resume sequence missed a step | Correlation with idle time, sleep/resume, screen off. Power transitions in traces | Fails during continuous use |
| H6 | **Driver lost wakeup** | Data read correctly but a request is stuck or never completed (lab 002's F09) | Interrupts **and** I2C reads continue, but nothing reaches the app. A waiting request found in a live dump | Interrupt count stopped |
| H7 | **Overflow in the device** | Host too slow during bursts. The device's FIFO overflows into a state its firmware doesn't recover from | Correlates with fast multi-finger input. Device overflow or status bits | Fails at rest |

### 6.4 The walk: four questions, in order

```
 1. Are interrupts still arriving?            (driver counters, ETW interrupt events, !idt counts, /proc/interrupts on Linux)
      no  → 2.    yes → 3.
 2. What is the line doing?                   (logic analyzer on INT; GPIO controller state)
      held asserted → H1 (missed edge) or H2 (storm masked)    → check the configured trigger vs the datasheet
      idle          → H4 (device not producing), H5 (asleep), or the line was disconnected/masked
 3. Do bus transfers succeed?                 (driver/SPB traces, analyzer on SDA/SCL)
      no  → H3 (bus hung) or H4 (device hung)
      yes → 4.
 4. Does the data reach the app?              (HID/input traces, a live dump: waiting requests)
      no  → H6 (driver or stack lost wakeup)
```

Each answer moves the fault to one layer: the device, the line and controller, the bus, the driver, or the stack above. That's the routing skill from lab 002, applied to a device that isn't crashing.

### 6.5 The lab reproduces H1, and shows the evidence

On an **edge** controller with fault T1 (one packet per interrupt):

```
C:\lab\003\tools> tgtouch stats                                     (simulated; numbers from the model)
driver: interrupts 1  isr runs 2  fifo reads 2  bytes read 7
        packets ok 1  checksum errors 0  bytes skipped 0  dropped 0  queued 0
device: line EDGE (falling)  asserted YES  fifo 64/64  in service no
        produced 213  overflow 142  edges 1  deliveries 1
fault:  T1 read one packet per interrupt
```

**Reading it like a field report:**
- `interrupts 1` and it never grows: question 1 answered, interrupts stopped.
- `asserted YES` with `fifo 64/64`: question 2 answered, the line is held, and the device has data it can't deliver.
- `overflow 142`: the device is dropping new data, so the user's touches are lost *inside the device*.
- `edges 1`: only one edge ever happened. Every burst since then landed on a non-empty FIFO.
- `isr runs 2` but `interrupts 1`: one run was the initial look at start.

`tgtouch fault none` (fixing the driver) changes nothing, because no new edge will ever come. `tgtouch reset` empties the FIFO, the line rises, the next burst makes an edge, and it works again: **"stays dead until a hard reset."**

The fix, in priority order:
1. **Drain until empty** on every interrupt (the correct `TgTouchIsr` loop).
2. **Configure the trigger to match the device:** level for a device whose line means "data available".
3. **Look once at start and after resume:** read until empty even without an interrupt.
4. **Add a watchdog:** if the line is asserted but no interrupt has arrived for a while, read anyway, and log it as a bug.

---

## 7. Designing a blocking ReadBuffer device driver

**The scenario:** an external device has a 64-entry queue and signals the computer by pulling an interrupt line low. `ReadBuffer()` (or `ReadByte()`) is **blocking**. The device sends in bursts. Design the hardware connection and the software path to a GUI, with the buffers.

### 7.1 The hardware side

| Decision | Choice | Why |
|---|---|---|
| Line meaning | **Low while the queue is non-empty** (level, active low) | Data can't be stranded: if the host leaves anything behind, the line stays low and fires again |
| Not shared | Given | Then "is it mine?" is trivial, but the ISR still checks |
| Overflow | The device must define it: drop newest, drop oldest, or set a flag | The host must be able to *detect* loss (a counter or flag), whichever policy is chosen |
| Burst size vs queue depth | Queue (64) must hold a whole burst plus whatever arrives during the host's worst-case service latency | The device's queue is the buffer that covers interrupt latency |

### 7.2 The key consequence of "blocking"

**If reading the device blocks, the device isn't memory-mapped:** it's behind a bus (I2C, SPI, UART, USB). So the read can't be done in the ISR (DIRQL) **or** the DPC (DISPATCH_LEVEL). It has to happen at PASSIVE_LEVEL.

### 7.3 The software path

```
 device: queue non-empty → INT low
        │
        ▼
 ┌─ kernel / ISR (Windows: passive-level ISR; kernel masks the level line first) ───────────────────┐
 │  loop:  ReadBuffer()  ← blocking bus transfer, fine at PASSIVE_LEVEL                            │
 │         parse bytes → packets  (state machine, §8)                                              │
 │         deliver each packet → (a waiting request) or (the driver's ring buffer)                 │
 │  until the device's queue is empty  → INT goes high on its own (that IS the clear)              │
 │  return → kernel unmasks the line                                                               │
 └─────────────────────────────────────────────────────────────────────────────────────────────────┘
        │                                       ring buffer (e.g. 16–256 packets), overflow counted
        ▼
 ┌─ I/O manager ─────────────────────────────────────────────────────────────────────────────────────┐
 │  the GUI's reader thread has IOCTL_READ_PACKET pending (or several, to avoid gaps)               │
 │  driver completes one per packet  → the I/O manager copies the packet into the app's buffer      │
 └───────────────────────────────────────────────────────────────────────────────────────────────────┘
        │
        ▼
 GUI: reader thread (or overlapped I/O + completion) → posts to the UI thread → draw
      the UI thread never blocks on the device
```

Without passive-level ISR support (older Windows, or the classic answer), you get the same behavior in three stages: the **ISR** (DIRQL) masks the device's interrupt and queues a **DPC**, the DPC queues a **work item** (because it can't block either), and the work item drains, then unmasks. Passive-level ISRs simply let the kernel do the masking and scheduling for you.

### 7.4 The buffers, and the lock that keeps them honest

```c
// tgtouch.c — a finished packet: hand it to a waiting reader, or keep it in the ring
WdfSpinLockAcquire(ctx->RingLock);
if (ctx->RingCount == 0)
    status = WdfIoQueueRetrieveNextRequest(ctx->WaitingReads, &waiting);
if (!NT_SUCCESS(status)) {
    waiting = NULL;
    if (ctx->RingCount == TG_RING_PACKETS) {                 // full: drop the OLDEST
        ctx->RingHead = (ctx->RingHead + 1) % TG_RING_PACKETS;
        ctx->RingCount--;
        TG_COUNT(PacketsDropped);
    }
    ctx->Ring[(ctx->RingHead + ctx->RingCount) % TG_RING_PACKETS] = *Packet;
    ctx->RingCount++;
}
WdfSpinLockRelease(ctx->RingLock);
if (waiting != NULL) TgTouchCompleteRead(waiting, Packet);  // never complete under a lock
```

```c
// tgtouch.c — a read: take a packet, or park the request
WdfSpinLockAcquire(ctx->RingLock);
if (ctx->RingCount > 0) { packet = ctx->Ring[ctx->RingHead]; ...; have = TRUE; }
else                    status = WdfRequestForwardToIoQueue(Request, ctx->WaitingReads);
WdfSpinLockRelease(ctx->RingLock);
```

**Why both decisions happen under the same lock:** without it, this interleaving loses a packet's wakeup:

```
 reader (IOCTL)                         ISR (packet arrives)
 sees ring empty
                                        finds no waiting request → puts packet in ring
 parks itself in WaitingReads
 ... sleeps, while a packet sits in the ring
```

With the lock, "check the ring" and "park" are one step, so the ISR either sees the parked request or the reader sees the packet. (Lab 002's deadlock lecture covers what goes wrong in the other direction: holding locks while waiting.)

| Buffer | Lives in | Absorbs | Sized by | When full |
|---|---|---|---|---|
| Device queue (64) | The device | Interrupt latency: from INT low until the ISR reads | Burst size + data rate × worst-case service latency | Device policy, ideally with a flag |
| Driver ring | Kernel memory | The app's scheduling latency | Packets per second × how long the app may not read | Driver policy: for touch, drop **oldest** (the latest position matters) and count it |
| Pending requests | Driver's manual queue | Nothing: they wait for data | One or a few per reader | — |
| App buffers | The app | UI work | — | The app's choice |

### 7.5 Refining the answer to the design question

| What was said | Refined |
|---|---|
| The device holds the line low while the queue has data; the line isn't shared | ✅ Level, active low. This is what makes partial service safe |
| Raised overflow: drop old or refuse new? | ✅ Good instinct. Add: make loss **observable** (a counter or flag), and size the queue for burst + latency |
| ISR exits fast, creates a "DSP" | The **DPC** (Deferred Procedure Call). ✅ The ISR must exit fast |
| The DPC calls the blocking `ReadByte()` until the queue is empty, because "we need to be below DISPATCH_LEVEL" | ❌ The DPC runs **at** DISPATCH_LEVEL, so it can't block. The blocking reads belong in a **passive-level ISR** or a **work item**. The *reasoning* (blocking needs below DISPATCH, where the scheduler can switch threads) was exactly right. Only the placement was off |
| Read until the queue is empty | ✅ Exactly right, and it's also what **clears** the interrupt for this device |
| Put bytes into a buffer the I/O manager handles; the I/O manager gives them to the GUI | Refine: the **driver** owns a ring buffer. The GUI keeps a **read request pending** in the driver. The driver completes it when a packet exists, and the I/O manager copies the data and wakes the app. Add: the hand-off under one lock (§7.4), and a GUI reader that never blocks the UI thread |
| (Not said) | Mask the level line until the reads finish (the kernel does it for passive-level ISRs). Look once at start. Count drops |

---

## 8. The serial packet parser

**The scenario:** a stream of bytes like `[0x00, 0xAA, 0x04, ...]` must become packets of the form `[0xAA][len][data][checksum]`. The leading `0x00` looks like it doesn't belong, and that's the point: **streams carry noise and partial data, so the parser has to find the next header itself.** "Checking the state of the system" means the parser's **state machine**.

### 8.1 The state machine

```
            byte == 0xAA                  1 ≤ byte ≤ 8                 got == len
  ┌────────┐ ────────────► ┌────────┐ ─────────────────► ┌──────┐ ──────────────► ┌──────────┐
  │ HEADER │               │ LENGTH │                    │ DATA │                 │ CHECKSUM │
  └────────┘ ◄──────────── └────────┘                    └──────┘                 └──────────┘
   ▲  │ other byte:          bad length (0 or > 8):        each byte: store,          byte == sum: emit packet
   │  │ skip (count it)      error, back to HEADER         add to sum                 else: error
   │  └──┐                                                                            either way → HEADER
   └─────┴────────────────────────────────────────────────────────────────────────────────────┘
```

### 8.2 The code (Python, tested; the driver's C `TgParseByte` is the same machine)

```python
class PacketParser:
    def feed(self, chunk):
        """Feed any number of bytes; return the list of complete, valid packets (as bytes)."""
        packets = []
        for b in chunk:
            packet = self._step(b)
            if packet is not None:
                packets.append(packet)
        return packets

    def _step(self, b):
        if self.state is State.HEADER:
            if b == HEADER:
                self.state = State.LENGTH
            else:
                self.stats.bytes_skipped += 1
            return None
        if self.state is State.LENGTH:
            if b == 0 or b > MAX_DATA:               # impossible: we were not really at a header
                self.stats.checksum_errors += 1
                self.state = State.HEADER
                return None
            self.length, self.data, self.running_sum = b, [], b
            self.state = State.DATA
            return None
        if self.state is State.DATA:
            self.data.append(b)
            self.running_sum = (self.running_sum + b) & 0xFF
            if len(self.data) == self.length:
                self.state = State.CHECKSUM
            return None
        # State.CHECKSUM
        self.state = State.HEADER
        if b != self.running_sum:
            self.stats.checksum_errors += 1
            return None
        self.stats.packets_ok += 1
        return bytes(self.data)
```

The tests in `tools/serial_packet_parser.py` cover a single packet, noise before the header (`[0x00, 0xAA, ...]`), a packet split across chunks, a bad checksum followed by recovery, an impossible length followed by resync, and the forgetful parser (T3) losing split packets.

### 8.3 Design points

| Point | Why |
|---|---|
| **State survives between calls** | Reads don't align with packets (16-byte transfers vs 7-byte packets). T3 shows the cost: one packet per burst lost, silently |
| **Bound the length** | A noise byte that happens to be `0xAA` followed by `0xC8` must not make the parser wait for 200 bytes |
| **On error, go back to HEADER, not forward** | Resynchronize on the next `0xAA` |
| **Count everything** | Skipped bytes, checksum errors, packets: these counters *are* the field diagnostics |
| **Known weakness** | `0xAA` can appear inside data, so after an error the parser may sync on a data byte. Real protocols add byte stuffing or escapes, a length plus a stronger CRC, or an idle gap between frames |

---

## 9. Two processes, one piece of memory

**The question:** how can two processes share memory, and how do they *agree* on the memory?

### 9.1 The mechanism: a section object

```
 process A                          kernel                                  process B
 virtual 0x0000_01F0_0000 ──┐   section object "Local\TgShared" ──┐   virtual 0x0000_7A30_0000
                             └──► (backed by the paging file) ◄────┘
                                        │
                                        ▼
                                same physical pages
```

```c
// process A: create and map
HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, L"Local\\TgShared");
PVOID  view    = MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, 4096);

// process B: open the SAME object by name, and map it
HANDLE section = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\TgShared");
PVOID  view    = MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, 4096);
```

**How they agree: through a name**, in the object manager's namespace (`\Sessions\<n>\BaseNamedObjects\TgShared`). Other ways: handle inheritance (a child inherits the parent's handle) or `DuplicateHandle` into the other process. The two processes get **different virtual addresses** for the **same physical pages**. That's the "they each have their own address space" puzzle, solved: the kernel maps the same pages into both.

### 9.2 Synchronizing across processes

| Tool | Works across processes? |
|---|---|
| Critical section, SRW lock | **No:** they live in one process's memory |
| **Named mutex / event / semaphore** (`CreateMutexW(..., L"Local\\TgSharedLock")`) | **Yes:** kernel objects, found by name like the section |
| Atomic operations on the shared memory itself | Yes: for example a single-producer/single-consumer ring with interlocked head and tail indexes |

So locks **can** cross processes, when they're kernel objects with names (or shared handles). On Linux the same ideas are `shm_open` + `mmap`, POSIX named semaphores, and futexes in shared memory. Drivers can share memory with an app too, by mapping an MDL into the app's address space, but that's harder to get right than a section or IOCTLs.

---

# Part IV. How it all gets loaded

## 10. Power-on to desktop: firmware, boot loader, kernel

### 10.1 The firmware *has* drivers

A common mental model is "at boot there are no drivers, the firmware just runs things." The firmware runs things **with its own drivers**. UEFI firmware is a small operating environment with a driver model:

| Firmware driver | Lets the firmware |
|---|---|
| PCI bus driver | Enumerate devices (config space, BARs: Part I) |
| USB host controller + USB HID drivers | Read the keyboard in the boot menu |
| NVMe / AHCI (SATA) drivers | Read sectors from the boot disk ("Block I/O protocol") |
| **FAT file system driver** | Read *files* from the EFI System Partition. That's why the ESP is FAT32: the firmware can read FAT |
| GOP (Graphics Output Protocol) driver | Draw the menu on the monitor (built in, or from the graphics card's option ROM) |

### 10.2 The handover

```
 power on → firmware initializes CPU, memory, buses → firmware drivers start
   → boot manager (\EFI\Microsoft\Boot\bootmgfw.efi on the FAT ESP)      uses: Block I/O, FAT, GOP, keyboard
       reads the BCD store (a registry hive): which OS, which options (testsigning, debug ...)
   → Windows boot loader (winload.efi)                                       uses: the same firmware services
       loads ntoskrnl.exe, hal.dll, the SYSTEM registry hive
       loads every driver with Start = 0 (boot-start): storage controller, disk, file system ...
       calls ExitBootServices()  ◄── from here on the FIRMWARE's drivers are gone
   → kernel starts: memory manager, object manager, PnP manager
       PnP enumerates from the root: ACPI → PCI → USB ... building the device tree (lab 001)
       loads drivers for each device found (§11)
   → session manager, services, logon, desktop
```

**This is why boot-start drivers matter.** After `ExitBootServices()`, the only way to read the disk is Windows' own storage driver, which must already be in memory. If the storage driver isn't boot-start, the kernel can't read the disk it booted from: `0x7B INACCESSIBLE_BOOT_DEVICE`. The registry lecture's `Start` value, seen from the boot side.

### 10.3 Refining the boot-time picture

| What it seemed like | Refined |
|---|---|
| "We don't need drivers at boot" | Windows' drivers aren't loaded yet. **The firmware's drivers** do the work: USB, storage, graphics, FAT |
| "The firmware interacts with keyboard, monitor and block storage" | ✅ Exactly: through its USB HID, GOP and Block I/O / file system drivers |
| "So it has access to USB, the monitor and block storage" | ✅ Until `ExitBootServices()`. After that, Windows' drivers take over (some firmware *runtime* services, like UEFI variables, remain) |

---

## 11. Finding and loading a driver: IDs, INF, registry, GUIDs

### 11.1 The whole sequence, for the touch controller in Track A

```
  1. tgplug in 3 3 level ─► tgbus reports a new child ─► PnP manager asks for bus relations
  2. KMDF builds a PDO; the PnP manager asks it for IDs (IRP_MN_QUERY_ID):
        hardware IDs:   TGBUS\VID_7467&PID_0003&REV_01, TGBUS\VID_7467&PID_0003
        compatible ID:  TGBUS\CLASS_TOUCH
        instance ID:    00000003
  3. PnP manager creates the devnode and its registry key:  HKLM\SYSTEM\CurrentControlSet\Enum\TGBUS\VID_7467&PID_0003\<instance>
  4. Driver search: the driver store (C:\Windows\System32\DriverStore\FileRepository) is searched for INFs whose
     models section names any of those IDs.  tgtouch.inf names TGBUS\VID_7467&PID_0003 → a match.
     If several INFs match, Windows ranks them: hardware-ID match beats compatible-ID match, then signature, then date/version.
  5. Install: the INF's directives become registry writes (lecture 020 §8):
        Enum key:     Service = TgTouch, Driver = {class GUID}\NNNN
        service key:  HKLM\SYSTEM\CurrentControlSet\Services\TgTouch  (ImagePath → DriverStore\...\tgtouch.sys, Start = 3)
        class key:    Control\Class\{4d36e97d-...}\NNNN  (InfPath, version)
  6. Load: the service isn't running → the kernel loads tgtouch.sys (a PE file, §13), runs DriverEntry
  7. AddDevice: KMDF calls TgTouchEvtDeviceAdd → our FDO is attached on top of the PDO (the device stack)
  8. Start: the PnP manager assigns resources (none here; BARs + an interrupt for edu), sends START_DEVICE
        → PrepareHardware (query the line interface) → D0Entry (connect, look once)
  9. Interface: WdfDeviceCreateDeviceInterface registered GUID_DEVINTERFACE_TGTOUCH; on start it's enabled
 10. tgtouch.exe: CM_Get_Device_Interface_List(GUID_DEVINTERFACE_TGTOUCH) → a path → CreateFile → IOCTLs
```

For the edu device, steps 1–2 are done by `pci.sys`, which reads the IDs from configuration space (`PCI\VEN_1234&DEV_11E8&SUBSYS_...&REV_10`). Step 8 hands over real resources: BAR 0 and an interrupt (INTx or MSI). The INF's `.HW` section writes `MSISupported` into the hardware key *before* start, which is how the driver gets an MSI.

### 11.2 The GUIDs, untangled

A GUID is a 128-bit name that nobody else will pick, written into two pieces of code so they can find each other. It doesn't compute anything: it's an *identifier*. There are several kinds, and they're often confused:

| Kind | Example in these labs | Who uses it | For |
|---|---|---|---|
| **Setup class GUID** | `ClassGuid = {4d36e97d-...}` in the INFs ("System devices") | Device Manager, installers, class filters | Grouping devices into classes. Class-wide settings and filters |
| **Device interface class GUID** | `GUID_DEVINTERFACE_TGTOUCH`, `GUID_DEVINTERFACE_TGEDU` | Drivers register, **apps search** | "Find every device that offers *this* interface", without knowing names |
| **Driver-to-driver interface GUID** | `GUID_TGBUS_LINE_INTERFACE` | A function driver asks the bus via `IRP_MN_QUERY_INTERFACE` | A table of function pointers passed between two drivers in one stack |
| ETW provider GUID, WMI GUIDs | (not used here) | Tracing and management tools | Naming event sources |

### 11.3 The INF is a matching rule and an install script

```ini
[TgModels.NTamd64.10.0...16299]
%TgTouch.DeviceDesc% = TgTouch_Install, TGBUS\VID_7467&PID_0003     ; THE MATCH: device description, section, ID

[TgTouch_Install.NT.Services]
AddService = TgTouch, 0x00000002, TgTouch_Service                    ; → Services\TgTouch, and this is the function driver

[TgEdu_Install.NT.HW]                                                ; (tgedu.inf) → the device's HARDWARE key
AddReg = TgEdu_Msi_AddReg
[TgEdu_Msi_AddReg]
HKR,"Interrupt Management\MessageSignaledInterruptProperties",MSISupported,0x00010001,1
```

**The hardware ID isn't "mapped to the INF" by a table somewhere.** The INF *contains* the ID in its models section, and the driver store is searched for INFs that contain any of the device's IDs. Installing a driver package (`pnputil /add-driver`) means: copy it into the driver store and index it, so future searches find it.

---

## 12. Storage and file systems

### 12.1 From blocks to files

| Layer | What it is |
|---|---|
| **Block device** | Storage addressed in fixed-size blocks: *sectors* of 512 or 4096 bytes, numbered 0, 1, 2 ... (logical block addresses, LBAs). An NVMe SSD, a SATA disk, a USB stick: all look like this. No notion of files |
| **Partition table** | Sector 1 onward (GPT): a list of partitions, each a range of LBAs with a type GUID (EFI System Partition, Microsoft basic data ...) |
| **Volume** | One partition (or several, combined), as a single run of blocks |
| **File system** | **An on-disk data structure format** (NTFS's Master File Table, FAT's allocation table, ext4's inodes) **plus a driver** that turns "open `C:\lab\003\tools\tgtouch.exe`" into "read blocks 81 920 – 81 935" |

That matches the refined picture: a file system isn't "the folders". It's a format for storing files and directories in blocks, with a driver that understands that format.

### 12.2 The Windows storage stack

```
 app: CreateFile("C:\\lab\\003\\tools\\tgtouch.exe"), ReadFile
   │  I/O manager: the path's volume is mounted by NTFS → send the IRP to NTFS's volume device
   ▼
 file system driver (ntfs.sys)       ── its OWN device object for this volume (created at mount)
   │  (file system filter drivers / minifilters: antivirus, backup ... sit above it)
   │  translates file offsets → volume block numbers; caches through the cache manager
   ▼                                                           ┌─ linked by the VPB (volume parameter block)
 volume device stack  (\Device\HarddiskVolume3)  ◄─────────────┘
   │  volume manager (volmgr) made this device; filters like volsnap (shadow copies), BitLocker
   ▼
 disk device stack
   │  partmgr (filter: knows the partition table)
   │  disk.sys (FDO: the disk class driver: "read N blocks at LBA X")
   ▼
 storage controller (storport + a miniport such as stornvme) — it's the BUS driver for the disks: it reported their PDOs
   │  builds the controller's commands, programs DMA (Part I), takes its interrupts
   ▼
 SSD: DMA moves the sectors into RAM; an interrupt (usually MSI-X) says "done"
```

### 12.3 How a file system is found: mounting

The first time something is opened on a volume, the I/O manager checks the volume's **VPB** to see whether a file system has mounted it. If not, it asks each registered file system driver in turn to **mount** it (`IRP_MJ_FILE_SYSTEM_CONTROL` / `IRP_MN_MOUNT_VOLUME`). Each one reads the volume's first sectors and checks for its own signature (NTFS's boot sector says `NTFS    `, FAT has its own layout). The one that recognizes the format creates its volume device object, and the VPB links the two. Small *file system recognizers* stand in for drivers that aren't loaded yet, and load them on demand.

So the guess "the OS queries the device to learn its file system, then gets that driver" is right in spirit. The refinement: **the file system isn't an FDO in the disk's devnode stack.** PnP builds the *storage* stacks (controller → disk → volume). File systems sit beside them, attached at mount time through the VPB. They're a separate stack, which is why the file system's driver doesn't appear when you look at the disk's device stack with `!devstack`.

---

## 13. From source code to a running program

### 13.1 Compiling and linking

```
 tgtouch.c ──compiler (cl)──► tgtouch.obj   machine code + data + "I need CreateFileW, DeviceIoControl ..."
                                             + relocations (places that depend on final addresses)
 tgtouch.obj + cfgmgr32.lib ──linker──► tgtouch.exe   a PE (Portable Executable) image
                                         + tgtouch.pdb  the symbols: function names, types, source lines
```

### 13.2 What's in a PE file

| Part | Contents | Why you care |
|---|---|---|
| Headers | Machine (x64 / ARM64), entry point, preferred base, subsystem (console, GUI, **native** for drivers) | An ARM64 `.sys` won't load on x64 |
| Sections | `.text` (code), `.rdata` (constants, import names), `.data`, `.pdata` (unwind info for stack walks); drivers also have `PAGE` (pageable code) and `INIT` (discarded after DriverEntry) | Lab 002's F06: a function in `PAGE` called at DISPATCH_LEVEL |
| **Import table** | "From `KERNEL32.dll`: `CreateFileW`…"; for drivers: "from `ntoskrnl.exe`…", "from `WDFLDR.SYS`…" | Missing imports = the program or driver won't load |
| Export table | Functions this image offers others (DLLs) | — |
| Relocations | Fix-ups if the image is loaded somewhere other than its preferred base (ASLR does that) | — |
| **Debug directory** | The PDB's file name and **GUID + age** | That GUID is how WinDbg and `symchk` find the *matching* symbols. Lab 002's S0 checked exactly this |

### 13.3 Loading an application

```
 CreateProcess("tgtouch.exe")
   kernel: open the file, create a SECTION from it (SEC_IMAGE: mapped section by section, with the right protections)
           create the process (new address space, handle table), map the image and ntdll.dll into it
           create the first thread
   ntdll (in the new process): LdrInitializeThunk → the LOADER
           map each imported DLL (and their imports), resolve every import to an address,
           apply relocations if needed, run DLL initializers
   jump to the entry point → C runtime startup → main(argc, argv)
   pages of code are read from disk lazily, on first touch (page faults)
```

### 13.4 Loading a driver

The same PE format with subsystem *native*. When the PnP manager needs the service (§11 step 6), the kernel maps `tgtouch.sys` into kernel space, resolves its imports against `ntoskrnl.exe`, `hal.dll` and `WDFLDR.SYS` (which binds it to the KMDF runtime `Wdf01000.sys` named by `KmdfLibraryVersion`), then calls `DriverEntry`. On Linux the format is ELF and modules are `.ko` files loaded by `insmod`/`modprobe`, but the ideas match: sections, symbols, imports resolved at load.

---

## 14. Where settings come from

| Source | Read by | When | Example |
|---|---|---|---|
| The device itself | Bus driver | Enumeration | PCI config space IDs and BARs, USB descriptors |
| **Platform firmware (ACPI tables)** | ACPI driver, PnP | Boot / enumeration | A touch controller's I2C address and **interrupt type** (`GpioInt(Level, ActiveLow...)`), `_HID`/`_CID`, `_DSD` properties |
| UEFI variables, BCD store | Firmware, boot manager | Boot | Boot order, `testsigning`, `debug` |
| **INF** | Installer | Install | Writes the registry entries below |
| **Registry** | Kernel, drivers, services | Boot, device start, on demand | `Start`, `FaultOnStart`, `DmaAddressBits`, `MSISupported` |
| Group Policy | Policy engine → registry | Logon, refresh | Managed settings |
| Defaults in code | The driver | Always | `TGEDU_DMA_BITS_DEFAULT 28` |

**Debugging "why does it behave this way?"** usually means finding which of these supplied the value, and **when it was read** (lecture 020: a setting does nothing until its reader runs).

---

## 15. Logs: where the evidence is

| Log / source | Where | Answers |
|---|---|---|
| **setupapi.dev.log** | `C:\Windows\INF\setupapi.dev.log` | Which INF matched (or didn't: Code 28), what was installed, errors during install |
| **Event Viewer → System** | `eventvwr.msc` | Bug check record after reboot (`BugCheck`, event 1001), unexpected shutdown (`Kernel-Power` 41), hardware errors (`WHEA-Logger`), disk and driver errors |
| **Kernel-PnP / Configuration** | Applications and Services Logs → Microsoft → Windows → Kernel-PnP | Device start failures (event 411 with the problem status), driver installs |
| **Crash dumps** | `C:\Windows\MEMORY.DMP`, `C:\Windows\Minidump\` | Crashes (lab 002) |
| **Live kernel reports** | `C:\Windows\LiveKernelReports\` | Dumps Windows took *without* crashing: watchdog timeouts, hangs in display and USB stacks |
| **Reliability Monitor** | `perfmon /rel` | Timeline of crashes, failed installs, app failures |
| **ETW traces** | WPR → `.etl`, read in WPA or with `tracerpt` | Interrupt and DPC timing, I/O, power, driver events (`TraceLogging` in your own drivers) |
| **Driver debug output** | DebugView / a kernel debugger | `DbgPrintEx` lines such as our `TG_TRACE` |
| Windows Update / servicing | `Get-WindowsUpdateLog`, `C:\Windows\Logs\CBS\CBS.log` | Updates and component installs |
| `pnputil /enum-devices /problem` | Command line | Every device with a problem code, right now |
| **Linux equivalents** | `dmesg`, `journalctl -k`, `/proc/interrupts`, `/var/log/` | Kernel messages, interrupt counts and types, service logs |
| **Hypervisor logs** (labs) | `/var/log/libvirt/qemu/<vm>.log` | The emulated device's own complaints (edu: `clamping DMA`) |

---

# Wrap-up

## 16. Misconceptions

| You might think | Actually |
|---|---|
| A DPC runs below DISPATCH_LEVEL, so it can block | It runs **at** DISPATCH_LEVEL. Blocking work goes to PASSIVE_LEVEL: a work item or a passive-level ISR |
| The ISR should read the device's data | Only if reading is fast and non-blocking (MMIO). For I2C/SPI devices, the ISR runs at PASSIVE_LEVEL or hands off |
| "Clearing an interrupt" is something the OS does | For a level line, the **device** must stop asserting, and the driver tells it to (ACK register, or empty the FIFO) |
| Level and edge are interchangeable if the driver works | A correct, fully-draining driver behaves the same on both. The difference appears exactly when something goes wrong (T1) |
| A device address is a physical address | It's a *logical* address from the DMA adapter. Often equal to physical, but not with an IOMMU |
| Telling Windows "more DMA bits" is harmless | If the device can't drive them, its DMA lands at the wrong address: corruption (E3) |
| MSI is just a faster INTx | It's a memory write. Nothing is held asserted, so there's no storm, and it's never shared |
| Hardware IDs are mapped to INFs in some table | The INF lists IDs. The driver store is searched for INFs that name the device's IDs, then ranked |
| A GUID is computed from something | It's a random 128-bit name chosen once. Several kinds exist (setup class, device interface, driver interface) |
| At boot there are no drivers | UEFI firmware has its own drivers until `ExitBootServices()` |
| The file system driver is an FDO in the disk's stack | It mounts on a volume and builds its own device object, linked through the VPB |
| Processes can't share locks | Named kernel objects (mutex, event, semaphore) work across processes |
| A blocking read means a thread spins until data arrives | The request waits in the driver. The thread sleeps until the driver completes it |

---

## 17. Self-check

<details><summary>1. Name the three channels between CPU and device, and which one each of "start the DMA", "move 4 KB" and "I'm done" uses.</summary>

MMIO (start: register writes), DMA (move: the device copies into RAM), interrupt (done).
</details>

<details><summary>2. Why is a BAR mapped with PAGE_NOCACHE?</summary>

Device registers have side effects and change on their own. A cached read could return a stale value, and a cached write might never reach the device.
</details>

<details><summary>3. What address does the driver program into edu's DMA_SRC register, where does it come from, and what goes wrong if the device has fewer address bits than the driver declared?</summary>

The common buffer's logical (device) address from `WdfCommonBufferGetAlignedLogicalAddress`. If it's beyond the device's width, the device truncates it and DMAs to the wrong memory: corruption (E3).
</details>

<details><summary>4. A level-triggered device's ISR returns TRUE but never acknowledges the device. What happens, and why doesn't the same bug storm with MSI?</summary>

The line stays asserted, so the ISR is re-entered immediately and forever: an interrupt storm (a hang, possibly `0xF2`). MSI is a one-time message write per event. Nothing stays asserted, so there's nothing to re-trigger.
</details>

<details><summary>5. An edge-triggered device's driver reads one item per interrupt. Describe what happens during a burst, and why fixing the driver later doesn't revive the device.</summary>

The first interrupt reads one item. Data remains, so the line stays low, and no new edge ever occurs. The FIFO fills and overflows. A fixed driver still never gets an interrupt, until something empties the FIFO (a reset, or an initial read at start).
</details>

<details><summary>6. Why can't the blocking ReadBuffer() go in the DPC, and where does it go instead?</summary>

The DPC runs at DISPATCH_LEVEL, where the scheduler can't switch threads, so waiting is illegal. It goes in a passive-level ISR (`PassiveHandling = TRUE`) or a work item.
</details>

<details><summary>7. In tgtouch.sys, what race would happen if the read IOCTL and the packet delivery didn't take RingLock?</summary>

The reader sees the ring empty, the ISR then finds no waiting request and puts the packet in the ring, and the reader parks: it sleeps with a packet waiting (a lost wakeup).
</details>

<details><summary>8. Where would you look to learn whether a touch controller's interrupt is level or edge?</summary>

The ACPI `_CRS` (`GpioInt(Level|Edge, ActiveLow|High, ...)`), the interrupt resource's flags in the driver (`CM_RESOURCE_INTERRUPT_LATCHED`), the datasheet. On Linux, `/proc/interrupts`.
</details>

<details><summary>9. A touchscreen stops; interrupt counts are frozen and the INT line measures low. Which hypotheses fit, and what's your next step?</summary>

A missed edge (edge configuration with partial service, or data pending at start) or a storm the OS masked. Check the configured trigger against the datasheet, check whether the ISR drains completely, and see whether a driver restart that reads once revives it.
</details>

<details><summary>10. Why is the EFI System Partition formatted FAT32?</summary>

Because the firmware must read files from it before any OS driver exists, and UEFI firmware includes a FAT driver.
</details>

<details><summary>11. Walk the sequence from "tgbus reports a child" to "tgtouch.exe opens it" in five steps.</summary>

IDs reported → INF found in the driver store by ID → install writes the Enum, service and class keys → driver loaded, AddDevice builds the stack, start → interface GUID enabled, the app looks it up and opens the path.
</details>

<details><summary>12. Two processes need a shared 4 KB buffer and a lock. What do they call, and how do they agree?</summary>

`CreateFileMappingW` / `OpenFileMappingW` with the same name, `MapViewOfFile` in each, plus a named mutex (`CreateMutexW` with a shared name). They agree on the names.
</details>

<details><summary>13. Where does the file system driver sit relative to disk.sys, and how is it attached?</summary>

Above the volume stack, in its own device object created at mount time. The VPB links the volume device to the file system's volume device object. It isn't in the disk's PnP stack.
</details>

<details><summary>14. Which part of a PE file lets WinDbg find matching symbols?</summary>

The debug directory: the PDB name plus GUID and age, matched against the PDB file.
</details>

---

## Sources

Checked 2026-12-29 (fetched or searched while writing this lab):

- QEMU: *edu device specification*: https://www.qemu.org/docs/master/specs/edu.html and source `hw/misc/edu.c`: https://github.com/qemu/qemu/blob/master/hw/misc/edu.c
- Microsoft Learn: *Supporting Passive-Level Interrupts*: https://learn.microsoft.com/windows-hardware/drivers/wdf/supporting-passive-level-interrupts
- Microsoft Learn: *Interrupts from SPB-connected peripheral devices*: https://learn.microsoft.com/windows-hardware/drivers/spb/interrupts-from-spb-connected-peripheral-devices
- Microsoft Learn: *Passive-level ISRs* (GPIO; level: mask; edge: clear): https://learn.microsoft.com/windows-hardware/drivers/gpio/passive-level-isrs
- Microsoft Learn: *WDF_INTERRUPT_CONFIG*: https://learn.microsoft.com/windows-hardware/drivers/ddi/wdfinterrupt/ns-wdfinterrupt-_wdf_interrupt_config
- Microsoft Learn: *WDF_DMA_ENABLER_CONFIG* (`AddressWidthOverride`): https://learn.microsoft.com/windows-hardware/drivers/ddi/wdfdmaenabler/ns-wdfdmaenabler-_wdf_dma_enabler_config
- Microsoft Learn: *Bug Check 0xF2 HARDWARE_INTERRUPT_STORM*: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0xf2--hardware-interrupt-storm
- Microsoft Learn: *Debugging an Interrupt Storm*: https://learn.microsoft.com/windows-hardware/drivers/debugger/debugging-an-interrupt-storm
- Microsoft Learn: *SpbTestTool sample* (passive-level GPIO interrupts with SPB): https://learn.microsoft.com/samples/microsoft/windows-driver-samples/spbtesttool

Background reading (not re-checked for this lab):

- Microsoft Learn: *Enabling Message-Signaled Interrupts in the Registry*: https://learn.microsoft.com/windows-hardware/drivers/kernel/enabling-message-signaled-interrupts-in-the-registry
- Microsoft Learn: *HID over I2C*: https://learn.microsoft.com/windows-hardware/drivers/hid/hid-over-i2c-guide
- Microsoft Learn: *How Windows selects a driver for a device*: https://learn.microsoft.com/windows-hardware/drivers/install/how-windows-selects-a-driver-for-a-device
- Microsoft Learn: *PE format*: https://learn.microsoft.com/windows/win32/debug/pe-format
- Microsoft Learn: *Creating Named Shared Memory*: https://learn.microsoft.com/windows/win32/memory/creating-named-shared-memory
- Microsoft Learn: *About file system recognizers*: https://learn.microsoft.com/windows-hardware/drivers/ifs/about-file-system-recognizers
- UEFI Forum: *UEFI Specification* (boot services, driver model, Block I/O, Simple File System, GOP): https://uefi.org/specifications
