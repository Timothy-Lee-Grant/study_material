# Lab 002 Walkthrough, Lesson 1: From Source Code to an Installable Driver

> **Covers:** what we did on 2026-12-23: S0 (the environment check) and the build half of S1.
> **Where we stopped:** both driver packages are built and signed. When this was written, they hadn't been installed or run, so §9 is a preview.
> **Outputs:** everything labeled "our output" is real, copied from your VM. Long outputs are trimmed.
> **Goes with:** the [main lecture](../002-device_failure_triage.md) (how to investigate failures) and the [progress notes](../002-device_failure_triage_progress.md) (what to do next).

---

## The question

> **You have two C files that describe drivers. What has to happen before Windows will run them, and why did each step need its own setup?**

A normal program needs one step: compile it, then run it. A driver needs several more, because it runs **inside the kernel**, where one mistake can crash the whole machine. Windows wants to know what the driver is for, whether its files have been changed, and who vouches for it.

Almost everything we did today, and everything that went wrong, belongs to one of those steps.

## Core ideas

1. **Check that you can collect evidence before you cause a failure.** That's all S0 was (§2).
2. **A command runs inside an environment.** The same `cl` works in one window and doesn't exist in another (§3).
3. **A driver has to match the kernel's processor type.** Yours is ARM64 (§4).
4. **The compiler complains about what it can't prove,** not only about what's broken (§5).
5. **A `.sys` file is only the code.** Windows installs a *package*: `.sys` + `.inf` + `.cat` (§6).
6. **"Build succeeded" means the steps that ran succeeded.** It doesn't mean every step ran (§7).
7. **A signature answers "who signed this, and has it changed?"** Whether you *trust* the signer is a separate question (§8).

## Contents

- [1. The whole journey in one picture](#1-the-whole-journey-in-one-picture)
- [2. S0: will a crash leave evidence?](#2-s0-will-a-crash-leave-evidence)
- [3. Which machine, which window?](#3-which-machine-which-window)
- [4. Tools and drivers: two sides of a wall](#4-tools-and-drivers-two-sides-of-a-wall)
- [5. Compiling: the two build problems in the code](#5-compiling-the-two-build-problems-in-the-code)
- [6. The driver package: .sys, .inf and .cat](#6-the-driver-package-sys-inf-and-cat)
- [7. The build that succeeded but skipped a step](#7-the-build-that-succeeded-but-skipped-a-step)
- [8. Signing and trust](#8-signing-and-trust)
- [9. Preview: what installing will do](#9-preview-what-installing-will-do)
- [10. Everything that went wrong, in one table](#10-everything-that-went-wrong-in-one-table)
- [11. Misconceptions](#11-misconceptions)
- [12. Self-check](#12-self-check)
- [13. Glossary](#13-glossary)
- [Sources](#sources)

---

## 1. The whole journey in one picture

```
 ON THE MAC                         INSIDE THE WINDOWS VM
 ──────────                         ──────────────────────────────────────────────

 lab source ──► lab002.zip ──HTTP──► C:\lab\002
                                        │
                        S0: Test-LabEnvironment.ps1       "will a crash leave evidence?"
                                        │
               ┌────────────────────────┴───────────────────────┐
               ▼                                                ▼
     TOOLS (user mode)                                DRIVERS (kernel mode)
     cl tgfault.c                                     tgbus.c             tgbus.inf
        │                                                │ compile + link    │ stamp
        ▼                                                ▼                   ▼
     tgfault.exe                                      tgbus.sys           tgbus.inf
     tgplug.exe                                          │ sign              │
     tgfind.exe                                          └────────┬──────────┘
        │                                                         ▼ Inf2Cat
        │                                                      tgbus.cat ──► sign
        │                                                         │
        ▼                                                         ▼
     ready to run                                     PACKAGE: .sys + .inf + .cat
                                                                  │
                                        ══════════ WE ARE HERE ═══╪══════════════
                                                                  ▼
                                                      trust the certificate, install
```

`tgsensor` goes through exactly the same steps as `tgbus`.

---

## 2. S0: will a crash leave evidence?

This lab crashes Windows on purpose and then works out why. That only works if each crash leaves something readable behind, so S0 checks that *first*. It's like checking that a security camera is recording before you need the footage.

Our output, trimmed to the lines that matter most:

```
INFO   Windows build                         26300.9974 (26H2, ARM64)
PASS   ntoskrnl.exe symbols                  resolved from the public symbol server
PASS   Dump type                             kernel
PASS   Automatic restart after a bug check   on
PASS   Page file                             C:\pagefile.sys 4096 MB
PASS   Test signing                          on
PASS   Kernel debugging                      off
FAIL   OpenSSH server                         /
```

| Check | What it is | What happens without it |
|---|---|---|
| **Kernel symbols** | Files (PDBs) that map addresses back to names | The dump says `fffff800'63b3124c` instead of `TgDispatchDeviceControl` |
| **Dump type: kernel** | Windows saves the kernel's memory when it crashes | There's nothing to investigate |
| **Page file** | Disk space the dump is written through during a crash | Windows may have nowhere to put the dump |
| **Automatic restart** | Windows reboots after a crash | The VM sits on the blue screen |
| **Test signing: on** | Allows drivers signed with a test certificate | The lab's drivers won't load |
| **Kernel debugging: off** | No kernel debugger enabled | A later experiment (F08) might not crash the way it should |

### Why we paused Windows Update

Symbols belong to **one exact build**. When Microsoft recompiles the kernel, functions move, so old symbols give wrong names or don't load at all.

Your VM went from build `26300.9711` in October to `26300.9974` today, so it had been updating itself. Symbols for today's build are available, and pausing updates keeps it that way.

### Why one FAIL was fine

OpenSSH lets the Mac control the VM automatically, which only matters in S5. **A check result needs a second question: "does this block what I'm doing now?"** For S1, it doesn't.

---

## 3. Which machine, which window?

Three of today's problems had nothing to do with drivers. The command was fine but ran in the wrong place.

### 3.1 The Mac and the VM are two computers

The VM has its own disk, so a file on your Mac doesn't exist in Windows until you copy it. That's why this failed:

```
The path 'C:\Users\Timothy\Desktop\lab002.zip' either does not exist
or is not a valid file system path.
```

The errors after it (`Cannot find path 'C:\lab\002'`, `.\Test-LabEnvironment.ps1 is not recognized`) were all caused by that first one. **When you see a pile of errors, fix the first one first.**

We moved the file over the private network between the two machines:

```
 MAC  192.168.176.1                                WINDOWS VM
 python3 -m http.server 8002    ◄── "GET lab002.zip" ──   Invoke-WebRequest ...
 (offers one folder)            ──── the file ────────►   (saves it to the desktop)
```

`--bind 192.168.176.1` made the server listen only on the VM's network, rather than on every network your Mac is connected to.

It also means there are now **two copies of the source code**. When we fixed a line in the VM, the Mac copy needed the same fix.

### 3.2 A window has an environment

```
cl: The term 'cl' is not recognized as a name of a cmdlet, function, script file,
or executable program.
```

`cl.exe` was installed the whole time. PowerShell just didn't know where to look.

When you type a command name, the shell searches a list of folders called **`PATH`**. Each window has its own copy of that list. The **ARM64 Native Tools Command Prompt** is an ordinary Command Prompt that first runs a setup script, `vcvarsall.bat arm64`, which sets:

| Variable | Tells the tools |
|---|---|
| `PATH` | Where `cl.exe` and `link.exe` are |
| `INCLUDE` | Where Windows' own header files are |
| `LIB` | Where Windows' own libraries are |

Those settings live in that one window. Close it and they're gone, and other windows never had them.

### 3.3 Each shell has its own language

`cd /d C:\lab\002\tools` failed in PowerShell and worked in Command Prompt. In Command Prompt, `/d` means "change drive too". PowerShell's `cd` changes drives without it and doesn't accept `/d`.

**How to tell them apart:** a PowerShell prompt starts with `PS`.

| Window | Prompt | We used it for |
|---|---|---|
| PowerShell 7 (as administrator) | `PS C:\...>` | S0, copying files, the project-file script |
| ARM64 Native Tools Command Prompt | `C:\...>` | `cl` |
| Visual Studio | — | Building the drivers |
| The Mac's Terminal | — | The file server |

---

## 4. Tools and drivers: two sides of a wall

Windows runs code in two modes:

```
 USER MODE      tgfault.exe   tgplug.exe   tgfind.exe
                A bug here crashes only that program.
 ═══════════════════════ DeviceIoControl ═══════════════════════
 KERNEL MODE    tgsensor.sys   tgbus.sys   the Windows kernel
                A bug here can crash the whole machine.
```

| | Tools (`.exe`) | Drivers (`.sys`) |
|---|---|---|
| Built with | One `cl` command each | A Visual Studio project using the Windows Driver Kit (WDK) |
| Started by | You, by typing the name | Windows, when a matching device appears |
| Needs a package and trusted signature | No | Yes |

### The two drivers have different jobs

- **`tgbus` is the bus driver.** On real hardware, a bus driver notices devices being plugged in. Ours is pretend, so `tgplug in 2` stands in for plugging in a cable. It then tells Windows, "a device is here, and this is its ID."
- **`tgsensor` is the function driver.** It knows how to *operate* the sensor and answers when a program asks for the temperature.

They're separate so that the bus doesn't need to know what a sensor is, just as a USB controller doesn't need to know how your printer works.

### Why everything had to be ARM64

Your Mac's M2 chip is an Arm processor, so your VM runs Windows for ARM64. Windows on Arm can emulate x64 for ordinary *programs*, but **not for drivers**. A driver becomes part of the kernel, so it has to be built for the same processor type.

That's why these details mattered:

- `cl` had to say `for ARM64`.
- Visual Studio's toolbar had to be on **ARM64**, not x64.

Visual Studio shows the platform in two places, which is easy to mix up:

| Place | What it controls |
|---|---|
| The **toolbar** dropdown | What gets **built** |
| The **Platform** box in the Properties window | Which settings you're **editing** |

---

## 5. Compiling: the two build problems in the code

### 5.1 Where is `tg_public.h`?

Both drivers and all three tools contain this line:

```c
#include "tg_public.h"
```

That file is the **contract** between them: the request codes, the shape of the data, and the device IDs. Everyone includes the same file, so nobody can disagree about what a request looks like.

The compiler looks for it next to the `.c` file, and it isn't there. We had to name the folder, in two different ways:

| Where | How |
|---|---|
| Command line | `cl /W4 /I ..\driver\include tgfault.c` |
| Visual Studio | Additional Include Directories: `C:\lab\002\driver\include;$(IntDir);%(AdditionalIncludeDirectories)` |

Those are the same setting: Visual Studio turns the box into `/I` options. In that box, `;` separates folders, `$(IntDir)` is the project's folder for temporary build files, and `%(AdditionalIncludeDirectories)` means "keep whatever was already set".

### 5.2 A warning that stopped the build

Our output:

```
tgbus.c(321): error C2220: the following warning is treated as an error
tgbus.c(321): warning C4701: potentially uninitialized local variable 'out' used
tgbus.c(321): error C4703: potentially uninitialized local pointer variable 'out' used
LINK : fatal error LNK1257: code generation failed
```

That's four lines but **one** problem:

| Line | What it means |
|---|---|
| `C4701`, `C4703` | The real complaint: `out` might be used before it has a value |
| `C2220` | "This project treats warnings as errors, so I'm stopping" |
| `LNK1257` | "There was nothing for me to finish, because the step before me failed" |

Here's the code, shortened:

```c
PULONG in, out;                                          // no values yet
status = WdfRequestRetrieveInputBuffer(..., &in, ...);
if (NT_SUCCESS(status))
    status = WdfRequestRetrieveOutputBuffer(..., &out, ...);   // out is set ONLY here
if (NT_SUCCESS(status)) {
    ...
    *out = value;                                        // line 321
}
```

Follow the two cases:

- **First call succeeds:** the second call runs. If it also succeeds, `out` is set and line 321 is safe.
- **First call fails:** the second call is skipped and `out` is never set. But `status` is still a failure, so line 321 is skipped too.

So the code was safe. You know that because you connected `status` to `out`. The compiler doesn't make that connection. It only sees *a path where `out` isn't set* and *a later line that uses it*.

The fix:

```c
PULONG in = NULL, out = NULL;
```

**Why this is better than ignoring the warning:** an unset pointer holds whatever happened to be in memory. Writing through it could silently damage something unrelated. If someone later breaks the logic, writing through `NULL` normally crashes right there, at the line with the bug. In this lab's terms, it swaps *corruption* for a clean *crash*, which is much easier to investigate.

`tgsensor.c` had the same pattern, so we fixed it before its first build, and it compiled on the first try.

### 5.3 Why were the tool warnings fine?

`tgfault.c` gave six `C4996` warnings, such as `'strcpy': This function or variable may be unsafe`. Two things were different:

1. **The setting.** Our `cl` command used `/W4` (show lots of warnings). The driver projects use `/W4` **and `/WX`** (treat every warning as an error).
2. **The stakes.** A bug in a small user-mode tool crashes that tool. A bug in a driver can crash Windows, so driver projects are stricter by default.

---

## 6. The driver package: `.sys`, `.inf` and `.cat`

Windows doesn't install a `.sys` file by itself here. It installs a **package**:

| File | Its job | Think of it as |
|---|---|---|
| `tgsensor.sys` | The compiled driver code | The product |
| `tgsensor.inf` | Which devices it's for and how to install it | The instructions |
| `tgsensor.cat` | A signed list of the files' fingerprints | The tamper-evident seal |

You also have a `.pdb` file. It isn't part of the package. It holds the driver's symbols, which you'll need when you analyze a crash (§2).

### 6.1 The INF connects a device to a driver

The bus driver announces a sensor with an ID like this:

```
TGBUS\VID_7467&PID_0001&REV_01      (most specific)
TGBUS\VID_7467&PID_0001             (less specific)
```

`VID` is the vendor, `PID` is the product, and `REV` is the revision. The INF contains this line:

```
%TgSensor.DeviceDesc% = TgSensor_Install, TGBUS\VID_7467&PID_0001
```

In plain words: *"If a device with this ID appears, I'm its driver. Install me using the section called `TgSensor_Install`."* Windows matches the two:

```
 tgbus announces an ID ──►  Windows searches installed INFs ──► tgsensor.inf matches
                                                                     │
                                          Windows loads tgsensor.sys for that device
```

TgCounter, your earlier driver, didn't need any of this. It had no device, so you registered it by name with `sc.exe create` and started it yourself.

### 6.2 Stamping fills in the blanks

The INF in the source folder is really a template. It contains a placeholder:

```
KmdfLibraryVersion = $KMDFVERSION$
```

During the build, a tool called `stampinf` replaces it with a real version number and adds the date and a version. Our output:

```
Stamping ARM64\Debug\tgsensor.inf
Stamping [Version] section with DriverVer=12/23/2026,14.4.51.560
```

That version, `14.4.51.560`, looks like the time of the build: 14:04:51. Each new build gets a higher number that day, which helps Windows tell which one is newer.

**This is why you install the INF from the build output folder, not the one from the source folder.** The source one still has the blank in it.

### 6.3 The catalog seals the package

`Inf2Cat` reads the INF, finds every file it mentions, and records a **hash** (a fingerprint) of each one in the `.cat` file. Then the catalog is signed. Change the INF or the driver code afterward and its fingerprint no longer matches.

---

## 7. The build that succeeded but skipped a step

This was the most useful mistake of the day. Our output:

```
tgbus.vcxproj -> C:\lab\002\build\tgbus\ARM64\Debug\tgbus.sys
Inf2Cat task was skipped as there were no inf files to process
DrvCat task was skipped as there was no catalog file to process
========== Build: 1 succeeded, 0 failed ==========
```

It says **1 succeeded**, yet there was no package to install.

### What happened

A Visual Studio project is a text file (`.vcxproj`) that lists each file **and what kind of thing it is**. The kind decides which tool handles it:

| Entry in the project file | What the build does with it |
|---|---|
| `<ClCompile Include="tgbus.c" />` | Compiles it |
| `<Inf Include="tgbus.inf" />` | Stamps it and passes it to Inf2Cat |
| `<None Include="tgbus.inf" />` | Nothing. It's just listed |
| `<Text Include="tgbus.inf" />` | Nothing useful for a driver |

When we added the lab's INF by hand, Visual Studio filed it as "Does not participate in build". The file was visible in Solution Explorer, so it *looked* included. The template's own INF would have had the right type, but we'd deleted it to use the lab's.

Double-clicking the setting moved it to the next choice in the list, `Text`, which was also wrong. So we closed the solution and used a short script to change the entry to `<Inf ...>` in both project files.

### How we knew it was fixed

```
Stamping ARM64\Debug\tgbus.inf
Signability test complete.    Errors: None    Warnings: None
Catalog generation complete.
C:\lab\002\build\tgbus\ARM64\Debug\tgbus\tgbus.cat
Successfully signed: ...\tgbus\tgbus.cat
========== Build: 2 succeeded, 0 failed ==========
```

### The lesson

**Check that the thing you need exists, not only that the command reported success.** The summary counted failures, and a skipped step isn't a failure. The same thing happens with a test run that passes because it found zero tests.

---

## 8. Signing and trust

A **digital signature** tells you two things:

1. **Who** signed the file (which certificate).
2. **Whether it has changed** since then.

It does *not* tell you that the signer is trustworthy. That's a separate decision, and Windows makes it by looking in its **certificate stores**.

### Two checks, at two moments

| Moment | What Windows wants | What satisfies it here |
|---|---|---|
| **Installing** the package | A signed catalog from a certificate this computer trusts | Adding the test certificate to two stores: **Root** ("I accept this certificate as genuine") and **TrustedPublisher** ("I accept drivers from this publisher") |
| **Loading** the `.sys` into the kernel | A signature. Normally it has to be one Microsoft accepts | **Test signing** mode, which accepts any certificate, including one you made. The file still has to be signed |

That's why test signing alone isn't enough this time:

- **TgCounter** was loaded directly with `sc.exe`, so only the second check applied. That's why it ran even though adding its certificate to TrustedPublisher had failed.
- **`tgbus` and `tgsensor`** are installed as packages, so both checks apply.

**Why Secure Boot had to be off:** it protects the boot settings, and test signing is one of them. With Secure Boot on, Windows refuses to turn test signing on.

This setup is only for a test VM. Test signing lowers a real protection, so you wouldn't use it on a computer you rely on.

### Correction: re-signing the `.sys`

During the session I said that running `signtool` on the `.sys` would break the package. **That was wrong.** Microsoft's documentation says a signature embedded in a driver file doesn't interfere with the catalog, because the fingerprint leaves out the signature part of the file.

The advice to skip that step still holds, for a simpler reason: Visual Studio had already signed both the `.sys` and the `.cat`, so there was nothing to add. What *does* break the seal is changing the driver's **code** or its **INF** after the catalog is made. If you change either one, rebuild, and you'll get a new catalog.

---

## 9. Preview: what installing will do

None of this had been run when this lesson was written. Each command should make more sense now:

| Step | Why, in terms of this lesson |
|---|---|
| Take the snapshot `lab002-before-install` | This is the first time this code runs in the kernel, where a bug can crash Windows |
| `certutil -addstore Root` and `TrustedPublisher` | Passes the install-time check (§8) |
| Copy the `.pdb` files to `C:\lab\002\symbols` | So crash dumps can show function names (§2) |
| `devcon install ...\tgbus.inf Root\TgBus` | There's no real hardware to announce the bus, so this creates a pretend device with the ID `Root\TgBus`, then installs the driver that matches it |
| `pnputil /add-driver ...\tgsensor.inf /install` | Adds the sensor's package, so Windows can match it when a sensor appears (§6.1) |
| `tgplug in 2` | Tells the bus driver "a sensor was plugged in", which starts the matching |
| `tgfault read 2 3` | A user-mode program asks the kernel driver for three readings (§4) |

**Why `devcon install` runs only once:** each run creates *another* pretend bus.

**Try predicting:** what would you see if you plugged in sensor 2 *before* adding `tgsensor.inf`?

<details><summary>Answer</summary>

Windows would know a device had appeared, because the bus announced it, but no INF would match its ID. The device would show up without a working driver. That's "Code 28", and it's the lab's F01 scenario.
</details>

---

## 10. Everything that went wrong, in one table

| What you saw | What was really going on | The general lesson |
|---|---|---|
| `lab002.zip does not exist`, then more errors | The file was still on the Mac | Fix the first error first; the rest may disappear |
| `cl is not recognized` | Right command, wrong window | "Not recognized" means "not found from here", not "not installed" |
| `cd /d` fails | Command Prompt syntax in PowerShell | Know which shell a command was written for |
| `C4701` / `C4703` on `out` | The compiler couldn't prove the code was safe | Give pointers a starting value |
| `Build: 1 succeeded`, but no `.cat` | The INF was listed but not processed | Check for the result, not just "success" |
| Item Type changed to `Text` | Double-clicking moves to the next option | Read a setting back after you change it |

Only one of the six was a problem in the C code. That's normal in driver work: much of the difficulty is in the environment, the build and the packaging. It's also what this lab trains you to ask: **which layer failed?**

---

## 11. Misconceptions

| Misconception | Correction |
|---|---|
| "`cl` isn't recognized, so I need to install it" | It's installed. That window's `PATH` doesn't include it |
| "A warning means the code is broken" | It means the compiler sees a risk. Here the code was safe, but the fix still made it sturdier |
| "Four errors mean four problems" | One problem often causes several messages |
| "If a file is in Solution Explorer, it's part of the build" | Its Item Type decides that |
| "The `.sys` file is the driver, so that's all I need" | The device also needs an INF to match it and a signed catalog to install it |
| "Signed means safe" | Signed means you know who signed it and that it hasn't changed |
| "Test signing turns off signature checks" | Drivers still need a signature. Windows just accepts a wider range of signers |

---

## 12. Self-check

Try to answer each one out loud before opening it.

<details><summary>1. Why did we check for kernel symbols before building anything?</summary>

The lab is about investigating crashes. Without symbols that match this exact Windows build, a dump shows addresses instead of function names, so every later session would be guesswork.
</details>

<details><summary>2. You open a new Command Prompt tomorrow and <code>cl</code> isn't recognized. What happened?</summary>

The compiler's settings belonged to yesterday's window. Open the ARM64 Native Tools Command Prompt, or run `vcvarsall.bat arm64` in the new one.
</details>

<details><summary>3. Why can't you build the drivers for x64, when Windows on Arm can run x64 programs?</summary>

It runs x64 *programs* by emulating them. Drivers are part of the kernel and aren't emulated, so they have to match its processor type.
</details>

<details><summary>4. The code with <code>out</code> was safe. Why did the compiler complain, and why was setting it to NULL still a good idea?</summary>

There was a path where `out` wasn't set, and the compiler didn't connect that path to the `status` check protecting the later line. Starting at `NULL` means a future mistake would normally crash at the faulty line instead of silently writing to a random address.
</details>

<details><summary>5. What does each of <code>.sys</code>, <code>.inf</code>, <code>.cat</code> and <code>.pdb</code> do?</summary>

`.sys` is the driver code. `.inf` says which devices it's for and how to install it. `.cat` is the signed list of fingerprints. `.pdb` holds the symbols for debugging and isn't part of the package.
</details>

<details><summary>6. The build said "1 succeeded" but you couldn't install the driver. Which line gave it away?</summary>

`Inf2Cat task was skipped as there were no inf files to process`. No INF was processed, so there was no catalog and no package.
</details>

<details><summary>7. TgCounter ran without a certificate in TrustedPublisher. Why do these drivers need one?</summary>

TgCounter was loaded directly with `sc.exe`, so only the kernel's load-time check applied, and test signing satisfied it. These drivers are installed as packages, which adds an install-time check that the publisher is trusted.
</details>

<details><summary>8. You change one line of <code>tgsensor.c</code>. What has to be redone before you can test it?</summary>

Rebuild, which compiles a new `.sys`, stamps the INF, and creates and signs a new catalog. Then install the new package and copy the new `.pdb`, because the old symbols no longer match.
</details>

**The two-minute test:** explain the picture in §1 from memory, naming what each step adds. If you can do that, you have this lesson.

---

## 13. Glossary

| Term | Meaning |
|---|---|
| **ARM64 / x64** | Two processor types. Code built for one doesn't run directly on the other |
| **Bus driver** | Finds devices and announces them to Windows |
| **Catalog (`.cat`)** | A signed list of fingerprints for a package's files |
| **Certificate store** | Where Windows keeps the certificates it knows, sorted by what they're trusted for |
| **Crash dump** | A copy of memory saved when Windows crashes |
| **Function driver** | Operates one kind of device |
| **Hardware ID** | The text a bus driver reports so Windows can find a matching driver |
| **Hash** | A short fingerprint of a file. If the contents change, so does the hash |
| **INF** | A text file saying which devices a driver is for and how to install it |
| **KMDF** | Microsoft's framework that handles much of the routine work in a driver |
| **Linker** | Combines compiled code and libraries into one `.exe` or `.sys` |
| **PDB** | A symbol file: it maps addresses to function names and source lines |
| **Snapshot** | A saved state of the VM that you can go back to |
| **WDK** | Windows Driver Kit: the headers, libraries and tools for building drivers |

---

## Sources

**From this session:** the outputs you pasted on 2026-12-23, the lab's source files, and your earlier TgCounter notes (`windows_experiment/011-session_handoff.md`).

**Microsoft documentation**, checked 2026-12-23 for §6 and §8:

- [Embedded Signatures in a Driver File](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/embedded-signatures-in-a-driver-file) (why re-signing doesn't break a catalog; the exact statement is in the [older version](https://technet.microsoft.com/en-us/ff544872(v=vs.96)))
- [Catalog Files and Digital Signatures](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/catalog-files)
- [The TESTSIGNING Boot Configuration Option](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/the-testsigning-boot-configuration-option)
- [Installing a Test Certificate on a Test Computer](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/installing-a-test-certificate-on-a-test-computer)

**Not looked up:** the compiler, Visual Studio and emulation details come from general knowledge plus what we saw in the build. The reading of the version number as a time (§6.2) is based on it matching the build time.
