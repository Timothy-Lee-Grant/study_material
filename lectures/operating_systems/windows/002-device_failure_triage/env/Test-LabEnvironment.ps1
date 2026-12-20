<#
Test-LabEnvironment.ps1 - SESSION S0. RUNS ON THE DEVICE UNDER TEST (the Windows VM), elevated.

Checks everything this lab depends on BEFORE anything is crashed on purpose, and writes the answers
to env_check.md. Every line is PASS / WARN / FAIL with the fix next to it.

  .\Test-LabEnvironment.ps1                       # writes .\env_check.md
  .\Test-LabEnvironment.ps1 -LabRoot C:\lab\002   # also checks the lab's folders

Nothing here changes the machine. The fixes are printed for you to run.
#>
param(
    [string]$LabRoot = 'C:\lab\002',
    [string]$OutFile = (Join-Path (Get-Location) 'env_check.md')
)
$ErrorActionPreference = 'Continue'
$rows = [System.Collections.Generic.List[object]]::new()
function Add-Row([string]$Status, [string]$Check, [string]$Found, [string]$Fix = '') {
    $rows.Add([pscustomobject]@{ Status = $Status; Check = $Check; Found = $Found; Fix = $Fix })
}

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Warning 'Not elevated: bcdedit and some registry checks will fail. Re-run as administrator.' }

# ---- 1. The exact build, and whether its kernel symbols exist ---------------------------------
$cv   = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$arch = $env:PROCESSOR_ARCHITECTURE
Add-Row 'INFO' 'Windows build' "$($cv.CurrentBuild).$($cv.UBR) ($($cv.DisplayVersion), $arch)"

$kits = @('arm64', 'x64') | ForEach-Object { "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\$_" } | Where-Object { Test-Path "$_\kd.exe" }
$dbg  = $kits | Select-Object -First 1
if ($dbg) { Add-Row 'PASS' 'kd.exe present' $dbg }
else      { Add-Row 'FAIL' 'kd.exe present' 'not found' 'Install "Debugging Tools for Windows" (part of the Windows SDK installer)' }

if ($dbg -and (Test-Path "$dbg\symchk.exe")) {
    # The single most important check in this lab: without matching kernel symbols, every
    # !analyze is guesswork. Preview builds can be ahead of the public symbol server.
    $out = & "$dbg\symchk.exe" "$env:SystemRoot\System32\ntoskrnl.exe" /s 'srv*C:\symbols*https://msdl.microsoft.com/download/symbols' 2>&1 | Out-String
    if ($out -match 'FAILED files = 0') { Add-Row 'PASS' 'ntoskrnl.exe symbols' 'resolved from the public symbol server' }
    else { Add-Row 'FAIL' 'ntoskrnl.exe symbols' 'NOT resolved' 'Move to a build with public symbols (released build or an older snapshot), then pause Windows Update' }
} else { Add-Row 'WARN' 'ntoskrnl.exe symbols' 'symchk.exe not found, not checked' }

# ---- 2. Will a crash leave a dump? -------------------------------------------------------------
$cc = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'
$dumpKinds = @{ 0 = 'none'; 1 = 'complete'; 2 = 'kernel'; 3 = 'small (minidump)'; 7 = 'automatic' }
$kind = $dumpKinds[[int]$cc.CrashDumpEnabled]
if ([int]$cc.CrashDumpEnabled -in 1, 2, 7) { Add-Row 'PASS' 'Dump type' $kind }
else { Add-Row 'FAIL' 'Dump type' "$kind" 'System Properties > Advanced > Startup and Recovery > Kernel memory dump (or Automatic)' }

if ([int]$cc.AutoReboot -eq 1) { Add-Row 'PASS' 'Automatic restart after a bug check' 'on' }
else { Add-Row 'FAIL' 'Automatic restart after a bug check' 'off' 'Turn it on: the harness detects a crash by the boot time changing' }

$dumpFile = [Environment]::ExpandEnvironmentVariables([string]$cc.DumpFile)
Add-Row 'INFO' 'Dump file' $dumpFile

$pf = Get-CimInstance Win32_PageFileUsage -ErrorAction SilentlyContinue
if ($pf) { Add-Row 'PASS' 'Page file' (($pf | ForEach-Object { "$($_.Name) $($_.AllocatedBaseSize) MB" }) -join ', ') }
else     { Add-Row 'FAIL' 'Page file' 'none' 'A kernel dump is written through the page file (or a dedicated dump file): enable one' }

$free = [math]::Round((Get-PSDrive C).Free / 1GB, 1)
if ($free -ge 10) { Add-Row 'PASS' 'Free space on C:' "$free GB" }
else { Add-Row 'WARN' 'Free space on C:' "$free GB" 'Windows skips writing a dump when space is short: free at least 10 GB' }

# ---- 3. Boot configuration ---------------------------------------------------------------------
$bcd = (bcdedit /enum '{current}' 2>&1) | Out-String
if ($bcd -match '(?m)^testsigning\s+Yes') { Add-Row 'PASS' 'Test signing' 'on' }
else { Add-Row 'FAIL' 'Test signing' 'off' 'bcdedit /set testsigning on, then reboot (the lab drivers are test-signed)' }
if ($bcd -match '(?m)^debug\s+Yes') {
    Add-Row 'WARN' 'Kernel debugging' 'ON' 'bcdedit /debug off, then reboot: with a debugger attached the DPC watchdog (F08) may never fire'
} else { Add-Row 'PASS' 'Kernel debugging' 'off' }

# ---- 4. Verifier, power, and the live-dump path ------------------------------------------------
$ver = (verifier /querysettings 2>&1) | Out-String
if ($ver -match 'No drivers are currently verified|Verified Drivers:\s*$' -or $ver -notmatch '\.sys') { Add-Row 'PASS' 'Driver Verifier' 'off (the baseline snapshot must have it off)' }
else { Add-Row 'INFO' 'Driver Verifier' (($ver -split "`n" | Where-Object { $_ -match '\.sys' }) -join ' ').Trim() }

$sleep = (powercfg /a 2>&1) | Out-String
$avail = if ($sleep -match '(?s)available on this system:(.*?)The following') { ($Matches[1] -split "`n" | Where-Object { $_.Trim() }) -join '; ' } else { 'see powercfg /a' }
Add-Row 'INFO' 'System sleep states (powercfg /a)' $avail.Trim()

$sub = Get-StorageSubSystem -ErrorAction SilentlyContinue | Select-Object -First 1
if ($sub) { Add-Row 'PASS' 'Live dump path (storage subsystem)' $sub.FriendlyName }
else { Add-Row 'WARN' 'Live dump path (storage subsystem)' 'none found' 'Take hang dumps from Task Manager instead (Details > System > Create live kernel memory dump file)' }

# ---- 5. Remote control: what the controller needs ----------------------------------------------
$sshd = Get-Service sshd -ErrorAction SilentlyContinue
if ($sshd -and $sshd.Status -eq 'Running' -and $sshd.StartType -eq 'Automatic') { Add-Row 'PASS' 'OpenSSH server' 'running, starts automatically' }
else { Add-Row 'FAIL' 'OpenSSH server' "$($sshd.Status) / $($sshd.StartType)" 'Add-WindowsCapability -Online -Name OpenSSH.Server~~~~0.0.1.0; Set-Service sshd -StartupType Automatic; Start-Service sshd' }
$pwsh = Get-Command pwsh -ErrorAction SilentlyContinue
if ($pwsh) { Add-Row 'PASS' 'PowerShell 7' $pwsh.Source } else { Add-Row 'FAIL' 'PowerShell 7' 'not found' 'winget install Microsoft.PowerShell' }

# ---- 6. The lab itself ---------------------------------------------------------------------------
foreach ($p in 'tools\tgfault.exe', 'tools\tgplug.exe', 'tools\tgfind.exe', 'harness\dut\Collect-Evidence.ps1', 'symbols') {
    $full = Join-Path $LabRoot $p
    if (Test-Path $full) { Add-Row 'PASS' "lab: $p" 'present' } else { Add-Row 'WARN' "lab: $p" 'missing' 'See README.md, "Install on the VM"' }
}
$tg = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'TGBUS\*' -or $_.FriendlyName -like 'TG *' }
Add-Row 'INFO' 'TG devices' (($tg | ForEach-Object { "$($_.InstanceId) [$($_.Status)]" }) -join '; ')

# ---- Write it ------------------------------------------------------------------------------------
$md = @("# Lab 002 environment check", '', "Run $(Get-Date -Format 'yyyy-MM-dd HH:mm') on $env:COMPUTERNAME.", '',
        '| Status | Check | Found | Fix |', '|---|---|---|---|')
$md += $rows | ForEach-Object { "| $($_.Status) | $($_.Check) | $($_.Found -replace '\|', '/') | $($_.Fix -replace '\|', '/') |" }
$md | Set-Content -Path $OutFile -Encoding utf8
$rows | Format-Table -AutoSize -Wrap
$bad = @($rows | Where-Object Status -eq 'FAIL').Count
Write-Host "$bad FAIL line(s). Written to $OutFile"
exit $bad
