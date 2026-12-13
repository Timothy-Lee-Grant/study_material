# operating_systems/windows — Windows concepts through code

Conventions: see [`../README.md`](../README.md). Each module is one folder holding one self-contained lecture plus runnable code, one file per actor.

**Environment:** Part-1-style simulations run anywhere (Mac, Pi, VM). Real Windows code targets your Windows 11 Arm VM with test signing on, Visual Studio + WDK (ARM64), the same setup as the driver lab in `../../windows_os/labs/`.

| # | Module | Concept | Code | Status |
|---|---|---|---|---|
| OS-Win 001 | [001-device_enumeration](001-device_enumeration/) | PCI enumeration from the device's and the enumerator's side (BAR sizing, bridges); Windows PnP: bus driver → PDO → hardware IDs → INF ranking → function driver → start → device interface → app | C simulation (runs) · KMDF bus + function driver · INFs · 2 user-mode tools | 📄 generated 2026-12-12 |

## Ideas for next modules

Not a commitment, just candidates that fit the "see every side in code" format:

- **Interrupts end to end**: device raises a line → controller → IDT/vector → ISR at DIRQL → DPC → work item → request completion (simulated controller + a KMDF driver).
- **Memory-mapped I/O and DMA**: driver maps a BAR, programs a descriptor ring, the "device" writes RAM (simulated device + driver).
- **Power transitions**: D0 ↔ D3, idle timeouts, wake (KMDF callbacks traced against a simulated device).
