# OS-Win 003: Interrupts, MMIO, DMA and Blocking I/O (the lab)

Start with [`001-onboarding.md`](001-onboarding.md): what's new compared with labs 001 and 002, the two tracks, and the sessions.
The concepts are in [`002-interrupts_dma_and_the_device_chain.md`](002-interrupts_dma_and_the_device_chain.md), one self-contained lecture.

The question: **how does a device get the CPU's attention, how does data move between a device and memory, and how does a driver turn that into a read that an application can block on without losing data?**

## Two tracks

| Track | Device | Runs on | Teaches |
|---|---|---|---|
| **A** | A **touch controller** on lab 001's TG bus (simulated): 64-byte FIFO, one interrupt line (level or edge), packets, blocking bus reads | **Any** Windows VM, including the VMware ARM64 VM from lab 002 | Level vs edge, "clearing" an interrupt, passive-level ISRs, draining a FIFO, ring buffers, the inverted call, the packet parser, the "touchscreen stops until reset" failure |
| **B** | QEMU's **`edu`** teaching device: a real (emulated) PCI device | A **QEMU/KVM** VM started with `-device edu` (see [`hardware/README.md`](hardware/README.md)) | BARs and MMIO, a real ISR at DIRQL, INTx (level) vs MSI, interrupt storms, DMA, device addresses and address width |

## File map

| File | What it is | Runs on | Status |
|---|---|---|---|
| `001-onboarding.md` | What's new, setup, sessions, predictions | — | — |
| `002-interrupts_dma_and_the_device_chain.md` | The lecture | — | — |
| `driver/include/tg_public.h` | Lab 002's contract + section 5 (touch) + section 6 (edu) | — | compiled (both sides) |
| `driver/tgbus/tgbus.c` + `.inf` | Lab 002's bus driver + **model 3: the touch controller** (FIFO, burst timer, interrupt-line interface) | Windows kernel | syntax-checked only (no WDK here) |
| `driver/tgsensor/` | Lab 002's sensor driver, unchanged | Windows kernel | built and run in lab 002 |
| `driver/tgtouch/tgtouch.c` + `.inf` | **New:** the touch controller's function driver (passive-level ISR, drain loop, parser, ring, inverted call, faults T1–T4) | Windows kernel | syntax-checked only |
| `driver/tgedu/tgedu.c` + `.inf` | **New:** driver for QEMU's edu device (BAR mapping, ISR/DPC, MSI/INTx, DMA, faults E1–E2, setting E3) | Windows kernel | syntax-checked only |
| `tools/tgplug.c` | Lab 002's tool + model 3 and `level`/`edge` | Windows user mode | compiled (MinGW) |
| `tools/tgtouch.c` | **New:** blocking reads with timeout + cancel, stats, watch, faults, reset | Windows user mode | compiled (MinGW) |
| `tools/tgedu.c` | **New:** info, factorial, DMA round trip, faults, MSI on/off, DMA width | Windows user mode | compiled (MinGW) |
| `tools/tgfind.c`, `tools/tgfault.c` | Lab 002's tools, unchanged | Windows user mode | built and run in lab 002 |
| `tools/serial_packet_parser.py` | The driver's packet parser in Python, with 6 tests | anywhere (Python 3) | tests pass |
| `tools/touch_model.py` | Track A without a VM: a model of the touch controller + driver logic | anywhere (Python 3) | runs |
| `hardware/README.md` | Adding `-device edu` to a libvirt VM (or UTM) | — | — |
| `triage_notes/` | Lab 002's note template applies unchanged | — | — |

## Build

Exactly as lab 002 (the build lesson in `../002-device_failure_triage/lab_walkthrough_lessions/001-from_source_code_to_driver_package.md` applies), plus two new KMDF projects:

```bat
:: Visual Studio: "Kernel Mode Driver, Empty (KMDF)" projects, include path ..\include
::   tgbus    : driver\tgbus\tgbus.c + tgbus.inf          (replaces lab 002's)
::   tgsensor : driver\tgsensor\tgsensor.c + tgsensor.inf (lab 002's code, rebuilt)
::   tgtouch  : driver\tgtouch\tgtouch.c + tgtouch.inf    (Track A)
::   tgedu    : driver\tgedu\tgedu.c + tgedu.inf          (Track B; platform x64 on the KVM VM)
:: Remember lab 002's fix: the INF must be an <Inf Include=...> item, or Inf2Cat is skipped.
:: Tools (Native Tools Command Prompt for your architecture):
cd tools
cl /W4 /I ..\driver\include tgplug.c  cfgmgr32.lib
cl /W4 /I ..\driver\include tgtouch.c cfgmgr32.lib
cl /W4 /I ..\driver\include tgedu.c   cfgmgr32.lib advapi32.lib
```

## Install and first run (Track A)

```bat
:: elevated, in the folder with the built, signed packages
pnputil /add-driver tgbus.inf /install        & :: DriverVer 3.0 replaces lab 002's bus driver
pnputil /add-driver tgsensor.inf /install
pnputil /add-driver tgtouch.inf /install
tgplug in 3 3 level                           & :: serial 3, model 3 (touch), level-triggered line
tgtouch read 5
tgtouch watch 10
```

## Install and first run (Track B, QEMU VM with -device edu)

```bat
pnputil /add-driver tgedu.inf /install
tgedu info
tgedu factorial 10
tgedu dma 256
```
