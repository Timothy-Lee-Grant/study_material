# Lecture OS-Win 001 — Device Enumeration: How a Device Gets Found, Configured, Matched to a Driver, and Opened

> **For:** Timothy · **Date:** 2026-12-12 · **Folder:** `lectures/operating_systems/windows/001-device_enumeration/`
> **Prerequisites:** none. Everything this lecture uses is shown inside it, code included. (If you've read `windows_os/lectures/006` or `009`, some words will look familiar; you don't need them.)
> **Why this lecture:** you said you've been trying to understand *how device enumeration works and how the operating system is going to configure all of this*, and that seeing actual code would help. So this module comes with code for every actor: the **device**, the **bus**, the **software that enumerates**, a Windows **bus driver**, a Windows **function driver**, the **INF files** that connect them, and the **applications** that find the result. The lecture walks through that code, with each snippet placed right next to the explanation that uses it.

---

## Core ideas (the answer key)

1. **Enumeration = a bus driver asking the hardware "what is attached?" and reporting the answer as a list of children.** It's done per bus, by the driver that owns that bus, and it repeats whenever something changes, not just at boot.
2. **Two kinds of hardware:** *discoverable* buses (PCIe, USB) can be asked "who is there?"; *non-discoverable* parts (on-chip blocks, many sensors) must be *described* by firmware tables (ACPI on PCs, device tree on many Arm boards).
3. **PCI discovery works before any device has an address** because configuration accesses are routed by *position* (bus, device, function), not by memory address. No device present = the read returns all ones (`0xFFFF` vendor ID).
4. **Software configures a device by writing its registers.** Writing all ones to a BAR and reading back reveals its size (`size = ~(readback & ~0xF) + 1`). Writing an address into the BAR makes the device answer that address range. There's no central router: each device compares addresses against its own BARs.
5. **On Windows, a bus driver creates one PDO per child and answers the PnP manager's questions** (IDs, capabilities, text, resources). The PnP manager, not the bus driver, decides what happens next.
6. **Hardware IDs are strings the bus driver builds from the device's identity fields**, most specific first (`TGBUS\VID_7467&PID_0001&REV_01`, then `TGBUS\VID_7467&PID_0001`). They're the only link between a device and a driver.
7. **Windows picks the function driver by matching those IDs against INF files** in the driver store and ranking the matches (hardware-ID match beats compatible-ID match; earlier in the list beats later; signature also counts). No match → the device exists but has no driver (Device Manager problem code 28).
8. **The function driver never finds its device.** The PnP manager loads it, calls `AddDevice` to stack its FDO on the PDO, then sends *start*. Only after start does the driver touch hardware (and, for PCI, receive its BAR address as an assigned resource).
9. **Applications find devices through device interfaces**: the driver enables an interface of a class GUID; apps ask cfgmgr32 for every enabled interface of that class, or subscribe to arrival/removal notifications, then open the returned path.
10. **Every step happens at setup time;** at run time, reads and writes travel through an already-built path (handle → FDO → PDO → hardware) with no enumeration involved.

---

## Table of Contents

- [0. Direct answers](#0-direct-answers)
- [1. The map: who is involved and where each one runs](#1-the-map-who-is-involved-and-where-each-one-runs)
- [2. What's in this module](#2-whats-in-this-module)
- [3. Part 1 — On the wire: PCI enumeration from both sides](#3-part-1--on-the-wire-pci-enumeration-from-both-sides)
- [4. Part 2 — Windows: from "the bus found something" to "an app opened it"](#4-part-2--windows-from-the-bus-found-something-to-an-app-opened-it)
- [5. Running it in your VM](#5-running-it-in-your-vm)
- [6. Linux preview](#6-linux-preview)
- [7. Misconceptions](#7-misconceptions)
- [8. Interview relevance: a triage ladder for "my device doesn't work"](#8-interview-relevance-a-triage-ladder-for-my-device-doesnt-work)
- [9. Self-check](#9-self-check)
- [10. What was verified, and how](#10-what-was-verified-and-how)
- [Sources](#sources)

---

## 0. Direct answers

**"How does device enumeration work?"**

1. Each **bus** has a driver (or firmware code) that knows how to ask *that kind of bus* what's attached. PCI: read a register at every position and see who answers. USB: the hub detects a new device electrically, then the host asks it for its descriptor.
2. The bus driver turns each answer into a **child** with an identity (vendor, product, revision, class, serial) and reports the list upward.
3. On Windows, the **PnP manager** receives that list, creates a **device node** for each new child, asks it for its **hardware IDs**, finds a matching **INF**, loads the **function driver**, and **starts** the device.
4. It's **recursive**: a device found on one bus can itself be a bus (a PCI bridge, a USB hub, or our TG bus), whose driver enumerates *its* children. The whole system is a tree built this way, starting from a root.

**"How does the OS configure all of this?"**

5. For buses with addresses (PCI), software **asks each device how much address space it needs** (BAR sizing), picks a free range, and **writes that range into the device**. After that, the device itself responds to those addresses. Firmware usually does this first at boot; the OS's PCI driver reads the result and keeps it or reassigns it.
6. The PnP manager then hands each function driver its **assigned resources** (address ranges, interrupts) in the *start* request. The driver maps the range and starts reading registers.

**"Should this live in `lectures/` or `examples/`?"** In `lectures/operating_systems/`, where you put it. The lecture is the thing you read; the code exists to be read *through* the lecture (and run, if you want). `examples/` fits standalone showcases like the PowerShell video project. `lectures/operating_systems/README.md` records this decision and the folder conventions.

---

## 1. The map: who is involved and where each one runs

Enumeration feels confusing mostly because "the OS" is really eight different actors. Here they are, bottom to top. 🟢 = own it, 🔵 = know the contract, ⚫ = black box for now.

| # | Actor | What it is | Where it runs | Its job in enumeration | Tag |
|---|---|---|---|---|---|
| 1 | **Device** | Silicon on a card or chip | Hardware | Holds identity registers; reveals BAR sizes; answers addresses software programs into it | 🟢 |
| 2 | **Bus / root complex / bridges** | Wires and address decoders | Hardware | Route configuration accesses by position; route memory accesses by programmed ranges | 🟢 |
| 3 | **Firmware** (UEFI) + **ACPI tables** | Code in flash + description tables mostly written by the board maker | CPU, before the OS | Does a first PCI enumeration to boot; hands the OS tables describing non-discoverable hardware and the address windows | 🔵 |
| 4 | **PnP manager** (kernel part) | Part of `ntoskrnl.exe` | Kernel | Owns the device tree: asks bus drivers for children, asks children for IDs, loads drivers, sends start/remove | 🟢 |
| 5 | **Bus drivers** (`acpi.sys`, `pci.sys`, `usbhub3.sys`, our `tgbus.sys`) | Kernel drivers | Kernel | Find children on their bus; create a **PDO** per child; answer the PnP manager's questions about it | 🟢 |
| 6 | **Device installation** (user-mode PnP service + `DrvInst.exe`) | A Windows service and the process it starts | User mode, SYSTEM account | Search the driver store for INFs matching the IDs, rank them, install the best one | 🔵 |
| 7 | **Function drivers** (our `tgsensor.sys`) | Kernel drivers | Kernel | Create an **FDO** on top of the PDO; get resources at start; talk to the device; enable a device interface | 🟢 |
| 8 | **KMDF** (`Wdf01000.sys`) | The kernel-mode driver framework | Kernel | Translates PnP requests into callbacks in our drivers (we never handle raw PnP requests ourselves) | 🔵 |
| 9 | **Applications** (our `tgfind.exe`) | Normal programs | User mode | Ask "which devices of class X are ready?" and open them | 🟢 |

Keep one more distinction in mind the whole time:

| Setup time (enumeration, this lecture) | Run time (after setup) |
|---|---|
| Discover devices, size and assign address ranges, build the device tree, choose and load drivers, start devices, enable interfaces | App reads/writes through a handle; driver touches registers at the address it was given; nothing is searched for or looked up |
| Happens at boot **and** whenever a bus reports a change (hot-plug) | Happens millions of times, on a path that's already wired |

---

## 2. What's in this module

```
001-device_enumeration/
├── 001-device_enumeration.md      ← this lecture
├── README.md                      ← file map + build/run commands
├── hardware_sim/                  ← PART 1: runs anywhere with a C compiler (Mac, Pi, VM)
│   ├── pci_config.h               ←   the register layout (the PCI "contract")
│   ├── sim.h                      ←   the simulated machine's types
│   ├── devices.c                  ←   THE DEVICE: what the silicon in each card does
│   ├── bus.c                      ←   THE BUS: routing and address decoding
│   ├── enumerator.c               ←   THE ENUMERATING SOFTWARE (firmware / OS PCI driver role)
│   └── Makefile
└── windows/                       ← PART 2: real Windows code for your Windows 11 VM
    ├── include/tg_public.h        ←   contract shared by all four programs (IDs, GUIDs, IOCTLs)
    ├── tgbus/tgbus.c, tgbus.inf   ←   BUS DRIVER: enumerates TG devices, creates their PDOs
    ├── tgsensor/tgsensor.c, .inf  ←   FUNCTION DRIVER: what Windows loads for a TG sensor
    └── apps/tgplug.c, tgfind.c    ←   pretend hot-plug events; an app that finds sensors
```

Why two parts? Because no single runnable program can show everything:

- **Part 1** shows the bottom of the stack, *the device and the bus*, which on real hardware is silicon you can't read. So it's simulated in plain C, with the device logic and the enumerating software kept in separate files that can only talk through "hardware" accesses. You can run it on your Mac in one second.
- **Part 2** shows everything Windows does *above* the bus, with real KMDF drivers you can build and load in your VM. Its bus is a software bus (devices are "plugged in" by a command), because you can't add a real PCI card to a VM at will. Everything above the line "the bus driver learned a device exists" is exactly what happens for a real device.

Section 4.12 maps our software bus onto `pci.sys` and `usbhub3.sys`, so you can see where the two parts meet.

---

## 3. Part 1 — On the wire: PCI enumeration from both sides

### 3.1 What a device looks like to software: configuration space 🟢

Every PCI/PCIe function has a small block of registers called **configuration space**: 256 bytes (4 KB on PCIe). The first 64 bytes have a **standard layout**, so software that knows nothing about the device can still ask: *who are you, what kind of device are you, how much address space do you need?*

Here's the part of the layout this module uses (`hardware_sim/pci_config.h`):

```c
// --- Offsets shared by every header type (all accesses in this simulation are 32-bit) ---
#define PCI_ID              0x00  // bits 15:0 vendor ID, bits 31:16 device ID         (read-only)
#define PCI_COMMAND_STATUS  0x04  // bits 15:0 command, bits 31:16 status
#define   PCI_CMD_MEMORY    0x0002 //   command bit 1: "respond to memory addresses in my BARs"
#define PCI_CLASS_REV       0x08  // bits 7:0 revision, 15:8 prog-if, 23:16 subclass, 31:24 class (read-only)
#define PCI_HEADER          0x0C  // bits 23:16 header type: bit 7 = multi-function, bits 6:0 = layout
#define   PCI_HEADER_ENDPOINT 0x00 //   type 0: an ordinary device (has six BARs)
#define   PCI_HEADER_BRIDGE   0x01 //   type 1: a PCI-to-PCI bridge (has bus numbers + windows)

// --- Type 0 (endpoint) ---
#define PCI_BAR0            0x10  // six Base Address Registers: 0x10, 0x14, ... 0x24
#define PCI_NUM_BARS        6
#define PCI_SUBSYSTEM       0x2C  // bits 15:0 subsystem vendor, 31:16 subsystem ID (read-only)

// --- Type 1 (bridge) ---
#define PCI_BRIDGE_BUSES    0x18  // bits 7:0 primary, 15:8 secondary, 23:16 subordinate bus number
#define PCI_BRIDGE_MEMWIN   0x20  // bits 15:0 memory base, 31:16 memory limit (each holds address bits 31:20)
```

What each number stands for:

| Field | Stands for | Who decides its value |
|---|---|---|
| **Vendor ID** (e.g. `8086`) | Which company made it. Assigned by PCI-SIG. | Burned into the device |
| **Device ID** (e.g. `100E`) | Which product, chosen by that vendor | Burned in |
| **Class / subclass** (e.g. `02.00` = Ethernet) | What kind of device, in a standard numbering | Burned in |
| **BAR** (Base Address Register) | Where in the physical address space the device's own registers appear | **Software writes it** |
| **Command bit 1** | "Respond to memory accesses in my BAR ranges: yes/no" | **Software writes it** |
| **Bridge bus numbers** | Which bus numbers live behind this bridge | **Software writes them** |

The first three rows are what *identification* uses. The last three are what *configuration* means: the device doesn't decide where it lives, software does.

### 3.2 The device's code 🟢

On real hardware this is logic in silicon. Nobody calls it: it reacts when a transaction addressed to it arrives. In the simulation, each device is a struct holding its config bytes plus a few facts fixed in silicon (`hardware_sim/sim.h`):

```c
typedef struct pci_device {
    const char *label;              // for printing ONLY; real hardware has no name string
    uint8_t     cfg[256];           // the configuration space, as the device stores it
    uint32_t    bar_size[PCI_NUM_BARS]; // bytes each BAR decodes (0 = unused). Fixed in silicon.
    uint32_t  (*mmio_read)(struct pci_device *dev, uint32_t offset); // registers behind BAR0
    struct pci_bus *secondary;      // bridges only: the bus on the far side
    uint32_t    reads;              // device-private state (the sensor uses it)
} pci_device;
```

The interesting behavior is what happens when software **writes** a config register (`hardware_sim/devices.c`):

```c
void dev_cfg_write32(pci_device *d, uint8_t off, uint32_t value)
{
    off &= 0xFC;
    uint8_t layout = (get32(d, PCI_HEADER) >> 16) & 0x7F;

    if (off == PCI_COMMAND_STATUS) {                 // command bits are writable, status is not
        put32(d, off, (get32(d, off) & 0xFFFF0000u) | (value & 0xFFFFu));
        return;
    }
    if (layout == PCI_HEADER_ENDPOINT && off >= PCI_BAR0 && off < PCI_BAR0 + 4 * PCI_NUM_BARS) {
        int bar = (off - PCI_BAR0) / 4;
        uint32_t size = d->bar_size[bar];
        if (size == 0) return;                       // unimplemented BAR: hard-wired to 0
        // THE SIZING RULE. The BAR only has flip-flops for the address bits ABOVE its size.
        // A 4 KB BAR cannot store bits 11:0 - they always read back as 0.
        // (Bits 3:0 are type bits: 0 = 32-bit, non-prefetchable memory.)
        uint32_t writable = ~(size - 1);
        put32(d, off, value & writable);
        return;
    }
    if (layout == PCI_HEADER_BRIDGE && (off == PCI_BRIDGE_BUSES || off == PCI_BRIDGE_MEMWIN)) {
        put32(d, off, value);                        // bus numbers and window are plain storage
        return;
    }
    // Everything else (IDs, class, header type) is read-only: the write is ignored.
}
```

Three behaviors to notice:

1. **IDs ignore writes.** Software can't change who a device is.
2. **A BAR only stores the bits above its size.** This one hardware fact is the entire trick behind BAR sizing (§3.5).
3. **A bridge's bus numbers and window are plain storage.** The bridge does nothing useful until software fills them in.

And here's the TG sensor itself, with its register file: what a driver will see at `BAR0 + offset`:

```c
#define TGS_REG_ID      0x00  // reads 'TGS1': lets a driver confirm it found the right hardware
#define TGS_REG_SERIAL  0x04
#define TGS_REG_TEMP    0x08  // temperature in hundredths of a degree C

static uint32_t tg_sensor_mmio(pci_device *d, uint32_t offset)
{
    switch (offset) {
    case TGS_REG_ID:     return 0x31534754u;        // bytes 'T','G','S','1' in little-endian order
    case TGS_REG_SERIAL: return get32(d, 0x40);     // serial kept in a device-specific config register
    case TGS_REG_TEMP:   return 2150 + (d->reads++ % 5) * 10;  // 21.50 C, 21.60 C, ...
    default:             return 0;
    }
}

pci_device *make_tg_sensor(uint32_t serial)
{
    // 0x7467 is a made-up vendor ID for this course ("tg"). Real vendor IDs are assigned by PCI-SIG.
    pci_device *d = new_device("TG sensor", 0x7467, 0x0001, PCI_CLASS_SIGNAL, 0x80, 0x01, PCI_HEADER_ENDPOINT);
    put32(d, PCI_SUBSYSTEM, (0x0001u << 16) | 0x7467);
    put32(d, 0x40, serial);
    d->bar_size[0] = 4 * 1024;                       // one 4 KB page of registers
    d->mmio_read = tg_sensor_mmio;
    return d;
}
```

The other devices on the pretend motherboard use real IDs you'll see in QEMU and VMs: an Intel host bridge (`8086:29C0`), the Intel e1000 network card (`8086:100E`, 128 KB BAR), and a QEMU PCI-to-PCI bridge (`1B36:0001`). The sensor sits **behind the bridge**, so the scan has to go one level deep.

### 3.3 The bus's code: routing without addresses 🟢

The CPU can do exactly two kinds of things to PCI, and the enumerating software is only allowed those two (`hardware_sim/sim.h`):

```c
uint32_t cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset);
void     cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset, uint32_t value);
uint32_t mmio_read32(uint32_t phys_addr);
```

**Configuration accesses are addressed by position**: bus number, device number (slot 0–31), function number, register offset. That's why enumeration is possible at all: you can talk to a device before it has any memory address. (On real x86 and Arm machines these accesses are themselves memory reads in a special window called ECAM, whose base address the firmware publishes in an ACPI table called MCFG. The routing by bus/device/function is the same. ⚫ for now.)

How a config access finds its target (`hardware_sim/bus.c`):

```c
// A bridge forwards config accesses only for bus numbers inside the range
// software wrote into it: secondary <= target_bus <= subordinate.
// An unprogrammed bridge has secondary = 0, so nothing behind it is reachable yet.
static pci_device *route_config(pci_bus *bus, uint8_t this_bus_no, uint8_t target_bus, uint8_t dev)
{
    if (target_bus == this_bus_no)
        return bus->slot[dev];

    for (int i = 0; i < 32; i++) {
        pci_device *d = bus->slot[i];
        if (!d || !d->secondary) continue;                 // only bridges forward
        uint32_t buses = dev_cfg_read32(d, PCI_BRIDGE_BUSES);
        uint8_t secondary   = (buses >> 8) & 0xFF;
        uint8_t subordinate = (buses >> 16) & 0xFF;
        if (secondary != 0 && target_bus >= secondary && target_bus <= subordinate)
            return route_config(d->secondary, secondary, target_bus, dev);
    }
    return NULL;
}

uint32_t cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset)
{
    pci_device *d = (fn == 0) ? route_config(root_bus, 0, bus, dev) : NULL;
    // Nobody answered ("master abort"): the root complex returns all ones.
    // That's why a vendor ID of 0xFFFF means "no device here".
    return d ? dev_cfg_read32(d, offset) : 0xFFFFFFFFu;
}
```

Two rules come out of this code, and the enumerator depends on both:

- **Empty slot → all ones.** No device drives the bus, so the read returns `0xFFFFFFFF`. `0xFFFF` is not a valid vendor ID, so software reads it as "nobody home".
- **Bus numbers aren't wired. Software assigns them.** A bridge forwards only the bus numbers written into it. Before that, the sensor on the far side is unreachable even though it's physically there.

**Memory accesses** are different: they carry a physical address, and every device checks it against its own BARs:

```c
// Every device (and bridge) compares the address against its own registers.
// There is no central lookup table: the "map" is the set of BAR values that
// software programmed into the devices.
static pci_device *decode_memory(pci_bus *bus, uint32_t addr, uint32_t *offset_out)
{
    for (int i = 0; i < 32; i++) {
        pci_device *d = bus->slot[i];
        if (!d) continue;
        uint32_t cmd = dev_cfg_read32(d, PCI_COMMAND_STATUS) & 0xFFFF;
        if (!(cmd & PCI_CMD_MEMORY)) continue;             // decoding switched off: ignore all addresses

        if (d->secondary) {                                // bridge: forward if inside its window
            uint32_t win = dev_cfg_read32(d, PCI_BRIDGE_MEMWIN);
            uint32_t base  = (win & 0xFFF0u) << 16;               // address bits 31:20
            uint32_t limit = ((win >> 16) & 0xFFF0u) << 16 | 0xFFFFF;
            if (addr >= base && addr <= limit) {
                pci_device *t = decode_memory(d->secondary, addr, offset_out);
                if (t) return t;
            }
            continue;
        }
        for (int b = 0; b < PCI_NUM_BARS; b++) {           // endpoint: compare against each BAR
            uint32_t size = d->bar_size[b];
            if (!size) continue;
            uint32_t base = dev_cfg_read32(d, PCI_BAR0 + 4 * b) & ~0xFu;
            if (addr >= base && addr < base + size) {
                *offset_out = addr - base;
                return d;
            }
        }
    }
    return NULL;
}
```

(The loop is how a simulation expresses it. In silicon, every device's comparator checks the address at the same moment, and the one that matches claims the transaction.)

### 3.4 The enumerator: the scan loop 🟢

Now switch sides. This is the **software**: firmware at boot, or the OS's PCI bus driver later. It has no pointer to any device. It learns everything through `cfg_read32`/`cfg_write32` (`hardware_sim/enumerator.c`):

```c
static void scan_bus(uint8_t bus, int depth)
{
    for (uint8_t dev = 0; dev < 32; dev++) {
        uint32_t id = cfg_read32(bus, dev, 0, PCI_ID);
        if ((id & 0xFFFF) == 0xFFFF) continue;             // all ones = nobody home

        found_device *f = &found[found_count++];
        memset(f, 0, sizeof *f);
        f->bus = bus; f->dev = dev; f->fn = 0; f->depth = depth;
        f->vendor = id & 0xFFFF;
        f->device = id >> 16;
        uint32_t cr = cfg_read32(bus, dev, 0, PCI_CLASS_REV);
        f->cls = cr >> 24; f->subcls = (cr >> 16) & 0xFF; f->rev = cr & 0xFF;
        uint8_t layout = (cfg_read32(bus, dev, 0, PCI_HEADER) >> 16) & 0x7F;
        f->is_bridge = (layout == PCI_HEADER_BRIDGE);

        /* ...print a line... */

        if (f->is_bridge) {
            configure_bridge(bus, dev, depth);
        } else {
            uint32_t ss = cfg_read32(bus, dev, 0, PCI_SUBSYSTEM);
            f->subsys_vendor = ss & 0xFFFF; f->subsys_id = ss >> 16;
            for (int bar = 0; bar < PCI_NUM_BARS; bar++) {
                uint32_t base = 0;
                uint32_t size = size_and_assign_bar(bus, dev, bar, &base, depth);
                if (bar == 0 && size) { f->bar0_base = base; f->bar0_size = size; }
            }
        }
        // Finally: allow the function to respond to its memory range(s).
        uint32_t cmd = cfg_read32(bus, dev, 0, PCI_COMMAND_STATUS);
        cfg_write32(bus, dev, 0, PCI_COMMAND_STATUS, cmd | PCI_CMD_MEMORY);
    }
}
```

Per position, the algorithm is:

1. **Probe:** read the vendor ID. All ones → skip.
2. **Identify:** read device ID, class, revision, subsystem. (This becomes the hardware ID later.)
3. **Classify:** header type 1 = bridge → go configure the bus behind it (§3.6). Otherwise it's an endpoint.
4. **Configure:** size each BAR and give it an address (§3.5).
5. **Enable:** set the command register's memory bit. Only now does the device respond to its range.

A note on scope: real code also checks function numbers 1–7 when the header type's bit 7 says the device is *multi-function*, handles 64-bit BARs (two registers combined), I/O-space BARs, and prefetchable windows. The simulation leaves those out on purpose. They're variations on the same moves.

### 3.5 BAR sizing, derived step by step 🟢

This is the step that usually feels like magic, so let's derive it, using the TG sensor (4 KB BAR) as the example. Every number gets its meaning first.

**Name the quantities.**
- `size` = how many bytes of registers the device has behind this BAR. A power of two, fixed in silicon. Here, 4096 = `0x1000`.
- `writable` = which bits of the BAR register actually exist (have flip-flops). From §3.2: `writable = ~(size − 1)`.
- `readback` = what software reads after writing.

**Derive what the device stores.**

1. `size − 1` = `0x00000FFF`: a 1 in every bit position *inside* one 4 KB block (bits 11:0).
2. `writable = ~(size − 1)` = `0xFFFFF000`: a 1 in every bit position *above* the block. Those are the only bits a 4 KB BAR can store. That's also why any base address it holds is a multiple of 4096: the low 12 bits are always 0.
3. Software writes `0xFFFFFFFF`. The device stores `0xFFFFFFFF & writable` = `0xFFFFF000`.
4. Software reads back `readback = 0xFFFFF000`.

**Derive the size from the readback (software's side).**

5. Clear the 4 type bits: `mask = readback & ~0xF` = `0xFFFFF000`. (Here they were already 0. A prefetchable or 64-bit BAR would have type bits set.)
6. `~mask` = `0x00000FFF` = `size − 1` (undoing step 2).
7. `size = ~mask + 1` = `0x1000` = 4096. ✔

**Verify with the network card.** 128 KB = `0x20000`. `size − 1` = `0x1FFFF`, so `writable` = `0xFFFE0000`. Readback `0xFFFE0000` → `~` = `0x1FFFF` → `+1` = `0x20000`. ✔ That's exactly what the run prints in §3.7.

**Then assign:**

8. Round the next free address up to a multiple of `size` (natural alignment, required because the low bits can't be stored): `base = align_up(next_mmio, size)`.
9. Write `base` into the BAR. The device stores it, since its low bits are already zero.
10. Advance `next_mmio = base + size`.

In code (`hardware_sim/enumerator.c`):

```c
static uint32_t size_and_assign_bar(uint8_t bus, uint8_t dev, int bar, uint32_t *base_out, int depth)
{
    uint8_t off = PCI_BAR0 + 4 * bar;

    uint32_t original = cfg_read32(bus, dev, 0, off);
    cfg_write32(bus, dev, 0, off, 0xFFFFFFFFu);            // step 1: write all ones
    uint32_t readback = cfg_read32(bus, dev, 0, off);      // step 2: read back what stuck
    cfg_write32(bus, dev, 0, off, original);               // (restore while we think)
    if (readback == 0) return 0;                           // nothing stuck: no BAR here

    uint32_t mask = readback & ~0xFu;                      // step 3: drop the 4 type bits
    uint32_t size = ~mask + 1;                             // step 4: lowest set bit = size
    uint32_t base = align_up(next_mmio, size);             // step 5: naturally aligned slot
    cfg_write32(bus, dev, 0, off, base);                   // step 6: program the BAR
    next_mmio = base + size;
    /* ...print... */
    *base_out = base;
    return size;
}
```

(The comment numbers in the code count the code's own steps, not the derivation's.) Where does `next_mmio` start? At `MMIO_WINDOW_START = 0xC0000000`. On a real PC, that window, the stretch of physical addresses reserved for devices rather than RAM, is described to the OS by the firmware in ACPI (the PCI root bridge's resource list). Software can only hand out addresses inside it.

### 3.6 Bridges: why the tree is walked depth-first 🔵

A bridge needs two ranges programmed before anything behind it works: **bus numbers** (for config accesses) and a **memory window** (for memory accesses). The trouble is that you don't know how many buses or how much memory lies behind a bridge until you've explored it. So you explore first and close the range afterwards:

```c
static void configure_bridge(uint8_t bus, uint8_t dev, int depth)
{
    uint8_t secondary = next_bus++;
    // Temporarily claim every bus number above `secondary`, so config accesses for
    // anything behind this bridge are forwarded while we explore.
    cfg_write32(bus, dev, 0, PCI_BRIDGE_BUSES, (0xFFu << 16) | ((uint32_t)secondary << 8) | bus);

    next_mmio = align_up(next_mmio, 1u << 20);             // bridge windows have 1 MB granularity
    uint32_t window_base = next_mmio;

    scan_bus(secondary, depth + 1);                        // depth-first: the tree below first

    uint8_t subordinate = next_bus - 1;                    // highest bus number found below
    cfg_write32(bus, dev, 0, PCI_BRIDGE_BUSES, ((uint32_t)subordinate << 16) | ((uint32_t)secondary << 8) | bus);

    next_mmio = align_up(next_mmio, 1u << 20);
    if (next_mmio == window_base) next_mmio += 1u << 20;   // keep a 1 MB window even if empty
    uint32_t window_limit = next_mmio - 1;
    cfg_write32(bus, dev, 0, PCI_BRIDGE_MEMWIN,
                ((window_limit >> 16) & 0xFFF0u) << 16 | ((window_base >> 16) & 0xFFF0u));
}
```

Read it as a recursion with a clear contract: *"after `configure_bridge` returns, the bridge forwards exactly the bus numbers and addresses used by everything below it."* That's why the result is a **tree**: bus 0 → bridge → bus 1 → (more bridges → more buses). It's also why both ends of a bus-number range are just numbers in registers: `secondary..subordinate` is a closed range that software computed.

### 3.7 The run, annotated 🟢

`make run` on any machine. This is the real output, captured 2026-12-12:

```
=== Before enumeration ===
config read 00:03.0 vendor/device = 00011B36  (the bridge answers; config needs no address)
config read 01:00.0 vendor/device = FFFFFFFF  (bus 1 does not exist yet: no bridge forwards it)
memory read at C0100000          = FFFFFFFF  (nobody decodes this address yet)

=== Enumeration: depth-first scan from bus 0 ===
00:00.0  vendor 8086 device 29C0 class 06.00
00:02.0  vendor 8086 device 100E class 02.00
  BAR0: wrote FFFFFFFF, read back FFFE0000 -> size 128 KB -> assigned C0000000..C001FFFF
00:03.0  vendor 1B36 device 0001 class 06.04  (bridge)
  bridge: secondary bus = 1, exploring behind it...
    01:00.0  vendor 7467 device 0001 class 11.80
      BAR0: wrote FFFFFFFF, read back FFFFF000 -> size 4 KB -> assigned C0100000..C0100FFF
  bridge: buses 1..1, memory window C0100000..C01FFFFF

=== What software now knows (and how each OS names it) ===
  Linux 0000:00:00.0   Windows PCI\VEN_8086&DEV_29C0&SUBSYS_00000000&REV_02     -> (bus driver handles it)
  Linux 0000:00:02.0   Windows PCI\VEN_8086&DEV_100E&SUBSYS_001E8086&REV_03     -> e1000 network driver
                         BAR0 = C0000000 (128 KB)
  Linux 0000:00:03.0   Windows PCI\VEN_1B36&DEV_0001&REV_00                     -> (bus driver handles it)
  Linux 0000:01:00.0   Windows PCI\VEN_7467&DEV_0001&SUBSYS_00017467&REV_01     -> tgsensor driver
                         BAR0 = C0100000 (4 KB)

=== A driver uses the address it was given ===
tgsensor: BAR0 at C0100000
  read C0100000 (ID register)     = 31534754 'TGS1'
  read C0100004 (serial register) = 1001
  read C0100008 (temperature)     = 2150 -> 21.50 C
  read C0100008 (temperature)     = 2160 -> 21.60 C
  read C0100008 (temperature)     = 2170 -> 21.70 C
  read C0102000 (past the BAR)    = FFFFFFFF (still unclaimed)
```

Line by line:

| Output | What it shows |
|---|---|
| `00:03.0 ... = 00011B36` | Config access works **before** anything is configured: vendor `1B36`, device `0001`. Position is enough. |
| `01:00.0 ... = FFFFFFFF` | The sensor is physically there, but bus 1 doesn't exist yet. No bridge has been told to forward bus number 1. |
| `memory read at C0100000 = FFFFFFFF` | Remember this address. Before enumeration, **nothing answers it**. |
| `read back FFFE0000 -> 128 KB` | §3.5's derivation for the NIC. |
| `secondary bus = 1, exploring` | Bus 1 starts existing at the moment software writes `1` into the bridge. |
| `assigned C0100000..C0100FFF` | The sensor gets the first 4 KB of the bridge's 1 MB window. |
| `Windows PCI\VEN_7467&DEV_0001&SUBSYS_00017467&REV_01` | The **same identity fields**, formatted the way Windows' `pci.sys` formats hardware IDs. Linux names devices by **position** instead (`0000:01:00.0` = domain:bus:device.function). |
| `-> tgsensor driver` | A match table maps IDs to drivers. Windows uses INF files for this (§4.7); Linux uses modalias tables. |
| `read C0100000 = 'TGS1'` | **The same address that returned all ones before** now reaches the sensor's ID register. The only thing that changed is a value software wrote into the sensor's BAR (and the bridge's window). |
| `C0102000 = FFFFFFFF` | Outside every programmed range → unclaimed again. |

### 3.8 Who makes an address reach the device? 🟢

This is the "orchestrator / mediator" question you raised in your Nov 4 talk-through. The run answers it:

> **There is no separate mediator. The routing *is* the BAR values.** Each device compares every address on the bus against the base and size in its own BARs. Each bridge compares against its window. Software becomes the "orchestrator" only during setup, by writing those registers. After that, it's pure hardware comparison at run time.

That's also why "rerouting" a device means **re-programming its BAR** (Windows' PnP manager can rebalance resources, which means stopping the device, writing new BARs, and restarting the driver with new addresses).

### 3.9 How this maps onto a real PC 🔵

| Stage | Who | What they do with the ideas above |
|---|---|---|
| Power-on | **UEFI firmware** | Trains RAM, then enumerates PCIe with its own small drivers (exactly the scan above) so it can find the boot disk and the display. Programs BARs and bridges. |
| Hand-off | **Firmware → OS** | Passes a memory map and a pointer to the **ACPI tables**. They're mostly written in advance by the board maker. They describe what **can't** be discovered: the PCI host bridge(s) and the address windows they may use (and the ECAM base in the MCFG table), plus on-board devices like embedded controllers, I2C sensors, and GPIO lines. They do **not** list your PCIe cards; those are found by scanning. |
| OS boot | **`acpi.sys`** | Reads the ACPI namespace and reports its devices (e.g. `ACPI\PNP0A08`, a PCIe root bridge) as children. Enumeration by **description**. |
| OS boot | **`pci.sys`** | Loaded as the function driver for that root bridge. Walks config space again (the same loop as §3.4), reads the BARs firmware programmed, creates a **PDO per function**, and reports each PDO's IDs and **resource requirements** (the sizes from BAR sizing). Usually keeps firmware's assignments; can reassign. Enumeration by **discovery**. |
| Driver start | **PnP manager** | Assigns final resources and passes them to the function driver inside the start request (§4.8 shows where they arrive). |

So on a real PC, enumeration happens **twice**: once by firmware to boot, once by the OS to run. The OS doesn't trust firmware's list of devices; it rebuilds its own.

---

## 4. Part 2 — Windows: from "the bus found something" to "an app opened it"

### 4.1 The device tree and the three roles 🟢

Windows keeps one **device tree**. Each node is a **devnode**, one device. For each devnode there's a **device stack**: a column of device objects, each created by a different driver.

```
            ROOT  (the PnP manager's own root enumerator)
              │
        Root\TgBus  ............ devnode. Stack:  [FDO  by tgbus.sys]
              │                                   [PDO  by the root enumerator]
      ┌───────┴────────┐
 TG sensor #1     TG sensor #2 ... devnode. Stack: [FDO  by tgsensor.sys]  ← function driver
                                                   [PDO  by tgbus.sys]     ← bus driver
```

| Role | Device object | Created by | Answers |
|---|---|---|---|
| **Bus driver** | **PDO** (physical device object), bottom of the child's stack | `tgbus.sys` (or `pci.sys`, `usbhub3.sys`) | "What are your IDs, capabilities, resource needs?" and the actual hardware access |
| **Function driver** | **FDO** (functional device object), on top of the PDO | `tgsensor.sys` (chosen by INF match) | Everything the device *does* for software: open, read, IOCTLs |
| **PnP manager** | none; it owns the tree | the kernel | Asks bus drivers for children, asks PDOs for IDs, gets drivers installed, sends start/stop/remove |

Note that **`tgbus.sys` plays both roles**: it's the *function* driver for its own devnode `Root\TgBus` (it created that FDO) and the *bus* driver for every TG device (it creates their PDOs). `pci.sys` does the same thing: function driver of the root bridge, bus driver of every PCI function.

### 4.2 The contract: `tg_public.h` 🟢

All four programs share one header. It holds the device's self-description, the interface GUIDs, and the IOCTL codes (`windows/include/tg_public.h`):

```c
typedef struct _TG_DEVICE_DESCRIPTOR {
    USHORT VendorId;
    USHORT ProductId;
    UCHAR  Revision;
    UCHAR  Reserved[3];
    ULONG  SerialNumber;                // must be unique among devices on one TG bus
} TG_DEVICE_DESCRIPTOR, *PTG_DEVICE_DESCRIPTOR;

#define TG_VENDOR_ID        0x7467      // made-up vendor ID for this course
#define TG_PRODUCT_SENSOR   0x0001      // a model our INF knows
#define TG_PRODUCT_UNKNOWN  0x0002      // a model NO INF knows (to see what Windows does then)

// {E0BA6F8C-F098-46BB-A2C8-C1F1C68832B3}  the bus's control panel (tgplug.exe opens it)
DEFINE_GUID(GUID_DEVINTERFACE_TGBUS,
    0xe0ba6f8c, 0xf098, 0x46bb, 0xa2, 0xc8, 0xc1, 0xf1, 0xc6, 0x88, 0x32, 0xb3);

// {161A90E9-79BB-4F85-989C-434A679EE6DA}  "a TG sensor that is ready to use" (tgfind.exe looks for it)
DEFINE_GUID(GUID_DEVINTERFACE_TGSENSOR,
    0x161a90e9, 0x79bb, 0x4f85, 0x98, 0x9c, 0x43, 0x4a, 0x67, 0x9e, 0xe6, 0xda);

#define IOCTL_TGBUS_PLUG_IN   CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x800, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_TGBUS_UNPLUG    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)
#define IOCTL_TGBUS_INTERNAL_READ_REGISTER \
                              CTL_CODE(FILE_DEVICE_BUS_EXTENDER, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_TGSENSOR_READ   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_READ_ACCESS)
```

`TG_DEVICE_DESCRIPTOR` plays the role of the identity registers from Part 1: vendor, product, revision, serial. On a real bus the bus driver *reads* these from the hardware. On ours, `tgplug.exe` *supplies* them. That's the only simulated step.

`CTL_CODE` packs four fields into one 32-bit number: `(DeviceType << 16) | (Access << 14) | (Function << 2) | Method`. Worked out, so you'll recognize them in a debugger:

| IOCTL | Device type | Access | Function | Value |
|---|---|---|---|---|
| `IOCTL_TGBUS_PLUG_IN` | `0x2A` (bus extender) | 2 (write) | `0x800` | `0x002AA000` |
| `IOCTL_TGBUS_UNPLUG` | `0x2A` | 2 | `0x801` | `0x002AA004` |
| `IOCTL_TGBUS_INTERNAL_READ_REGISTER` | `0x2A` | 0 (any) | `0x802` | `0x002A2008` |
| `IOCTL_TGSENSOR_READ` | `0x22` (unknown) | 1 (read) | `0x900` | `0x00226400` |

### 4.3 Who enumerates the bus driver? `Root\TgBus` 🔵

Enumeration is recursive, so something has to report `tgbus.sys`'s own device first. A real bus is reported by its parent (`pci.sys` reports a USB controller, which then enumerates USB). Our software bus has no hardware parent, so it's a **root-enumerated** device: you create a devnode with the hardware ID `Root\TgBus` by hand (§5), the PnP manager's built-in ROOT enumerator reports it, and `tgbus.inf` matches it:

```ini
[TgModels.NTarm64.10.0...16299]
%TgBus.DeviceDesc% = TgBus_Install, Root\TgBus

[TgBus_Install.NT.Services]
AddService = TgBus, 0x00000002, TgBus_Service     ; 0x2 = this service is the device's function driver

[TgBus_Service]
ServiceType   = 1                  ; SERVICE_KERNEL_DRIVER
StartType     = 3                  ; SERVICE_DEMAND_START: PnP loads it when a matching device appears
ServiceBinary = %13%\tgbus.sys
```

`StartType = 3` is worth pausing on: nobody starts this driver by name. The PnP manager loads it **because a device matched**. That's the general rule for PnP drivers. (Your earlier TgCounter lab driver was the opposite kind: a legacy driver you started with `sc start`, with no device to match.)

### 4.4 `tgbus.sys`: becoming a bus 🟢

When the PnP manager hands `Root\TgBus` to KMDF, KMDF calls our `EvtDeviceAdd`. This is where the driver declares *"I am a bus"* (`windows/tgbus/tgbus.c`):

```c
NTSTATUS TgBusEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_CHILD_LIST_CONFIG childConfig;
    WDF_IO_QUEUE_CONFIG   queueConfig;
    WDFDEVICE             bus;
    NTSTATUS              status;

    UNREFERENCED_PARAMETER(Driver);

    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_BUS_EXTENDER);
    WdfDeviceInitSetExclusive(DeviceInit, FALSE);

    // Declare "I am a bus: I keep a list of children, and here is how to build a PDO for one".
    WDF_CHILD_LIST_CONFIG_INIT(&childConfig, sizeof(TG_CHILD_ID), TgBusEvtChildListCreateDevice);
    childConfig.EvtChildListIdentificationDescriptionCompare = TgBusEvtChildCompare;
    WdfFdoInitSetDefaultChildListConfig(DeviceInit, &childConfig, WDF_NO_OBJECT_ATTRIBUTES);

    status = WdfDeviceCreate(&DeviceInit, WDF_NO_OBJECT_ATTRIBUTES, &bus);
    if (!NT_SUCCESS(status)) return status;

    // Control path for tgplug.exe (stands in for "a cable was plugged in").
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TgBusEvtIoDeviceControl;
    status = WdfIoQueueCreate(bus, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    status = WdfDeviceCreateDeviceInterface(bus, &GUID_DEVINTERFACE_TGBUS, NULL);
    if (!NT_SUCCESS(status)) return status;

    // One sensor is "already connected when the machine boots". A real bus driver finds
    // these by scanning the hardware when it starts (pci.sys walks config space here).
    {
        TG_DEVICE_DESCRIPTOR bootDevice = { TG_VENDOR_ID, TG_PRODUCT_SENSOR, 0x01, { 0 }, 1 };
        status = TgBusReportPresent(bus, &bootDevice);
    }
    return status;
}
```

A **child list** is KMDF's bookkeeping for a bus: a list of *identification descriptions* (one per child) plus two callbacks:

- **Create callback** (`TgBusEvtChildListCreateDevice`): "build a PDO for this child". KMDF calls it **only when the PnP manager asks for bus relations** and finds a child that doesn't have a PDO yet.
- **Compare callback**: "are these two descriptions the *same device*?" Ours compares serial numbers only:

```c
typedef struct _TG_CHILD_ID {
    WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER Header;   // KMDF requires this first
    TG_DEVICE_DESCRIPTOR                        Descriptor;
} TG_CHILD_ID, *PTG_CHILD_ID;

BOOLEAN TgBusEvtChildCompare(WDFCHILDLIST ChildList,
                             PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER First,
                             PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER Second)
{
    UNREFERENCED_PARAMETER(ChildList);
    return CONTAINING_RECORD(First,  TG_CHILD_ID, Header)->Descriptor.SerialNumber ==
           CONTAINING_RECORD(Second, TG_CHILD_ID, Header)->Descriptor.SerialNumber;
}
```

"Is this the same device as before?" is a real design question for every bus. USB answers it with port position plus serial; PCI answers it with bus/device/function position. Getting it wrong means a device shows up as "new" every time it's re-plugged.

### 4.5 `tgbus.sys`: reporting a device 🟢

Plugging in, as the bus driver sees it:

```c
static NTSTATUS TgBusReportPresent(WDFDEVICE Bus, const TG_DEVICE_DESCRIPTOR *Descriptor)
{
    TG_CHILD_ID id;
    NTSTATUS status;

    RtlZeroMemory(&id, sizeof(id));
    WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER_INIT(&id.Header, sizeof(id));
    id.Descriptor = *Descriptor;

    // KMDF adds the child to its list and tells the PnP manager "my children changed"
    // (IoInvalidateDeviceRelations(BusRelations) underneath). It returns immediately;
    // the PDO is built later, when the PnP manager comes back and asks.
    status = WdfChildListAddOrUpdateChildDescriptionAsPresent(
                 WdfFdoGetDefaultChildList(Bus), &id.Header, NULL);

    if (status == STATUS_OBJECT_NAME_EXISTS) {            // same serial already on the bus
        TG_TRACE("serial %lu is already present", Descriptor->SerialNumber);
        return STATUS_DEVICE_ALREADY_ATTACHED;
    }
    /* ...trace... */
    return status;
}
```

This is the key moment in the protocol. **The bus driver doesn't create a device and announce it. It says "my children changed" and waits to be asked.** That one call (`IoInvalidateDeviceRelations` underneath) is the entire "hot-plug" signal in Windows. A USB hub driver calls it when a port's status bit flips; `pci.sys` calls it when a hot-plug slot reports presence.

Unplugging is the mirror image: mark the child missing, KMDF reports the change, and the PnP manager tears down that devnode's stack:

```c
static NTSTATUS TgBusReportMissing(WDFDEVICE Bus, ULONG SerialNumber)
{
    TG_CHILD_ID id;
    RtlZeroMemory(&id, sizeof(id));
    WDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER_INIT(&id.Header, sizeof(id));
    id.Descriptor.SerialNumber = SerialNumber;            // compare callback only looks at this
    return WdfChildListUpdateChildDescriptionAsMissing(WdfFdoGetDefaultChildList(Bus), &id.Header);
}
```

Both are triggered from the bus's IOCTL handler, which `tgplug.exe` calls:

```c
    case IOCTL_TGBUS_PLUG_IN: {
        PTG_DEVICE_DESCRIPTOR descriptor;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*descriptor), (PVOID *)&descriptor, NULL);
        if (!NT_SUCCESS(status)) break;
        if (descriptor->VendorId != TG_VENDOR_ID || descriptor->SerialNumber == 0) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        status = TgBusReportPresent(bus, descriptor);
        break;
    }
```

### 4.6 `tgbus.sys`: building the PDO = answering the PnP manager's questions 🟢

When the PnP manager comes back and asks "who are your children?" (the request `IRP_MN_QUERY_DEVICE_RELATIONS` with type `BusRelations`), KMDF answers it for us, calling our create callback for each new child. **Everything we set on `ChildInit` becomes the answer to a later PnP question:**

```c
NTSTATUS TgBusEvtChildListCreateDevice(WDFCHILDLIST ChildList,
                                       PWDF_CHILD_IDENTIFICATION_DESCRIPTION_HEADER IdentificationDescription,
                                       PWDFDEVICE_INIT ChildInit)
{
    const TG_DEVICE_DESCRIPTOR *d = &CONTAINING_RECORD(IdentificationDescription, TG_CHILD_ID, Header)->Descriptor;
    /* ...declarations... */
    DECLARE_CONST_UNICODE_STRING(compatibleId, L"TGBUS\\CLASS_SENSOR");

    // Hardware IDs: most specific first.
    status = RtlUnicodeStringPrintf(&hardwareId, L"TGBUS\\VID_%04X&PID_%04X&REV_%02X",
                                    d->VendorId, d->ProductId, d->Revision);
    status = RtlUnicodeStringPrintf(&deviceId, L"TGBUS\\VID_%04X&PID_%04X", d->VendorId, d->ProductId);
    // Instance ID: tells apart two identical devices on THIS bus. Here: the serial number.
    status = RtlUnicodeStringPrintf(&instanceId, L"%08X", d->SerialNumber);
    status = RtlUnicodeStringPrintf(&description, L"TG device %04X:%04X (serial %lu)",
                                    d->VendorId, d->ProductId, d->SerialNumber);

    status = WdfPdoInitAssignDeviceID(ChildInit, &deviceId);           // BusQueryDeviceID
    status = WdfPdoInitAddHardwareID(ChildInit, &hardwareId);          // BusQueryHardwareIDs [0]
    status = WdfPdoInitAddHardwareID(ChildInit, &deviceId);            // BusQueryHardwareIDs [1]
    status = WdfPdoInitAddCompatibleID(ChildInit, &compatibleId);      // BusQueryCompatibleIDs
    status = WdfPdoInitAssignInstanceID(ChildInit, &instanceId);       // BusQueryInstanceID
    status = WdfPdoInitAddDeviceText(ChildInit, &description, &location, 0x409);  // IRP_MN_QUERY_DEVICE_TEXT
    WdfPdoInitSetDefaultLocale(ChildInit, 0x409);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TG_PDO_CONTEXT);
    status = WdfDeviceCreate(&ChildInit, &attributes, &child);         // the PDO exists now
    TgPdoGetContext(child)->Descriptor = *d;

    // The PDO's own queue: requests the function driver sends DOWN the stack land here.
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoInternalDeviceControl = TgPdoEvtIoInternalDeviceControl;
    status = WdfIoQueueCreate(child, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);

    WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
    caps.Removable         = WdfTrue;     // can disappear while running (hot-plug)
    caps.SurpriseRemovalOK = WdfTrue;     // ...even without warning; don't nag the user
    caps.UniqueID          = WdfFalse;    // serial is unique on this bus only
    caps.Address           = d->SerialNumber;
    caps.UINumber          = d->SerialNumber;
    WdfDeviceSetPnpCapabilities(child, &caps);                         // IRP_MN_QUERY_CAPABILITIES
    return STATUS_SUCCESS;
}
```

(The `if (!NT_SUCCESS(status)) return status;` after each call is in the file; it's trimmed here to keep the flow visible.)

The conversation, as a table: what the PnP manager asks the new PDO, and which line above answers it:

| PnP manager asks (minor IRP) | Meaning | Our answer for serial 2 | Set by |
|---|---|---|---|
| `QUERY_ID` / `BusQueryDeviceID` | The device's primary ID | `TGBUS\VID_7467&PID_0001` | `WdfPdoInitAssignDeviceID` |
| `QUERY_ID` / `BusQueryHardwareIDs` | Ordered list, most specific first | `TGBUS\VID_7467&PID_0001&REV_01`, `TGBUS\VID_7467&PID_0001` | `WdfPdoInitAddHardwareID` ×2 |
| `QUERY_ID` / `BusQueryCompatibleIDs` | Generic fallbacks | `TGBUS\CLASS_SENSOR` | `WdfPdoInitAddCompatibleID` |
| `QUERY_ID` / `BusQueryInstanceID` | Tells siblings apart | `00000002` | `WdfPdoInitAssignInstanceID` |
| `QUERY_CAPABILITIES` | Removable? Surprise-removal OK? Address? | yes, yes, 2 | `WdfDeviceSetPnpCapabilities` |
| `QUERY_DEVICE_TEXT` | Name to show before a driver supplies one | "TG device 7467:0001 (serial 2)" | `WdfPdoInitAddDeviceText` |
| `QUERY_RESOURCE_REQUIREMENTS` | Address ranges / interrupts needed | none | (not set) |

That last row is where Part 1 and Part 2 connect: **for a PCI device, `pci.sys` answers resource requirements with the BAR sizes it learned by BAR sizing**, and the PnP manager's resource arbiter picks the actual ranges.

Who builds the full **instance path**? The PnP manager: device ID + `\` + instance ID. Because we said `UniqueID = WdfFalse`, it first makes our instance ID unique system-wide by adding a prefix derived from the parent. You'll see something shaped like `TGBUS\VID_7467&PID_0001\2&1a2b3c4d&0&00000002` (illustrative: the middle part differs per machine). The registry key for the device lives at `HKLM\SYSTEM\CurrentControlSet\Enum\<instance path>`.

Finally, the PDO's "registers". This is the one place the simulation stands in for wires. A real bus driver would turn this into a bus transaction:

```c
VOID TgPdoEvtIoInternalDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                                     size_t OutputBufferLength, size_t InputBufferLength, ULONG IoControlCode)
{
    PTG_PDO_CONTEXT ctx = TgPdoGetContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS  status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytes  = 0;
    /* ... */
    if (IoControlCode == IOCTL_TGBUS_INTERNAL_READ_REGISTER) {
        PULONG in, out;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&in, NULL);
        if (NT_SUCCESS(status))
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&out, NULL);
        if (NT_SUCCESS(status)) {
            ULONG offset = *in;           // read input FIRST: METHOD_BUFFERED uses one buffer for both
            ULONG value;
            switch (offset) {
            case TG_REG_ID:          value = TG_ID_MAGIC; break;
            case TG_REG_SERIAL:      value = ctx->Descriptor.SerialNumber; break;
            case TG_REG_TEMPERATURE: value = 2150 + (ctx->Descriptor.SerialNumber % 10) * 25
                                           + (ULONG)(InterlockedIncrement(&ctx->Reads) % 5) * 10; break;
            default:                 value = 0xFFFFFFFF; break;   // like an unclaimed PCI read
            }
            *out  = value;
            bytes = sizeof(ULONG);
        }
    }
    WdfRequestCompleteWithInformation(Request, status, bytes);
}
```

The `read input FIRST` comment marks a real trap. With `METHOD_BUFFERED`, the I/O manager uses **one** system buffer for both input and output. If you write the output before reading the input, you've overwritten the input.

### 4.7 Choosing a driver: hardware IDs, INF match, ranking 🟢

The PnP manager now has a devnode with IDs and no driver. Choosing one is a **user-mode** job. The kernel part of the PnP manager asks the user-mode part (the *Plug and Play* service, running inside a `svchost.exe`), which starts **`DrvInst.exe`** to:

1. **Search** the driver store for INFs whose `[Models]` entries name any of the device's hardware or compatible IDs. (A package gets into the store with `pnputil /add-driver`; §5.)
2. **Rank** every match (details below).
3. **Install** the best one: record it for this device instance, create the service key from `AddService`, register the KMDF version.

Our sensor's INF claims exactly one ID (`windows/tgsensor/tgsensor.inf`):

```ini
[TgModels.NTarm64.10.0...16299]
%TgSensor.DeviceDesc% = TgSensor_Install, TGBUS\VID_7467&PID_0001
;%TgSensorGeneric.DeviceDesc% = TgSensor_Install, TGBUS\CLASS_SENSOR

[TgSensor_Install.NT.Services]
AddService = TgSensor, 0x00000002, TgSensor_Service

[TgSensor_Install.NT.Wdf]
KmdfService = TgSensor, TgSensor_WdfSection
```

**Ranking, derived.** A rank is a number. **Lower is better**. It has the form `0xSSGGTHHH`:

| Digits | Score | Meaning |
|---|---|---|
| `SS` | signature | How the package is signed (Microsoft-signed is best; your test-signed package scores worse but is still accepted with test signing on) |
| `GG` | feature | Optional INF `FeatureScore`; default `FF` |
| `T` | match type | `0` = a device **hardware** ID matched the INF's ID; `1`/`2`/`3` = matches involving a **compatible** ID |
| `HHH` | position | Where in the device's list the matching ID was: `000` = first (most specific) |

For our sensor and our INF:

1. The device's hardware ID list is `[REV_01 form, VID&PID form]`.
2. The INF names `TGBUS\VID_7467&PID_0001`. That's the device's **hardware** ID → `T = 0`.
3. It's the **second** entry in the list (position 1) → `HHH = 001`.
4. Low four digits: `0001`. That means "hardware-ID match, one step less specific than perfect".

If you uncomment the generic line, a second match appears: the INF's ID `TGBUS\CLASS_SENSOR` matches the device's **compatible** ID at position 0 → low digits `2000`. `0001 < 2000`, so the specific entry wins for model 0001. For model 0002, the generic entry is the *only* match, so it gets installed. (Read the real full numbers with `pnputil /enum-devices /instanceid "<instance path>" /drivers`, §5.)

**When nothing matches** (model 0002 with the generic line commented out): the devnode still exists. The bus found the device, and the tree has a node for it. Only the install step failed. Device Manager shows it under *Other devices* with a yellow mark, named with the text from `WdfPdoInitAddDeviceText`, with **problem code 28** ("The drivers for this device are not installed"). That's a useful fact to hold on to: **"device present but no driver" and "device not present" are different failures at different layers** (§8).

### 4.8 `tgsensor.sys`: the function driver 🟢

The PnP manager loads `tgsensor.sys` (its `DriverEntry` runs once), then calls its AddDevice, which KMDF turns into `EvtDeviceAdd` (`windows/tgsensor/tgsensor.c`):

```c
NTSTATUS TgSensorEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES        attributes;
    WDF_IO_QUEUE_CONFIG          queueConfig;
    WDFDEVICE                    device;
    NTSTATUS                     status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = TgSensorEvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TG_SENSOR_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;   // our callbacks may wait (sync sends)

    // Creates the FDO and attaches it to the top of the stack whose bottom is the PDO.
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = TgSensorEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;

    // Register "a TG sensor lives here". KMDF ENABLES the interface after the device starts
    // and disables it on removal; enabling is what makes apps see it and get notified.
    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_TGSENSOR, NULL);
}
```

Notice what **AddDevice does not do**: touch hardware. It only builds the stack (FDO on top of PDO) and registers callbacks. **Starting** is a separate, later step: the PnP manager assigns resources and sends `IRP_MN_START_DEVICE` down the stack. The bus driver's PDO handles it first; then, on the way back up, KMDF calls our `EvtDevicePrepareHardware`:

```c
NTSTATUS TgSensorEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PTG_SENSOR_CONTEXT ctx = TgSensorGetContext(Device);
    ULONG id = 0, serial = 0;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    // Our software bus assigns no resources, so this list is empty. For a PCI device it
    // would hold the BAR's translated physical address and length, plus an interrupt.
    TG_TRACE("PrepareHardware: %lu resources assigned", WdfCmResourceListGetCount(ResourcesTranslated));

    // Check we really have the hardware the INF promised (cheap, and catches mismatches).
    status = TgSensorReadRegister(Device, TG_REG_ID, &id);
    if (!NT_SUCCESS(status)) return status;
    if (id != TG_ID_MAGIC) {
        TG_TRACE("unexpected ID register 0x%08X", id);
        return STATUS_DEVICE_CONFIGURATION_ERROR;    // Device Manager will show the device as failed
    }
    status = TgSensorReadRegister(Device, TG_REG_SERIAL, &serial);
    if (!NT_SUCCESS(status)) return status;

    ctx->SerialNumber = serial;
    return STATUS_SUCCESS;
}
```

**The contrast with real PCI**, which closes the loop with Part 1. If the TG sensor were the PCI card from §3, the BAR address the enumerator assigned (`C0100000`, 4 KB) would arrive right here, in `ResourcesTranslated`. The driver would map it and read registers directly. This snippet is illustrative and isn't part of the module's files:

```c
// ILLUSTRATIVE (PCI version of PrepareHardware): find the memory range and map it.
for (ULONG i = 0; i < WdfCmResourceListGetCount(ResourcesTranslated); i++) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
    if (r->Type == CmResourceTypeMemory) {
        ctx->Regs = MmMapIoSpaceEx(r->u.Memory.Start, r->u.Memory.Length,   // physical C0100000, 4 KB
                                   PAGE_READWRITE | PAGE_NOCACHE);           // -> a kernel virtual address
    }
}
// later: ULONG temp = READ_REGISTER_ULONG((PULONG)((PUCHAR)ctx->Regs + TG_REG_TEMPERATURE));
```

So the *only* difference between our software bus and PCI, from the function driver's view, is **how it reaches registers**. On PCI it maps an assigned range. On our bus (and on USB) it sends requests to the PDO:

```c
static NTSTATUS TgSensorReadRegister(WDFDEVICE Device, ULONG Offset, PULONG Value)
{
    WDF_MEMORY_DESCRIPTOR input, output;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input,  &Offset, sizeof(Offset));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, Value,   sizeof(*Value));

    // WdfDeviceGetIoTarget = "the next driver below me in this device stack" = the PDO.
    // Synchronous send: allowed only at PASSIVE_LEVEL (see ExecutionLevel in EvtDeviceAdd).
    status = WdfIoTargetSendInternalIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
                 IOCTL_TGBUS_INTERNAL_READ_REGISTER, &input, &output, NULL, &bytes);
    if (NT_SUCCESS(status) && bytes != sizeof(ULONG))
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    return status;
}
```

Why `ExecutionLevel = WdfExecutionLevelPassive`? A *synchronous* send waits until the request completes, and waiting is only allowed at `PASSIVE_LEVEL`. Without this attribute KMDF may call queue callbacks at `DISPATCH_LEVEL`, where waiting is a bug check. Setting it on the device makes every callback for this device run at passive level, so waiting is legal. (Same rule you met with DPCs: a context that can't be paused out may not wait.)

### 4.9 Applications: `tgfind` and `tgplug` 🟢

An application doesn't know any device names. It asks for **every enabled interface of a class** (`windows/apps/tgfind.c`):

```c
static PWSTR get_interface_list(const GUID *interfaceClass)
{
    PWSTR list = NULL;
    ULONG chars = 0;
    CONFIGRET cr;
    do {
        cr = CM_Get_Device_Interface_List_SizeW(&chars, (LPGUID)interfaceClass, NULL,
                                                CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (cr != CR_SUCCESS) return NULL;
        free(list);
        list = (PWSTR)malloc(chars * sizeof(WCHAR));
        if (!list) return NULL;
        cr = CM_Get_Device_Interface_ListW((LPGUID)interfaceClass, NULL, list, chars,
                                           CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    } while (cr == CR_BUFFER_SMALL);       // a device arrived between the two calls: ask again
    if (cr != CR_SUCCESS) { free(list); return NULL; }
    return list;
}
```

The retry loop matters: enumeration is **live**. A device can arrive between "how big is the list?" and "give me the list".

Each entry is a **symbolic-link path**, roughly `\\?\TGBUS#VID_7467&PID_0001#2&1a2b3c4d&0&00000002#{161a90e9-79bb-4f85-989c-434a679ee6da}`: the instance path with `\` replaced by `#`, plus the interface class GUID (illustrative). It's a name in the kernel's object namespace that points at the device stack, not a file on disk. From the path, the app can get back to the devnode and everything the PnP manager stored:

```c
        if (CM_Get_Device_Interface_PropertyW(path, &DEVPKEY_Device_InstanceId, &type,
                                              (PBYTE)instanceId, &size, 0) == CR_SUCCESS &&
            CM_Locate_DevNodeW(&devnode, instanceId, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
            printf("    %-16s %ls\n", "instance path", instanceId);
            print_string_list_property(devnode, &DEVPKEY_Device_HardwareIds,   "hardware IDs");
            print_string_list_property(devnode, &DEVPKEY_Device_CompatibleIds, "compatible IDs");
            print_string_property(devnode, &DEVPKEY_Device_Service,       "driver service");
            print_string_property(devnode, &DEVPKEY_Device_DriverInfPath, "INF in store");
            print_ancestors(devnode);
        }
```

`print_ancestors` walks **up** the tree with `CM_Get_Parent`, so you can see the recursion from §0 printed: sensor → TG bus → root:

```c
static void print_ancestors(DEVINST devnode)
{
    WCHAR id[MAX_DEVICE_ID_LEN];
    DEVINST current = devnode, parent;
    int depth = 0;
    printf("    device tree (this device first, then each parent):\n");
    while (CM_Get_Device_IDW(current, id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) {
        printf("      %*s%ls\n", depth * 2, "", id);
        if (CM_Get_Parent(&parent, current, 0) != CR_SUCCESS) break;
        current = parent;
        depth++;
    }
}
```

Then it opens the path like a file and sends an IOCTL. The I/O manager routes the handle to the **top** of that device's stack, which is `tgsensor.sys`'s FDO:

```c
        device = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                             OPEN_EXISTING, 0, NULL);
        /* ... */
        if (DeviceIoControl(device, IOCTL_TGSENSOR_READ, NULL, 0, &reading, sizeof(reading),
                            &bytes, NULL) && bytes == sizeof(reading))
            printf("    reading          serial %lu: %ld.%02ld C\n", reading.SerialNumber,
                   reading.CentiCelsius / 100, reading.CentiCelsius % 100);
```

**Watching for arrivals** is the app-side view of hot-plug:

```c
static int cmd_watch(void)
{
    CM_NOTIFY_FILTER filter;
    HCMNOTIFICATION notification;
    PWSTR list;

    ZeroMemory(&filter, sizeof(filter));
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    filter.u.DeviceInterface.ClassGuid = GUID_DEVINTERFACE_TGSENSOR;

    // Register FIRST, then list what already exists. In the other order, a device that
    // arrives in between would be in neither.
    if (CM_Register_Notification(&filter, NULL, on_interface_event, &notification) != CR_SUCCESS) {
        printf("CM_Register_Notification failed\n");
        return 1;
    }
    list = get_interface_list(&GUID_DEVINTERFACE_TGSENSOR);
    /* ...print PRESENT lines, wait for Enter... */
}
```

The ordering comment is the same kind of reasoning as the retry loop. Notifications only cover *future* arrivals, and the list only covers *current* ones. Registering first means every device is in at least one of them.

`tgplug.exe` finds the **bus** the same way (by `GUID_DEVINTERFACE_TGBUS`) and sends the plug/unplug IOCTL. Remember its role: it stands in for **hardware**, your hand plugging a cable in. No real app does this.

### 4.10 The whole trace, numbered 🟢

Starting state: `Root\TgBus` is installed and running, the boot-time sensor (serial 1) is working, and `tgfind watch` is running in one window. You type `tgplug in 2` in another.

| # | Who (where it runs) | What happens |
|---|---|---|
| 1 | `tgplug.exe` (user, its own thread) | `CM_Get_Device_Interface_ListW(GUID_DEVINTERFACE_TGBUS)` → gets the bus's path. `CreateFileW` → the I/O manager sends `IRP_MJ_CREATE` to the top of the `Root\TgBus` stack (tgbus FDO) → handle. |
| 2 | `tgplug.exe` → kernel | `DeviceIoControl(0x002AA000, descriptor{7467, 0001, rev 1, serial 2})`. System call; the I/O manager copies the descriptor into a system buffer (`METHOD_BUFFERED`) and builds an `IRP_MJ_DEVICE_CONTROL`. |
| 3 | KMDF → `tgbus.sys` (kernel, still tgplug's thread, PASSIVE) | `TgBusEvtIoDeviceControl` → `TgBusReportPresent` → `WdfChildListAddOrUpdateChildDescriptionAsPresent`. KMDF stores the child and calls `IoInvalidateDeviceRelations(BusRelations)`. The request completes; `tgplug` prints `plugged in`. **No PDO exists yet.** |
| 4 | PnP manager (kernel, a system worker thread, *asynchronously*) | Sends `IRP_MN_QUERY_DEVICE_RELATIONS / BusRelations` to the `Root\TgBus` stack. |
| 5 | KMDF on behalf of `tgbus.sys` | Compares its child list with the existing PDOs: serial 1 has a PDO, serial 2 doesn't → calls `TgBusEvtChildListCreateDevice` → new PDO. Returns `[PDO#1, PDO#2]`. |
| 6 | PnP manager | Sees PDO#2 is new → creates a devnode → sends `QUERY_ID` ×4, `QUERY_CAPABILITIES`, `QUERY_DEVICE_TEXT`, `QUERY_RESOURCE_REQUIREMENTS` … to PDO#2. KMDF answers each from what step 5 set (table in §4.6). Builds the instance path; creates its `Enum` registry key. |
| 7 | PnP manager | Is a driver already installed for this instance path? First time: no → hand off to user mode. |
| 8 | Plug and Play service → `DrvInst.exe` (user, SYSTEM) | Searches the driver store, finds `tgsensor.inf` matching `TGBUS\VID_7467&PID_0001` (rank `…0001`), installs it for this device: service `TgSensor`, KMDF registration. *(The second time the same instance appears, steps 7–8 are skipped: it's already installed.)* |
| 9 | PnP manager → I/O manager | Loads `tgsensor.sys` if it isn't loaded → `DriverEntry` → `WdfDriverCreate`. |
| 10 | PnP manager → KMDF → `tgsensor.sys` | AddDevice(PDO#2) → `TgSensorEvtDeviceAdd` → `WdfDeviceCreate` builds the FDO and attaches it on top of PDO#2. Interface registered, **not yet enabled**. |
| 11 | PnP manager | Assigns resources (none) and sends `IRP_MN_START_DEVICE` to the top of the stack. It travels down; PDO#2 (tgbus) completes it; on the way back up, KMDF calls `TgSensorEvtPrepareHardware`. |
| 12 | `tgsensor.sys` → `tgbus.sys` | `TgSensorReadRegister(TG_REG_ID)` → internal IOCTL `0x002A2008` sent down to PDO#2 → `TgPdoEvtIoInternalDeviceControl` → `0x31534754` ('TGS1') ✔. Same for serial → 2. Start succeeds. |
| 13 | KMDF | Device is started → **enables** `GUID_DEVINTERFACE_TGSENSOR` for this device. |
| 14 | PnP manager → cfgmgr32 → `tgfind watch` (user, a thread-pool thread) | `on_interface_event(CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL)` prints `ARRIVAL \\?\TGBUS#VID_7467&PID_0001#…#{161a90e9-…}`. |
| 15 | You run `tgfind list` (user) | Interface list → path → devnode properties → `CreateFileW` (reaches tgsensor's FDO) → `DeviceIoControl(0x00226400)`. |
| 16 | `tgsensor.sys` → `tgbus.sys` → back up | `TgSensorEvtIoDeviceControl` → `TgSensorReadRegister(TG_REG_TEMPERATURE)` → PDO answers e.g. 2210 → completed up the stack → `tgfind` prints `serial 2: 22.10 C`. |

Steps 1–14 are **setup time**. Steps 15–16 are **run time**: they could repeat a million times and nothing in 1–14 would run again.

### 4.11 Unplug, in short

`tgplug out 2` → `TgBusReportMissing` → `WdfChildListUpdateChildDescriptionAsMissing` → `IoInvalidateDeviceRelations` → the PnP manager asks for bus relations again → the list has no PDO#2 → the PnP manager sends **surprise removal** (allowed without asking because `SurpriseRemovalOK = WdfTrue`) and then **remove** down that stack → KMDF disables the interface (`tgfind watch` prints `REMOVAL …`) and deletes the FDO, then the PDO. The devnode disappears from the tree. Its registry key stays, so plugging serial 2 back in skips the driver search (step 8).

### 4.12 Our software bus vs `pci.sys` vs `usbhub3.sys` 🔵

| Question | `tgbus.sys` (this module) | `pci.sys` | `usbhub3.sys` |
|---|---|---|---|
| How does it learn a device exists? | `tgplug.exe` sends an IOCTL | Scans config space at start (§3.4); hot-plug slots interrupt on presence change | Port status change interrupt → reset port → assign USB address |
| Where does the identity come from? | `TG_DEVICE_DESCRIPTOR` | Config registers (vendor, device, subsystem, revision, class) | USB device descriptor (idVendor, idProduct, bcdDevice, class) |
| Hardware ID shape | `TGBUS\VID_7467&PID_0001&REV_01` | `PCI\VEN_8086&DEV_100E&SUBSYS_001E8086&REV_03` | `USB\VID_045E&PID_0040&REV_0300` |
| Resource requirements reported | none | BAR sizes (from BAR sizing), interrupt | none (USB devices have no memory address on the CPU) |
| How the function driver reaches the device | internal IOCTL to the PDO | maps its assigned BAR, reads registers directly | sends URBs (USB request blocks) to the PDO |
| Who enumerated *it*? | ROOT (hand-made devnode) | `acpi.sys` (the PCI root bridge is described in ACPI) | the USB controller's driver, which was itself enumerated by `pci.sys` |

The last row is the recursion again. On a laptop, the tree really goes **ROOT → ACPI → PCI root bridge → PCI devices → USB controller → USB root hub → your mouse**, one bus driver per level, each doing §4.4–4.6 for its own children.

---

## 5. Running it in your VM

Everything here runs in your Windows 11 Arm VM with test signing on, the same setup as your TgCounter lab. Part 1 also runs on your Mac. The module's `README.md` has the same commands in short form.

**Part 1 (Mac, Pi, or VM):**

```bash
cd hardware_sim
make run
```

**Part 2 (Windows VM):**

1. **Build.** In Visual Studio, create two *Kernel Mode Driver, Empty (KMDF)* projects, `tgbus` and `tgsensor`. Add the `.c` and `.inf` from each folder, add `..\include` to *C/C++ → Additional Include Directories*, set the platform to **ARM64**, and build. The WDK's `stampinf` replaces `$KMDFVERSION$` in the INFs, and test signing produces `.cat` files. Build the apps from a Developer Command Prompt:
   ```bat
   cl /W4 /I ..\include tgfind.c cfgmgr32.lib
   cl /W4 /I ..\include tgplug.c cfgmgr32.lib
   ```
2. **Install the bus** (elevated prompt, in the tgbus output folder). Either the classic tool you used before:
   ```bat
   devcon install tgbus.inf Root\TgBus
   ```
   or Microsoft's newer pair: `devgen /add /bus ROOT /hardwareid "Root\TgBus"` followed by `pnputil /add-driver tgbus.inf /install`. Check `devgen /?` on your WDK version for the exact flags.
3. **Stage the sensor driver** (it installs itself whenever a matching device appears):
   ```bat
   pnputil /add-driver tgsensor.inf
   ```
4. **Look.** Device Manager → *View → Devices by connection*: under *TG Software Bus* you should see *TG Temperature Sensor* (the boot-time serial 1). Or:
   ```bat
   pnputil /enum-devices /bus TGBUS /deviceids /drivers
   ```
5. **Play:**
   ```bat
   :: window A
   tgfind watch
   :: window B (elevated)
   tgplug in 2
   tgfind list
   :: model 0002: no INF matches -> "Other devices", problem code 28
   tgplug in 3 2
   pnputil /enum-devices /problem 28
   tgplug out 2
   ```
6. **The ranking experiment.** Uncomment the two `TGBUS\CLASS_SENSOR` lines in `tgsensor.inf`, rebuild, `pnputil /add-driver tgsensor.inf /install`. Serial 3 (model 0002) now gets the generic match. Compare the ranks with `pnputil /enum-devices /instanceid "<serial 3's instance path>" /drivers`.
7. **Watch the drivers talk.** Every `TG_TRACE` line is a `DbgPrintEx` at error level. You'll see them in WinDbg attached to the VM, or in Sysinternals DebugView with *Capture Kernel* on. In WinDbg, `!devnode 0 1 TgBus` dumps that subtree of the PnP manager's tree, and `!devstack` on a sensor's PDO shows the FDO-over-PDO column from §4.1.

Illustrative `tgfind list` output (illustrative because I couldn't run Windows drivers here; your instance prefixes and numbers will differ):

```
[1] interface path  \\?\TGBUS#VID_7467&PID_0001#2&1a2b3c4d&0&00000002#{161a90e9-79bb-4f85-989c-434a679ee6da}
    instance path    TGBUS\VID_7467&PID_0001\2&1a2b3c4d&0&00000002
    hardware IDs     TGBUS\VID_7467&PID_0001&REV_01
                     TGBUS\VID_7467&PID_0001
    compatible IDs   TGBUS\CLASS_SENSOR
    driver service   TgSensor
    INF in store     oem7.inf
    device tree (this device first, then each parent):
      TGBUS\VID_7467&PID_0001\2&1A2B3C4D&0&00000002
        ROOT\SYSTEM\0001
          HTREE\ROOT\0
    reading          serial 2: 22.10 C
```

`ROOT\SYSTEM\0001` is the devnode `devcon` created for `Root\TgBus` (with `devgen` it's a `ROOT\DEVGEN\…`-style path). `HTREE\ROOT\0` is the root of the whole tree.

---

## 6. Linux preview

The same Part 1 code describes Linux too. Only the names change:

| Idea | Windows | Linux |
|---|---|---|
| Name of a PCI device | `PCI\VEN_7467&DEV_0001&…` (by identity) | `0000:01:00.0` (by position); `lspci -nn` shows `[7467:0001]` |
| Driver matching | INF `[Models]` + ranking, done in user mode by `DrvInst.exe` | `modalias` string (`pci:v00007467d00000001…`) matched by `udev`/`modprobe` against the drivers' ID tables; then the kernel calls the driver's `probe()` |
| Function driver gets its BAR | `ResourcesTranslated` in `EvtDevicePrepareHardware` | `pci_resource_start()` / `pci_iomap()` inside `probe()` |
| Apps find devices | Device interfaces + cfgmgr32 | `/dev` nodes created by udev; `/sys/bus/pci/devices/…` |

The natural companion module is `linux/001-device_enumeration`: the same sensor as a Linux PCI driver (or a platform device described by a device tree, the "non-discoverable" path), runnable on your Pi.

---

## 7. Misconceptions

| You might think | Reality | Why it matters |
|---|---|---|
| "The OS finds devices." | Eight actors (§1). A **bus driver** finds them, the **PnP manager** builds the tree, **user mode** picks a driver, the **function driver** runs them. | When something fails, "the OS" isn't a place to look. A layer is. |
| "The driver finds its device." | The device is found and identified **before** the driver is even loaded. The driver is chosen *because of* the IDs, then handed a PDO. | Explains why a wrong INF ID = no driver, even with perfect driver code. |
| "Some orchestrator routes addresses to devices." | Each device compares addresses against **its own BARs**. Software programmed them during setup. | The "mediator" from your Nov 4 talk-through is the set of BAR values. |
| "Firmware finds the devices and writes the ACPI table the OS uses." | ACPI tables are mostly written **in advance by the board maker**. They describe what *can't* be discovered, plus address windows. PCIe/USB devices are found by **scanning**, by firmware and again by the OS. | Two different mechanisms: description vs discovery. |
| "You need an address to talk to a device." | Config accesses are addressed by **position** (bus/device/function). That's why discovery works first. | It's the reason enumeration can bootstrap itself. |
| "Device number = device ID." | Device *number* is the slot position (0–31). Device *ID* is the product code the vendor burned in. | `00:02.0` vs `8086:100E`: different questions. |
| "The hardware ID is a name stored in the device." | The **bus driver builds the string** from identity fields, in its bus's format. | You can predict a device's hardware ID from its registers/descriptor. |
| "Enumeration happens once at boot." | It happens whenever a bus driver calls `IoInvalidateDeviceRelations`: plug-in, unplug, rescan (`pnputil /scan-devices`). | Hot-plug is the same mechanism as boot. |
| "AddDevice starts the device." | AddDevice **builds the stack**. *Start* comes later, with resources. The interface is enabled after start. | A driver touching hardware in AddDevice has no resources yet. |
| "Reading an unassigned address crashes." | On PCI, nobody claims it and the read returns **all ones**. (On many SoC buses an unclaimed access *does* fault. Platform-dependent.) | `0xFFFFFFFF` from a register is a classic "device gone / not decoding" signal. |
| "The interface path is a file." | It's a symbolic link in the kernel's object namespace to the device stack. | `CreateFile` on it reaches the **top** of the stack, the FDO. |

---

## 8. Interview relevance: a triage ladder for "my device doesn't work"

For validation and reliability roles, the most useful thing this lecture gives you is **a way to place a failure on a layer**. Each rung below is a different actor from §1, with its own symptom and its own tool:

| Rung | Question | Symptom if it failed here | Where to look |
|---|---|---|---|
| 1 | Did the **bus** see the device? | No devnode at all (not even "Unknown device") | Bus driver traces; for PCI, did config space answer (all ones?); for USB, did the port report a connect |
| 2 | Did the **PDO report IDs**? | Devnode with no or garbage hardware IDs | `pnputil /enum-devices /deviceids` |
| 3 | Did **driver selection** succeed? | "Other devices", **code 28** | `pnputil /enum-devices /problem 28 /deviceids`; compare IDs vs the INF `[Models]` |
| 4 | Did the driver **load and AddDevice**? | Code 31/39 style failures, driver not loaded | Signing (test signing on?), service key, `setupapi.dev.log` |
| 5 | Did **start** succeed? | **Code 10** ("cannot start") | The driver's `PrepareHardware`/`D0Entry` return value (ours: `STATUS_DEVICE_CONFIGURATION_ERROR` on a bad ID register) |
| 6 | Is the **interface enabled**? | Device "working" in Device Manager, but the app can't find it | `pnputil /enum-interfaces /class {GUID}` |
| 7 | **Run-time** path | Opens fine, I/O fails | IOCTL codes, buffers, the driver's dispatch |

Saying *"First I'd establish whether the bus enumerated it at all, then whether a driver was selected, then whether start failed"* is exactly the top-down, layer-by-layer answer interviewers want, instead of "I'd check the drivers".

---

## 9. Self-check

**1. Why can software read a PCI device's vendor ID before the device has any address?**
<details><summary>Answer</summary>Configuration accesses are routed by position (bus, device, function, offset), not by memory address. The root complex and bridges deliver them to whatever device sits at that position. Memory addresses only matter after BARs are programmed.</details>

**2. A config read of `03:05.0` returns `0xFFFFFFFF`. Give two different reasons this can happen.**
<details><summary>Answer</summary>(a) No device is in slot 5 of bus 3 (nobody answers → all ones). (b) Bus 3 isn't reachable yet: no bridge has been programmed with a secondary..subordinate range that includes 3. In the simulation, `01:00.0` returned all ones before enumeration for reason (b), though the sensor was physically present.</details>

**3. A BAR reads back `0xFFFF8000` after you write all ones. How big is it, and why must its base be a multiple of that size?**
<details><summary>Answer</summary>Mask = `0xFFFF8000` (type bits already 0). `~mask` = `0x7FFF`, +1 = `0x8000` = 32 KB. The BAR has no storage for bits 14:0 (they always read 0), so any address it holds has those bits zero: a multiple of 32 KB.</details>

**4. In §3.7, the read at `C0100000` returns all ones before enumeration and `'TGS1'` after. What exactly changed?**
<details><summary>Answer</summary>Software wrote values into hardware registers: `C0100000` into the sensor's BAR0, the memory-enable bit into its command register, and bus numbers plus a memory window `C0100000..C01FFFFF` into the bridge. Now the bridge forwards that range and the sensor's comparator claims it. No table anywhere else changed.</details>

**5. Why does `configure_bridge` write subordinate = `0xFF` before scanning, and the real subordinate afterwards?**
<details><summary>Answer</summary>Before exploring, software doesn't know how many buses lie behind the bridge. `0xFF` makes the bridge forward every higher bus number so the whole subtree is reachable during the scan. Afterwards, `next_bus − 1` is the highest bus actually used, so the range is closed to exactly `secondary..subordinate`.</details>

**6. In the TG example, which driver is the bus driver and which is the function driver for (a) the `Root\TgBus` devnode and (b) a sensor devnode?**
<details><summary>Answer</summary>(a) The ROOT enumerator created the PDO (bus role); `tgbus.sys` is the function driver (FDO). (b) `tgbus.sys` created the PDO (bus driver); `tgsensor.sys` is the function driver (FDO).</details>

**7. `tgbus.sys` calls `WdfChildListAddOrUpdateChildDescriptionAsPresent`. Does a PDO exist when that call returns? What happens next, and who drives it?**
<details><summary>Answer</summary>No. KMDF records the child and tells the PnP manager that bus relations changed (`IoInvalidateDeviceRelations`). Later, asynchronously, the PnP manager sends `IRP_MN_QUERY_DEVICE_RELATIONS/BusRelations`. While answering it, KMDF calls `EvtChildListCreateDevice`, which creates the PDO. The PnP manager then queries its IDs.</details>

**8. The device reports hardware IDs `[TGBUS\VID_7467&PID_0001&REV_01, TGBUS\VID_7467&PID_0001]` and compatible ID `TGBUS\CLASS_SENSOR`. INF A lists `TGBUS\VID_7467&PID_0001`; INF B lists `TGBUS\CLASS_SENSOR`. Signatures and feature scores are equal. Which wins, and what are the low four rank digits of each?**
<details><summary>Answer</summary>INF A: a device hardware ID at position 1 matched → `0001`. INF B: a device compatible ID at position 0 matched the INF's ID → `2000`. Lower is better, so A wins.</details>

**9. Model 0002 is plugged in and no INF matches. Does it appear in the device tree? What does Device Manager show?**
<details><summary>Answer</summary>Yes. The bus enumerated it and the PnP manager created a devnode with its IDs. Only driver selection failed. Device Manager shows it under "Other devices" with a yellow mark and problem code 28 (drivers not installed), named with the text from `WdfPdoInitAddDeviceText`.</details>

**10. Why is touching the hardware in `EvtDeviceAdd` wrong, and where does a PCI driver learn its BAR address?**
<details><summary>Answer</summary>AddDevice only builds the stack. The device hasn't been started and has no assigned resources yet. A PCI driver receives its translated BAR address and length in the resource list passed with the start request (`ResourcesTranslated` in `EvtDevicePrepareHardware`), then maps it with `MmMapIoSpaceEx`.</details>

**11. Why does `tgfind watch` register for notifications before listing existing interfaces?**
<details><summary>Answer</summary>Notifications cover only future arrivals, and the list covers only current ones. If it listed first, a device arriving between the two steps would be in neither. Registering first guarantees each device appears in at least one (possibly both, which is harmless).</details>

**12. Why does `tgsensor.sys` set `ExecutionLevel = WdfExecutionLevelPassive`?**
<details><summary>Answer</summary>Its callbacks send synchronous requests, which wait for completion. Waiting is only allowed at PASSIVE_LEVEL. Without the attribute, KMDF may invoke queue callbacks at DISPATCH_LEVEL, where waiting is a bug.</details>

**13. A user reports: Device Manager says the device works, but the app says "no device found". Which rung of §8 do you check, and with what?**
<details><summary>Answer</summary>Rung 6: is the device interface enabled, and is it the class GUID the app asks for? `pnputil /enum-interfaces /class {GUID}`. Common causes: the driver never created/enabled the interface, or the app and the driver use different GUIDs.</details>

---

## 10. What was verified, and how

| Part | Status |
|---|---|
| `hardware_sim/` | **Compiled and run** (gcc 13, `-Wall -Wextra`, also under AddressSanitizer + UBSan, no warnings or findings). The output in §3.7 is the real output. |
| `windows/apps/tgfind.c`, `tgplug.c` | **Compiled and linked with MinGW-w64** (x86-64 target, `-Wall -Wextra`, zero warnings). MinGW's headers lack three newer cfgmgr32 prototypes (`CM_Get_Device_Interface_PropertyW`, `CM_Register_Notification`, `CM_Unregister_Notification`), so they were declared for that check; the Windows SDK declares them normally. **Not run** (they need the drivers). |
| `windows/tgbus`, `windows/tgsensor` (KMDF) | **Not compiled here.** There's no WDK in this environment. API names and signatures were checked against Microsoft's KMDF documentation and the dynamic-enumeration (toaster bus) sample's structure. Build them in your VM; if the WDK flags anything, that's a quick fix worth noting in the module README. |
| Windows outputs in §5 | **Illustrative**, labeled as such. |

---

## Sources

All checked 2026-12-12.

- Microsoft Learn: *Dynamic Enumeration* (KMDF child lists): https://learn.microsoft.com/windows-hardware/drivers/wdf/dynamic-enumeration
- Microsoft Learn: `WdfChildListAddOrUpdateChildDescriptionAsPresent` ("immediately updates the child list and informs the PnP manager"): https://learn.microsoft.com/windows-hardware/drivers/ddi/wdfchildlist/nf-wdfchildlist-wdfchildlistaddorupdatechilddescriptionaspresent
- Microsoft Learn: `EVT_WDF_CHILD_LIST_CREATE_DEVICE`: https://learn.microsoft.com/windows-hardware/drivers/ddi/wdfchildlist/nc-wdfchildlist-evt_wdf_child_list_create_device
- Microsoft, Windows-driver-samples: toaster KMDF dynamic bus driver (`general/toaster/toastDrv/kmdf/bus/dynamic/busenum.c`): https://github.com/microsoft/Windows-driver-samples
- Microsoft Learn: *Step 2: A Driver Package for the Device is Selected* and *Step 3: The Driver Package is Installed*: https://learn.microsoft.com/windows-hardware/drivers/install/step-2--a-driver-for-the-device-is-selected
- Microsoft Learn: *How Windows Ranks Driver Packages* (rank `0xSSGGTHHH`) and *Identifier Score*: https://learn.microsoft.com/windows-hardware/drivers/install/how-windows-ranks-driver-packages
- Microsoft Learn: *Debugging device installations* (DrvInst.exe): https://learn.microsoft.com/windows-hardware/drivers/install/debugging-device-installations-with-a-user-mode-debugger
- Microsoft Learn: `CM_Register_Notification`, `CM_NOTIFY_FILTER`, `CM_Get_Device_Interface_List` (retry on `CR_BUFFER_SMALL`): https://learn.microsoft.com/windows/win32/api/cfgmgr32/nf-cfgmgr32-cm_register_notification
- Microsoft Learn: *PnPUtil command syntax* and *Replacing DevCon* (devgen + pnputil): https://learn.microsoft.com/windows-hardware/drivers/devtest/pnputil-command-syntax
- Wikipedia: *PCI configuration space* (enumeration by probing vendor ID; BAR sizing by writing all ones): https://en.wikipedia.org/wiki/PCI_configuration_space
- Linux kernel docs: *ACPI considerations for PCI host bridges* (ECAM base from MCFG or `_CBA`; discovery via config accesses): https://docs.kernel.org/PCI/acpi-info.html
