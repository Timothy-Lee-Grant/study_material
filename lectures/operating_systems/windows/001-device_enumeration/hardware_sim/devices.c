// devices.c - THE DEVICE SIDE. What the logic inside each PCI card does.
//
// LAYER: hardware. On a real board this is silicon (or FPGA logic), not software.
// Nobody "calls" it: it reacts when a configuration transaction or a memory
// transaction addressed to it arrives on the bus.
//
// Each device knows only three things about enumeration:
//   1. its identity registers (vendor, device, class) - read-only, burned in;
//   2. how big each BAR is - fixed in silicon; it reveals this through the
//      "write all ones, read back" rule below;
//   3. whatever address software writes into each BAR - from then on it claims
//      memory transactions in that range (if the command register allows it).
#include <stdlib.h>
#include <string.h>
#include "sim.h"

static void put32(pci_device *d, uint8_t off, uint32_t v) { memcpy(&d->cfg[off], &v, 4); }
static uint32_t get32(pci_device *d, uint8_t off) { uint32_t v; memcpy(&v, &d->cfg[off], 4); return v; }

static pci_device *new_device(const char *label, uint16_t vendor, uint16_t device,
                              uint8_t cls, uint8_t subcls, uint8_t rev, uint8_t header_type)
{
    pci_device *d = calloc(1, sizeof *d);
    d->label = label;
    put32(d, PCI_ID, ((uint32_t)device << 16) | vendor);
    put32(d, PCI_CLASS_REV, ((uint32_t)cls << 24) | ((uint32_t)subcls << 16) | rev);
    put32(d, PCI_HEADER, (uint32_t)header_type << 16);
    return d;
}

// ---- Configuration-space behaviour: what happens when software reads or writes a register ----

uint32_t dev_cfg_read32(pci_device *d, uint8_t off)
{
    return get32(d, off & 0xFC);
}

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

// ---- The devices on our pretend motherboard ----

pci_device *make_host_bridge(void)
{
    // The root complex's own function at 00:00.0. Real IDs: Intel Q35 host bridge (QEMU's default PC).
    return new_device("host bridge", 0x8086, 0x29C0, PCI_CLASS_BRIDGE, 0x00, 0x02, PCI_HEADER_ENDPOINT);
}

static uint32_t nic_mmio(pci_device *d, uint32_t offset) { (void)d; (void)offset; return 0; }

pci_device *make_nic(void)
{
    // Real IDs: Intel 82540EM "e1000", the network card QEMU emulates by default.
    pci_device *d = new_device("network card", 0x8086, 0x100E, PCI_CLASS_NETWORK, 0x00, 0x03, PCI_HEADER_ENDPOINT);
    put32(d, PCI_SUBSYSTEM, (0x001Eu << 16) | 0x8086);
    d->bar_size[0] = 128 * 1024;                     // 128 KB of registers
    d->mmio_read = nic_mmio;
    return d;
}

// The sensor's register file: what a driver sees at BAR0 + offset.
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

pci_device *make_pci_bridge(pci_bus *far_side)
{
    // Real IDs: Red Hat/QEMU PCI-to-PCI bridge (1b36:0001).
    pci_device *d = new_device("PCI-to-PCI bridge", 0x1B36, 0x0001, PCI_CLASS_BRIDGE, 0x04, 0x00, PCI_HEADER_BRIDGE);
    d->secondary = far_side;
    return d;
}
