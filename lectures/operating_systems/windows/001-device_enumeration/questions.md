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
> ffffc60a'1b2c4e00  \Driver\TgSensor   ffffc60a'1b2c4f50
  ffffc60a'1a9d7a30  \Driver\TgBus      ffffc60a'1a9d7b80  0000004e
!DevNode ffffc60a'1a3e1c90 :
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


---
---

Dec 15, 2026:

(Your questions, condensed from your message.)

- A device object seems to be one struct the kernel keeps in RAM. It holds a pointer to the driver, the driver implements the logic through its major-function dispatch table, and the I/O manager calls the dispatch function of that device's driver. But then I don't know what a device object is trying to represent or encapsulate. In a stack the device objects are chained like a linked list, each representing the same device but exposing different functionality.
- The driver seems to be a `.sys` file compiled from C (I used `sc` before). So the driver isn't a struct in RAM, it's the file we load?
- I'm now seeing a "driver object table", which seems connected to the `.sys` files.
- There's an object manager, a separate executive in the kernel. So why does the PnP manager own the device tree? I thought the object manager did that.
- What does the PnP manager actually do? I can't see the chain of events in the code. When I plug in a device, does it automatically enumerate? Does that create the driver or the device? I always mix up driver and device, and I don't know what the PnP manager creates.
- PCIe: with I2C you first address the device, so a sweep goes through all possible addresses. With PCIe it seems we aren't doing that. Instead we hit a configuration register location that lives inside the external device, but we don't even have the address of that device.

Answers:

# OS-Win 001 — Follow-up (Dec 15): what I think you're stuck on, and what should unlock it

> **For:** Timothy · **Date:** 2026-12-15 · Self-contained: every struct and snippet used is shown here.
> Debugger addresses are written `ffffc60a'1b2c4e00`. WinDbg itself prints a backtick there; an apostrophe is used here so markdown doesn't break.

## Core ideas (the answer key)

1. **Five different things get called "the driver" or "the device":** the `.sys` file on disk, the loaded driver code in kernel memory, the **driver object** (one struct per loaded driver), the **device object** (one struct per driver-per-device), and the **devnode** (one struct per hardware device, owned by the PnP manager).
2. **A driver object is "the driver" as the kernel sees it:** a struct the I/O manager creates when it loads a `.sys` file. It holds the table of entry points (`MajorFunction[]`, `AddDevice`, `DriverUnload`). One per driver, shared by every device that driver serves.
3. **A device object is "this driver's handle on this one device":** the thing an I/O request (IRP) is *addressed to*. It pairs *which code* (`DriverObject`) with *which state* (`DeviceExtension`) and *where in the stack* (`AttachedDevice`). Your dispatch model is exactly right.
4. **The object manager owns names, handles and reference counts for every kernel object; the PnP manager owns hardware relationships** (parent, child) in its own private structs, the devnodes. Two different trees answering two different questions.
5. **Who creates what:** the **I/O manager** creates driver objects (when it loads a `.sys`); **drivers** create device objects (bus driver → PDO, function driver → FDO); the **PnP manager** creates devnodes and *causes* everything else, but creates no driver objects or device objects itself.
6. **On real hardware, plugging in triggers enumeration automatically:** hardware event → bus driver notices → bus driver tells the PnP manager "my children changed" → the PnP manager runs its loop. In this module, `tgplug.exe` stands in for the first two steps.
7. **PCIe config access *is* an addressed access, just like I2C:** the device's address is its **position** (bus/device/function), which exists from power-on, plus a **register offset** inside it. I2C: (device address 0x48, register 0x00). PCIe: (01:00.0, register 0x00).
8. **PCIe has two kinds of address:** the **position address** (bus/device/function), used for configuration from the start, and the **memory address** (BAR), assigned during enumeration and used at run time.

---

## 0. What I think you're struggling with

Reading your message, I see three roots. Almost every question you asked hangs off one of them.

| # | Root | Where it shows up in your message |
|---|---|---|
| **R1** | **One word, five things.** "Driver" sometimes means the file, sometimes the loaded code, sometimes the driver object. "Device" sometimes means the hardware, sometimes the device object, sometimes the devnode. Until each has its own name and its own box, the sentences about them can't line up. | "the driver is not a struct in ram, but is rather the file"; "I don't know what a device object actually is"; "I always get those things wrong about the driver or the device" |
| **R2** | **Who creates what is invisible.** The chain of events lives in three places you never see: the PnP manager, the I/O manager, and KMDF. Your code is only the callbacks, so the code can't show you the chain. | "I don't see the chain of events"; "does that create the driver or create the device?"; "what the plug and play manager is even creating" |
| **R3** | **"Address" means only memory address to you.** You're treating "the device's address" as the BAR (assigned later), so configuration looks like reaching into a device you have no address for. But there's a second address space, the position address, which exists from power-on. | "we don't even have the address of that external device" |

Plus one smaller one: **two different trees** (the object manager's namespace and the PnP manager's device tree) that you've been treating as one.

That's the same pattern your clicks log keeps finding: you need to know **what each name stands for** before the sentences using it make sense. So this follow-up gives each thing its own name, then its own row in a table, and only then the chains.

Before the corrections: **a lot of your model is right.**

## 1. Your model, checked

| What you said | Verdict | The precise version |
|---|---|---|
| A device object is one struct the kernel keeps in RAM | ✅ | It's a `DEVICE_OBJECT` struct in non-paged kernel memory. A **driver** asks for it (`IoCreateDevice`; in KMDF, `WdfDeviceCreate` calls it for you). |
| It holds a pointer to the driver, and the driver implements the logic through the major-function dispatch table | ✅ | `DeviceObject->DriverObject->MajorFunction[...]`. Exactly that. |
| When a request comes in, the I/O manager invokes the dispatch function of that device's driver | ✅ | That's literally what `IoCallDriver` does (§2.3). |
| In a stack, each device object represents the same device but exposes different functionality | 🟡 | Each is a **different driver's layer of responsibility** for the same device. Apps don't choose among them: every request enters at the top and is passed down. "Different functionality" is visible to the drivers, not to apps. |
| The driver is the `.sys` file, not a struct in RAM | 🟡 | **Both, at different stages:** a file on disk → code loaded into kernel memory → a **driver object** struct describing that loaded code (§3). |
| The object manager owns the device tree | ❌ | The object manager owns **names and handles**. The PnP manager owns the **device tree** (§4). |
| Plugging in creates the driver or the device | ❌ | Plugging in makes the PnP manager create a **devnode**. Drivers create **device objects**. The I/O manager creates **driver objects** when it loads a `.sys` (§5). |
| PCIe config reaches into a device whose address we don't have | ❌ | Bus/device/function **is** its address, a position address that exists from power-on (§6). |

---

## 2. The five things called "device" or "driver"

### 2.1 The table

| # | Name | What it is | Where it lives | Created by | When | How many in this project |
|---|---|---|---|---|---|---|
| 1 | **`.sys` file** | The compiled driver: a PE image, same format as an `.exe` | Disk (the driver store) | The compiler; installed by `pnputil` / DrvInst | Build / install | 2: `tgbus.sys`, `tgsensor.sys` |
| 2 | **Loaded image** | The same code, mapped into kernel memory so the CPU can run it | Kernel memory | The memory manager, at the I/O manager's request | Driver load | 2 (one per `.sys`) |
| 3 | **Driver object** (`DRIVER_OBJECT`) | "This driver, as the kernel knows it": name + entry-point table + list of its device objects | Kernel memory; named `\Driver\TgSensor` | The **I/O manager** | Driver load, right before `DriverEntry` | 2 |
| 4 | **Device object** (`DEVICE_OBJECT`) | "This driver's handle on one device": where IRPs are sent | Kernel memory | **A driver** (`IoCreateDevice` / `WdfDeviceCreate`) | Bus driver: during enumeration (PDO). Function driver: in AddDevice (FDO). | Root\TgBus: 1 FDO (+ 1 PDO from the PnP manager's root enumerator). Each sensor: 1 PDO + 1 FDO |
| 5 | **Devnode** (`DEVICE_NODE`) | "One hardware device", as a node in the device tree: IDs, state, parent/children, pointer to its PDO | Kernel memory, private to the PnP manager | The **PnP manager** | When a bus driver reports a new child | 1 for Root\TgBus + 1 per sensor |

And the hardware itself, the thing in the slot or on the cable, is a sixth item that's not a struct at all.

A test you can use whenever a sentence confuses you: **replace the word "driver" or "device" with the row number it means.** "The PnP manager creates the device" becomes either "creates #5" (true) or "creates #4" (false), and the sentence stops being ambiguous.

### 2.2 The two structs, field by field

Abridged from the Windows Driver Kit header `wdm.h` (fields this lecture doesn't need are left out):

```c
typedef struct _DRIVER_OBJECT {            // #3: one per loaded driver
    PDEVICE_OBJECT     DeviceObject;       // first device object THIS driver created (list via NextDevice)
    PVOID              DriverStart;        // where the loaded image (#2) begins in kernel memory
    ULONG              DriverSize;
    PDRIVER_EXTENSION  DriverExtension;    // ->AddDevice: "call me when a PDO needs my FDO"
    UNICODE_STRING     DriverName;         // L"\\Driver\\TgSensor"
    PDRIVER_INITIALIZE DriverInit;         // DriverEntry
    PDRIVER_UNLOAD     DriverUnload;
    PDRIVER_DISPATCH   MajorFunction[IRP_MJ_MAXIMUM_FUNCTION + 1];   // THE dispatch table
} DRIVER_OBJECT;

typedef struct _DEVICE_OBJECT {            // #4: one per (driver, device) pair
    struct _DRIVER_OBJECT *DriverObject;   // WHICH CODE handles IRPs sent here
    struct _DEVICE_OBJECT *NextDevice;     // next device object created by the SAME driver
    struct _DEVICE_OBJECT *AttachedDevice; // the device object ABOVE this one in its stack
    ULONG                  Flags;
    PVOID                  DeviceExtension;// WHICH STATE: the driver's private data for this device
    DEVICE_TYPE            DeviceType;
    CCHAR                  StackSize;      // how many device objects are at or below this one
    /* ... */
} DEVICE_OBJECT;
```

Read those two side by side and the relationship becomes visible:

- The **driver object** holds the **code** (pointers to functions), and it's shared.
- The **device object** holds **which code** (`DriverObject`) plus **this device's data** (`DeviceExtension`) plus **its position** (`AttachedDevice`).

If you've seen classes and objects: a driver object is like a class's method table, shared by every instance. A device object is like one instance, whose `this` pointer is the `DeviceExtension`. One driver, many device objects. `tgbus.sys` has **one** driver object and **many** device objects: its bus FDO, plus one PDO per plugged-in sensor, all chained through `NextDevice`.

### 2.3 Why IRPs go to device objects, not to drivers

What does a device object *encapsulate*? Answer it by asking where an IRP is sent. It's always sent to a device object:

```c
// What IoCallDriver boils down to (simplified: the real one also advances the IRP's
// "stack location", the per-driver parameter slot, and handles a few special cases).
NTSTATUS IoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetNextIrpStackLocation(Irp);      // this layer's parameters
    PDRIVER_OBJECT driver = DeviceObject->DriverObject;          // which code?
    return driver->MajorFunction[sp->MajorFunction](DeviceObject, Irp);   // run it, WITH this device
}
```

The dispatch routine receives the **device object** as its first argument. That's how one routine in `tgbus.sys` knows whether a request is for the bus FDO or for sensor #2's PDO: each device object carries its own extension. So a device object is **the address of a (driver, device) pair**. It's the thing you can send an IRP to. That's what it represents.

KMDF adds one twist. In a KMDF driver, `WdfDriverCreate` fills `MajorFunction[]` with **KMDF's own** routines (in `Wdf01000.sys`), and KMDF calls your `Evt…` callbacks from there. That's why you never see a dispatch table in `tgsensor.c`. Illustrative `!drvobj` output for our sensor driver:

```
kd> !drvobj TgSensor 2
Driver object (ffffc60a'19e0b8e0) is for:
 \Driver\TgSensor

DriverEntry:   fffff806'3a2b1010  tgsensor!FxDriverEntry
DriverUnload:  fffff806'3a2b1200  tgsensor!FxStubDriverUnload
AddDevice:     fffff806'2f4c5a20  Wdf01000!FxDriver::AddDevice

Dispatch routines:
[00] IRP_MJ_CREATE                   fffff806'2f4b1010  Wdf01000!FxDevice::DispatchWithLock
[02] IRP_MJ_CLOSE                    fffff806'2f4b1010  Wdf01000!FxDevice::DispatchWithLock
[0e] IRP_MJ_DEVICE_CONTROL           fffff806'2f4b1010  Wdf01000!FxDevice::DispatchWithLock
[0f] IRP_MJ_INTERNAL_DEVICE_CONTROL  fffff806'2f4b1010  Wdf01000!FxDevice::DispatchWithLock
[1b] IRP_MJ_PNP                      fffff806'2f4b1010  Wdf01000!FxDevice::DispatchWithLock
```

This is very likely the **"driver object table"** you ran into: the `MajorFunction[]` array, printed one row per IRP type. `FxDriverEntry` is KMDF's small wrapper that the build links in ahead of your `DriverEntry`. Every row pointing into `Wdf01000` is KMDF taking the request and routing it to your callbacks.

### 2.4 The whole picture for one sensor, in memory

```
 DISK (driver store)      KERNEL MEMORY
 ───────────────────      ───────────────────────────────────────────────────────────────────────

 tgbus.sys    ─load─►  [tgbus code]     ◄── DriverStart ── DRIVER_OBJECT  \Driver\TgBus
                                                             MajorFunction[] → Wdf01000 routines
                                                             DeviceObject → bus FDO → sensor PDO
                                                                            (chained by NextDevice)

 tgsensor.sys ─load─►  [tgsensor code]  ◄── DriverStart ── DRIVER_OBJECT  \Driver\TgSensor
                                                             DeviceObject → sensor FDO

 The sensor's stack (DEVICE_OBJECTs):                The sensor's DEVICE_NODE (PnP manager's):
   sensor FDO   DriverObject = \Driver\TgSensor        TGBUS\VID_7467&PID_0001\...00000002
       ▲                                               hardware IDs, state,
       │ AttachedDevice                                parent = the Root\TgBus devnode
   sensor PDO   DriverObject = \Driver\TgBus   ◄────── points to its PDO
```

Three kinds of link, three different questions:

- `DriverObject->DeviceObject / NextDevice`: **"which device objects did this driver create?"** (per driver)
- `DeviceObject->AttachedDevice`: **"what's above me in this device's stack?"** (per device)
- `DEVICE_NODE → PDO`: **"which stack belongs to this hardware device?"** (per devnode)

---

## 3. From `.sys` file to driver object: the load chain

The `sc` command and the PnP manager are just two different ways of *asking* for the same load. Numbered:

1. **On disk:** `tgsensor.sys` is a file. Nothing in the kernel knows about it yet. A **service key** in the registry (`HKLM\SYSTEM\CurrentControlSet\Services\TgSensor`, created by the INF's `AddService`) says where the file is and that it's a kernel driver.
2. **Someone asks for it to be loaded:**
   - `sc start TgCounter` → the Service Control Manager (user mode) → `NtLoadDriver` system call, **or**
   - the **PnP manager**, because a devnode's installed driver names service `TgSensor`.
3. **The I/O manager** asks the memory manager to **map the image** into kernel memory, and resolve its imports (e.g. functions from `ntoskrnl.exe`, `Wdf01000.sys`). Now item #2 exists.
4. **The I/O manager creates the `DRIVER_OBJECT`** (through the object manager, so it gets the name `\Driver\TgSensor`). Now item #3 exists.
5. **The I/O manager calls `DriverEntry(DriverObject, RegistryPath)`.** The driver fills in its table. For our KMDF driver, that's this:

```c
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, TgSensorEvtDeviceAdd);   // "call me when you have a device for me"
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    //     ^ KMDF fills DriverObject->MajorFunction[] and DriverExtension->AddDevice for us
}
```

6. **What happens next depends on the kind of driver:**
   - A **legacy** driver (like a lab driver started with `sc`) has no device to wait for, so it **creates its own device object right here** in `DriverEntry`. Illustrative WDM shape:
     ```c
     // ILLUSTRATIVE legacy (non-PnP) DriverEntry: nobody will call AddDevice, so make the device yourself.
     DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = MyDispatchIoctl;   // fill the table
     IoCreateDevice(DriverObject, sizeof(MY_EXT), &name, FILE_DEVICE_UNKNOWN, 0, FALSE, &deviceObject);
     ```
   - A **PnP** driver creates **nothing** in `DriverEntry`. It waits for the PnP manager to call `AddDevice` with a PDO (§5).

So: **file (#1) → loaded image (#2) → driver object (#3) → `DriverEntry` fills its table → device objects (#4) come later, made by the driver.**

---

## 4. Object manager vs PnP manager: two trees

### 4.1 What each one is for

| | Object manager | PnP manager |
|---|---|---|
| Question it answers | "What is this **name** / **handle**, and who may use it?" | "What **hardware** is connected to what, and what state is it in?" |
| Manages | Every kind of kernel object: processes, threads, files, events, sections, **driver objects, device objects**, symbolic links… | Devnodes, hardware IDs, driver installation, start/stop/remove, resource assignment |
| Its tree | The **object namespace**: directories like `\Driver`, `\Device`, `\GLOBAL??` | The **device tree**: parent bus → child device |
| Tree means | "This name is stored in this directory" | "This device was found on this bus" |
| WinDbg | `!object \Driver` | `!devnode 0 1` |

The object manager is a **general service** that other parts of the kernel use. When the I/O manager creates a driver object or a driver creates a device object, the object manager gives it an object header, a reference count, security, and (optionally) a name. But the object manager has no idea that one device object is "the child of" another, or that a sensor sits on a TG bus. **That relationship isn't a naming relationship, so it isn't the object manager's business.** The PnP manager keeps it in its own `DEVICE_NODE` structs (linked parent / child / sibling), which aren't object-manager objects at all.

### 4.2 The two trees, side by side

```
 OBJECT NAMESPACE (object manager)            DEVICE TREE (PnP manager)
 "where is this name filed?"                  "what is connected to what?"

 \                                            HTREE\ROOT\0                  (root devnode)
 ├── Driver                                   └── ROOT\SYSTEM\0001          (Root\TgBus)
 │   ├── TgBus     ← DRIVER_OBJECT                ├── TGBUS\...\00000001    PDO = \Device\0000004d
 │   └── TgSensor  ← DRIVER_OBJECT                └── TGBUS\...\00000002    PDO = \Device\0000004e
 ├── Device
 │   ├── 0000004d  ← sensor #1's PDO
 │   └── 0000004e  ← sensor #2's PDO
 └── GLOBAL??
     └── TGBUS#VID_7467&PID_0001#...#{161a90e9-...}   ← symbolic link → \Device\0000004e
```

The two trees **meet at device objects**. A device object is an object-manager object (so it can have a name like `\Device\0000004e`), *and* it's what a devnode points to.

This also finishes the story of the **interface path** from the main lecture. When `tgfind.exe` opens `\\?\TGBUS#VID_7467&PID_0001#...#{161a90e9-...}`:

1. The **object manager** resolves the name: it's a symbolic link in `\GLOBAL??` pointing to `\Device\0000004e`, sensor #2's **PDO**.
2. The **I/O manager** doesn't send the create request to the PDO itself. It sends it to the **top of the stack attached to that PDO**, the FDO from `tgsensor.sys`.

Object manager: names. I/O manager: requests. PnP manager: hardware relationships.

---

## 5. What the PnP manager actually does (and what it doesn't create)

### 5.1 Who creates what

| Thing | Created by | Triggered by | In this project's code |
|---|---|---|---|
| **Devnode** (#5) | **PnP manager** | A bus driver reports a new child | Not in our code (inside the kernel) |
| **PDO** (#4, bottom) | **Bus driver** | The PnP manager asks "who are your children?" | `TgBusEvtChildListCreateDevice` → `WdfDeviceCreate` |
| **Driver object** (#3) | **I/O manager** | The PnP manager needs a driver that isn't loaded yet | Not in our code; our `DriverEntry` runs right after |
| **FDO** (#4, top) | **Function driver** | The PnP manager calls its AddDevice with the PDO | `TgSensorEvtDeviceAdd` → `WdfDeviceCreate` |
| Registry entries (`Enum\...`, `Services\...`) | PnP manager + DrvInst (user mode) | New devnode / driver install | `tgsensor.inf` describes what to write |

The PnP manager **creates devnodes and orchestrates**. It never creates a driver object or a device object itself. A mnemonic:

> **Devices are found. Drivers are chosen. Drivers make device objects. The PnP manager makes devnodes. The I/O manager makes driver objects when it loads a `.sys`.**

### 5.2 The chain you can't see in the code

You don't see the chain because **it's the PnP manager's loop**, and your code is only the callbacks it reaches. Here's that loop written out as pseudo-code. It's **illustrative**: the real code is spread across many functions and runs asynchronously on worker threads, but the order is right:

```c
// ILLUSTRATIVE PSEUDO-CODE: what the PnP manager does after a bus driver says "my children changed".
void PnpEnumerateChildren(DEVICE_NODE *parent)
{
    // (a) Ask the bus. The IRP enters at the TOP of the parent's stack; for TG, KMDF in tgbus.sys answers.
    DEVICE_RELATIONS *kids = SendPnpIrp(TopOf(parent->Pdo), IRP_MN_QUERY_DEVICE_RELATIONS, BusRelations);
                                         // ^ during this, KMDF calls TgBusEvtChildListCreateDevice -> new PDOs

    for (each pdo in kids) {
        if (HasDeviceNode(pdo)) continue;                        // seen before: nothing to do

        // (b) Create the devnode and ask the PDO who it is.
        DEVICE_NODE *dn = NewDeviceNode(parent, pdo);            // <-- the ONE thing the PnP manager creates
        dn->DeviceId    = SendPnpIrp(pdo, IRP_MN_QUERY_ID, BusQueryDeviceID);
        dn->HardwareIds = SendPnpIrp(pdo, IRP_MN_QUERY_ID, BusQueryHardwareIDs);
        dn->InstanceId  = SendPnpIrp(pdo, IRP_MN_QUERY_ID, BusQueryInstanceID);
        dn->Caps        = SendPnpIrp(pdo, IRP_MN_QUERY_CAPABILITIES);

        // (c) Make sure a driver is installed for it (user mode: Plug and Play service -> DrvInst.exe).
        if (!DriverInstalledFor(dn))
            AskUserModeToInstallDriver(dn);                      // matches INFs against HardwareIds

        // (d) Load the function driver if needed: I/O manager maps tgsensor.sys,
        //     creates DRIVER_OBJECT \Driver\TgSensor, calls its DriverEntry.
        DRIVER_OBJECT *fn = LoadDriverIfNeeded(ServiceOf(dn));   // "TgSensor"

        // (e) Let the driver build its layer of the stack.
        fn->DriverExtension->AddDevice(fn, pdo);                 // -> TgSensorEvtDeviceAdd -> FDO created, attached

        // (f) Give it resources and start it. START goes down the stack; the PDO completes it first.
        CM_RESOURCE_LIST *res = AssignResources(dn);             // BARs/interrupts for PCI; none for TG
        SendPnpIrp(TopOf(pdo), IRP_MN_START_DEVICE, res);        // -> TgSensorEvtPrepareHardware

        // (g) The new device might itself be a bus. Recurse.
        PnpEnumerateChildren(dn);
    }
}
```

Mapped onto our code and the main lecture's 16-step trace:

| Pseudo-code | Our code that runs | Main lecture trace step |
|---|---|---|
| trigger | `TgBusReportPresent` → `WdfChildListAddOrUpdateChildDescriptionAsPresent` | 3 |
| (a) | `TgBusEvtChildListCreateDevice` | 4–5 |
| (b) | KMDF answers from what the create callback set | 6 |
| (c) | nothing of ours runs; DrvInst reads `tgsensor.inf` | 7–8 |
| (d) | `DriverEntry` in `tgsensor.c` | 9 |
| (e) | `TgSensorEvtDeviceAdd` | 10 |
| (f) | `TgSensorEvtPrepareHardware` → `TgPdoEvtIoInternalDeviceControl` | 11–12 |
| after (f) | KMDF enables the interface → `tgfind watch` prints ARRIVAL | 13–14 |

### 5.3 Does plugging in enumerate automatically?

**Yes, on real hardware.** The chain is:

1. **Physical event:** you plug in a USB device; the hub's port sees the voltage change.
2. **Hardware notification:** the hub reports a port-status change; the USB controller raises an interrupt.
3. **The bus driver notices** (its interrupt handling runs, it reads the port status) and calls `IoInvalidateDeviceRelations` on its devnode: "my children changed".
4. **The PnP manager runs the loop above.**

In this module, **`tgplug.exe` stands in for steps 1–2** (there's no real cable on a software bus). The bus driver's reaction, step 3, is real code: `TgBusReportPresent`. Everything from step 4 onward is exactly what happens for a real device.

---

## 6. PCIe: you do have the address. There are two kinds.

### 6.1 Your I2C picture is the right picture

Look at how you read a register on an I2C temperature sensor:

```
 START  [ 0x48 | W ]  [ register 0x00 ]  RESTART  [ 0x48 | R ]  [ data ]  STOP
          ▲                  ▲
          device address     register inside that device
```

Two levels: **which device**, then **which register inside it**. And the device address `0x48` is known **before anything is configured**, because it's fixed by the chip and its address pins.

A PCIe configuration read has exactly the same two levels:

```
 [ CfgRd   bus 01 : device 00 : function 0   register 0x00 ]  →  [ Completion  data = 0x00017467 ]
             ▲                                   ▲
             device address (position)           register inside that device
```

| | I2C | PCIe configuration |
|---|---|---|
| **Which device** | 7-bit address (e.g. `0x48`) | Bus : device : function (e.g. `01:00.0`) |
| Where that address comes from | Fixed in the chip (plus address pins) | **The device's position in the PCIe tree**: which bus it's on, which slot |
| Known before configuration? | Yes | Yes. That's the whole point |
| **Which register** | Register byte you send after the address | Register offset inside the device's 4 KB config block (`0x00` = vendor/device ID) |
| Sweep | Try addresses `0x08..0x77`, watch for ACK | Try every bus:device:function, watch for a completion (absent → all ones) |

So when you write "we are trying to hit this configuration register location, but we don't even have the address of that external device", the fix is: **the bus/device/function *is* the address of the external device.** "Register 0x00" is the location *inside* it. The scan really is a sweep, over positions instead of 7-bit numbers.

### 6.2 Why the position address exists from power-on

PCIe links are **point-to-point**: each link has exactly two ends. So "which device on this link?" is never a question. Behind a given port there's one device, and it's always device number 0. A device's position is fully described by **which bus it's on** (bus number) plus **which function** of it you mean.

- **Bus 0** is wired to the root complex. It exists at power-on.
- **Every other bus number** sits behind a bridge or switch port. Software hands those numbers out during the scan, top-down: "the bus behind this port is bus 1" (written into the port's secondary/subordinate registers, exactly what `configure_bridge` did in the simulation).
- The device **doesn't need to know its own address in advance.** It accepts the configuration request that arrives on its link and remembers the bus and device number from it. (The PCIe spec requires a function to capture its bus and device numbers from the configuration writes it receives.)

How the packet finds the TG sensor at `01:00.0`:

```
 CPU ─► root complex ─────────────────────────► root port / bridge ─────────────► TG sensor
        "bus 1 is behind the port whose          secondary=1, subordinate=1         (only device on
         range is 1..1 → send it there"          "bus 1 is my own link →            this link: it's
                                                  deliver as a local (Type 0)       device 0, it
                                                  config request"                   accepts it)
```

Each hop compares the **bus number** in the packet against the range software programmed. That's routing by position, the `route_config()` function from the simulation, reproduced here:

```c
// From hardware_sim/bus.c: a bridge forwards a config access only for bus numbers
// in [secondary, subordinate], which SOFTWARE wrote into it.
static pci_device *route_config(pci_bus *bus, uint8_t this_bus_no, uint8_t target_bus, uint8_t dev)
{
    if (target_bus == this_bus_no)
        return bus->slot[dev];                      // we're on the right bus: pick by device number
    for (int i = 0; i < 32; i++) {
        pci_device *d = bus->slot[i];
        if (!d || !d->secondary) continue;          // only bridges forward
        uint32_t buses = dev_cfg_read32(d, PCI_BRIDGE_BUSES);
        uint8_t secondary   = (buses >> 8) & 0xFF;
        uint8_t subordinate = (buses >> 16) & 0xFF;
        if (secondary != 0 && target_bus >= secondary && target_bus <= subordinate)
            return route_config(d->secondary, secondary, target_bus, dev);
    }
    return NULL;                                    // nobody there → caller returns all ones
}
```

### 6.3 Where the "memory address" fits: the second kind

| | Position address (configuration) | Memory address (BAR) |
|---|---|---|
| Form | bus : device : function + register offset | A physical address, e.g. `0xC0100008` |
| Exists | From power-on (bus 0) / as soon as a bridge's bus range is programmed | Only after software writes the BAR during enumeration |
| Used for | Discovering and configuring: IDs, BAR sizing, enabling | Run-time register access by the driver |
| Routed by | Bus number ranges in bridges | Address windows in bridges + each device's BAR comparators |

**ECAM** ties them together. The CPU can only issue memory loads, so the position address is *spelled* as a memory address inside a special window:

```
 ECAM address = ECAM_BASE + (bus << 20) + (device << 15) + (function << 12) + register
              = 0xE0000000 + (1 << 20)  + 0             + 0                + 0x000     (illustrative base)
              = 0xE0100000   → the root complex turns this into  [CfgRd 01:00.0 reg 0x00]
```

So the "predetermined location" you noticed is predetermined **inside** each device (register `0x00` is always the vendor ID). The bus/device/function bits in the ECAM address choose **which** device. Every device has its own 4 KB slot in that window, at a position computed from where it's plugged in.

**Your original question, answered in one line:** you never reach into a device without its address. Configuration uses the device's position address, which exists before any memory address is assigned, and one of the first things configuration does is give it a memory address (the BAR) for later.

---

## 7. Self-check

**1. Name the five things that get called "driver" or "device", and say who creates each.**
<details><summary>Answer</summary>The .sys file (compiler / installer); the loaded image (memory manager, at the I/O manager's request); the driver object (I/O manager, at load time); the device object (a driver: bus driver → PDO, function driver → FDO); the devnode (PnP manager, when a bus reports a new child).</details>

**2. `tgbus.sys` is loaded and three sensors are plugged in. How many driver objects belong to it, and how many device objects does it own?**
<details><summary>Answer</summary>One driver object (\Driver\TgBus). Four device objects: its bus FDO plus one PDO per sensor, chained through NextDevice. (The PDO under Root\TgBus belongs to the PnP manager's root enumerator, not to tgbus.sys.)</details>

**3. How does one dispatch routine in `tgbus.sys` know whether a request is for the bus or for sensor #2?**
<details><summary>Answer</summary>IoCallDriver passes the device object as the first argument. Each device object has its own DeviceExtension (in KMDF, its own context and queues), so the same code acts on different state.</details>

**4. Which manager resolves the interface path `\\?\TGBUS#...`, and which one decides that the create request goes to tgsensor's FDO rather than the PDO?**
<details><summary>Answer</summary>The object manager resolves the name (a symbolic link in \GLOBAL?? to the PDO's name, e.g. \Device\0000004e). The I/O manager sends the request to the top of the stack attached to that device object, the FDO.</details>

**5. Does the PnP manager create the FDO? If not, what exactly does it do to make the FDO exist?**
<details><summary>Answer</summary>No. It makes sure the function driver is installed and loaded (the I/O manager creates the driver object and runs DriverEntry), then calls the driver's AddDevice with the PDO. The driver creates the FDO (WdfDeviceCreate) and attaches it on top of the PDO.</details>

**6. On real USB hardware, what replaces `tgplug.exe`?**
<details><summary>Answer</summary>The physical plug-in, detected by the hub (port status change), signalled by an interrupt, noticed by the hub's bus driver, which then calls IoInvalidateDeviceRelations. From there the PnP manager's loop is identical.</details>

**7. Fill in the analogy: an I2C register read is (device 0x48, register 0x00). A PCIe config read of the TG sensor's vendor ID is (____, ____).**
<details><summary>Answer</summary>(bus 01 : device 00 : function 0, register 0x00). The first part is the device's position address; the second is the register inside it.</details>

**8. Why can the root complex route a config read to bus 1 before the TG sensor has any memory address, and when can it NOT?**
<details><summary>Answer</summary>Config requests are routed by bus number, not memory address, so no BAR is needed. It can't reach bus 1 until software has programmed the bridge in front of it with a secondary..subordinate range that includes 1. Until then, reads of 01:00.0 return all ones.</details>

**9. Say it back (recall prompt for a walk):** *"Trace what gets created, by whom, and in what order, from the moment a TG sensor is plugged in until `tgfind` can open it. Use the five names, never just 'the driver' or 'the device'."*

---
---

Dec 17, 2026:

(Your talk-through, condensed into the claims it makes. The full text was a pasted voice note.)

1. Surprised that a driver object points to a device object ("the first device that driver created"). I thought drivers were mostly independent of their devices.
2. A device object has pointers to the device immediately above and immediately below, plus a pointer to its driver object. `NextDevice` is "created by the same driver", so one driver creates and fills out all the devices in this chain.
3. USB example: the USB driver has one driver object; the I/O manager allocates it and passes it to `DriverEntry`, which fills in the fields.
4. Who loaded it? Guess: the PnP manager noticed the hub was plugged in, checked the INF files for that hardware, found the `.sys` file, and called `DriverEntry`.
5. At that point there's a driver object at `\Driver\TgBus` but no device yet, so I don't understand who created the device object its `DeviceObject` field points to, or why it points at one specific one.
6. Plug in a mouse: the hub driver gets the hardware interrupt and notices it must load the mouse's driver. It "invalidates all of its children", the most compatible INF is found, and the PnP manager creates the mouse's driver object and calls its `DriverEntry`. Now there are two driver objects in kernel memory.
7. Next the linked list that acts as a stack gets built. It's not a LeetCode push/pop stack; it's a linked list showing the direction of flow, like ASP.NET Core middleware.
8. The same driver code can process many IRPs at the same time, which is OK because we have separate *something*.
9. The I/O manager creates the IRP and calls the dispatch function of the first driver in the stack. Going down, "the driver remains constant and we go through the devices"?
10. `IoCallDriver` seems to take the same IRP and the same device object on every call and get a different `IO_STACK_LOCATION` each time, so we recursively go down the *same* driver's dispatch table, only possibly calling a different function based on the IRP's frame?

Answers:

# OS-Win 001 — Follow-up (Dec 17): your talk-through, checked

> **For:** Timothy · **Date:** 2026-12-17 · Self-contained: every struct and snippet used is shown here.

## Core ideas (the answer key)

1. **A device object sits on two different chains:** `NextDevice` links all device objects made by **one driver** (across many devices); the stack links the device objects of **one device** (made by **different drivers**). Mixing these two up is the single biggest correction here.
2. **`DriverObject->DeviceObject` is bookkeeping, not a link to "the" device:** it's the head of the list of device objects this driver has created so far. It's `NULL` until the driver creates one, and the I/O manager maintains it for the driver.
3. **Driver *code* stays independent of any particular device;** the driver *object* just keeps a list of the instances it currently serves.
4. **A bus driver doesn't load drivers.** When a device appears, it only reports "my list of children is stale" (`IoInvalidateDeviceRelations`), then creates a **PDO** when the PnP manager asks.
5. **The I/O manager creates driver objects** (at the PnP manager's request). The PnP manager creates devnodes.
6. **The step your trace skipped:** after the mouse driver's `DriverEntry`, the PnP manager calls its **AddDevice** with the mouse's PDO. That's where the mouse's FDO is created and stacked on the PDO.
7. **Going down a stack, the driver changes at every layer:** each device object points to a *different* driver object. The IRP stays the same; the device object, and therefore the driver, changes at each hop.
8. **An IRP carries one `IO_STACK_LOCATION` per layer:** a parameter slot for each driver it will visit. That array is the part of the I/O system that really behaves like a stack.
9. **Your middleware comparison is a good one:** each layer can handle the request, change it, pass it down, and run code on the way back up (a completion routine, like code after `await next()`).

---

## 1. Your claims, checked

| # | Your claim | Verdict | Precise version |
|---|---|---|---|
| 1 | A driver object points to the first device it created, though drivers seem independent of devices | ✅ fact, ❓ the surprise is fair | Both are true: the *code* is device-independent, and the *driver object* keeps a list of the instances it currently serves (§2). |
| 2a | A device object has pointers to the device above and below | 🟡 | The documented struct has only **above** (`AttachedDevice`). The **below** pointer is kept by the driver that attached (KMDF keeps it for you: `WdfDeviceGetIoTarget`). |
| 2b | `NextDevice` = same driver, so one driver creates all the devices in the chain | ❌ | Two different chains. `NextDevice` = **all device objects of one driver**. The stack = **one device's** device objects, from **different** drivers (§2.2). |
| 3 | The I/O manager allocates the driver object and passes it to `DriverEntry`, which fills it in | ✅ | Exactly. |
| 4 | The PnP manager noticed the hub, checked INFs, found the `.sys`, called `DriverEntry` | 🟡 | The **parent bus driver** noticed and reported it. The **INF match** happens once at install time (user mode, DrvInst). The **I/O manager** maps the `.sys`, creates the driver object and calls `DriverEntry`. The PnP manager *requests* the load. |
| 5 | Driver object exists, no device yet, so who made the device object it points to? | ✅ + answered | Correct: at that moment `DriverObject->DeviceObject` is **`NULL`**. Nothing has been created yet. It gets filled in later, when the driver itself creates a device object (§2.1). |
| 6a | The hub driver gets the interrupt and notices it must load the mouse's driver | ❌ | The hub driver only **reports a change**. It never loads drivers or reads INFs. |
| 6b | "Invalidate all of its children" | 🟡 | `IoInvalidateDeviceRelations(hubPdo, BusRelations)`: it invalidates the **list** of children ("my list is out of date, ask me again"), not the children themselves. Existing children aren't touched. |
| 6c | The PnP manager creates the mouse's driver object | ❌ | The I/O manager does, at the PnP manager's request. |
| 6d | Then there are two driver objects | ✅ | Yes (a real USB mouse involves several more; see §3.2). |
| 6e | (Missing step) | — | Before `DriverEntry`, the hub driver created the mouse's **PDO**. After `DriverEntry`, the PnP manager calls the mouse driver's **AddDevice(PDO)**, which creates the **FDO** and attaches it. Without those two steps there's no stack (§3). |
| 7 | Not a push/pop stack; a linked list that gives the direction of flow, like ASP.NET Core middleware | ✅ | A strong comparison. §4 shows where it holds exactly and where it differs. |
| 8 | Same driver code, many IRPs at once, OK because "separate something" | ✅ (fill in the blank) | Separate **IRPs** (each request's own parameters and buffers), separate **device objects/extensions** (each device's own state), separate **threads** (each with its own call stack). Data shared between them still needs a lock. |
| 9 | Going down, the driver stays constant and we move through the devices | ❌ | The **IRP** stays constant. Each hop goes to the next **device object**, which belongs to a **different driver** (§5). |
| 10 | `IoCallDriver` gets the same IRP and the same device object each call; we recurse into the same driver's table | ❌ (close) | Same **IRP**, yes. The **device object is the next-lower one**, passed in by the caller, so its `DriverObject` is a different driver with a different table. The `IO_STACK_LOCATION` changes too: one slot per layer (§5). |

---

## 2. Why a driver object points to a device object

### 2.1 What the field is

From `wdm.h` (abridged):

```c
typedef struct _DRIVER_OBJECT {
    PDEVICE_OBJECT DeviceObject;      // HEAD of the list of device objects THIS driver has created.
                                      // NULL right after DriverEntry starts. The I/O manager links
                                      // each new device object in when the driver calls IoCreateDevice,
                                      // and unlinks it on IoDeleteDevice.
    /* ... DriverStart, DriverExtension (->AddDevice), DriverName, DriverUnload ... */
    PDRIVER_DISPATCH MajorFunction[IRP_MJ_MAXIMUM_FUNCTION + 1];
} DRIVER_OBJECT;

typedef struct _DEVICE_OBJECT {
    struct _DRIVER_OBJECT *DriverObject;    // the driver whose code handles IRPs sent HERE
    struct _DEVICE_OBJECT *NextDevice;      // next device object created by the SAME driver  (horizontal)
    struct _DEVICE_OBJECT *AttachedDevice;  // device object ABOVE this one in ITS stack       (vertical)
    PVOID                  DeviceExtension; // this device's state, for this driver
    /* ... */
} DEVICE_OBJECT;
```

So your "who created this random device object?" moment came from looking at the field too early. At that point it's empty. Here's how it gets filled for `tgbus.sys`:

1. **Load:** the I/O manager creates `\Driver\TgBus`; `DeviceObject = NULL`. `DriverEntry` runs and fills in the table. Still `NULL`.
2. **AddDevice for Root\TgBus:** the driver creates its **bus FDO**. The I/O manager links it in: `DeviceObject = bus FDO`.
3. **A sensor is reported, and the PnP manager asks for children:** the driver creates a **PDO for sensor #1**. It's linked into the same list: `bus FDO → (NextDevice) → sensor #1 PDO`.
4. **Another sensor:** `... → sensor #2 PDO`. (The order inside the list is an implementation detail; what matters is that it holds every device object this driver currently owns.)

"The first device that driver created" is the doc's shorthand for "the head of the list".

### 2.2 Why that list exists

The I/O manager needs to answer **"which device objects does this driver still own?"**, and a driver's code never has to walk the list itself. The main use: **a driver can't be unloaded while any device object it created still exists**, because an IRP might still arrive at it and jump into code that's no longer in memory. Debuggers use the list too: `!drvobj TgBus 1` lists exactly these device objects.

That matches your instinct. The **code** is independent of devices, and one copy serves them all. The **driver object** is a record of the loaded driver, and part of that record is "the instances I'm serving right now".

### 2.3 The two chains, drawn as a grid

This is the picture behind claim 2b. **Columns are drivers** (the `NextDevice` chains). **Rows are device stacks** (the `AttachedDevice` chains). Every box is one device object, and it sits on exactly one chain of each kind:

```
                        \Driver\TgSensor        \Driver\TgBus            root enumerator (PnP mgr)
                        DeviceObject list       DeviceObject list        DeviceObject list
                               │                       │                         │
                               │                       ▼                         ▼
 Root\TgBus's stack            │                 [ bus FDO ] ◄────────────── [ root PDO ]
                               │                       │
                               ▼                       ▼ NextDevice
 sensor #1's stack      [ sensor #1 FDO ] ◄──── [ sensor #1 PDO ]
                               │                       │
                               ▼ NextDevice            ▼ NextDevice
 sensor #2's stack      [ sensor #2 FDO ] ◄──── [ sensor #2 PDO ]

   ◄────  = AttachedDevice: from a device object to the one ABOVE it in the same stack (a row)
   ▼      = DeviceObject / NextDevice: the next device object made by the SAME driver (a column)
```

The same information as a table:

| Device object | Created by (its `DriverObject`) | In which driver's `NextDevice` list | In which stack | Above it (`AttachedDevice`) |
|---|---|---|---|---|
| root PDO | PnP manager's root enumerator | root enumerator's | Root\TgBus | bus FDO |
| bus FDO | tgbus.sys | **tgbus.sys** | Root\TgBus | — (top) |
| sensor #1 PDO | tgbus.sys | **tgbus.sys** | sensor #1 | sensor #1 FDO |
| sensor #1 FDO | tgsensor.sys | **tgsensor.sys** | sensor #1 | — (top) |
| sensor #2 PDO | tgbus.sys | **tgbus.sys** | sensor #2 | sensor #2 FDO |
| sensor #2 FDO | tgsensor.sys | **tgsensor.sys** | sensor #2 | — (top) |

Read down the "created by" column: **the bus FDO and both sensor PDOs belong to `tgbus.sys`, yet they're in three different stacks.** And each sensor's stack holds objects from **two different drivers**. So "one driver creates all the devices in this chain" is backwards for stacks. A stack is almost always *several* drivers. A `NextDevice` chain is always *one* driver, spread across *several* stacks.

---

## 3. The USB mouse, corrected step by step

### 3.1 Your story, with the missing steps added

Starting point: the hub's own stack already exists and is started (hub PDO from the layer below, hub FDO from the hub driver). Nothing is plugged into port 3.

1. **Hardware:** you plug in the mouse. The hub sees the port's state change and reports it; an interrupt brings the news into the kernel. *(Your version: ✅.)*
2. **The hub driver** reads the port status: "port 3: new device". It talks to the mouse just enough to **read its descriptor** (vendor ID, product ID, class), then calls
   `IoInvalidateDeviceRelations(hubPdo, BusRelations)`: "my list of children is out of date". **It does not load anything.** *(Your version said it notices it must load a driver: ❌.)*
3. **The PnP manager** (on a worker thread, later) sends `IRP_MN_QUERY_DEVICE_RELATIONS / BusRelations` to the hub's stack.
4. **The hub driver creates the mouse's PDO** and returns the updated list. *(Missing from your version.)* In our project this is `TgBusEvtChildListCreateDevice`.
5. **The PnP manager** creates a **devnode** for the new PDO and asks it for its hardware IDs (`USB\VID_045E&PID_0040…`).
6. **Driver selection** (first time only, in user mode, DrvInst): match the IDs against the INFs in the driver store, rank them, install the best. *(Your "most compatible INF": ✅, but it's a user-mode step and only on first appearance.)*
7. **The I/O manager** maps the driver's `.sys`, **creates its driver object**, and calls `DriverEntry`, which fills in the table. *(Your version said the PnP manager creates it: ❌, the I/O manager does, at the PnP manager's request.)* If that driver is already loaded for another mouse, this step is skipped. One driver object serves both mice.
8. **The PnP manager calls the driver's AddDevice(mouse PDO).** The driver creates the mouse's **FDO** (now linked into *that driver's* `NextDevice` list) and **attaches it on top of the PDO** (now the PDO's `AttachedDevice` points to it). *(Missing from your version.)* In our project this is `TgSensorEvtDeviceAdd`.
9. **Start:** resources, `IRP_MN_START_DEVICE` (down the stack: PDO first), then the driver's start callback (`TgSensorEvtPrepareHardware`).

Step 8 is the answer to "who builds the linked list?": **each driver attaches its own device object to the top of the current stack, in its AddDevice, and the PnP manager decides the order** by calling the AddDevice routines bottom-up: lower filters, then the function driver, then upper filters.

The attach step, which KMDF does for you inside `WdfDeviceCreate`, looks like this in raw WDM (illustrative):

```c
// ILLUSTRATIVE WDM AddDevice: create my device object and put it on top of the stack.
NTSTATUS MyAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT fdo;
    IoCreateDevice(DriverObject, sizeof(MY_EXT), NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
          // ^ the I/O manager links fdo into DriverObject->DeviceObject / NextDevice  (horizontal chain)
    PMY_EXT ext = fdo->DeviceExtension;
    ext->Lower = IoAttachDeviceToDeviceStack(fdo, Pdo);
          // ^ old top's AttachedDevice = fdo; returns the old top = MY "below" pointer  (vertical chain)
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
```

Those two calls are the two chains from §2.3, in two lines: `IoCreateDevice` builds the **horizontal** one, `IoAttachDeviceToDeviceStack` builds the **vertical** one.

### 3.2 (Aside) A real USB mouse has more layers

🔵 Contract-level only: you don't need these names, just the shape. A real USB mouse isn't one driver on one PDO. It's a column of drivers, each one a bus driver for the next layer up: the USB hub driver creates the device's PDO; a HID-over-USB driver turns it into a HID bus and creates a HID PDO; a HID mouse driver sits on that; a generic mouse class driver sits above, so every mouse looks the same to the rest of Windows. Same pattern as our TG bus, just more levels. Each level repeats steps 2–9.

---

## 4. The stack vs ASP.NET Core middleware

Your comparison holds at the level that matters:

| ASP.NET Core middleware | Device stack |
|---|---|
| Ordered chain, built at startup by `app.Use…` calls | Ordered chain, built at AddDevice time by attach calls |
| Request enters at the first middleware | IRP enters at the **top** device object |
| Each middleware can handle it and stop (short-circuit) | Each driver can complete the IRP and stop |
| …or call `await next(context)` | …or call `IoCallDriver(lower, Irp)` |
| Code after `await next()` runs on the way back | A **completion routine** runs on the way back up |
| One `HttpContext` flows through | One **IRP** flows through |

Two differences worth knowing:

1. **Who builds it.** You wrote the middleware order in `Program.cs`. Nobody writes a device stack in one place: each driver attaches itself, and the PnP manager decides the order (bus driver at the bottom, filters around the function driver).
2. **Per-layer data.** An `HttpContext` is one shared object. An IRP has **a separate parameter slot for each layer**, the `IO_STACK_LOCATION` array. That array really is used like a stack (§5), which is part of why the name stuck.

---

## 5. How an IRP actually goes down (claims 9 and 10)

### 5.1 The IRP's shape

Abridged:

```c
typedef struct _IRP {
    IO_STATUS_BLOCK IoStatus;          // final result: Status + Information (bytes)
    CHAR            StackCount;        // how many slots = how many layers the IRP can visit
    CHAR            CurrentLocation;   // which slot is "mine" for the driver running right now
    /* ... buffers (SystemBuffer / MdlAddress / UserBuffer), thread, cancel info ... */
    /* followed in memory by: IO_STACK_LOCATION slots[StackCount]                     */
} IRP;

typedef struct _IO_STACK_LOCATION {    // ONE PER LAYER: this layer's view of the request
    UCHAR MajorFunction;               // e.g. IRP_MJ_DEVICE_CONTROL
    UCHAR MinorFunction;               // e.g. IRP_MN_START_DEVICE for PnP IRPs
    union { /* Parameters: IOCTL code + buffer lengths, read offset + length, ... */ } Parameters;
    PDEVICE_OBJECT         DeviceObject;      // which device object this slot is for
    PIO_COMPLETION_ROUTINE CompletionRoutine; // "call me on the way back up" (set by the layer ABOVE)
    PVOID                  Context;
} IO_STACK_LOCATION;
```

When the I/O manager builds an IRP for the sensor's stack, it allocates **one slot per device object in that stack** (the top device object's `StackSize` says how many). It fills in the **top layer's slot** and calls the top device object.

### 5.2 What `IoCallDriver` changes at each hop

Here's the simplified `IoCallDriver` again, this time annotated against your claim:

```c
NTSTATUS IoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    Irp->CurrentLocation--;                                  // move to the NEXT slot (the lower layer's)
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    sp->DeviceObject = DeviceObject;                         // this slot belongs to THIS device object
    PDRIVER_OBJECT driver = DeviceObject->DriverObject;      // <-- whose driver? the one that CREATED
                                                             //     the device object passed in
    return driver->MajorFunction[sp->MajorFunction](DeviceObject, Irp);
}
```

Who passes in `DeviceObject`? **The caller.** A driver passing an IRP down calls `IoCallDriver(ext->Lower, Irp)`, its **below** pointer. That's a different device object, created by a different driver:

```c
// ILLUSTRATIVE WDM pass-through: a layer that doesn't handle this IRP forwards it.
NTSTATUS MyDispatchPassThrough(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PMY_EXT ext = DeviceObject->DeviceExtension;    // MY state for THIS device
    IoCopyCurrentIrpStackLocationToNext(Irp);       // fill the lower layer's slot with the same parameters
    IoSetCompletionRoutine(Irp, MyOnTheWayBack, ext, TRUE, TRUE, TRUE);  // "code after await next()"
    return IoCallDriver(ext->Lower, Irp);           // DIFFERENT device object -> DIFFERENT driver's table
}
```

So per hop:

| | Changes at each hop? |
|---|---|
| The **IRP** (same memory, same buffers, same final status) | **No.** This is what you were picturing as "the same object". |
| The **device object** passed to `IoCallDriver` | **Yes.** It's the next one down. |
| The **driver** whose dispatch table runs | **Yes**, because the new device object's `DriverObject` is a different driver. |
| The **stack location** (slot) | **Yes**, one slot per layer. |
| The **major function** in the slot | **Usually no.** A read stays a read, an IOCTL stays an IOCTL. The *driver* changes, not the kind of request. |

So it *is* a nested chain of calls (the CPU's call stack grows with each hop), but it isn't recursion into the same driver. It's **one hop per layer, into a different driver each time**, with that layer's own slot. Your picture had the IRP and the driver held constant; the correct picture holds the **IRP** constant and moves through **device objects → drivers**.

### 5.3 In this project

In `tgsensor.c`, the sensor driver doesn't forward the app's IRP. It **handles** `IOCTL_TGSENSOR_READ` itself, and to get a register value it sends a **new, separate** request down (`WdfIoTargetSendInternalIoctlSynchronously`, which KMDF builds as a new IRP addressed to the PDO below). Both patterns are normal:

- **Forward the same IRP** (filters, pass-through): the table in §5.2.
- **Complete it yourself, issuing your own requests down to get the work done** (function drivers, like ours):

```
 tgfind.exe ── IRP A: IRP_MJ_DEVICE_CONTROL (READ) ──► sensor FDO  (tgsensor.sys)
                                                          │  handles A itself:
                                                          │  IRP B: IRP_MJ_INTERNAL_DEVICE_CONTROL (READ_REGISTER)
                                                          ▼
                                                       sensor PDO  (tgbus.sys) completes B with the value
                                                          │
                                  tgsensor.sys completes A with the temperature ◄──┘
```

---

## 6. Self-check

**1. Right after `DriverEntry` returns for `tgsensor.sys`, what's in `DriverObject->DeviceObject`? When does it first change?**
<details><summary>Answer</summary>NULL. It changes when the driver creates its first device object: in AddDevice, when the PnP manager hands it the first sensor's PDO (WdfDeviceCreate → IoCreateDevice, and the I/O manager links it in).</details>

**2. Two sensors are plugged in. Which device objects are on tgbus.sys's `NextDevice` list, and which drivers own the device objects in sensor #2's stack?**
<details><summary>Answer</summary>tgbus.sys's list: the bus FDO, sensor #1's PDO, sensor #2's PDO. Sensor #2's stack: the PDO (tgbus.sys) and the FDO (tgsensor.sys), two different drivers.</details>

**3. When the mouse is plugged in, what exactly does the hub driver do, and what does it NOT do?**
<details><summary>Answer</summary>It notices the port change, reads the device's descriptor, calls IoInvalidateDeviceRelations(BusRelations), and later creates the mouse's PDO when the PnP manager asks for children. It does not read INFs, choose a driver, load a driver, or create the FDO.</details>

**4. Which two calls in a WDM AddDevice build the two chains, and which chain does each build?**
<details><summary>Answer</summary>IoCreateDevice links the new device object into its driver's DeviceObject/NextDevice list (horizontal, per driver). IoAttachDeviceToDeviceStack sets the old top's AttachedDevice to it and returns the old top as the new driver's "below" pointer (vertical, per device stack).</details>

**5. An IRP goes from an upper filter to the function driver to the bus driver. Which of these change at each hop: the IRP, the device object, the driver, the stack location, the major function?**
<details><summary>Answer</summary>The IRP stays the same. The device object, the driver and the stack location change at each hop. The major function usually stays the same (a read stays a read).</details>

**6. Map `await next(context)` and "code after it" onto the device-stack world.**
<details><summary>Answer</summary>await next(context) ≈ IoCallDriver(lowerDeviceObject, Irp) (in KMDF, sending the request to the I/O target). Code after it ≈ a completion routine, set by the upper layer with IoSetCompletionRoutine, which runs as the IRP travels back up after a lower driver completes it.</details>

**7. Say it back (recall prompt for a walk):** *"Draw the grid: columns are drivers, rows are device stacks, for two plugged-in TG sensors. Name which pointer links each column and which links each row, and which call in AddDevice creates each link."*
