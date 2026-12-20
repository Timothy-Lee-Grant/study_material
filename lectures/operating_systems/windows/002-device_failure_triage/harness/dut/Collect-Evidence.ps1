<#
Collect-Evidence.ps1 - RUNS ON THE DEVICE UNDER TEST. Gathers everything a triage needs into one
folder, BEFORE anything resets the device.

What it collects (only what's newer than -Since, where that applies):
  tg_devices.txt      every TG device: serial, state / problem code, driver   (tgfault list)
  pnp.txt             PnP view of the TG devices + ProblemStatus (why a start failed)
  events_system.txt   System log: bug check records, Kernel-PnP, Kernel-Power, driver events
  events_pnp.txt      Kernel-PnP/Configuration log (device configured / failed to start)
  setupapi_tail.txt   the last 300 lines of the driver-install log
  verifier.txt        what Driver Verifier is checking right now
  dump_info.txt       which dump was found (bug check dump, minidump, live dump) and when
  minidump.dmp        small dump of a crash, if Windows wrote one
  triage.txt          kd !analyze -v (+ KMDF log) on the best dump found
  (live dump, or MEMORY.DMP, only with -KeepFullDump: they're big)

  .\Collect-Evidence.ps1 -Since 2026-12-20T22:00:00Z -OutDir C:\lab\002\evidence\run1 [-LiveDump]
#>
param(
    [Parameter(Mandatory)][string]$Since,      # scenario start, UTC, from THIS machine's clock
    [Parameter(Mandatory)][string]$OutDir,
    [int]$Serial = 2,
    [switch]$LiveDump,                          # take a live kernel dump now (hangs: nothing else writes one)
    [switch]$KeepFullDump
)
$ErrorActionPreference = 'Continue'
$since   = ([datetime]::Parse($Since, $null, [Globalization.DateTimeStyles]::RoundtripKind)).ToUniversalTime()
$labRoot = Split-Path (Split-Path $PSScriptRoot)
$tools   = Join-Path $labRoot 'tools'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# ---- 1. Device state -------------------------------------------------------------------------
& (Join-Path $tools 'tgfault.exe') list *> (Join-Path $OutDir 'tg_devices.txt')

$tg = @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object InstanceId -like 'TGBUS\*')
$pnp = foreach ($d in $tg) {
    $props = Get-PnpDeviceProperty -InstanceId $d.InstanceId -ErrorAction SilentlyContinue `
             -KeyName DEVPKEY_Device_ProblemCode, DEVPKEY_Device_ProblemStatus, DEVPKEY_Device_DriverInfPath
    [pscustomobject]@{
        InstanceId    = $d.InstanceId
        Present       = $d.Present
        Status        = $d.Status
        ProblemCode   = [int]$d.ConfigManagerErrorCode
        ProblemStatus = ($props | Where-Object KeyName -eq 'DEVPKEY_Device_ProblemStatus').Data   # NTSTATUS from the failed start
        Inf           = ($props | Where-Object KeyName -eq 'DEVPKEY_Device_DriverInfPath').Data
    }
}
$pnp | Format-List | Out-String -Width 300 | Set-Content (Join-Path $OutDir 'pnp.txt')

# ---- 2. Logs ---------------------------------------------------------------------------------
$start = $since.ToLocalTime()
Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $start } -ErrorAction SilentlyContinue |
    Select-Object TimeCreated, Id, ProviderName, LevelDisplayName, Message |
    Format-List | Out-String -Width 300 | Set-Content (Join-Path $OutDir 'events_system.txt')
Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-Kernel-PnP/Configuration'; StartTime = $start } -ErrorAction SilentlyContinue |
    Select-Object TimeCreated, Id, LevelDisplayName, Message |
    Format-List | Out-String -Width 300 | Set-Content (Join-Path $OutDir 'events_pnp.txt')
Get-Content (Join-Path $env:windir 'INF\setupapi.dev.log') -Tail 300 -ErrorAction SilentlyContinue |
    Set-Content (Join-Path $OutDir 'setupapi_tail.txt')
& verifier.exe /query *> (Join-Path $OutDir 'verifier.txt')

# ---- 3. Dumps --------------------------------------------------------------------------------
$info = @()
$dump = $null
$extra = ''

$memory = Join-Path $env:windir 'MEMORY.DMP'
if ((Test-Path $memory) -and (Get-Item $memory).LastWriteTimeUtc -gt $since) {
    $dump = $memory
    $info += "bug check dump: $memory ($([int]((Get-Item $memory).Length / 1MB)) MB, written $((Get-Item $memory).LastWriteTimeUtc.ToString('o')))"
}
$mini = Get-ChildItem (Join-Path $env:windir 'Minidump\*.dmp') -ErrorAction SilentlyContinue |
        Where-Object LastWriteTimeUtc -gt $since | Sort-Object LastWriteTimeUtc | Select-Object -Last 1
if ($mini) {
    Copy-Item $mini.FullName (Join-Path $OutDir 'minidump.dmp')
    $info += "minidump: $($mini.FullName)"
    if (-not $dump) { $dump = $mini.FullName }
}
# Live dumps Windows took by itself (watchdogs that don't bug check write these).
$auto = Get-ChildItem (Join-Path $env:windir 'LiveKernelReports') -Recurse -Filter *.dmp -ErrorAction SilentlyContinue |
        Where-Object LastWriteTimeUtc -gt $since
foreach ($a in $auto) { $info += "system live dump: $($a.FullName)" }

if ($LiveDump) {
    # A hang writes nothing by itself, so take a live dump now. The storage cmdlet is one documented
    # way to trigger one from a script; Task Manager (System process) is the interactive way.
    $sub = Get-StorageSubSystem | Where-Object FriendlyName -like 'Windows Storage*' | Select-Object -First 1
    $liveDir = Join-Path $OutDir 'livedump'
    Get-StorageDiagnosticInfo -StorageSubSystemFriendlyName $sub.FriendlyName -IncludeLiveDump -DestinationPath $liveDir | Out-Null
    $live = Get-ChildItem $liveDir -Recurse -Filter *.dmp -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($live) {
        $dump = $live.FullName
        $info += "live dump taken now: $($live.FullName) ($([int]($live.Length / 1MB)) MB)"
        $extra = ".echo ==== threads of tgfault.exe (who is waiting?) ====; !process 0 17 tgfault.exe; "
    } else {
        $info += 'live dump requested but none was produced'
    }
}
if (-not $dump -and $auto) { $dump = ($auto | Sort-Object LastWriteTimeUtc | Select-Object -Last 1).FullName }
if (-not $dump) { $info += 'no dump newer than the scenario start' }
$info | Set-Content (Join-Path $OutDir 'dump_info.txt')

# ---- 4. First-pass triage --------------------------------------------------------------------
if ($dump) {
    & (Join-Path $PSScriptRoot 'Invoke-Triage.ps1') -DumpPath $dump -OutFile (Join-Path $OutDir 'triage.txt') -ExtraCommands $extra
    if ($KeepFullDump -and $dump -eq $memory) { Copy-Item $memory (Join-Path $OutDir 'MEMORY.DMP') }
}
if (-not $KeepFullDump) {
    # Big dumps stay off the controller unless asked for (the triage text is in triage.txt).
    Get-ChildItem $OutDir -Recurse -Filter *.dmp | Where-Object { $_.Length -gt 64MB } | Remove-Item -Force
}
exit 0
