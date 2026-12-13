// pci_config.h - the register layout every PCI/PCIe function exposes.
//
// LAYER: hardware contract (the PCI specification). Both sides use it:
//   - the DEVICE (devices.c) stores these registers and answers reads/writes,
//   - the ENUMERATOR (enumerator.c: firmware or the OS's PCI bus driver) reads and writes them.
//
// Every function has a 256-byte "configuration space" (PCIe extends it to 4 KB).
// The first 64 bytes have a standard layout, so software that knows nothing about
// the device can still ask "who are you, what are you, how much address space do you need?".
#ifndef PCI_CONFIG_H
#define PCI_CONFIG_H

#include <stdint.h>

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

// Class codes used in this example (bits 31:24 / 23:16 of PCI_CLASS_REV)
#define PCI_CLASS_NETWORK   0x02
#define PCI_CLASS_BRIDGE    0x06
#define PCI_CLASS_SIGNAL    0x11  // "data acquisition and signal processing controller"

#endif
