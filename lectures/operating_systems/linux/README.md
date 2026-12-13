# operating_systems/linux — Linux concepts through code

Conventions: see [`../README.md`](../README.md). Modules pair with the Windows ones by number and name when they cover the same concept.

**Environment:** your Raspberry Pi (real kernel modules, device tree overlays, `dmesg`, `/sys`) or a Linux VM / QEMU for PCI examples.

| # | Module | Concept | Status |
|---|---|---|---|
| OS-Linux 001 | `001-device_enumeration` (planned) | The same TG sensor on Linux: PCI discovery seen through `lspci` and `/sys`, `modalias` → udev → `modprobe` → the driver's `probe()`, plus the non-discoverable path (a device-tree node binding a platform driver) | not started |

The Windows lecture `../windows/001-device_enumeration/001-device_enumeration.md` §6 has a one-table preview of how the Windows concepts map to Linux.
