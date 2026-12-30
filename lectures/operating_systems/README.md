# operating_systems — OS concepts, investigated through code

This folder is for the OS ideas that only click once you can **see the code on every side**: the device, the bus, the kernel, the driver, and the application. Each concept gets its own module: a runnable example plus one lecture that walks through that example step by step.

It's split by operating system, because the same idea (device enumeration, interrupts, memory mapping…) is implemented differently on each:

```
operating_systems/
├── README.md                ← this file: what the folder is for and how modules are built
├── windows/
│   ├── README.md            ← index of Windows modules
│   └── 001-device_enumeration/
└── linux/
    ├── README.md            ← index of Linux modules
    └── (001-... to come)
```

## Why this lives in `lectures/` and not `examples/`

Each module is **lecture-first**: the lecture is what you read, and the code is the specimen it dissects. `examples/` stays for standalone showcases where the code is the product (like the PowerShell video project).

## What every module contains

```
NNN-concept_name/
├── NNN-concept_name.md      ← THE LECTURE (read this; it's self-contained)
├── README.md                ← file map (which layer each file plays) + build/run commands
└── <one folder per layer>   ← e.g. hardware_sim/, driver/, apps/ - named by the role they play
```

Rules for the code:

1. **One file per actor.** The device, the bus, the kernel component, the driver, and the app each live in their own file, so "who does what" is visible from the file tree.
2. **A header comment in every file** says which layer it plays, where it runs (hardware / kernel / user mode), and who calls each entry point.
3. **Actors talk only through the interfaces they'd have in reality.** For example, the enumerating software in a simulation may only use "hardware" accesses, never a pointer into the device's struct.
4. **Simulate only what you can't run.** Silicon gets simulated in portable C. Anything that can be real (Windows drivers, Linux modules, apps) is real code for the real OS.
5. **State the verification status honestly**: compiled and run / compiled only / not compiled here (and why).

Rules for the lecture (on top of `learning_system/lecture_standards.md`):

1. **Every snippet it talks about is inside the lecture**, right where it's explained. You never need to open a file to follow along.
2. **Top-down:** map of the actors and layers first, then each actor's code, then one numbered trace that names every actor in order.
3. **Separate setup time from run time** explicitly.
4. **Real output where it was run, labeled "illustrative" where it wasn't.**
5. End with misconceptions, interview relevance, and self-check questions with hidden answers.

## Numbering

Each OS folder numbers its own modules (`windows/001`, `linux/001`…). When both OSes cover the same concept, use the **same number and name** in both folders so they pair up (e.g. `windows/001-device_enumeration` ↔ `linux/001-device_enumeration`). Lectures are titled `OS-Win 001…` / `OS-Linux 001…` so they don't collide with other folders' numbers (`windows_os/walkthroughs` already uses `W001…`).

## Modules

| # | Windows | Linux | Concept |
|---|---|---|---|
| 001 | [device_enumeration](windows/001-device_enumeration/) | — | How a device gets found, configured (BARs), matched to a driver (IDs → INF), started, and opened by an app |
| 002 | [device_failure_triage](windows/002-device_failure_triage/) (built, not run) | — | When a device or driver fails: the five failure shapes, crash/hang/watchdog/corruption triage with WinDbg, Verifier, and an automated test harness that collects evidence and classifies results |
| 003 | [interrupts_dma_and_blocking_io](windows/003-interrupts_dma_and_blocking_io/) (built, not run) | — | How a device gets the CPU's attention and moves data: level vs edge interrupts, clearing and storms, passive-level ISRs, MMIO and DMA on QEMU's edu device, blocking reads with a ring buffer, the packet parser, and the device chain from firmware to app |
