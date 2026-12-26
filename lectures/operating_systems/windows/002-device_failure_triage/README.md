# OS-Win 002 — Device Failure Triage (the lab)

Read [`002-device_failure_triage.md`](002-device_failure_triage.md) first: it's the lecture, and it walks through every session.
Deadlocks (what they are, how tgsensor's code avoids them, four ways to break it): [`002-device_failure_triage_deadlocks.md`](002-device_failure_triage_deadlocks.md).
Running it on a Linux desktop (KVM/libvirt) instead of a Mac? [`002-device_failure_triage_linux_host_setup.md`](002-device_failure_triage_linux_host_setup.md).
No VM available? [`002-device_failure_triage_walkthrough.md`](002-device_failure_triage_walkthrough.md) plays out every session with simulated outputs and line-by-line readings, so the lab can be followed by reading alone.
[`002-device_failure_triage_plan.md`](002-device_failure_triage_plan.md) is the plan the lab was built from (why these topics, budget, risks).

The question: **a device, a driver or a test failed. Which layer failed, whose code is it, and what evidence proves it? And how does a machine collect that evidence and sort the failures for you?**

## File map

| File | What it is | Runs on | Status |
|---|---|---|---|
| `driver/include/tg_public.h` | 001's contract + fault IDs + the `ARM_FAULT` IOCTL | — | compiled (user side) |
| `driver/tgbus/tgbus.c` + `.inf` | 001's **bus driver**. One change: the PDO queue isn't power-managed (so the sensor can talk to it while powering down) | Windows kernel | syntax-checked only (no WDK here) |
| `driver/tgsensor/tgsensor.c` + `.inf` | 001's **function driver**, plus: timer DPC + work item + spin lock, device idle power-down, and the fault knobs F02–F12 | Windows kernel | syntax-checked only (no WDK here) |
| `tools/tgfault.c` | Arms faults; scriptable `list` / `arm` / `start` / `read` / `restart` | Windows user mode | compiled (MinGW) |
| `tools/tgplug.c`, `tools/tgfind.c` | 001's plug/unplug and find/watch tools, copied | Windows user mode | compiled (MinGW) |
| `env/Test-LabEnvironment.ps1` | Session S0: symbols, dump settings, boot options, ssh, writes `env_check.md` | the VM | parse-checked |
| `harness/TgLab.psm1` | **The controller**: revert, arm, run, watch, collect, triage, classify, report. Reverts via VMware `vmrun` or libvirt `virsh` (`Hypervisor` in config) | the host (PowerShell 7, macOS or Linux) | unit-tested + run against a simulated VM |
| `harness/scenarios.psd1` | The fault catalog **as data**: tests, scenarios, expected shapes, sets | — | integrity-tested |
| `harness/Invoke-TestPass.ps1` | Entry point: `-Set Smoke/Core`, `-Scenario`, `-Blind` | the host | run against a simulated VM |
| `harness/dut/Collect-Evidence.ps1` | Device side: dumps, event logs, PnP state, setupapi log → one folder | the VM | parse-checked |
| `harness/dut/Invoke-Triage.ps1` | Device side: `kd -z <dump> -c "!analyze -v; !wdfkd.wdflogdump ..."` | the VM | parse-checked |
| `harness/config.example.psd1` | Copy to `config.psd1` (git-ignored) and fill in | — | — |
| `harness/tests/TgLab.Tests.ps1` | Offline tests of the harness's decisions (36 checks) | anywhere with pwsh 7 | passing |
| `triage_notes/TEMPLATE.md` | The note every scenario ends with | — | — |

## Build (on the VM, or any Windows machine with Visual Studio + the WDK)

```bat
:: Drivers: two "Kernel Mode Driver, Empty (KMDF)" projects, platform ARM64 (or x64 on an x64 VM).
::   tgbus:    add driver\tgbus\tgbus.c + tgbus.inf
::   tgsensor: add driver\tgsensor\tgsensor.c + tgsensor.inf
::   both:     C/C++ > Additional Include Directories += ..\include (driver\include)
::   tgsensor is a LAB build by default (TG_FAULT_INJECTION 1). Define TG_FAULT_INJECTION=0 for a clean one.
:: Tools (Developer Command Prompt for ARM64):
cd tools
cl /W4 /I ..\driver\include tgfault.c cfgmgr32.lib advapi32.lib
cl /W4 /I ..\driver\include tgplug.c  cfgmgr32.lib
cl /W4 /I ..\driver\include tgfind.c  cfgmgr32.lib
```

## Install on the VM (elevated, test signing on)

```bat
mkdir C:\lab\002\tools C:\lab\002\symbols C:\lab\002\harness\dut C:\lab\002\evidence
copy tools\*.exe                      C:\lab\002\tools\
copy harness\dut\*.ps1                C:\lab\002\harness\dut\
copy <build output>\tgbus.pdb         C:\lab\002\symbols\      &:: the driver PDBs: no PDB, no function names
copy <build output>\tgsensor.pdb      C:\lab\002\symbols\

:: If 001's drivers are installed, remove them first (same hardware IDs):
::   pnputil /enum-drivers   ->  pnputil /delete-driver oemNN.inf /uninstall   (for each of tgbus, tgsensor)
devcon install tgbus.inf Root\TgBus
pnputil /add-driver tgsensor.inf /install

cd C:\lab\002\tools
tgfault list                  &:: serial 1 (the bus's boot-time sensor) should be "started"
tgplug in 2 & tgfault read 2 3
```

Then S0: `pwsh C:\lab\002\env\Test-LabEnvironment.ps1` (copy `env\` over too) until there are no FAIL lines, and take the two snapshots:

| Snapshot | State |
|---|---|
| `lab002-baseline` | lab drivers installed, Driver Verifier **off**, VM idle |
| `lab002-verifier` | the same, after `verifier /standard /driver tgsensor.sys` + reboot (this also turns on KMDF Verifier for it) |

## Controller setup (the host)

```bash
brew install --cask powershell            # pwsh 7
ssh-keygen -t ed25519                     # then put the public key in the VM's administrators_authorized_keys
ssh labuser@<vm-ip> 'pwsh -c "$PSVersionTable.PSVersion"'     # must work with no password prompt
cd harness && cp config.example.psd1 config.psd1               # fill in your paths and address
pwsh ./tests/TgLab.Tests.ps1              # 36 checks, no VM needed
pwsh ./Invoke-TestPass.ps1 -Scenario BASE # the first real run: must PASS
pwsh ./Invoke-TestPass.ps1 -Set Smoke     # BASE, F02, F04, F09
```

## Run a fault by hand (on the VM)

```bat
tgplug in 2
tgfault arm 2 F04            &:: runtime faults F03-F11; add a percentage for a coin flip: tgfault arm 2 F04 30
tgfault read 2 1             &:: F04 fires on this read
tgfault start 2 F02          &:: start-time faults F02, F12: a registry value, then a restart
tgfault start 2 none         &:: clears it
```

## Notes from building it

_(Add WDK warnings/fixes and real outputs here as the sessions run.)_
