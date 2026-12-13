// sim.h - the simulated machine: devices and the buses they sit on.
//
// Three roles live in three files:
//   devices.c    = the DEVICES (what the silicon inside each card does)
//   bus.c        = the WIRES and ROUTING (root complex, bridges, address decoding)
//   enumerator.c = the SOFTWARE that finds and configures devices (firmware or the OS)
//
// The enumerator may only use the two functions a real CPU has for talking to PCI:
//   cfg_read32/cfg_write32 (configuration accesses, addressed by bus/device/function)
//   mmio_read32            (ordinary memory loads to a physical address)
// It never touches a pci_device struct directly. That's the point: software learns
// everything by asking the hardware.
#ifndef SIM_H
#define SIM_H

#include <stdint.h>
#include "pci_config.h"

struct pci_bus;

typedef struct pci_device {
    const char *label;              // for printing ONLY; real hardware has no name string
    uint8_t     cfg[256];           // the configuration space, as the device stores it
    uint32_t    bar_size[PCI_NUM_BARS]; // bytes each BAR decodes (0 = unused). Fixed in silicon.
    uint32_t  (*mmio_read)(struct pci_device *dev, uint32_t offset); // registers behind BAR0
    struct pci_bus *secondary;      // bridges only: the bus on the far side
    uint32_t    reads;              // device-private state (the sensor uses it)
} pci_device;

typedef struct pci_bus {
    pci_device *slot[32];           // device numbers 0..31 on this bus (function 0 only here)
} pci_bus;

// devices.c: build the hardware
pci_device *make_host_bridge(void);
pci_device *make_nic(void);
pci_device *make_tg_sensor(uint32_t serial);
pci_device *make_pci_bridge(pci_bus *far_side);
uint32_t    dev_cfg_read32(pci_device *dev, uint8_t offset);
void        dev_cfg_write32(pci_device *dev, uint8_t offset, uint32_t value);

// bus.c: what the CPU can do
void     bus_attach_root(pci_bus *root);
uint32_t cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset);
void     cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset, uint32_t value);
uint32_t mmio_read32(uint32_t phys_addr);

#endif
