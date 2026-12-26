2026_12_25_19_00-(The-Windows-Registry)

# 020 — The Registry: Windows' Configuration Database, from Boot to Your Driver

> **For:** Timothy · **Date:** 2026-12-25
> **Prerequisites:** none. Every key, value, piece of code and tool output used here is shown here. Where the lab-002 code appears, it's quoted in full at that point.
> **Why this lecture:** you ran into "the registry" in your reading, described as important for understanding Windows, and you'd never heard of it. It's been underneath several things you've already done without being named: lab 002's `FaultOnStart` value, the dump settings that S0 checks, `bcdedit /set testsigning on`, Driver Verifier needing a reboot, and the `Enum` key where 001's devnodes are recorded.
> **Simulated outputs** are labeled. Commands, key paths and value names are real.

---

## Core ideas (the answer key)

1. **The registry is a hierarchical database of configuration,** kept by the kernel: *keys* (like folders) contain *values* (name, type, data) and more keys. Boot, drivers, services, devices, users and apps all keep their settings there.
2. **It exists so there's one structured, secured, transactional place for configuration** that the boot loader, the kernel, drivers and apps can all reach, including *before* any file system driver is running.
3. **On disk it's a set of files called hives** (`SYSTEM`, `SOFTWARE`, `SAM`, `SECURITY`, `DEFAULT`, each user's `NTUSER.DAT`, and others). In memory, the kernel's **Configuration Manager** maps them and presents them as one tree under `\REGISTRY`.
4. **There are only two real roots, `HKEY_LOCAL_MACHINE` (machine) and `HKEY_USERS` (per user).** `HKEY_CURRENT_USER`, `HKEY_CLASSES_ROOT` and `HKEY_CURRENT_CONFIG` are views or links into those two.
5. **The `SYSTEM` hive decides how the machine boots.** The boot loader reads it to find which drivers to load before the kernel can read any file system.
6. **Every driver has a service key** (`...\Services\<name>`: where its binary is, when to start it). **Every device has an `Enum` key** (its IDs, which driver it got). Both are written by the INF at install time and read by the PnP manager.
7. **Drivers read their settings through the device's hardware key and software key.** Use the API (`WdfDeviceOpenRegistryKey`, `CM_Open_DevNode_Key`), never a hard-coded path. Lab 002's `FaultOnStart` travels exactly this way.
8. **Many "settings that need a reboot" are registry values read once at boot:** Driver Verifier's list, crash-dump options, a driver's start type. Changing the value changes nothing until the reader runs again.
9. **Keys are kernel objects with security descriptors,** so access is checked like files: "access denied" in Regedit is the ACL working, not a bug.
10. **For triage, the registry is evidence:** what a device was assigned, how a driver was configured, what dump settings were in force. Process Monitor shows live registry access; `!reg` reads the registry inside a dump.

---

## Table of contents

0. [Direct answers](#0-direct-answers)
1. [Keys, values and types](#1-keys-values-and-types)
2. [Why Windows has a registry](#2-why-windows-has-a-registry)
3. [The tree: two real roots and three views](#3-the-tree-two-real-roots-and-three-views)
4. [Hives: where the data lives on disk](#4-hives-where-the-data-lives-on-disk)
5. [Inside the kernel: the Configuration Manager](#5-inside-the-kernel-the-configuration-manager)
6. [CurrentControlSet](#6-currentcontrolset)
7. [The keys a driver developer must know](#7-the-keys-a-driver-developer-must-know)
8. [From INF to registry: what installing tgsensor writes](#8-from-inf-to-registry-what-installing-tgsensor-writes)
9. [Worked trace: the life of `FaultOnStart`](#9-worked-trace-the-life-of-faultonstart)
10. ["Requires a reboot": settings read once](#10-requires-a-reboot-settings-read-once)
11. [Tools: how to look at the registry](#11-tools-how-to-look-at-the-registry)
12. [The registry in failures and triage](#12-the-registry-in-failures-and-triage)
13. [Misconceptions](#13-misconceptions)
14. [Self-check](#14-self-check)
15. [Sources](#sources)

---

## 0. Direct answers

**What is it?** A database built into Windows that stores configuration as a tree: keys hold values and other keys. Think of it as a file system for settings: paths, folders (keys), small typed files (values), and permissions on each folder. It's maintained by the kernel, not by an app.

**How does it work?** The data lives in a handful of files called *hives*. At boot, the boot loader loads the `SYSTEM` hive. The kernel's Configuration Manager then loads the others, maps them into memory, and serves every read and write through system calls (`RegOpenKeyEx` → `NtOpenKey`). Changes are logged, then written back to the hive files.

**Why is it important?** Almost every decision Windows makes about *how to behave* is a registry lookup: which drivers start at boot, which driver a new device gets, where crash dumps go, which drivers Verifier watches, what a user's settings are. When you change "how Windows behaves", you're usually changing a registry value, directly or through a tool.

---

## 1. Keys, values and types

A **key** is a container with a name. It holds values and subkeys, and has a last-write timestamp and a security descriptor. A **value** is a named, typed piece of data inside a key. A path names a key the way a file path names a folder:

```
HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Control\CrashControl     ← a key
    CrashDumpEnabled   REG_DWORD    0x7                              ← a value: name, type, data
    AutoReboot         REG_DWORD    0x1
    DumpFile           REG_EXPAND_SZ %SystemRoot%\MEMORY.DMP
```

Names are **case-insensitive** (`crashcontrol` finds `CrashControl`). Every key also has one unnamed value, shown as `(Default)` in Regedit.

The value types you'll actually meet:

| Type | Holds | Example |
|---|---|---|
| `REG_DWORD` | 32-bit number | `Start = 3`, `FaultOnStart = 2` |
| `REG_QWORD` | 64-bit number | timestamps, large counters |
| `REG_SZ` | one string | `DisplayName = TG Temperature Sensor Driver` |
| `REG_EXPAND_SZ` | a string with `%VARIABLES%` the reader expands | `DumpFile = %SystemRoot%\MEMORY.DMP` |
| `REG_MULTI_SZ` | a list of strings | `HardwareID = { TGBUS\VID_7467&PID_0001, TGBUS\CLASS_SENSOR }` |
| `REG_BINARY` | raw bytes | packed structures, resource lists |

The type is a label the *writer* chooses and the *reader* trusts. Nothing stops a program from writing a string where a reader expects a `REG_DWORD`. Careful readers check the type, and the WDF helpers do: `WdfRegistryQueryULong` fails if the value isn't a `REG_DWORD`.

---

## 2. Why Windows has a registry

Before the registry, Windows 3.x kept settings in scattered text `.ini` files, one per app plus `win.ini` and `system.ini`. Windows NT introduced the registry to fix four problems with that:

| Problem with scattered text files | What the registry provides |
|---|---|
| Every program parsed its own format | One API and typed values |
| No per-item security | Each key has an access control list, like a file |
| A crash mid-write could leave a half-written file | Writes are logged to transaction logs first, so a hive recovers to a consistent state |
| The kernel needs settings **before** any file system driver runs | The boot loader can read the `SYSTEM` hive itself and hand it to the kernel in memory |

The last row is the deep reason. At power-on, the kernel can't read `C:\` yet: the storage and file system drivers aren't loaded, and *which* drivers to load is itself a setting. The boot loader solves this by reading the `SYSTEM` hive from disk using its own simple file reading, and passing it to the kernel along with the boot-start drivers listed in it.

```
 firmware ──► boot manager ──► boot loader (winload)
                                  │ reads the BCD store (itself a hive): which OS, which options
                                  │ reads the SYSTEM hive: which drivers are boot-start (Start = 0)
                                  │ loads ntoskrnl.exe + those drivers into memory
                                  ▼
                               kernel starts with the SYSTEM hive already in memory
                                  │ Configuration Manager takes it over, loads the other hives
                                  ▼
                               PnP manager, service control manager, logon ... all read the registry
```

---

## 3. The tree: two real roots and three views

Regedit shows five top-level keys. Only two of them are real:

| Shown as | Short | What it really is |
|---|---|---|
| `HKEY_LOCAL_MACHINE` | `HKLM` | **Real.** Machine-wide configuration: hardware, drivers, services, installed software |
| `HKEY_USERS` | `HKU` | **Real.** One subkey per loaded user profile, named by the user's security ID (SID), e.g. `S-1-5-21-...-1001` |
| `HKEY_CURRENT_USER` | `HKCU` | **A view:** the calling user's subkey of `HKU`. Two users see two different `HKCU`s |
| `HKEY_CLASSES_ROOT` | `HKCR` | **A merged view** of `HKLM\SOFTWARE\Classes` and `HKCU\Software\Classes` (file associations, COM registrations). The user's entries win |
| `HKEY_CURRENT_CONFIG` | `HKCC` | **A link** to `HKLM\SYSTEM\CurrentControlSet\Hardware Profiles\Current` (a leftover from hardware profiles) |

Inside the kernel, the names are different and plainer. The real roots are object-manager paths:

```
\REGISTRY\MACHINE\...        =  HKEY_LOCAL_MACHINE\...
\REGISTRY\USER\<SID>\...     =  HKEY_USERS\<SID>\...
```

Drivers use the kernel names (`ZwOpenKey` on `\Registry\Machine\System\...`). The `HKEY_...` names exist in user mode only.

What's under `HKLM`:

| Subkey | Contents |
|---|---|
| `SYSTEM` | **Everything that controls booting and devices**: services and drivers, `Enum` (devices), `Control` (class keys, crash settings, session manager, Verifier settings) |
| `SOFTWARE` | Machine-wide software settings: Windows' own (`SOFTWARE\Microsoft\Windows NT\CurrentVersion` has the build number) and installed programs |
| `HARDWARE` | Built at **every boot** by the kernel from what it detected (processors, firmware tables). Never saved to disk |
| `SAM`, `SECURITY` | Local accounts and security policy. Locked down even from administrators |
| `BCD00000000` | The Boot Configuration Data store, mounted as a hive. `bcdedit` edits it |
| `DRIVERS` | The driver store's database: which driver packages are staged and installed |

---

## 4. Hives: where the data lives on disk

A **hive** is one file that holds one subtree. Most system hives live in `C:\Windows\System32\config\`:

| File | Mounted at | Notes |
|---|---|---|
| `SYSTEM` | `HKLM\SYSTEM` | Loaded by the boot loader |
| `SOFTWARE` | `HKLM\SOFTWARE` | Usually the largest |
| `SAM` | `HKLM\SAM` | Account database |
| `SECURITY` | `HKLM\SECURITY` | Security policy, cached secrets |
| `DEFAULT` | `HKU\.DEFAULT` | Settings for the system account (the logon screen) |
| `DRIVERS` | `HKLM\DRIVERS` | Driver store database |
| `C:\Users\<name>\NTUSER.DAT` | `HKU\<SID>` | That user's `HKCU`, loaded when they log on |
| `C:\Users\<name>\AppData\Local\Microsoft\Windows\UsrClass.dat` | `HKU\<SID>_Classes` | That user's half of `HKCR` |
| `\Boot\BCD` (or `\EFI\Microsoft\Boot\BCD`) | `HKLM\BCD00000000` | Boot entries and options: `testsigning`, `debug` |
| (none) | `HKLM\HARDWARE` | **Volatile:** exists only in memory, rebuilt each boot |

Next to each hive file sit **transaction logs** (`SYSTEM.LOG1`, `SYSTEM.LOG2`). Changes are recorded in a log before the hive file itself is updated, so a power cut mid-update leaves something recoverable. Changes in memory are written back to disk lazily, within seconds, not on every write.

Two practical consequences:

- **You can't copy a loaded hive file while Windows runs.** The kernel holds it open. Backups use the registry's own export or volume shadow copies.
- **You can load a hive from another (offline) Windows into your registry** to read or fix it. That's how a machine that won't boot gets repaired (§12):

```bat
:: from a recovery environment, with the broken install on D:
reg load HKLM\Offline D:\Windows\System32\config\SYSTEM
reg query HKLM\Offline\ControlSet001\Services\tgsensor /v Start
reg unload HKLM\Offline
```

---

## 5. Inside the kernel: the Configuration Manager

The registry is implemented by a kernel component called the **Configuration Manager** (its functions start with `Cm`). Regedit, `reg.exe`, PowerShell and your driver all go through it:

```
 user mode:   regedit / reg.exe / PowerShell / tgfault.exe
                  │  RegOpenKeyExW, RegQueryValueExW, RegSetValueExW        (advapi32 / kernelbase)
                  ▼
              ntdll:  NtOpenKey, NtQueryValueKey, NtSetValueKey             (system calls)
 ─────────────────────────────────────────────────────────────────────────────── kernel boundary
 kernel:      Configuration Manager
                  │  looks up the path in the hive's in-memory index (cells, not files)
                  │  checks the key's security descriptor against the caller's token
                  │  reads or writes the value; marks the page dirty; logs it
                  ▼
              hive files, written back lazily

 a driver:    ZwOpenKey / ZwQueryValueKey   or (KMDF)   WdfDeviceOpenRegistryKey / WdfRegistryQueryULong
              ──► the same Configuration Manager, from inside the kernel
```

Three things follow from "keys are kernel objects":

- **Opening a key gives you a handle**, like a file. You close it when done (`RegCloseKey`, `ZwClose`, `WdfRegistryClose`). Leaked key handles are a real resource leak.
- **Each key has a security descriptor.** Your account must be granted the access you ask for (`KEY_READ`, `KEY_SET_VALUE`). That's why `tgfault start` says "elevated prompt?" when it can't open the hardware key: device keys are writable by administrators only.
- **The kernel can notify you of changes** (`RegNotifyChangeKeyValue`), which is how some programs pick up a new setting without restarting.

Two quirks to recognize when you see them:

| Quirk | What you'll see | Why |
|---|---|---|
| **WOW64 redirection** | 32-bit programs reading `HKLM\SOFTWARE\X` actually get `HKLM\SOFTWARE\WOW6432Node\X` | Keeps 32-bit and 64-bit software settings apart on 64-bit Windows |
| **Registry virtualization** | Old programs writing to `HKLM\SOFTWARE` without admin rights get silently redirected to a per-user copy | A compatibility layer for software written before UAC |

---

## 6. CurrentControlSet

Under `HKLM\SYSTEM` you'll see `ControlSet001` (sometimes `ControlSet002`) and `CurrentControlSet`. **`CurrentControlSet` isn't a separate copy. It's a link** to whichever numbered set this boot uses, recorded in `HKLM\SYSTEM\Select`:

```
HKLM\SYSTEM\Select
    Current   REG_DWORD   0x1        ← this boot uses ControlSet001
    Default   REG_DWORD   0x1
```

A control set holds the boot-critical configuration: `Services`, `Enum`, `Control`. Always write paths with `CurrentControlSet`: it's correct whichever numbered set is active. (When reading an *offline* hive, there is no link, because the link is created at boot. That's why the `reg load` example in §4 uses `ControlSet001`.)

---

## 7. The keys a driver developer must know

All under `HKLM\SYSTEM\CurrentControlSet` unless noted.

### 7.1 `Services\<name>`: one per driver and service

```
HKLM\SYSTEM\CurrentControlSet\Services\TgSensor
    Type          REG_DWORD     0x1                   ← 1 = kernel driver (16/32 = Win32 service)
    Start         REG_DWORD     0x3                   ← when to load it (table below)
    ErrorControl  REG_DWORD     0x1                   ← what to do if it fails at boot (1 = log, continue)
    ImagePath     REG_EXPAND_SZ \SystemRoot\System32\DriverStore\FileRepository\tgsensor.inf_amd64_3f2a...\tgsensor.sys
    DisplayName   REG_SZ        TG Temperature Sensor Driver
    Parameters\Wdf\
        KmdfLibraryVersion  REG_SZ  1.xx              ← written by the INF's KmdfService section (the WDK stamps the number)
```

`Start` is the most consequential number in the registry:

| `Start` | Name | Who loads it, when |
|---|---|---|
| 0 | Boot | **The boot loader**, before the kernel runs. For storage and file system drivers needed to read the disk |
| 1 | System | The kernel, during its initialization |
| 2 | Automatic | The service control manager, once the system is up |
| 3 | Demand (manual) | When something needs it. **For PnP drivers: when a device it matches appears.** tgsensor is 3 |
| 4 | Disabled | Never |

A **boot-start driver that crashes** causes a crash on *every* boot, before you can log on to fix it. §12 shows the way out.

### 7.2 `Enum\<enumerator>\<device ID>\<instance ID>`: one per device ever seen

This is the PnP manager's record of each devnode (lab 001 built these):

```
HKLM\SYSTEM\CurrentControlSet\Enum\TGBUS\VID_7467&PID_0001\2&1a2b3c4d&0&00000002
    HardwareID     REG_MULTI_SZ  TGBUS\VID_7467&PID_0001
    CompatibleIDs  REG_MULTI_SZ  TGBUS\CLASS_SENSOR
    DeviceDesc     REG_SZ        @oem14.inf,%tgsensor.devicedesc%;TG Temperature Sensor
    Service        REG_SZ        TgSensor                       ← which Services\ key is its driver
    Driver         REG_SZ        {4d36e97d-e325-11ce-bfc1-08002be10318}\0012   ← its software key (7.3)
    ClassGUID      REG_SZ        {4d36e97d-e325-11ce-bfc1-08002be10318}
    ConfigFlags    REG_DWORD     0x0
    Device Parameters\                                           ← the HARDWARE key (§9)
        FaultOnStart   REG_DWORD  0x2                            ← lab 002's start-time fault
```

The key **stays after the device is unplugged** (as 001 noted). That's how Windows remembers which driver a device had, and why plugging the same device back in skips the driver search.

### 7.3 `Control\Class\{class GUID}\NNNN`: the software key

One per device *instance with a driver*, under its setup class (tgsensor's INF says `Class = System`, GUID `{4d36e97d-...}`):

```
HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e97d-e325-11ce-bfc1-08002be10318}\0012
    InfPath         REG_SZ   oem14.inf
    InfSection      REG_SZ   TgSensor_Install
    DriverVersion   REG_SZ   1.0.0.0
    ProviderName    REG_SZ   TG Course
```

The class key itself (`...\Class\{GUID}`) can hold `UpperFilters` / `LowerFilters`: filter drivers inserted into the stack of *every* device of that class. A wrong value here can break every device of a class at once.

### 7.4 Hardware key vs software key

Every devnode has two keys a driver can store settings in. The difference is ownership:

| | Hardware key | Software (driver) key |
|---|---|---|
| Path today | `Enum\<instance path>\Device Parameters` | `Control\Class\{GUID}\NNNN` |
| About | **This piece of hardware** | **The driver installed for it** |
| Survives a driver update? | Yes | Replaced when a different driver package is installed |
| KMDF | `WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, ...)` | `WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DRIVER, ...)` |
| User mode | `CM_Open_DevNode_Key(..., CM_REGISTRY_HARDWARE)` | `CM_Open_DevNode_Key(..., CM_REGISTRY_SOFTWARE)` |

**Rule: open these keys with the API, never by building the path yourself.** The "Path today" row is an implementation detail Windows has changed before. The API is the contract. Lab 002 follows the rule: neither the driver nor the tool ever spells out `Enum\...`.

### 7.5 Others you'll meet in this lab

| Key | What it controls | Where it came up |
|---|---|---|
| `Control\CrashControl` | Dump type, automatic restart, dump file path | S0's environment check reads these |
| `Control\Session Manager\Memory Management` | Paging file; **Driver Verifier's settings** (`VerifyDrivers`, `VerifyDriverLevel`) | `verifier /standard` writes here (§10) |
| `Control\DeviceClasses\{interface GUID}` | Registered device interfaces | 001's interface GUID: how apps find the sensor |
| `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion` | Build number (`CurrentBuild`, `UBR`), edition | S0 reads the build from here |
| `HKLM\SOFTWARE\OpenSSH` | `DefaultShell` for the SSH server | The Linux setup guide sets it to `pwsh` |
| `HKLM\SYSTEM\Setup\LabConfig` | Windows 11 Setup's hardware-check bypasses | The Linux setup guide (Windows 11 only) |

---

## 8. From INF to registry: what installing tgsensor writes

An INF file is largely **a script of registry writes and file copies.** Here are the relevant parts of `tgsensor.inf`:

```ini
[Version]
Class       = System
ClassGuid   = {4d36e97d-e325-11ce-bfc1-08002be10318}
...
[DestinationDirs]
DefaultDestDir = 13                       ; 13 = run the driver from the driver store

[TgModels.NTamd64.10.0...16299]
%TgSensor.DeviceDesc% = TgSensor_Install, TGBUS\VID_7467&PID_0001

[TgSensor_Install.NT.Services]
AddService = TgSensor, 0x00000002, TgSensor_Service     ; 0x2 = this service is the device's driver

[TgSensor_Service]
DisplayName   = %TgSensor.SvcDesc%
ServiceType   = 1                         ; SERVICE_KERNEL_DRIVER
StartType     = 3                         ; SERVICE_DEMAND_START
ErrorControl  = 1                         ; SERVICE_ERROR_NORMAL
ServiceBinary = %13%\tgsensor.sys

[TgSensor_Install.NT.Wdf]
KmdfService = TgSensor, TgSensor_WdfSection

[TgSensor_WdfSection]
KmdfLibraryVersion = $KMDFVERSION$
```

How each line becomes registry data when `pnputil /add-driver tgsensor.inf /install` runs and a matching device appears:

| INF | Registry result |
|---|---|
| `[Version] ClassGuid` | The device's `Enum` key gets `ClassGUID`. A software key is created under `Control\Class\{4d36e97d-...}\NNNN` |
| Models line (`TGBUS\VID_7467&PID_0001`) | Matched against the device's `HardwareID` value (from its `Enum` key) to choose this INF |
| `AddService = TgSensor, 0x2, ...` | Creates `Services\TgSensor` and sets the device's `Service = TgSensor`. The `0x2` flag means "this is the function driver" |
| `ServiceType`, `StartType`, `ErrorControl` | `Type = 1`, `Start = 3`, `ErrorControl = 1` in `Services\TgSensor` |
| `ServiceBinary = %13%\tgsensor.sys` | `ImagePath` pointing into `DriverStore\FileRepository\tgsensor.inf_amd64_<hash>\` |
| `KmdfService` | `Services\TgSensor\Parameters\Wdf\KmdfLibraryVersion`: which KMDF version the driver needs |

An INF can also write arbitrary values with `AddReg` (for example `HKR,,"SampleRateMs",0x00010001,1000` writes a `REG_DWORD` into the device's key). tgsensor's INF doesn't. That's where default device settings would go.

**For troubleshooting:** after install, the `Enum` key, the software key and the service key together answer "what did Windows decide for this device?" Which driver (`Service`), from which INF (`InfPath`), which version (`DriverVersion`), and when it loads (`Start`).

---

## 9. Worked trace: the life of `FaultOnStart`

Lab 002 needs to fail a device **while it starts**, before any app can send an IOCTL. The only channel that exists before start is the registry. This is the full path.

### 9.1 The tool writes it (user mode)

```c
// tgfault.c — cmd_start (excerpt)
    if (CM_Locate_DevNodeW(&dn, id, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS ||
        CM_Open_DevNode_Key(dn, KEY_SET_VALUE, 0, RegDisposition_OpenAlways, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS) {
        printf("could not open the hardware key of %ls (elevated prompt?)\n", id);
        return EXIT_FAILED;
    }
    if (fault == TG_FAULT_NONE)
        rc = RegDeleteValueW(key, TG_START_FAULT_VALUE_NAME);              // L"FaultOnStart"
    else
        rc = RegSetValueExW(key, TG_START_FAULT_VALUE_NAME, 0, REG_DWORD, (const BYTE *)&fault, sizeof(fault));
    RegCloseKey(key);
```

Step by step:

1. `CM_Locate_DevNodeW` turns the instance path (`TGBUS\VID_7467&PID_0001\2&1a2b3c4d&0&00000002`) into a devnode handle.
2. `CM_Open_DevNode_Key(..., CM_REGISTRY_HARDWARE)` opens **that device's hardware key**. The tool never builds the `Enum\...\Device Parameters` path itself (rule 7.4). `RegDisposition_OpenAlways` creates the key if it doesn't exist yet. `KEY_SET_VALUE` is the access asked for, which only administrators get on device keys.
3. `RegSetValueExW(..., REG_DWORD, &fault, 4)` writes the value: `FaultOnStart = 2`.
4. `RegCloseKey` closes the handle. The Configuration Manager writes the change to the `SYSTEM` hive file within seconds.

### 9.2 The device restarts

```c
// tgfault restart <serial>  runs:   pnputil /restart-device "<instance path>"
```

The PnP manager stops and removes the device's stack, then starts it again. Nothing about the registry value has been read yet. It just sits in the hive.

### 9.3 The driver reads it (kernel mode)

```c
// tgsensor.c
static ULONG TgReadStartFault(WDFDEVICE Device)
{
    ULONG value = TG_FAULT_NONE;
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(valueName, TG_START_FAULT_VALUE_NAME);     // L"FaultOnStart"
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &valueName, &value)))
            value = TG_FAULT_NONE;                       // missing, or not a REG_DWORD: no fault
        WdfRegistryClose(key);
    }
    return value;
}
```

called from `TgSensorEvtPrepareHardware`, the start callback:

```c
    if (startFault == TG_FAULT_START_FAILS)
        return STATUS_DEVICE_HARDWARE_ERROR;             // → the device ends up with Code 10
```

1. `WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, ...)` opens **the same hardware key** from the kernel side. `PLUGPLAY_REGKEY_DEVICE` is the kernel's name for what user mode calls `CM_REGISTRY_HARDWARE`.
2. `WdfRegistryQueryULong` reads `FaultOnStart` and checks that it's a `REG_DWORD`.
3. The value is 2 (F02), so `PrepareHardware` fails with `STATUS_DEVICE_HARDWARE_ERROR`, and the PnP manager records Code 10.

```
 tgfault.exe (admin)                       SYSTEM hive                               tgsensor.sys
 CM_Open_DevNode_Key(HARDWARE) ─write─►  Enum\TGBUS\...\0002\Device Parameters  ◄─read─  WdfDeviceOpenRegistryKey
 RegSetValueExW FaultOnStart=2             FaultOnStart  REG_DWORD  2                       (PLUGPLAY_REGKEY_DEVICE)
                                                                                            in PrepareHardware
```

**Why the hardware key and not the software key:** the fault belongs to *this device instance* (serial 2), not to the driver package. If the driver were updated, the setting should still apply to serial 2. That's exactly the difference in §7.4.

**One more lesson:** the registry is how a driver gets configuration **at a moment when no app can talk to it.** Real drivers use the same mechanism for timeouts, feature switches and tuning values, usually seeded by the INF's `AddReg`.

---

## 10. "Requires a reboot": settings read once

A registry value does nothing by itself. It matters when the component that reads it *reads it*. Many components read their settings once, at boot or at start, which is the whole explanation behind "restart required":

| You run | It writes | Who reads it, when | So you must |
|---|---|---|---|
| `verifier /standard /driver tgsensor.sys` | `Session Manager\Memory Management\VerifyDrivers = tgsensor.sys`, `VerifyDriverLevel = <flags>` | The kernel, at boot, when deciding how to load each driver | Reboot |
| Startup and Recovery → "Kernel memory dump" | `Control\CrashControl\CrashDumpEnabled = 2` | The crash-dump setup at boot (it prepares the dump path ahead of time) | Reboot to be sure it's in force |
| `bcdedit /set testsigning on` | `testsigning` in the BCD store (a hive) | The boot loader and kernel, at boot | Reboot |
| `tgfault start 2 F02` | `FaultOnStart = 2` in the hardware key | tgsensor, in `PrepareHardware`, each time the device starts | Restart the *device* (no reboot) |
| `sc config TgSensor start= 4` | `Services\TgSensor\Start = 4` | The PnP manager / service control manager, the next time it would load the driver | Restart the device or the machine |

The `FaultOnStart` row is the instructive one. Its reader runs at *device* start, so a device restart is enough. **To know what a change needs, find out when its reader runs.**

---

## 11. Tools: how to look at the registry

### 11.1 Regedit (GUI)

`regedit.exe`. Browse, search, export a key to a `.reg` text file, load an offline hive (File → Load Hive, with `HKLM` selected). Careful: edits apply immediately, there's no undo, and a wrong edit in `SYSTEM` can make Windows unbootable. Export a key before editing it.

### 11.2 `reg.exe` (command line, scriptable)

```bat
reg query "HKLM\SYSTEM\CurrentControlSet\Services\TgSensor"
reg query "HKLM\SYSTEM\CurrentControlSet\Control\CrashControl" /v CrashDumpEnabled
reg add   "HKLM\SOFTWARE\MyLab" /v Enabled /t REG_DWORD /d 1 /f
reg export "HKLM\SYSTEM\CurrentControlSet\Services\TgSensor" tgsensor_service.reg
```

Simulated output of the first command:

```
HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\TgSensor
    Type    REG_DWORD    0x1
    Start    REG_DWORD    0x3
    ErrorControl    REG_DWORD    0x1
    ImagePath    REG_EXPAND_SZ    \SystemRoot\System32\DriverStore\FileRepository\tgsensor.inf_amd64_3f2a6c1e8b0d7a95\tgsensor.sys
    DisplayName    REG_SZ    TG Temperature Sensor Driver

HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\TgSensor\Parameters
```

### 11.3 PowerShell

PowerShell shows the registry as drives (`HKLM:`, `HKCU:`), so file-style commands work:

```powershell
Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' | Select CurrentBuild, UBR, DisplayVersion
Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\TGBUS' -Recurse | Select Name
# the safe, API-based way to a device's hardware key values:
Get-PnpDeviceProperty -InstanceId 'TGBUS\VID_7467&PID_0001\2&1A2B3C4D&0&00000002'
```

Lab 002's S0 script (`Test-LabEnvironment.ps1`) does exactly this for the build number and dump settings:

```powershell
$cv = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$cc = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'
```

### 11.4 Process Monitor: watching registry access live

Sysinternals **Process Monitor** (`procmon.exe`) records every registry operation (and file operation) with the process, path, result and stack. It's the fastest way to answer "which setting does this program actually read?" or "why does it say access denied?"

Simulated excerpt, filtered on `Path contains Device Parameters`, while running `tgfault start 2 F02`:

```
Time      Process      Operation        Path                                                                  Result
18:42:07  tgfault.exe  RegCreateKey     HKLM\System\CurrentControlSet\Enum\TGBUS\VID_7467&PID_0001\2&1a2b...\Device Parameters  SUCCESS
18:42:07  tgfault.exe  RegSetValue      HKLM\System\...\Device Parameters\FaultOnStart                        SUCCESS   Type: REG_DWORD, Data: 2
18:42:07  tgfault.exe  RegCloseKey      HKLM\System\...\Device Parameters                                     SUCCESS
```

(Driver-side reads come from the `System` process: Procmon shows kernel-mode registry access too.)

### 11.5 In a dump: `!reg`

The registry is in kernel memory, so it's in a kernel dump. The `!reg` debugger extension reads it:

```
kd> !reg hivelist                                   ← every loaded hive, its file, its size
kd> !reg querykey \REGISTRY\MACHINE\SYSTEM\CurrentControlSet\Services\TgSensor
kd> !reg openkeys                                   ← keys currently open (handle leaks show up here)
```

Simulated `!reg querykey` output:

```
Found KCB = ffffc60a'2d4e3a18 :: \REGISTRY\MACHINE\SYSTEM\CONTROLSET001\SERVICES\TGSENSOR

Hive         ffffc60a'1b2c4000
KeyNode      000002a1'4f3b1024

[SubKeyAddr]         [SubKeyName]
000002a1'4f3b2120    Parameters

 Use '!reg keyinfo ffffc60a'1b2c4000 <SubKeyAddr>' to dump the subkey details

[ValueType]         [ValueName]                   [ValueData]
REG_DWORD           Type                          1
REG_DWORD           Start                         3
REG_DWORD           ErrorControl                  1
REG_EXPAND_SZ       ImagePath                     \SystemRoot\System32\DriverStore\...\tgsensor.sys
REG_SZ              DisplayName                   TG Temperature Sensor Driver
```

**Why that's useful:** a crash dump records the configuration *at the moment of the crash*. If someone changes a setting after the crash, the dump still shows what was in force when it happened.

---

## 12. The registry in failures and triage

### 12.1 As evidence

| Question in a triage | Where the registry answers it |
|---|---|
| Which driver did this device get, from which package? | `Enum\...\Service`, `Driver` → `Control\Class\...\InfPath`, `DriverVersion` |
| Why Code 28 (no driver)? | The device's `HardwareID` / `CompatibleIDs` vs the INF's models line |
| Was Driver Verifier really on for this driver? | `Memory Management\VerifyDrivers` (and `!verifier` in the dump) |
| Why was no dump written? | `CrashControl` (dump type, dump file, auto-reboot) |
| Is a class filter in every stack of this class? | `Control\Class\{GUID}\UpperFilters` / `LowerFilters` |
| What does this driver read at start? | Procmon on a device restart, filtered on the `System` process and the driver's keys |

### 12.2 Registry-related bug checks

| Stop code | Meaning |
|---|---|
| `0x74 BAD_SYSTEM_CONFIG_INFO` | The `SYSTEM` hive is damaged or missing data Windows needs to boot |
| `0x51 REGISTRY_ERROR` | The Configuration Manager hit an error it can't recover from (often an I/O error reading a hive) |
| `0x7B INACCESSIBLE_BOOT_DEVICE` | Often a registry cause: the storage driver needed for the boot disk isn't boot-start (`Start` ≠ 0) or is disabled |

### 12.3 Recovering from a driver that crashes every boot

Suppose a driver was set to `Start = 0` (boot) and crashes during boot. Windows never gets far enough to let you log on. The fix is a registry edit made from *outside* the broken Windows:

```bat
:: Windows Recovery Environment → Troubleshoot → Command Prompt (the broken install is often D: here)
reg load HKLM\Broken D:\Windows\System32\config\SYSTEM
reg query HKLM\Broken\Select /v Current                         :: which control set? e.g. 0x1
reg add   HKLM\Broken\ControlSet001\Services\TgSensor /v Start /t REG_DWORD /d 4 /f    :: 4 = disabled
reg unload HKLM\Broken
```

Next boot, the driver isn't loaded, Windows starts, and you can fix or remove it. Safe Mode works on the same principle: a different set of start rules, read from the same registry. In the lab, the snapshot revert is the faster equivalent.

---

## 13. Misconceptions

| You might think | Actually |
|---|---|
| The registry is a file | It's a database the kernel keeps in memory, backed by several hive files plus transaction logs |
| There are five independent root keys | Two are real (`HKLM`, `HKU`). `HKCU`, `HKCR` and `HKCC` are views or links into them |
| Changing a value changes behavior immediately | Only when the reader next reads it, which for many settings is at boot (§10) |
| Drivers should read `HKLM\SYSTEM\CurrentControlSet\Enum\...\Device Parameters` directly | Use `WdfDeviceOpenRegistryKey` / `CM_Open_DevNode_Key`. The path is an implementation detail |
| Administrators can open every key | Keys have ACLs. `SAM` and `SECURITY` deny administrators by default, and device keys deny non-admins writes |
| Regedit's view is the whole truth for every program | 32-bit programs see `WOW6432Node`, and old programs may be virtualized to a per-user copy |
| `CurrentControlSet` is a separate copy | It's a link to `ControlSet00N`, chosen at boot (`HKLM\SYSTEM\Select`) |
| The registry is only for apps' settings | Its most important job is boot and device configuration in the `SYSTEM` hive |
| A value's type is enforced | The writer picks the type and the reader must check it (`WdfRegistryQueryULong` does) |

---

## 14. Self-check

<details><summary>1. What are keys and values, and what three things make up a value?</summary>

Keys are named containers (with subkeys, values, a timestamp and a security descriptor). A value has a name, a type and data.
</details>

<details><summary>2. Why must the boot loader read the SYSTEM hive itself, instead of letting the kernel do it?</summary>

The kernel can't read the disk until storage and file system drivers are loaded, and which drivers to load is recorded in the `SYSTEM` hive (those with `Start = 0`). The boot loader reads the hive with its own simple disk access and hands it, plus those drivers, to the kernel.
</details>

<details><summary>3. Which root keys are real, and what is HKEY_CURRENT_USER really?</summary>

`HKEY_LOCAL_MACHINE` and `HKEY_USERS`. `HKCU` is the current user's subkey of `HKU` (named by their SID), loaded from their `NTUSER.DAT`.
</details>

<details><summary>4. tgsensor's service key has Start = 3. What does that mean, and what would Start = 0 change?</summary>

3 = demand start: loaded when a matching device appears. 0 = boot start: the boot loader would load it before the kernel runs, so a crash in it would crash every boot.
</details>

<details><summary>5. What's the difference between a device's hardware key and its software key, and which did lab 002 use for FaultOnStart, and why?</summary>

The hardware key is about this device instance and survives driver changes. The software key belongs to the installed driver. `FaultOnStart` is per device (serial 2), so it goes in the hardware key (`CM_REGISTRY_HARDWARE` / `PLUGPLAY_REGKEY_DEVICE`).
</details>

<details><summary>6. Why does `verifier /standard` need a reboot but `tgfault start 2 F02` only needs a device restart?</summary>

Verifier's settings (`VerifyDrivers`) are read by the kernel at boot, when drivers are loaded. `FaultOnStart` is read by tgsensor in `PrepareHardware`, which runs every time the device starts.
</details>

<details><summary>7. What does the INF line `AddService = TgSensor, 0x00000002, TgSensor_Service` produce in the registry?</summary>

A `Services\TgSensor` key with `Type`, `Start`, `ErrorControl`, `ImagePath` from the `TgSensor_Service` section, and the device's `Enum` key gets `Service = TgSensor`. The `0x2` flag marks it as the device's function driver.
</details>

<details><summary>8. A machine crashes on every boot after a driver install. How does the registry get you out?</summary>

Boot the recovery environment, `reg load` the broken install's `SYSTEM` hive, set the driver's `Services\<name>\Start` to 4 (disabled) in the active `ControlSetNNN`, `reg unload`, reboot.
</details>

<details><summary>9. You want to know exactly which registry values a driver reads when its device starts. Which tool, and how?</summary>

Process Monitor, filtered on the `System` process (kernel-mode access) and the driver's keys, capturing during a device restart (`pnputil /restart-device`).
</details>

<details><summary>10. Why can a crash dump's `!reg` output be more trustworthy than looking at the registry afterwards?</summary>

The dump captures kernel memory, including the loaded hives, at the moment of the crash. Settings changed afterwards (by a person, an update, or a recovery step) don't alter what the dump shows was in force.
</details>

---

## Sources

Checked 2026-12-25.

- Microsoft Learn: Registry (Win32 overview, structure, hives, value types): https://learn.microsoft.com/windows/win32/sysinfo/registry
- Microsoft Learn: Registry hives: https://learn.microsoft.com/windows/win32/sysinfo/registry-hives
- Microsoft Learn: Registry value types: https://learn.microsoft.com/windows/win32/sysinfo/registry-value-types
- Microsoft Learn: Registry trees for devices and drivers (hardware key, software key, services key): https://learn.microsoft.com/windows-hardware/drivers/install/overview-of-registry-trees-and-keys
- Microsoft Learn: `WdfDeviceOpenRegistryKey`: https://learn.microsoft.com/windows-hardware/drivers/ddi/wdfdevice/nf-wdfdevice-wdfdeviceopenregistrykey
- Microsoft Learn: `CM_Open_DevNode_Key`: https://learn.microsoft.com/windows/win32/api/cfgmgr32/nf-cfgmgr32-cm_open_devnode_key
- Microsoft Learn: INF AddService directive and INF AddReg directive: https://learn.microsoft.com/windows-hardware/drivers/install/inf-addservice-directive
- Microsoft Learn: `!reg` debugger extension: https://learn.microsoft.com/windows-hardware/drivers/debuggercmds/-reg
- Microsoft Learn: Bug Check 0x74 BAD_SYSTEM_CONFIG_INFO and 0x51 REGISTRY_ERROR: https://learn.microsoft.com/windows-hardware/drivers/debugger/bug-check-0x74--bad-system-config-info
- Microsoft Learn: Sysinternals Process Monitor: https://learn.microsoft.com/sysinternals/downloads/procmon
- Microsoft Learn: `reg load` and `reg` command reference: https://learn.microsoft.com/windows-server/administration/windows-commands/reg-load
