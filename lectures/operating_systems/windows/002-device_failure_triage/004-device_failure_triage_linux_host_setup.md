# Lab 002 on a Linux desktop: setup guide

> **Date:** 2026-12-23 · **For:** running lab 002 (device failure triage) on an Ubuntu 24.04 desktop instead of the Mac.
> **Host it was written for:** Ubuntu 24.04.5, x86_64, 16 GB RAM (2 × 8 GB DDR3-1600), 316 GB free disk, GeForce GT 520. **CPU not yet checked**, and §1 is that check.
> **Status:** not tried on this machine yet. The commands are standard for Ubuntu 24.04 + KVM/libvirt. The harness's libvirt support was tested against a simulated `virsh`, not a real one.

---

## Contents

0. [The verdict](#0-the-verdict)
1. [Step 1: the CPU check that decides everything](#1-step-1-the-cpu-check-that-decides-everything)
2. [The layout and the memory budget](#2-the-layout-and-the-memory-budget)
3. [Step 2: install KVM and libvirt](#3-step-2-install-kvm-and-libvirt)
4. [Step 3: create the Windows VM](#4-step-3-create-the-windows-vm)
5. [Step 4: install Windows](#5-step-4-install-windows)
6. [Step 5: set up Windows for the lab](#6-step-5-set-up-windows-for-the-lab)
7. [Step 6: build and install the lab, then take the snapshots](#7-step-6-build-and-install-the-lab-then-take-the-snapshots)
8. [Step 7: run the harness from Ubuntu](#8-step-7-run-the-harness-from-ubuntu)
9. [What changes because the VM is x64](#9-what-changes-because-the-vm-is-x64)
10. [Optional, later: live kernel debugging](#10-optional-later-live-kernel-debugging)
11. [Troubleshooting](#11-troubleshooting)
12. [Checklist](#12-checklist)
13. [Sources](#sources)

---

## 0. The verdict

**Yes, the Linux desktop is the better host for this lab,** as long as its CPU passes the check in §1. 16 GB lets the Windows VM have 6 GB and still leaves Ubuntu room, where the Mac had nowhere near that. KVM also runs an x64 Windows guest at close to full speed.

The advice you pasted gets the big picture right (KVM + virt-manager, snapshots, 4–6 GB for the VM). Four parts of it don't fit this lab:

| The pasted advice | For this lab |
|---|---|
| Center everything on **live kernel debugging** (KDNET or serial, WinDbg attached) | The lab is built on **dumps**, read with `kd` *inside* the VM. Kernel debugging is deliberately **off**, because an attached debugger can stop the DPC watchdog from firing (F08). Live debugging is a nice extra later (§10), not a requirement |
| "Attach WinDbg from the host" | WinDbg and `kd` only run on Windows. There's no WinDbg for Ubuntu, so a "host debugger" means a *second* Windows VM, and that costs 4–6 GB this machine doesn't have spare |
| Two VMs: target + debugger | One VM is enough. The same VM builds the drivers, crashes, and analyzes its own dumps after it reboots. Ubuntu plays the controller (§2) |
| Use UEFI/TPM emulation if needed | **Use BIOS firmware**, because libvirt refuses internal snapshots of UEFI VMs (§4), and the harness reverts a snapshot before every scenario |

One thing the paste skipped matters most: **whether Windows 11 can run on this CPU at all.** That's §1.

---

## 1. Step 1: the CPU check that decides everything

A 16 GB DDR3-1600 board with a GT 520 is probably from around 2010–2013. Its CPU decides three things: whether KVM works at all, whether it's fast, and which Windows version will boot.

```bash
lscpu | grep -E 'Model name|Virtualization|^CPU\(s\)'
grep -m1 -o -w -E 'vmx|svm' /proc/cpuinfo          # hardware virtualization
grep -m1 -o -w -E 'ept|npt' /proc/cpuinfo           # second-level address translation (speed)
grep -m1 -o -w -E 'sse4_2' /proc/cpuinfo            # needed by Windows 11 24H2 and later
grep -m1 -o -w -E 'popcnt' /proc/cpuinfo            # needed by Windows 11 24H2 and later
sudo apt install -y cpu-checker && kvm-ok
```

How to read the results:

| Result | Meaning | What to do |
|---|---|---|
| `vmx` or `svm` missing | No hardware virtualization reported. Usually it's turned off in the BIOS | Reboot into the BIOS setup and enable Intel VT-x / AMD-V (sometimes called "SVM Mode"), then check again. If it's still missing, the CPU can't run this lab at a usable speed |
| `kvm-ok` says "KVM acceleration can be used" | KVM works | Continue |
| `ept` / `npt` missing | Virtualization works, but slower (every guest page-table change costs a trip to the hypervisor) | Workable, just slower. Expect slow builds |
| `sse4_2` **and** `popcnt` present | Windows 11 24H2 or later can boot | **Windows 11** (with the setup bypass in §5, since this CPU is older than Windows 11's official list) |
| Either one missing | Windows 11 24H2 and later won't boot on this CPU, even with bypasses | **Windows 10 22H2 x64.** Everything in the lab works the same on it |

Paste the `lscpu` line into a chat if you're unsure. The model name settles it.

> **Result for this desktop (checked 2026-12-23):** AMD Phenom II X4 B55 on an ASUS M4A88T-M board (BIOS 2202, 2010). `npt` and `popcnt` are present. **`sse4_2` is missing**, so **Windows 10 22H2** is the version to use (every Phenom II lacks SSE4.2). `svm` was missing and `kvm-ok` failed because the BIOS has virtualization switched off: `dmesg` shows "SVM disabled (by BIOS) in MSR_VM_CR", and `sudo rdmsr 0xC0010114` printed `18` (binary `1 1000`: bit 4 = SVM disabled, bit 3 = setting locked until the next reset). **Fix:** reboot, press Del at the ASUS screen, set Advanced → CPU Configuration → *Secure Virtual Machine Mode* (or a similarly named SVM option) to Enabled, save with F10. Check afterwards: `grep -c -w svm /proc/cpuinfo` > 0, `sudo kvm-ok` says KVM can be used, and `sudo rdmsr 0xC0010114` no longer has bit 4 set (`8` or `0`).

---

## 2. The layout and the memory budget

```
 UBUNTU DESKTOP (16 GB)
 ┌──────────────────────────────────────────────────────────────────────────────┐
 │ CONTROLLER: harness (PowerShell 7 for Linux)                                 │
 │   Invoke-TestPass.ps1 ── virsh snapshot-revert / reset ──► libvirt / KVM     │
 │                       ── ssh / scp ───────────────────┐                      │
 │                                                       ▼                      │
 │   ┌──────────────────────────────────────────────────────────────────────┐   │
 │   │ DEVICE UNDER TEST: Windows VM "lab002-win" (6 GB, x64)               │   │
 │   │   Visual Studio + WDK (build) · tgbus.sys / tgsensor.sys · tools     │   │
 │   │   kd.exe + symbols (triage of its own dumps after it reboots)        │   │
 │   └──────────────────────────────────────────────────────────────────────┘   │
 └──────────────────────────────────────────────────────────────────────────────┘
```

This is the same split as the Mac plan: the controller is separate from the machine being crashed. Ubuntu now does both jobs, controlling the VM and hosting it.

| Use | RAM |
|---|---|
| Windows VM during the crash sessions | 6 GB |
| Windows VM while building with Visual Studio | 6–8 GB (you can raise it while the VM is off, §11) |
| Ubuntu desktop + a browser with a few tabs | 4–6 GB |
| Headroom | the rest |

Disk: about 100 GB for the VM, including Visual Studio and the WDK (roughly 20–30 GB on their own), the symbol cache and dumps. You have 316 GB free.

---

## 3. Step 2: install KVM and libvirt

```bash
sudo apt update
sudo apt install -y qemu-kvm libvirt-daemon-system libvirt-clients virtinst virt-manager
sudo usermod -aG libvirt,kvm "$USER"
# log out and back in (or reboot) so the new groups apply, then:
virsh -c qemu:///system list --all        # an empty table, no permission error
systemctl is-active libvirtd               # active
virsh -c qemu:///system net-list --all     # "default" should be active (the VM's NAT network)
```

If `default` isn't active: `virsh -c qemu:///system net-start default` and `virsh -c qemu:///system net-autostart default`.

What each package is for:

| Package | Role |
|---|---|
| `qemu-kvm` | The emulator (QEMU) using the kernel's KVM module, so guest code runs directly on the CPU |
| `libvirt-daemon-system` | The service that manages VMs, snapshots and networks: the thing `virsh` talks to |
| `virtinst` | `virt-install`, to create a VM from one command |
| `virt-manager` | A GUI for the same things, and a window for the VM's screen |

---

## 4. Step 3: create the Windows VM

**Download:**
- The Windows ISO (x64, English) from Microsoft's download page: Windows 11, or Windows 10 22H2 if §1 said so. Save it as `~/iso/windows.iso`.
- Nothing else. The VM below deliberately uses hardware Windows has drivers for out of the box (SATA disk, Intel e1000e network card), so Setup needs no extra driver disk. (The `virtio` devices are faster but need drivers loaded during Setup. That speed doesn't matter for this lab.)

**Create it:**

```bash
sudo mkdir -p /var/lib/libvirt/images
virt-install --connect qemu:///system \
  --name lab002-win \
  --memory 6144 --vcpus 4 --cpu host-passthrough \
  --os-variant win10 \
  --disk size=100,format=qcow2,bus=sata \
  --network network=default,model=e1000e \
  --cdrom ~/iso/windows.iso \
  --graphics spice --video qxl \
  --noautoconsole
virt-manager &        # double-click lab002-win to see its screen
```

Why each choice:

| Option | Why |
|---|---|
| `--vcpus 4` | Use at most about half your host's CPUs (`lscpu` "CPU(s)"). F08 makes one guest CPU spin for 20 s, so the VM needs more than one |
| `--cpu host-passthrough` | The guest sees the real CPU and its features (SSE4.2, POPCNT), so nothing is hidden from Windows |
| `--os-variant win10` | Use this **even for Windows 11.** It gives the VM BIOS firmware. The `win11` variant switches to UEFI + TPM, and **libvirt refuses internal snapshots of a VM with UEFI firmware.** The harness depends on those snapshots |
| `format=qcow2` | The disk format that holds libvirt's internal snapshots |
| `bus=sata`, `model=e1000e` | Drivers built into Windows: no extra ISO. The e1000e is also a card Windows network debugging can use (§10) |

Check the firmware before installing anything:

```bash
virsh -c qemu:///system dumpxml lab002-win | grep -E "<loader|<nvram|firmware="
```

**No output** means BIOS, which is what you want. A `<loader ... type='pflash'>` line means UEFI: delete the VM (`virsh undefine lab002-win --nvram --remove-all-storage`) and create it again with `--os-variant win10`.

---

## 5. Step 4: install Windows

**Windows 10:** a normal install. Pick **Windows 10 Pro**, because Pro includes `gpedit` (pausing updates is easier).

**Windows 11 on this older CPU with BIOS firmware:** Setup will refuse at "This PC can't run Windows 11", since there's no TPM, no Secure Boot and the CPU is older than the official list. On the first Setup screen (language), press **Shift+F10** to open a command prompt and run:

```bat
reg add HKLM\SYSTEM\Setup\LabConfig /v BypassTPMCheck /t REG_DWORD /d 1 /f
reg add HKLM\SYSTEM\Setup\LabConfig /v BypassSecureBootCheck /t REG_DWORD /d 1 /f
reg add HKLM\SYSTEM\Setup\LabConfig /v BypassCPUCheck /t REG_DWORD /d 1 /f
exit
```

Then continue Setup. These three values tell Setup to skip those specific checks. They can't fix a missing SSE4.2 or POPCNT, which is why §1 comes first. If Setup asks for a Microsoft account, signing in with yours is fine for a lab VM.

**After the first login, in both versions:**

```powershell
# elevated PowerShell in the VM
powercfg /change standby-timeout-ac 0          # the VM never sleeps (the harness would see that as "unreachable")
powercfg /change monitor-timeout-ac 0
```

- Windows Update: install what's pending **once**, reboot, then pause updates (Settings → Windows Update → Pause). **A build that stays put keeps its symbols matching**, and the symbol mismatch was what blocked the old driver lab on the preview build. A released build has public symbols. A preview build may not.
- Note the build: `winver`.

---

## 6. Step 5: set up Windows for the lab

All in an **elevated** PowerShell inside the VM.

**a) Tools.**

| Install | How | Why |
|---|---|---|
| Visual Studio 2022 Community | `winget install Microsoft.VisualStudio.2022.Community`, then in the Visual Studio Installer add the workload **"Desktop development with C++"** | The compiler |
| Windows SDK + **WDK** | Follow Microsoft's "Download the Windows Driver Kit" page: it lists the matching SDK, the WDK, and the Visual Studio extension, in order | Driver headers, libraries, KMDF project templates, test signing. The SDK installer also has **Debugging Tools for Windows** (`kd.exe`, `symchk.exe`): make sure that box is ticked |
| Git | `winget install Git.Git` | To clone the repo into the VM |
| PowerShell 7 | `winget install Microsoft.PowerShell` | The harness's VM-side scripts run in `pwsh` |
| OpenSSH server | see b) | The controller's way in |

**b) SSH server**, so Ubuntu can control the VM:

```powershell
Add-WindowsCapability -Online -Name OpenSSH.Server~~~~0.0.1.0
Set-Service sshd -StartupType Automatic
Start-Service sshd
New-NetFirewallRule -Name sshd-lab -DisplayName 'OpenSSH (lab)' -Protocol TCP -LocalPort 22 -Action Allow -ErrorAction SilentlyContinue
# make pwsh the shell ssh commands run in
New-ItemProperty -Path HKLM:\SOFTWARE\OpenSSH -Name DefaultShell -Value 'C:\Program Files\PowerShell\7\pwsh.exe' -PropertyType String -Force
```

**c) Boot and crash settings:**

```powershell
bcdedit /set testsigning on        # the lab drivers are test-signed
bcdedit /debug off                 # keep the DPC watchdog live (F08)
# Startup and Recovery (sysdm.cpl → Advanced → Startup and Recovery):
#   Write debugging information: Automatic memory dump (or Kernel memory dump)
#   Automatically restart: checked
shutdown /r /t 0
```

**d) Get the lab into the VM:**

```powershell
git clone https://github.com/<your-account>/Studying_Lectures C:\src\Studying_Lectures
$lab = 'C:\src\Studying_Lectures\lectures\operating_systems\windows\002-device_failure_triage'
New-Item -ItemType Directory -Force C:\lab\002\tools, C:\lab\002\symbols, C:\lab\002\harness\dut, C:\lab\002\evidence, C:\lab\002\env | Out-Null
Copy-Item "$lab\harness\dut\*.ps1" C:\lab\002\harness\dut\
Copy-Item "$lab\env\*.ps1"         C:\lab\002\env\
```

**e) Session S0, the environment check:**

```powershell
pwsh C:\lab\002\env\Test-LabEnvironment.ps1
```

Work through the FAIL lines it prints. The most important is **`ntoskrnl.exe symbols`**: it has to say resolved before anything else is worth doing. The `lab:` lines for tools and symbols will be WARN until §7.

---

## 7. Step 6: build and install the lab, then take the snapshots

**S1, build.** It's the same as the lab README, with one difference: **platform x64, not ARM64.**

- In Visual Studio: two "Kernel Mode Driver, Empty (KMDF)" projects, `tgbus` and `tgsensor`. Add each one's `.c` and `.inf`. Set Additional Include Directories to `...\driver\include`. Set **Configuration: Debug, Platform: x64**.
- Tools, from a "Developer PowerShell for VS 2022":

```powershell
cd "$lab\tools"
cl /W4 /I ..\driver\include tgfault.c cfgmgr32.lib advapi32.lib
cl /W4 /I ..\driver\include tgplug.c  cfgmgr32.lib
cl /W4 /I ..\driver\include tgfind.c  cfgmgr32.lib
Copy-Item *.exe C:\lab\002\tools\
```

Expect a few compile errors the first time: these drivers have never been compiled. Fix them before anything else, so that later changes in behavior have exactly one cause.

**Install** (from the build output folder):

```powershell
devcon install tgbus.inf Root\TgBus
pnputil /add-driver tgsensor.inf /install
Copy-Item tgbus.pdb, tgsensor.pdb C:\lab\002\symbols\
cd C:\lab\002\tools
.\tgfault.exe list          # serial 1 started
.\tgplug.exe in 2
.\tgfault.exe read 2 3      # three readings near 22.00 C
```

(`devcon.exe` ships with the WDK under `C:\Program Files (x86)\Windows Kits\10\Tools\<version>\x64\`.)

**Snapshots.** Do §8's SSH key step first, so every reverted VM already accepts the controller's key. Then, back on Ubuntu, with the VM **shut down** (Start → Shut down in Windows):

```bash
virsh -c qemu:///system snapshot-create-as lab002-win lab002-baseline \
      --description "lab drivers installed, Verifier off"
```

Then the Verifier snapshot:

```bash
virsh -c qemu:///system start lab002-win
```

```powershell
# in the VM, elevated
verifier /standard /driver tgsensor.sys
shutdown /r /t 0
# after it's back: check it's on, then shut down
verifier /querysettings
shutdown /s /t 0
```

```bash
virsh -c qemu:///system snapshot-create-as lab002-win lab002-verifier \
      --description "same, plus Driver Verifier /standard on tgsensor.sys"
virsh -c qemu:///system snapshot-list lab002-win
```

**Test a revert before trusting it:**

```bash
virsh -c qemu:///system snapshot-revert lab002-win lab002-baseline --running
```

The VM boots with Verifier off (`verifier /querysettings` shows no drivers). A revert to a shut-off snapshot means a full boot each time, about 1–2 minutes. The harness waits for that.

---

## 8. Step 7: run the harness from Ubuntu

**PowerShell 7 on Ubuntu:**

```bash
sudo snap install powershell --classic
pwsh --version
```

**SSH key** (Windows wants keys for administrators in a specific file, with strict permissions):

```bash
ssh-keygen -t ed25519 -f ~/.ssh/lab002 -N ""
virsh -c qemu:///system domifaddr lab002-win        # the VM's address, e.g. 192.168.122.57
cat ~/.ssh/lab002.pub                                # copy this line
```

```powershell
# in the VM, elevated: paste the public key line between the quotes
Set-Content C:\ProgramData\ssh\administrators_authorized_keys 'ssh-ed25519 AAAA... you@ubuntu'
icacls C:\ProgramData\ssh\administrators_authorized_keys /inheritance:r /grant "Administrators:F" /grant "SYSTEM:F"
```

```bash
ssh -i ~/.ssh/lab002 <windows-user>@192.168.122.57 '$PSVersionTable.PSVersion'   # must work, no password prompt
```

If you took the snapshots before adding the key, delete them (`virsh snapshot-delete lab002-win lab002-baseline`, same for `lab002-verifier`) and take them again, or every revert will wipe the key.

**Configure the harness for libvirt.** The harness now supports `Hypervisor = 'Libvirt'`: it reverts with `virsh snapshot-revert ... --force --running` and resets with `virsh reset`.

```bash
cd ~/Studying_Lectures/lectures/operating_systems/windows/002-device_failure_triage/harness
cp config.example.psd1 config.psd1
```

Edit `config.psd1` so it reads:

```powershell
@{
    Hypervisor = 'Libvirt'
    VmName     = 'lab002-win'
    LibvirtUri = 'qemu:///system'
    Snapshots  = @{ Baseline = 'lab002-baseline'; Verifier = 'lab002-verifier' }
    SshTarget  = '<windows-user>@192.168.122.57'
    SshOptions = @('-i', '/home/timothy/.ssh/lab002', '-o', 'ConnectTimeout=5', '-o', 'BatchMode=yes',
                   '-o', 'ServerAliveInterval=5', '-o', 'ServerAliveCountMax=2', '-o', 'StrictHostKeyChecking=accept-new')
    DutLabRoot     = 'C:\lab\002'
    SensorSerial   = 2
    BootTimeoutSec = 300
    KeepFullDumps  = $false
    ResultsRoot    = './results'
}
```

(The VM keeps the same address across reverts, because the snapshot includes its network settings and libvirt's NAT network usually hands the same lease to the same card. If it ever changes, `virsh domifaddr` shows the new one.)

```bash
pwsh ./tests/TgLab.Tests.ps1                # 36 checks, no VM needed
pwsh ./Invoke-TestPass.ps1 -Scenario BASE   # must PASS first
pwsh ./Invoke-TestPass.ps1 -Set Smoke       # BASE, F02, F04, F09
```

---

## 9. What changes because the VM is x64

Nothing in the drivers, tools or harness is ARM-specific. The scripts look for `kd.exe` in `Debuggers\arm64` *and* `Debuggers\x64`. Only what you see in the debugger changes:

| | ARM64 (lecture and walkthrough examples) | x64 (this VM) |
|---|---|---|
| Registers | `x0`–`x28`, `fp`, `lr`, `sp`, `pc` | `rax`, `rbx`, `rcx`, `rdx`, `rsi`, `rdi`, `r8`–`r15`, `rsp`, `rip` |
| First function arguments | `x0`–`x7` | `rcx`, `rdx`, `r8`, `r9` |
| Return address | the `lr` register | on the stack |
| F04's faulting instruction | `ldr w8,[x8,#0xA4]` | something like `mov eax,dword ptr [rax+0A4h]` |
| Getting to the fault | `.cxr` from `!analyze` | `.trap` or `.cxr` from `!analyze` (whichever it prints) |

The method stays the same: register value + offset = the address touched, and `dt` names the field. Structure offsets (`Ring[3]` at `0xA4`) are identical, because both are 64-bit builds.

---

## 10. Optional, later: live kernel debugging

Not needed for lab 002, and it **must stay off** for F08 anyway. When you want it for other practice:

- **It needs a Windows machine running WinDbg** on the other end. Options: a second Windows VM on this desktop (tight at 16 GB: about 4 GB each and a quiet Ubuntu), or a separate Windows PC on the same network.
- **Network debugging (KDNET) under KVM has a known catch:** when the VM presents itself with Hyper-V enlightenments and the "Microsoft Hv" hypervisor ID (libvirt does this by default for Windows guests), KDNET tries to use Hyper-V's debugging path and fails to load. OSR's write-up gives the VM settings that avoid it.
- The VM's `e1000e` card is the right kind for KDNET. That was one reason to pick it in §4.

---

## 11. Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| `kvm-ok`: "KVM acceleration can NOT be used" | Virtualization off in the BIOS | Enable VT-x / AMD-V (SVM) in the BIOS setup |
| Windows 11 Setup reboots or hangs at the logo after the first restart | CPU lacks SSE4.2 or POPCNT | Use Windows 10 22H2 |
| `snapshot-create-as`: "internal snapshots of a VM with pflash based firmware are not supported" | The VM was created with UEFI | Recreate it with `--os-variant win10` (BIOS), §4 |
| Build is painfully slow | Too little guest RAM, or no EPT/NPT | VM off, then `virsh setmaxmem lab002-win 8G --config` and `virsh setmem lab002-win 8G --config`. Set back to 6 GB for the crash sessions |
| Ubuntu itself gets sluggish | Host swapping | Close the browser during builds. `free -h` shows "available" |
| `ssh` asks for a password | Key file in the wrong place or with loose permissions | §8: `administrators_authorized_keys` + the `icacls` line |
| Harness: "DUT unreachable before the test started" on every scenario | The VM's address changed, or sshd isn't in the snapshot | `virsh domifaddr`. Retake the snapshots after SSH works |
| `Test-LabEnvironment`: symbols NOT resolved | Symbol server doesn't have this build, or no network in the VM | `ping msdl.microsoft.com` in the VM. If it's a preview build, use a released ISO |
| F08 doesn't crash | Kernel debugging on | `bcdedit /debug off`, reboot, retake the snapshots |

---

## 12. Checklist

| # | Step | Time | Done when |
|---|---|---|---|
| 1 | CPU check (§1) | 5 min | You know: KVM yes/no, Windows 10 or 11 |
| 2 | KVM + libvirt (§3) | 15 min | `virsh list --all` works without sudo |
| 3 | Create the VM, BIOS firmware (§4) | 10 min | `dumpxml` shows no `<loader>` |
| 4 | Install Windows, pause updates (§5) | 45–60 min | Desktop, never sleeps, build noted |
| 5 | Tools, SSH, boot settings, S0 (§6) | 1.5–2 h | `env_check.md` has no FAIL lines |
| 6 | S1 build + install + snapshots (§7) | 2–3 h | Three readings; `lab002-baseline` and `lab002-verifier` listed; a revert works |
| 7 | Harness from Ubuntu (§8) | 30 min | `-Scenario BASE` passes |

Then the lab continues as written from session S2: the first crash, F04, by hand.

---

## Sources

Checked 2026-12-23.

- libvirt / Red Hat discussions of "internal snapshots of a VM with pflash based firmware are not supported" (UEFI): https://bugzilla.redhat.com/show_bug.cgi?id=1881850 and https://listman.redhat.com/archives/virt-tools-list/2017-September/msg00008.html
- Windows 11 24H2 requires SSE4.2 and POPCNT, and the requirement can't be bypassed: https://www.tomshardware.com/software/windows/microsoft-updates-windows-11-24h2-requirements-cpu-must-support-sse42-or-the-os-will-not-boot and https://www.tomshardware.com/software/windows/existing-workarounds-fail-with-new-windows-11-requirement-that-invalidates-older-cpus-microsofts-popcnt-restriction-appears-to-be-unbreakable
- OSR: Using WinDbg over KDNET on QEMU-KVM (the Hyper-V enlightenment / vendor ID problem): https://osr.com/blog/2021/10/05/using-windbg-over-kdnet-on-qemu-kvm
- Microsoft Learn: Set up KDNET network kernel debugging automatically (and the supported NIC lists): https://learn.microsoft.com/windows-hardware/drivers/debugger/setting-up-a-network-debugging-connection-automatically
- Microsoft Learn: Download the Windows Driver Kit (WDK): https://learn.microsoft.com/windows-hardware/drivers/download-the-wdk
- Microsoft Learn: OpenSSH for Windows, key-based authentication (`administrators_authorized_keys`): https://learn.microsoft.com/windows-server/administration/openssh/openssh_keymanagement
- libvirt: `virsh` manual (`snapshot-create-as`, `snapshot-revert --running --force`, `reset`, `domifaddr`): https://www.libvirt.org/manpages/virsh.html
