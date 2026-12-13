// bus.c - THE WIRES AND ROUTING. Root complex, bridges and address decoders.
//
// LAYER: hardware. The CPU core issues a transaction; this logic decides which
// device (if any) receives it. Two kinds of transaction exist:
//
//   configuration access  - addressed by (bus, device, function, register).
//                           Works before any device has an address. This is how
//                           enumeration is possible at all.
//   memory access         - addressed by a physical address. Only reaches a device
//                           after software has programmed that device's BAR.
//                           (Real x86/Arm hardware turns config accesses into memory
//                           accesses too, through a window called ECAM, but the
//                           routing by bus/device/function is the same.)
#include <stdio.h>
#include "sim.h"

static pci_bus *root_bus;   // bus 0: hard-wired to the root complex

void bus_attach_root(pci_bus *root) { root_bus = root; }

// Find the device that a config access to (target_bus, dev) reaches.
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

void cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset, uint32_t value)
{
    pci_device *d = (fn == 0) ? route_config(root_bus, 0, bus, dev) : NULL;
    if (d) dev_cfg_write32(d, offset, value);              // no device: the write is dropped
}

// ---- Memory decoding: who claims a physical address? ----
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

uint32_t mmio_read32(uint32_t phys_addr)
{
    uint32_t offset = 0;
    pci_device *d = decode_memory(root_bus, phys_addr, &offset);
    if (!d || !d->mmio_read) return 0xFFFFFFFFu;           // unclaimed address: all ones again
    return d->mmio_read(d, offset);
}
