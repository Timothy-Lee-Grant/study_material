Dec 12, 2026:

- I guess I don't really understand that header that you were talking about because I'm trying to figure out if that is a section in RAM memory or if the CPU is going to be doing something through PCIe communication. And so kind of like an I2C sweep where you just go through all of the different possible devices that are on the network, but I don't really know how I2C sweeps work or PCIe. And I'm trying to figure out even if PCIe is really capable of having communication between the CPU and the other devices or if it's just a physical bus that allows devices to all be connected up to this centralized location of RAM, and then based on RAM, you are able to communicate between the two, but the RAM is always the mediator between them.

- I have heard a lot about the stack of devices, and now in this, I see that we are talking about these different device objects, and we have physical device object and functional device object. And you are showing that both of the device nodes, which represent one single device, they have a stack, and then that stack has those two things, which is the PDO and FDO. So I'm trying to understand what the stack actually is, why it's necessary, who is owning it.

- This is essentially a way that we are able to apply a hash function and give certain parameters, and the idea is that this is going to create a hash of these numbers that comes out to the exact same thing. So then all parties involved are going to be able to use this centralized hash function to be able to get the same address or number, and then from that number, then they are able to do something with it? But I have no idea if that is true or how or why we need this.
```
DEFINE_GUID(GUID_DEVINTERFACE_TGBUS,
    0xe0ba6f8c, 0xf098, 0x46bb, 0xa2, 0xc8, 0xc1, 0xf1, 0xc6, 0x88, 0x32, 0xb3);
```

Answers:

# OS-Win 001 — Your questions, answered (+ the communication map)

> **For:** Timothy · **Date:** 2026-12-13 · **Answers:** `questions.md` in this folder (written Dec 12)
> **Companion to:** `001-device_enumeration.md`. As always, every snippet used here is shown here.

## Core ideas (the answer key)

1. **Configuration space is registers inside the device, not RAM.** The CPU reaches them with *configuration transactions* (packets) over PCIe, addressed by bus/device/function.
2. **PCIe carries three kinds of traffic:** CPU → device register reads/writes (MMIO, no RAM involved), device → RAM bulk copies (DMA), and device → CPU signals (interrupts, which are themselves small memory writes). RAM sits in the middle only for the bulk data.
3. **A PCI scan is like an I2C sweep:** try every address and see who answers. I2C's "answer" is an ACK bit; PCIe's is a completion packet. Silence means all ones.
4. **A device stack is a column of device objects for one device, each created by a different driver.** Requests enter at the top and are passed down. The bus driver's PDO is always the bottom.
5. **The stack exists to split knowledge:** the bus driver knows *how to reach* the device, the function driver knows *what it does*, and filters can be slotted in between without changing either.
6. **The PnP manager builds the stack (bottom-up) and tears it down (top-down); each device object is owned by the driver that created it.**
7. **A GUID is not a hash. It's a random 128-bit number generated once and hard-coded.** Its only property is that nobody else will ever pick the same number.
8. **An interface GUID is a meeting point, not an address.** The driver registers "I provide class X here", the app asks "who provides class X?", and the PnP manager's answer is a path the app can open.

## Contents

- [Q1. Is config space in RAM? How does a PCI scan work? Is RAM always the mediator?](#q1-is-config-space-in-ram-how-does-a-pci-scan-work-is-ram-always-the-mediator)
- [Q2. What is a device stack, why is it needed, and who owns it?](#q2-what-is-a-device-stack-why-is-it-needed-and-who-owns-it)
- [Q3. Is a GUID a hash everyone computes the same way?](#q3-is-a-guid-a-hash-everyone-computes-the-same-way)
- [Map: every component and channel in this project](#map-every-component-and-channel-in-this-project)
- [Self-check](#self-check)

---

## Q1. Is config space in RAM? How does a PCI scan work? Is RAM always the mediator?

> *Your question (short):* Is that header a section of RAM, or is the CPU doing something over PCIe, like an I2C sweep? And can PCIe really carry communication between the CPU and devices, or is it just a bus connecting everything to RAM, with RAM always the mediator?

### Direct answers

1. **Not RAM.** The configuration header is a set of **registers inside the device itself**: flip-flops on the card's chip. When the card is unplugged, its header goes with it.
2. **Yes, the CPU talks to it over PCIe**, using *configuration read/write* packets. Scanning every position is very much like an I2C sweep (explained below).
3. **PCIe does carry direct CPU ↔ device communication.** RAM is in the middle only for **bulk data** (DMA). Control (reading a status register, writing a command register) goes straight from the CPU to the device with no RAM involved.

Your model has a correct half. On a real high-throughput device (network card, NVMe drive), *data* really does go through RAM. That's DMA, and it's why you've probably seen "the device and the CPU share buffers in RAM". But that's one of three channels, not the only one.

### How the CPU sends a config read

The CPU core only knows how to do loads and stores to physical addresses. So the system reserves a window of physical addresses (**ECAM**, "enhanced configuration access mechanism") that **isn't RAM**. The root complex (the CPU-side end of PCIe) claims that window and turns each load into a PCIe packet. The firmware tells the OS where the window is (the ACPI table called MCFG).

The address encodes the **position**, not a location in memory. Bit layout of an ECAM offset:

```
 address = ECAM_BASE + (bus << 20) | (device << 15) | (function << 12) | register_offset
                        bits 27:20    bits 19:15       bits 14:12        bits 11:0
```

Worked example, with an illustrative `ECAM_BASE = 0xE0000000`, reading the TG sensor's BAR0 (bus 1, device 0, function 0, offset 0x10):

1. `bus << 20` = `1 << 20` = `0x00100000`
2. `device << 15` = `0`, `function << 12` = `0`
3. offset = `0x010`
4. address = `0xE0000000 + 0x00100010` = **`0xE0100010`**

What happens when the CPU does `load32(0xE0100010)`:

```
 CPU core                   root complex                     PCIe link(s)          TG sensor (01:00.0)
 ────────                   ────────────                     ────────────          ───────────────────
 load 0xE0100010 ──────────► "that's in the ECAM window,
                              not RAM" → decode:
                              bus 1, dev 0, fn 0, reg 0x10
                              build packet:
                              [CfgRd  ID=01:00.0  reg=0x10] ──► routed by bus
                                                                 number through
                                                                 the bridge ──────────► reads its own
                                                                                         BAR0 register
                              [Completion  data=0xC0100000] ◄────────────────────────── replies
 register ← 0xC0100000 ◄─────
```

No RAM chip is touched anywhere on that path. In the simulation, this whole path is `cfg_read32(1, 0, 0, 0x10)`, implemented in `bus.c` by `route_config`.

### The I2C sweep, and why a PCI scan is the same idea

An **I2C sweep** (what `i2cdetect` does on your Pi): I2C is two shared wires, SDA (data) and SCL (clock). Every device on the bus listens to every transaction. The controller sweeps addresses `0x08..0x77`, and for each one:

```
 controller:  START  [ 7-bit address | R/W bit ]  (releases SDA for one clock)  STOP
                                                       ▲
 a device whose address matches pulls SDA low here ────┘  = ACK  → "someone is at 0x48"
 nobody matches → SDA stays high (pull-up resistor)        = NACK → "nobody home"
```

A **PCI scan** is the same idea with different machinery:

| | I2C sweep | PCI(e) scan |
|---|---|---|
| What is tried | Every 7-bit address | Every bus/device/function position |
| How it's asked | Send the address byte on the shared wires | Send a *configuration read* packet for that position |
| "Someone is here" | The device pulls SDA low (ACK bit) | The device returns a completion with its vendor ID |
| "Nobody here" | Line stays high (NACK) | No device claims it → the root complex returns **all ones** (`0xFFFF` vendor ID) |
| What you learn | Only that *an* address answered; you need a datasheet to know what it is | Vendor, device, class, BAR sizes: the device **describes itself** |

The last row is the big difference, and it's why PCI is called *discoverable* and I2C isn't. An I2C sweep tells you "something at 0x48", but not what it is. That's why on-board I2C devices have to be described in ACPI or a device tree.

One more structural difference: **I2C is a shared bus** (every device sees every byte). **PCIe is a tree of point-to-point links**: each link connects exactly two things (root complex ↔ device, or switch/bridge ↔ device), and packets are *routed* hop by hop. That's why the bridge in the simulation has to be told which bus numbers to forward.

### PCIe's three channels

```
                 ┌─────────────────────── CPU package ────────────────────────┐
                 │   CPU core(s)          memory controller ──► DRAM (RAM)    │
                 │        │                      ▲                            │
                 │        ▼                      │                            │
                 │   ┌──────────────── root complex ──────────────────────┐   │
                 │   │  decodes CPU addresses: RAM range → memory ctrl    │   │
                 │   │                         BAR ranges → PCIe packets  │   │
                 │   └──────────────────────────┬─────────────────────────┘   │
                 └──────────────────────────────┼─────────────────────────────┘
                                                │ PCIe link (packets both ways)
                                          ┌─────┴──────┐
                                          │  device    │
                                          └────────────┘

 ① MMIO (control):     CPU load/store to a BAR address ──► [MemRd/MemWr packet] ──► device register
                       e.g. "read status", "write command", "ring doorbell"           (no RAM involved)

 ② DMA (bulk data):    device ──► [MemWr/MemRd packet to a RAM address] ──► root complex ──► DRAM
                       e.g. a NIC copying a received packet into a buffer the driver allocated
                       (the CPU isn't involved during the copy; RAM is the meeting point)

 ③ Interrupt (MSI):    device ──► [MemWr packet to a special address] ──► interrupt controller ──► CPU
                       an interrupt is just a tiny memory write that the interrupt controller
                       claims, NOT RAM
```

A real network driver uses all three together:

1. The driver allocates buffers and a *descriptor ring* (a list of buffer addresses) **in RAM**.
2. It tells the card where the ring is by **writing a register** (①, MMIO).
3. A packet arrives; the card **copies it into a RAM buffer** (②, DMA) and marks the descriptor done.
4. The card **raises an MSI** (③).
5. The driver's ISR/DPC **reads the descriptor from RAM** and passes the packet up.

So RAM is the mediator for *data*, because moving kilobytes through registers one load at a time would be far too slow. But the CPU and the device also talk directly (①, ③).

**In this project:** the simulation models ① (`mmio_read32`) and configuration accesses (`cfg_read32`/`cfg_write32`). It doesn't model ② or ③; they're good candidates for a future "DMA and interrupts" module. The Windows part uses none of them for real, since its bus is software (§4.12 of the lecture).

---

## Q2. What is a device stack, why is it needed, and who owns it?

> *Your question (short):* Each devnode (one device) has a stack with a PDO and an FDO. What is the stack actually, why is it necessary, and who owns it?

### Direct answers

1. **What:** a device stack is an **ordered column of device objects that all represent the same device**, each created by a different driver. Requests enter at the **top** and are passed **down**. The bottom is always the PDO (from the bus driver).
2. **Why:** different drivers know different things about one device. The bus driver knows **how to reach it** (how it's attached, its IDs, whether it's still present). The function driver knows **what it does**. Optional filter drivers add behavior in between. The stack is how those pieces cooperate on one device without knowing each other's code.
3. **Who owns it:** the **PnP manager** builds it, decides its order, and tears it down. **Each device object** is owned by the driver that created it. The **I/O manager** uses it to route requests.

### What a "device object" actually is

A `DEVICE_OBJECT` is a struct the kernel allocates (in non-paged memory) when a driver asks for one. It's that driver's handle on the device. The fields that matter here:

| Field | Meaning |
|---|---|
| `DriverObject` | Which driver owns this object. Its dispatch table (`MajorFunction[]`) is what runs when an IRP arrives at this object. |
| `DeviceExtension` | Private memory for that driver's state about this device (KMDF puts its `WDFDEVICE` data and our `TG_SENSOR_CONTEXT` here). |
| `AttachedDevice` | The device object **above** this one in the stack (`NULL` at the top). |

Each driver also remembers the object **below** it, returned when it attached. KMDF keeps it for you: that's what `WdfDeviceGetIoTarget(Device)` returns.

So "the stack" isn't a separate container. It's a **chain of these structs linked to each other**, anchored at the devnode:

```
 PnP manager's DEVNODE for the sensor (serial 2)
   │  "my PDO is ..."
   ▼
 ┌─────────────────────────────────────────┐
 │ DEVICE_OBJECT  (PDO)                    │  created by tgbus.sys in EvtChildListCreateDevice
 │   DriverObject  ──► tgbus.sys           │
 │   DeviceExtension ► TG_PDO_CONTEXT      │  (descriptor, read counter)
 │   AttachedDevice ─────────────┐         │
 └───────────────────────────────┼─────────┘
                                 ▼ (above)
 ┌─────────────────────────────────────────┐
 │ DEVICE_OBJECT  (FDO)                    │  created by tgsensor.sys in EvtDeviceAdd
 │   DriverObject  ──► tgsensor.sys        │
 │   DeviceExtension ► TG_SENSOR_CONTEXT   │  (serial number)
 │   AttachedDevice = NULL  (top)          │
 │   "lower device" = the PDO  ◄──────── kept by KMDF; WdfDeviceGetIoTarget()
 └─────────────────────────────────────────┘
          ▲
          │ CreateFile(interface path) → handle → I/O manager sends every IRP here first
```

In WinDbg, `!devstack <address of either object>` prints exactly this column, top first. Illustrative output:

```
  !DevObj           !DrvObj            !DevExt           ObjectName
> ffffc60a`1b2c4e00  \Driver\TgSensor   ffffc60a`1b2c4f50
  ffffc60a`1a9d7a30  \Driver\TgBus      ffffc60a`1a9d7b80  0000004e
!DevNode ffffc60a`1a3e1c90 :
  DeviceInst is "TGBUS\VID_7467&PID_0001\2&1a2b3c4d&0&00000002"
  ServiceName is "TgSensor"
```

(The `ObjectName` like `0000004e` is the auto-generated name PDOs get. FDOs usually have none, because apps reach them through the interface instead.)

### Why the stack is necessary: three concrete jobs

**Job 1: splitting knowledge.** Look at which driver does what in this project:

| Question | Who can answer it | Why only them |
|---|---|---|
| "What are your hardware IDs?" | tgbus.sys (PDO) | Only the bus driver can read the device's identity off the bus |
| "Is the device still plugged in?" | tgbus.sys (PDO) | Only the bus driver sees the bus |
| "Read register 0x08" | tgbus.sys (PDO) | Only it knows how to put a request on the "wire" |
| "What's the temperature in °C?" | tgsensor.sys (FDO) | Only it knows what register 0x08 *means* |

Without a stack, every sensor driver would need its own copy of the bus code, and every bus driver would need to know every device type. With a stack, `tgsensor.sys` works on any TG bus, and `tgbus.sys` serves any TG device. The same split is why one USB mouse driver works behind any USB controller.

**Job 2: routing requests in order.** Requests travel *down* the column. You saw this in `tgsensor.c`: when the FDO needs a register value, it sends a request to the next object down:

```c
    // WdfDeviceGetIoTarget = "the next driver below me in this device stack" = the PDO.
    status = WdfIoTargetSendInternalIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
                 IOCTL_TGBUS_INTERNAL_READ_REGISTER, &input, &output, NULL, &bytes);
```

PnP and power requests have to visit **every** driver in the stack, in a defined order. Start goes **bottom first** (the bus must make the device reachable before the function driver uses it). Remove goes **top first** (the function driver must stop using it before the bus forgets it). The stack *is* that order. In raw WDM code (without KMDF), "pass it down" is literally:

```c
// ILLUSTRATIVE (WDM, not in this project): a driver that doesn't handle an IRP passes it down.
IoSkipCurrentIrpStackLocation(Irp);
return IoCallDriver(devExt->LowerDeviceObject, Irp);   // next object down the column
```

KMDF does this for you, which is why you never see it in `tgbus.c` or `tgsensor.c`.

**Job 3: adding behavior without changing anyone.** A **filter driver** can attach between the FDO and the PDO (lower filter) or above the FDO (upper filter), just by being listed in the registry for that device or class. A real example is the keyboard stack: `kbdclass.sys` (an upper filter that turns key events into a common format) sits on `kbdhid.sys` (the HID keyboard function driver), which sits on a PDO from the HID bus driver. Antivirus, encryption and logging tools use the same slot. Nobody's code changes; the column just gets taller.

### Who owns what

| Thing | Owner | When it's created / destroyed |
|---|---|---|
| The **devnode** and the stack's order | PnP manager | Devnode when a bus reports a new child; stack built at AddDevice time; torn down on removal |
| The **PDO** | the bus driver (tgbus.sys) | Created while answering "who are your children?"; deleted after the device is reported missing and removed |
| **Lower filters, FDO, upper filters** | each one's own driver | Created in that driver's AddDevice, **in that order, bottom to top**; deleted top-down on remove |
| **Routing an app's request** | I/O manager | Every `CreateFile`/`DeviceIoControl`: handle → top of the stack |

### Clearing up "both device nodes have a stack"

Each devnode has exactly **one** stack, so in this project there are two stacks (more if you plug in more sensors):

```
 devnode Root\TgBus                       devnode TGBUS\VID_7467&PID_0001\...00000002
 ┌───────────────────────────┐            ┌───────────────────────────┐
 │ FDO   by tgbus.sys        │            │ FDO   by tgsensor.sys     │
 ├───────────────────────────┤            ├───────────────────────────┤
 │ PDO   by the PnP manager  │            │ PDO   by tgbus.sys        │
 │       (ROOT enumerator)   │            │                           │
 └───────────────────────────┘            └───────────────────────────┘
```

`tgbus.sys` appears in **both** columns in two different roles: function driver of its own devnode (left) and bus driver for the sensor (right). One driver can own objects in many stacks; one stack contains objects from several drivers.

---

## Q3. Is a GUID a hash everyone computes the same way?

> *Your question (short):* Is `DEFINE_GUID` applying a hash function to some parameters, so every party computes the same number and then does something with it? And why do we need it?

### Direct answers

1. **It isn't a hash, and nobody computes it.** A GUID (globally unique identifier) is a **128-bit random number generated once** when the code is written (I generated these two with a random-UUID generator; Visual Studio's *Tools → Create GUID* and `uuidgen` do the same). It's then **copied as a constant** into the shared header. Every party gets the same number because they **include the same header**, not because they run the same function.
2. **The numbers in `DEFINE_GUID` aren't inputs. They *are* the GUID**, split into fields.
3. **Why we need it:** a driver and an app have to agree on a name for "a TG sensor" without ever meeting and without a central authority handing out names. A random 128-bit number does that: you can pick one yourself, and nobody else on Earth will pick the same one.

Your instinct was right about one part: all parties *share one number*, and that shared number is how they find each other. The wrong part is "computed": the number carries no information, and no function produces it.

### What the macro does

```c
DEFINE_GUID(GUID_DEVINTERFACE_TGBUS,
    0xe0ba6f8c, 0xf098, 0x46bb, 0xa2, 0xc8, 0xc1, 0xf1, 0xc6, 0x88, 0x32, 0xb3);
```

A GUID is just this struct:

```c
typedef struct _GUID {
    unsigned long  Data1;      // 32 bits
    unsigned short Data2;      // 16 bits
    unsigned short Data3;      // 16 bits
    unsigned char  Data4[8];   // 64 bits
} GUID;                        // 128 bits total
```

`DEFINE_GUID(name, a, b, c, d0..d7)` expands to a constant of that struct, roughly:

```c
// with <initguid.h> included first: allocate storage (do this in ONE .c file per program)
const GUID GUID_DEVINTERFACE_TGBUS = { 0xe0ba6f8c, 0xf098, 0x46bb,
                                       { 0xa2, 0xc8, 0xc1, 0xf1, 0xc6, 0x88, 0x32, 0xb3 } };
// without <initguid.h>: only a declaration ("it exists somewhere")
extern const GUID GUID_DEVINTERFACE_TGBUS;
```

That's why each of our four programs includes `<initguid.h>` before `tg_public.h` exactly once.

The text form you see in the registry and in `tgfind` output is the same 16 bytes, printed field by field:

```
 { E0BA6F8C - F098 - 46BB - A2C8 - C1F1C68832B3 }
   Data1      Data2  Data3  Data4[0..1]  Data4[2..7]
```

You can even tell it was randomly generated: the first hex digit of the third group (`4`6BB) is the **version** digit, and `4` means "random". Every other bit is noise.

(For completeness: name-based UUIDs, versions 3 and 5, *are* made by hashing a name. You'd use them when several parties need to derive the same ID from a name independently. Windows interface GUIDs don't work that way.)

### Why a device interface needs it: a rendezvous

The driver and the app never call each other directly. The GUID is the **key both of them give to the PnP manager**:

```
  tgsensor.sys (kernel)                      PnP manager                        tgfind.exe (user)
  ─────────────────────                      ───────────                        ─────────────────
  WdfDeviceCreateDeviceInterface(            stores under the key:
     device, &GUID_DEVINTERFACE_TGSENSOR) ─► {161A90E9-...}:
                                               \\?\TGBUS#VID_7467&PID_0001#...#{161a90e9-...}
  device starts → KMDF enables it ─────────► marks it ENABLED, notifies ──────► ARRIVAL callback
                                               listeners for that key
                                                                                 CM_Get_Device_Interface_List(
                                             returns every ENABLED path ◄────── &GUID_DEVINTERFACE_TGSENSOR)
                                             under that key ──────────────────► path
                                                                                 CreateFile(path) → handle
                                                                                 → I/O manager → TOP of the
                                                                                   sensor's device stack (FDO)
```

The PnP manager keeps that table in the registry, under
`HKLM\SYSTEM\CurrentControlSet\Control\DeviceClasses\{161a90e9-79bb-4f85-989c-434a679ee6da}\`. One subkey per device that registered an interface of that class.

The GUID isn't an address and doesn't lead anywhere by itself. It's a **type tag** ("TG sensor control interface, version 1"), the way the vendor ID is a tag for "made by TG". It only becomes something openable after the PnP manager looks it up and returns a path.

Why not use a readable string like `"TgSensor"`? Anyone could pick the same string, and a collision would send your app to someone else's driver with incompatible IOCTLs. Choosing 122 random bits gives you a name with no registry and no chance of collision.

### The two other kinds of GUID in this project

| GUID | Where | What it names |
|---|---|---|
| `GUID_DEVINTERFACE_TGBUS` / `_TGSENSOR` | `tg_public.h` | **Device interface classes**: "a thing apps can open that speaks this IOCTL protocol". Invented by us. |
| `{4d36e97d-e325-11ce-bfc1-08002be10318}` | `ClassGuid` in both INFs | The **setup class** "System devices": which Device Manager category the device appears under and which install rules apply. Defined by Microsoft; we reuse it. |

Different questions, same tool (a unique 128-bit name).

---

## Map: every component and channel in this project

### Part 1 — the simulation (`hardware_sim/`)

```
  SOFTWARE (runs on the CPU)                          HARDWARE (silicon, simulated)

 ┌──────────────────────────────────┐
 │ enumerator.c                     │  [A] cfg_read32 / cfg_write32
 │  scan_bus, configure_bridge,     ├───── (bus, dev, fn, register) ─────┐
 │  size_and_assign_bar             │                                    ▼
 │  (firmware / pci.sys role)       │                      ┌─────────────────────────────┐
 │                                  │  [B] mmio_read32     │ bus.c  (root complex)       │
 │  main(): the "driver" reads the  ├───── (physical ─────►│ [A] route by POSITION:      │
 │  sensor through its BAR          │       address)       │     route_config()          │
 └──────────────────────────────────┘                      │ [B] decode by BAR ranges:   │
                                                           │     decode_memory()         │
                                                           └──────────────┬──────────────┘
                                                                          │ bus 0
          ┌────────────────────────────────┬──────────────────────────────┤
          │                                │                              │
 ┌────────┴─────────┐           ┌──────────┴─────────┐       ┌────────────┴─────────────────┐
 │ 00:00.0          │           │ 00:02.0  NIC       │       │ 00:03.0  PCI-to-PCI bridge   │
 │ host bridge      │           │ BAR0 = C0000000    │       │ buses 1..1                   │
 │                  │           │ (128 KB)           │       │ window C0100000..C01FFFFF    │
 └──────────────────┘           └────────────────────┘       └────────────┬─────────────────┘
                                                                          │ bus 1
                                                             ┌────────────┴─────────────────┐
                                                             │ 01:00.0  TG sensor           │
                                                             │ config: IDs, BAR0            │
                                                             │ BAR0 = C0100000 (4 KB):      │
                                                             │  +0 'TGS1' +4 serial +8 temp │
                                                             └──────────────────────────────┘
   The four devices are built in devices.c; nothing on the left may touch them directly.
```

| Channel | Carries | Code | Real-PCIe equivalent |
|---|---|---|---|
| **[A]** configuration access | "who are you?", BAR sizing, programming BARs and bridge bus numbers | `cfg_read32`, `cfg_write32` → `route_config` → `dev_cfg_read32/write32` | Configuration read/write packets (the CPU issues them through the ECAM window) |
| **[B]** memory-mapped I/O | reading the sensor's registers after setup | `mmio_read32` → `decode_memory` → `tg_sensor_mmio` | Memory read/write packets to a BAR address |
| *(not simulated)* DMA, MSI | bulk data into RAM; interrupts | — | Q1's channels ② and ③ |

### Part 2 — Windows (`windows/`)

```
════════════════════════════════════════════ USER MODE ═════════════════════════════════════════════

 ┌──────────────────────────────────────────┐          ┌──────────────────────────────────────────┐
 │ tgplug.exe  plays your hand: plug/unplug │          │ Plug and Play service (svchost.exe)      │
 │ tgfind.exe  an ordinary app: list/watch  │          │  starts DrvInst.exe: driver store →      │
 │                                          │          │  match INF → rank → install              │
 └─────┬─────────────────────────────┬──────┘          └────────────────────┬─────────────────────┘
       │[C] CreateFile,              │[H] cfgmgr32: interface lists,        │[G] "this devnode
       │    DeviceIoControl          │    properties, ARRIVAL/REMOVAL       │    needs a driver"
═══════╪═════════════════════════════╪══════════════════════════════════════╪═════ KERNEL MODE ═════
       ▼                             ▼                                      ▼
 ┌──────────────────────────┐   ┌──────────────────────────────────────────────────────────────────┐
 │ I/O manager              │   │ PnP manager  (owns the device tree and every devnode)            │
 │ handle → TOP of a stack; │   │ asks bus drivers for children, asks PDOs for IDs, gets drivers   │
 │ builds IRP, IoCallDriver │   │ installed, loads .sys files, calls AddDevice, sends START/REMOVE │
 └───┬─────────────────┬────┘   └──┬───▲──────────────────────────────────────────────────────┬────┘
     │[C] PLUG_IN /    │[C] READ   │   │                                                      │
     │    UNPLUG       │        [E]│   │[F] "my children changed"                          [E]│
     │                 └───────────┼───┼──────────────┐                                       │
     ▼                             ▼   │              ▼                                       ▼
 ┌─────────────────────────────────────┴─┐       ┌──────────────────────────────────────────────┐
 │ FDO  tgbus.sys                        │       │ FDO  tgsensor.sys                            │
 │  queue: PLUG_IN / UNPLUG              │       │  queue: TGSENSOR_READ                        │
 │  interface {E0BA6F8C-...}             │       │  interface {161A90E9-...}                    │
 │  child list (KMDF) ───────────────────┼──┐    │  TgSensorReadRegister()                      │
 │                                       │  │    │     │[D] internal IOCTL READ_REGISTER        │
 ├───────────────────────────────────────┤  │    ├─────▼────────────────────────────────────────┤
 │ PDO  PnP manager's ROOT enumerator    │  └───►│ PDO  tgbus.sys  (built from tgbus's child    │
 │                                       │       │      list in EvtChildListCreateDevice)       │
 │                                       │       │  "registers" = TG_PDO_CONTEXT                │
 └───────────────────────────────────────┘       └──────────────────────────────────────────────┘
   devnode Root\TgBus                              devnode TGBUS\VID_7467&PID_0001\...\00000002

 Every arrow that enters a driver passes through KMDF (Wdf01000.sys), which turns IRPs into our Evt… callbacks.
 [J] (not drawn): every TG_TRACE → DbgPrintEx → WinDbg / DebugView.
```

| Channel | From → to | Carries | Code (where to look) | When |
|---|---|---|---|---|
| **[C]** I/O requests | app → I/O manager → **top** of a stack | `CreateFile`, `DeviceIoControl` (`IRP_MJ_CREATE`, `IRP_MJ_DEVICE_CONTROL`) | `tgplug.c` `DeviceIoControl(IOCTL_TGBUS_PLUG_IN)`; `tgfind.c` `DeviceIoControl(IOCTL_TGSENSOR_READ)`; handled in `TgBusEvtIoDeviceControl`, `TgSensorEvtIoDeviceControl` | Run time (and the plug-in trigger) |
| **[D]** down the stack | FDO → PDO, same devnode | "read register" (`IRP_MJ_INTERNAL_DEVICE_CONTROL`, kernel-only) | `TgSensorReadRegister` → `TgPdoEvtIoInternalDeviceControl` | Start + run time |
| **[E]** PnP requests | PnP manager → each stack | Bus relations, `QUERY_ID`, capabilities, text, `START_DEVICE`, remove | KMDF answers most itself from what we set; calls `TgBusEvtChildListCreateDevice`, `TgSensorEvtDeviceAdd`, `TgSensorEvtPrepareHardware` | Setup time |
| **[F]** "children changed" | bus driver → PnP manager | A signal, no data: "ask me for my children again" | `WdfChildListAddOrUpdateChildDescriptionAsPresent` / `…AsMissing` (call `IoInvalidateDeviceRelations` underneath) | Plug-in / unplug |
| **[G]** installation | kernel PnP manager ↔ PnP service ↔ `DrvInst.exe` | "Devnode with these IDs needs a driver" → INF search, ranking, registry writes | `tgsensor.inf` `[Models]`, `AddService`; staged with `pnputil /add-driver` | First appearance of an instance |
| **[H]** discovery for apps | app ↔ cfgmgr32 ↔ PnP manager | Interface lists by GUID, devnode properties, parent links, arrival/removal notifications | `get_interface_list`, `CM_Get_Device_Interface_PropertyW`, `CM_Get_Parent`, `CM_Register_Notification` | Any time |
| **[J]** diagnostics | drivers → debugger | Trace text | `TG_TRACE` → `DbgPrintEx` | Any time |

How to read the map against the lecture's 16-step trace (§4.10): steps 1–3 are **[C]** + **[F]**, steps 4–6 and 10–11 are **[E]**, steps 7–8 are **[G]**, step 12 is **[D]**, steps 13–14 are **[H]**, and steps 15–16 are **[C]** + **[D]** again.

---

## Self-check

**1. A config read of the sensor's BAR0 goes through RAM: true or false? What does the CPU actually issue?**
<details><summary>Answer</summary>False. The CPU issues a load to an address in the ECAM window. The root complex claims it (it's not RAM), converts it into a configuration-read packet routed by bus/device/function, and returns the completion's data to the CPU register.</details>

**2. Name PCIe's three channels and say which one uses RAM as the meeting point.**
<details><summary>Answer</summary>① MMIO (CPU ↔ device registers, no RAM); ② DMA (device ↔ RAM, bulk data: RAM is the meeting point); ③ MSI interrupts (device writes to the interrupt controller's address, not RAM).</details>

**3. Why can a PCI scan tell you what a device is, while an I2C sweep can't?**
<details><summary>Answer</summary>A PCI device answers with standard identity registers (vendor, device, class) at fixed offsets. An I2C device only ACKs its address; what it is depends on a datasheet or a firmware description (ACPI / device tree).</details>

**4. In the sensor's stack, which object is at the top, and how does tgsensor.sys reach the one below?**
<details><summary>Answer</summary>The FDO from tgsensor.sys is at the top. It reaches the PDO (tgbus.sys) through `WdfDeviceGetIoTarget(Device)`, the lower device that KMDF remembered when the FDO was attached, by sending an internal IOCTL down.</details>

**5. Why does START go to the bottom of the stack first, and REMOVE to the top first?**
<details><summary>Answer</summary>The bus driver has to make the device reachable before the function driver can use it (start: bottom first). The function driver has to stop using the device before the bus driver forgets it (remove: top first).</details>

**6. tgbus.sys appears in two stacks. In which role in each?**
<details><summary>Answer</summary>In the Root\TgBus stack it's the function driver (FDO). In each sensor's stack it's the bus driver (PDO).</details>

**7. Two companies both use the string "SensorInterface" to name their interface; two others each run Create GUID. Which pair might collide, and why?**
<details><summary>Answer</summary>The string pair: nothing stops two people from picking the same text. The GUID pair practically can't collide: each GUID has 122 random bits, so the chance of a match is negligible without any central registry.</details>

**8. Does `GUID_DEVINTERFACE_TGSENSOR` tell the app where the sensor is?**
<details><summary>Answer</summary>No. It's a type tag. The app gives it to the PnP manager (`CM_Get_Device_Interface_List`), which returns the paths of every enabled interface of that type. The path is what gets opened, and it leads to the top of that device's stack.</details>

