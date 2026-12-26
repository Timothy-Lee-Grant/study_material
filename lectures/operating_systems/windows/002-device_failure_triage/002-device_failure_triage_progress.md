# Lab 002 progress tracker (living document)

> **Last updated:** 2026-12-23
> **Where we are:** S0 passed on 2026-12-23 (its only FAIL is OpenSSH, which isn't needed until S5). S1 works: both drivers are installed and the sensor returns readings. Only the `lab002-baseline` snapshot is left.
> **Next action:** take `lab002-baseline`, then S2 (F04), below.
> **How to use this:** update the status board and "Next action" after each step, and append to the log. Don't rewrite old log entries.
> **Related:** [lecture](002-device_failure_triage.md) · [commands](README.md) · [getting-started answers](questions.md) · [VM history](../011-session_handoff.md)

## Status board

| Session | What | Status |
|---|---|---|
| Step 0 | Harness offline tests on the Mac | ✅ 2026-12-23: 36 of 36 pass (PowerShell 7.7.1) |
| S0 | Environment check in the VM | ✅ 2026-12-23: all PASS except OpenSSH (needed from S5) |
| **S1** | **Build, sign and install `tgbus` + `tgsensor`, build the tools, snapshot `lab002-baseline`** | ⏳ installed and working 2026-12-23; snapshot still to take |
| S2 | First crashes: F04, F05 (F05 needs snapshot `lab002-verifier`) | ⬜ |
| S3 | Execution contexts: F06, F07, F08 | ⬜ |
| S4 | Hangs: F09, F10 | ⬜ |
| S5 | Automate from the Mac (SSH + `vmrun`) | ⬜ blocked, see issues 1 and 2 |
| S6 | Not working: F01, F02, F03 | ⬜ |
| S7 | Corruption: F11 | ⬜ |
| S8 | Classify, then 3 blind triage notes (the finish line) | ⬜ |
| S9–S12 | Optional | ⬜ |

Triage notes written: none.

## Next action: baseline snapshot, then S2 (F04)

1. **Close Visual Studio, shut down Windows, take snapshot `lab002-baseline`,** start the VM. `lab002-before-install` was never taken, so until this exists the newest way back is the 2026-12-13 snapshot, from before any lab 002 work.
2. After the restart, PowerShell 7 as administrator, in `C:\lab\002\tools`: `tgfault list` should show serial 1 `OK`. Serial 2 has to be plugged in again (`tgplug in 2`), because the bus keeps plugged-in sensors in memory only.
3. **F04:** predict the stop code, then `tgfault arm 2 F04` and `tgfault read 2 1`. The VM blue-screens and restarts.
4. Open `C:\Windows\MEMORY.DMP` (check its date: there's an older dump from 2026-11-25) and write `triage_notes/F04-bad-pointer.md` **before** looking at the F04 code.

## State of things

Checked from the Mac on 2026-12-23 unless marked otherwise.

| Item | State |
|---|---|
| VM | Running since 13:02 PST. Windows 11 Arm64, 4 cores, 4 GB RAM |
| VM file | `../applications/Windows 11 64-bit Arm.vmwarevm/Windows 11 64-bit Arm.vmx` (bundle 185 GB; T7 has 702 GB free) |
| VM address | `192.168.176.128` (DHCP, can change), host `DESKTOP-RRMEERP` |
| SSH to the VM | Port 22 doesn't answer |
| Shared folders | Not available: no Sharing pane in this VM's settings. HTTP from the Mac works: serve `/Volumes/T7/windows_experiment/shared` with `python3 -m http.server 8002 --bind 192.168.176.1`, download in the VM, then Ctrl+C on the Mac |
| Snapshots | 7. Current: `after-crash-before-device-triage-lab` (2026-12-13). Neither `lab002-*` snapshot exists |
| Test signing | On (S0, 2026-12-23) |
| Kernel debugging | Off (S0, 2026-12-23) |
| Dump type | Kernel, automatic restart on (S0, 2026-12-23) |
| Kernel symbols | Resolve for build 26300.9974 (S0, 2026-12-23) |
| Toolchain in the VM | VS 2026, SDK 10.0.28000.2957, WDK 10.0.28000 |
| Lab 002 drivers and tools | Source at `C:\lab\002` in the VM. Tools built (ARM64) in `C:\lab\002\tools`; `tgbus.sys` and `tgsensor.sys` in `C:\lab\002\build\tgbus\ARM64\Debug\`; signed packages in the `tgbus\` and `tgsensor\` folders beside them. Both installed 14:16–14:21 (`tgsensor.inf` = `oem6.inf`); PDBs in `C:\lab\002\symbols`. The installed build uses a KMDF version this VM accepts |
| Mac memory | 8 GB total, 39% free with the VM running. Close other apps before building |

## Known issues and gaps

1. **`vmrun` needs the VM encryption password (affects S5).** `listSnapshots` failed with "A password is required for this operation". `vmrun` accepts `-vp <password>`, but `harness/TgLab.psm1` never passes it, so snapshot reverts will fail until the harness is changed. Keep the password out of this file.
2. **SSH isn't reachable yet (affects S5).** It needs the OpenSSH server, a key, and `pwsh` working in an SSH session.
3. **The README doesn't cover driver package signing (affects S1).** These drivers install through INF + catalog, unlike TgCounter, which used `sc.exe`. The signing certificate must be trusted in the VM (Root and TrustedPublisher). Correction (2026-12-23): re-signing a `.sys` does **not** invalidate its catalog, because the hash leaves out the signature (Microsoft docs). It's just unnecessary, since VS signs both. Changing the code or the INF does invalidate it.
4. **KMDF version (didn't happen: both drivers load).** Original note: WDK 28000 may target a newer KMDF than the VM has. If a driver builds but won't load, lower the KMDF version in the project settings.
5. **First WDK compile: done.** Only issues 6 and 7 came up.

6. **C4701/C4703 "potentially uninitialized" (S1, fixed in the source).** The WDK projects use `/WX`. `tgbus.c`: `PULONG in = NULL, out = NULL;`. `tgsensor.c` has the same pattern in `TgSensorEvtIoDeviceControl`: `reading = NULL`, `raw = 0` (fixed before its first build). The Mac copies have both fixes; the VM copies must be edited to match.

7. **INFs skipped by the build (S1, fixed).** Fix: with the solution closed, a script changed the INF's element in both `.vcxproj` files to `<Inf Include=...>` (`.vcxproj.bak` copies kept). The Item Type menu was awkward and set `Text` instead. Original notes: Both builds say `Inf2Cat task was skipped as there were no inf files to process`, so there is no stamped INF and no catalog, and the drivers can't be installed yet. Likely cause (not confirmed): Visual Studio added the existing `.inf` files with a non-INF item type. To try: `.inf` → Properties → General → Item Type → the INF type, Excluded From Build = No, then Rebuild.

## Decisions

| Date | Decision | By |
|---|---|---|
| 2026-12-23 | Proposed: skip building 001 separately, since 002 contains its own versions of both 001 drivers and they can't be installed side by side | Claude, not confirmed |

## Log

### 2026-12-23
- Read the lab and the VM history, and checked the VM from the Mac. Nothing in the VM was changed.
- Ran the harness offline tests: all 36 pass.
- Found issues 1–4 above.
- VM runs on 2026-12-13 and 2026-12-20/21 have no notes. If lab 002 work was done then, add it here.
- The user confirmed 64-bit PowerShell, and that the Fusion settings have no Sharing pane, so the shared-folder step was replaced with an HTTP download.
- The user thinks the earlier truncated pastes were their own copying mistake, not a VM problem.
- Later session: the earlier HTTP server couldn't be confirmed as running, so Claude made `shared/lab002.zip` and changed S0 step 2 to drag-and-drop. S0 still hasn't been run.
- **S0 passed** (~13:30). The zip got into the VM by HTTP download; the user ran `Test-LabEnvironment.ps1`. Windows 26300.9974 (26H2, ARM64), `kd.exe` present, kernel symbols resolved, kernel dump, 4096 MB page file, 61.4 GB free, test signing on, debugging off, Verifier off, live dump path OK, PowerShell 7 present. FAIL: OpenSSH server only. WARN: tools and `symbols` missing (expected before S1). Sleep states: Hibernate, Fast Startup. No TG devices. Full table in the VM: `C:\lab\002\env\env_check.md`.
- Windows Update paused until 2027-01-27 (user screenshot).
- **S1 tools built** (13:36) with MSVC 19.51.36260 for ARM64: `tgfault.exe`, `tgplug.exe`, `tgfind.exe`. Only C4996 deprecation warnings, all in `tgfault.c`; harmless. `cl` and `cd /d` don't work in the plain PowerShell window: use the ARM64 Native Tools Command Prompt.
- **First `tgbus` build failed** (13:46, Debug ARM64, target platform Universal): C4701/C4703 on `out` at `tgbus.c` line 321, treated as errors. See issue 6. The headers and include path are fine. The VS solution is named `tgbus`, not `lab002`.
- **Both drivers compile and link** (Debug ARM64): `tgbus` at 13:49 after the issue 6 fix, `tgsensor` at 13:55 on its first build. VS signed both `.sys` files. Inf2Cat was skipped for both: see issue 7.
- **Both driver packages built** (14:04): INFs stamped, signability test with no errors or warnings, `tgbus.cat` and `tgsensor.cat` generated and signed. S1 part 1 done.
- Wrote lesson 1 on S0 and the S1 build, at the user's request: `lab_walkthrough_lessions/001-from_source_code_to_driver_package.md` (in the `Studying_Lectures` copy only).
- **S1 install worked** (~14:21), every step on the first try. Both packages are signed by one certificate, `WDKTestCert Timothy,134373706998217666` (SHA1 `639caf854ad0403dd36c5cfab5ee02920964218d`, valid 2026-10-24 to 2036-10-23), now in Root and TrustedPublisher. `devcon install` run once. `tgfault list`: serials 1 and 2 `OK` with driver `TgSensor`. `tgfault read 2 3`: 22.40, 22.00, 22.10 C.
- The readings fit the code: 22.00 plus 0.10 x (register reads so far mod 5). Three one-second background samples during `Start-Sleep 3` make the user's first read number 4, so 22.40, then 22.00, 22.10. That suggests the timer, DPC and work item are running.
- `lab002-before-install` was not taken: the `.vmsd` is unchanged since 2026-12-20 and the VM hasn't restarted since 13:02.
