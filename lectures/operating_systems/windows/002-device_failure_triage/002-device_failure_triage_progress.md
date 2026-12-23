# Lab 002 progress tracker (living document)

> **Last updated:** 2026-12-23
> **Where we are:** S0 (environment check) has not been run yet, as far as the files show. The Mac-side step 0 is done.
> **Next action:** the S0 steps below.
> **How to use this:** update the status board and "Next action" after each step, and append to the log. Don't rewrite old log entries.
> **Related:** [lecture](002-device_failure_triage.md) · [commands](README.md) · [getting-started answers](questions.md) · [VM history](../011-session_handoff.md)

## Status board

| Session | What | Status |
|---|---|---|
| Step 0 | Harness offline tests on the Mac | ✅ 2026-12-23: 36 of 36 pass (PowerShell 7.7.1) |
| **S0** | **Environment check in the VM** | ⏳ **next** |
| S1 | Build, sign and install `tgbus` + `tgsensor`, build the tools, snapshot `lab002-baseline` | ⬜ |
| S2 | First crashes: F04, F05 (F05 needs snapshot `lab002-verifier`) | ⬜ |
| S3 | Execution contexts: F06, F07, F08 | ⬜ |
| S4 | Hangs: F09, F10 | ⬜ |
| S5 | Automate from the Mac (SSH + `vmrun`) | ⬜ blocked, see issues 1 and 2 |
| S6 | Not working: F01, F02, F03 | ⬜ |
| S7 | Corruption: F11 | ⬜ |
| S8 | Classify, then 3 blind triage notes (the finish line) | ⬜ |
| S9–S12 | Optional | ⬜ |

Triage notes written: none.

## Next action: S0

Shared folders aren't available: this VM's Fusion settings have no Sharing pane (user screenshot, 2026-12-23). The lab is zipped at `/Volumes/T7/windows_experiment/shared/lab002.zip` (top-level folder `002`); drag it from Finder onto the VM's desktop. Drag-and-drop hasn't been confirmed on this VM. Fallback: in the Mac's Terminal, `cd /Volumes/T7/windows_experiment/shared && python3 -m http.server 8002 --bind 192.168.176.1`, then download `http://192.168.176.1:8002/lab002.zip` in the VM (Ctrl+C stops the server).

1. ✅ PowerShell is 64-bit (`[Environment]::Is64BitProcess` → `True`). Recheck in any new window: in a 32-bit one the script gives wrong results.
2. **Unpack**, in PowerShell 7 as administrator, once the zip is on the VM's desktop:
   ```powershell
   mkdir C:\lab -Force
   Expand-Archive "$env:USERPROFILE\Desktop\lab002.zip" -DestinationPath C:\lab
   dir C:\lab\002
   ```
3. **Run the check** (the symbol download may take a few minutes):
   ```powershell
   cd C:\lab\002\env
   Set-ExecutionPolicy -Scope Process Bypass
   .\Test-LabEnvironment.ps1
   ```
4. **Paste the output table to Claude.**

**S0 is done when** there are no FAIL lines. WARN lines for `tools\*.exe` and `symbols` are normal until S1.
The OpenSSH line will probably FAIL. It isn't needed until S5, so it doesn't block S1.
Don't run Windows Update: a newer build could lack public symbols.

## State of things

Checked from the Mac on 2026-12-23 unless marked otherwise.

| Item | State |
|---|---|
| VM | Running since 13:02 PST. Windows 11 Arm64, 4 cores, 4 GB RAM |
| VM file | `../applications/Windows 11 64-bit Arm.vmwarevm/Windows 11 64-bit Arm.vmx` (bundle 185 GB; T7 has 702 GB free) |
| VM address | `192.168.176.128` (DHCP, can change), host `DESKTOP-RRMEERP` |
| SSH to the VM | Port 22 doesn't answer |
| Shared folders | Not available: no Sharing pane in this VM's settings. Files go in by dragging `shared/lab002.zip` into the VM; HTTP from the Mac is the fallback |
| Snapshots | 7. Current: `after-crash-before-device-triage-lab` (2026-12-13). Neither `lab002-*` snapshot exists |
| Test signing | On, last seen 2026-11-25. S0 rechecks |
| Kernel debugging | Off, last seen 2026-11-25. S0 rechecks |
| Dump type | Kernel, set 2026-10-24; produced a good dump 2026-11-25. S0 rechecks |
| Kernel symbols | Resolved in WinDbg 2026-11-25. S0 rechecks for the current build |
| Toolchain in the VM | VS 2026, SDK 10.0.28000.2957, WDK 10.0.28000 |
| Lab 002 drivers and tools | No build output in this folder; what exists inside the VM is unknown |
| Mac memory | 8 GB total, 39% free with the VM running. Close other apps before building |

## Known issues and gaps

1. **`vmrun` needs the VM encryption password (affects S5).** `listSnapshots` failed with "A password is required for this operation". `vmrun` accepts `-vp <password>`, but `harness/TgLab.psm1` never passes it, so snapshot reverts will fail until the harness is changed. Keep the password out of this file.
2. **SSH isn't reachable yet (affects S5).** It needs the OpenSSH server, a key, and `pwsh` working in an SSH session.
3. **The README doesn't cover driver package signing (affects S1).** These drivers install through INF + catalog, unlike TgCounter, which used `sc.exe`. The signing certificate must be trusted in the VM (Root and TrustedPublisher). Re-signing a `.sys` after its catalog is made invalidates the catalog.
4. **KMDF version (possible, S1).** WDK 28000 may target a newer KMDF than the VM has. If a driver builds but won't load, lower the KMDF version in the project settings.
5. **The drivers have never been compiled with the WDK.** Expect some compile errors in S1.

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
