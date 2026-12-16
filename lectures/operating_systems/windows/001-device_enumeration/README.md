# OS-Win 001 — Device enumeration

**Read:** [`001-device_enumeration.md`](001-device_enumeration.md). The lecture includes every snippet it discusses, so you don't need to open the files below to follow it. They're here so you can run things.

**Follow-up Q&A:** [`questions.md`](questions.md) holds your questions with the answers under each batch (Dec 12: config space vs RAM, device stacks, GUIDs, plus an ASCII map of every component and channel; Dec 15: driver vs device objects vs devnodes, object manager vs PnP manager, what the PnP manager creates, PCIe position vs memory addresses).

**Question this module answers:** how does a device get found, configured, matched to a driver, and opened, and who does each step?

## File map

| File | Layer it plays | Runs on | Verified |
|---|---|---|---|
| `hardware_sim/pci_config.h` | PCI register layout (the hardware contract) | — | compiled |
| `hardware_sim/devices.c` | **The device**: config space, BAR sizing rule, the sensor's registers | any C compiler | compiled + run |
| `hardware_sim/bus.c` | **The bus**: config routing by bus/device/function, memory decoding by BARs | any C compiler | compiled + run |
| `hardware_sim/enumerator.c` | **Enumerating software** (firmware / OS PCI driver role) + `main` | any C compiler | compiled + run |
| `windows/include/tg_public.h` | Contract shared by the four Windows programs | — | compiled (user side) |
| `windows/tgbus/tgbus.c` + `.inf` | **Bus driver** (KMDF): child list, PDOs, IDs, the device's "registers" | Windows kernel | not compiled here (no WDK) |
| `windows/tgsensor/tgsensor.c` + `.inf` | **Function driver** (KMDF): FDO, start, interface, IOCTL | Windows kernel | not compiled here (no WDK) |
| `windows/apps/tgplug.c` | Pretend hardware event (plug/unplug) | Windows user mode | compiled (MinGW) |
| `windows/apps/tgfind.c` | **An application** that finds devices and watches arrivals | Windows user mode | compiled (MinGW) |

## Run Part 1 (one second, any machine)

```bash
cd hardware_sim && make run
```

## Run Part 2 (Windows 11 VM, test signing on, elevated prompt)

```bat
:: build tgbus + tgsensor as KMDF projects in Visual Studio (ARM64), add ..\include to include paths
cl /W4 /I ..\include tgfind.c cfgmgr32.lib
cl /W4 /I ..\include tgplug.c cfgmgr32.lib

devcon install tgbus.inf Root\TgBus        &:: or: devgen /add /bus ROOT /hardwareid "Root\TgBus" + pnputil /add-driver tgbus.inf /install
pnputil /add-driver tgsensor.inf

tgfind watch                                &:: in a second window
tgplug in 2
tgfind list
tgplug in 3 2                               &:: model 0002: no INF match -> problem code 28
tgplug out 2
```

Details, expected output, and the ranking experiment: lecture §5.

## Notes from building it

_(Add WDK warnings/fixes here when you build the drivers.)_
