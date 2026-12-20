# operating_systems/windows — Windows concepts through code

Conventions: see [`../README.md`](../README.md). Each module is one folder holding one self-contained lecture plus runnable code, one file per actor.

**Environment:** Part-1-style simulations run anywhere (Mac, Pi, VM). Real Windows code targets your Windows 11 Arm VM with test signing on, Visual Studio + WDK (ARM64), the same setup as the driver lab in `../../windows_os/labs/`.

| # | Module | Concept | Code | Status |
|---|---|---|---|---|
| OS-Win 001 | [001-device_enumeration](001-device_enumeration/) | PCI enumeration from the device's and the enumerator's side (BAR sizing, bridges); Windows PnP: bus driver → PDO → hardware IDs → INF ranking → function driver → start → device interface → app | C simulation (runs) · KMDF bus + function driver · INFs · 2 user-mode tools | 📄 generated 2026-12-12 |
| OS-Win 002 | [002-device_failure_triage](002-device_failure_triage/) | Failure triage on 001's drivers: injected faults (not working, crash, watchdog, hang, corruption), dump and live-dump triage, Driver/KMDF Verifier, a controller-side PowerShell harness that collects evidence and classifies results | Lecture · extended KMDF drivers (F02–F12 fault knobs, timer DPC, idle power) · `tgfault` · PowerShell controller harness + offline tests · S0 environment check · triage-note template | 🛠️ built 2026-12-20, not run: drivers syntax-checked only ([lecture](002-device_failure_triage/002-device_failure_triage.md) · [plan](002-device_failure_triage/002-device_failure_triage_plan.md)) |

## Ideas for next modules

Not a commitment, just candidates that fit the "see every side in code" format:

- **A real (emulated) PCIe device: interrupts and DMA end to end.** QEMU's `edu` teaching device has a BAR, MSI interrupts and DMA, so a KMDF driver for it would cover BAR mapping, ISR at device IRQL → DPC → work item, and a DMA transfer. It's 001's simulated PCI device, made real. Needs a QEMU-based Windows VM. (Deferred from 002, see its plan §9.)
- **Power transitions beyond device idle**: system sleep and resume, wake, and the power requests in between (002 covers device idle only).
- **Boot**: from firmware to the first driver, and what evidence exists at each stage (pairs naturally with a Linux module).
