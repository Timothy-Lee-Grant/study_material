<#
TgLab.psm1 - THE TEST CONTROLLER. Runs on the host (PowerShell 7), never on the device under test.

Why a separate machine: the device under test (DUT) is SUPPOSED to crash and hang. Whatever runs
the tests, waits, collects evidence and records results has to survive that, so it lives here
and reaches the DUT only through:
    ssh / scp   commands and file copies              (a lab's network connection to the device)
    vmrun       revert a snapshot, reset, start        (a lab's remote power and re-flash hardware)

One scenario = revert -> check reachable -> set up -> arm fault -> run test -> observe
             -> collect evidence (BEFORE the next revert destroys it) -> classify -> record.

The decision logic (Get-TgOutcome, ConvertFrom-TgAnalyze, result writers) is pure: no ssh,
no VM. That keeps it testable offline (tests/TgLab.Tests.ps1).
#>

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$script:Config = $null

# =============================================================================================
# Configuration
# =============================================================================================
function Import-TgLabConfig {
    param([Parameter(Mandatory)][string]$Path)
    $script:Config = Import-PowerShellDataFile -Path $Path
    $defaults = @{ SshOptions = @(); BootTimeoutSec = 300; KeepFullDumps = $false; Hypervisor = 'VMware'
                   VirshPath = 'virsh'; LibvirtUri = 'qemu:///system' }
    foreach ($k in $defaults.Keys) { if (-not $script:Config.ContainsKey($k)) { $script:Config[$k] = $defaults[$k] } }
    # Which keys are required depends on the hypervisor that plays the lab's "remote power + re-flash".
    $required = switch ($script:Config.Hypervisor) {
        'VMware'  { @('VmxPath', 'VmrunPath') }
        'Libvirt' { @('VmName') }
        default   { throw "config '$Path': Hypervisor must be 'VMware' or 'Libvirt', not '$($script:Config.Hypervisor)'" }
    }
    foreach ($key in @($required) + @('SshTarget', 'DutLabRoot', 'Snapshots', 'SensorSerial')) {
        if (-not $script:Config.ContainsKey($key)) { throw "config '$Path' is missing '$key'" }
    }
    $script:Config
}

function Get-TgLabConfig {
    if (-not $script:Config) { throw 'Call Import-TgLabConfig first.' }
    $script:Config
}

# =============================================================================================
# Talking to the device under test
# =============================================================================================

# Runs an external program with a hard timeout. Returns ExitCode, Output, TimedOut.
function Invoke-TgProcess {
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [string[]]$ArgumentList = @(),
        [int]$TimeoutSec = 120
    )
    $psi = [System.Diagnostics.ProcessStartInfo]::new($FilePath)
    foreach ($a in $ArgumentList) { $psi.ArgumentList.Add($a) }
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError  = $true
    $psi.UseShellExecute        = $false
    $p = [System.Diagnostics.Process]::Start($psi)
    $stdout = $p.StandardOutput.ReadToEndAsync()      # read both streams while waiting (no deadlock)
    $stderr = $p.StandardError.ReadToEndAsync()
    $exited = $p.WaitForExit($TimeoutSec * 1000)
    if (-not $exited) {
        try { $p.Kill($true) } catch { }
        $p.WaitForExit(5000) | Out-Null
    }
    [pscustomobject]@{
        ExitCode = if ($exited) { $p.ExitCode } else { $null }
        Output   = ($stdout.Result + $stderr.Result).TrimEnd()
        TimedOut = -not $exited
    }
}

# Runs PowerShell on the DUT over ssh. ssh exits with 255 when the CONNECTION failed, which is
# how we tell "the command failed" from "we couldn't reach the device".
function Invoke-TgDut {
    param(
        [Parameter(Mandatory)][string]$Command,
        [int]$TimeoutSec = 120
    )
    $cfg = Get-TgLabConfig
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($Command))
    $sshArgs = @($cfg.SshOptions) + @($cfg.SshTarget, "pwsh -NoProfile -NonInteractive -EncodedCommand $encoded")
    $r = Invoke-TgProcess -FilePath 'ssh' -ArgumentList $sshArgs -TimeoutSec $TimeoutSec
    $r | Add-Member -NotePropertyName ConnectionLost -NotePropertyValue ($r.ExitCode -eq 255) -PassThru
}

function Test-TgDutAlive {
    $r = Invoke-TgDut -Command 'Write-Output alive' -TimeoutSec 15
    (-not $r.TimedOut) -and $r.ExitCode -eq 0 -and $r.Output -match 'alive'
}

# The DUT's last boot time identifies "the same boot". If it changed, the DUT rebooted.
function Get-TgDutBootTime {
    $r = Invoke-TgDut -Command "(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToUniversalTime().ToString('o')" -TimeoutSec 30
    if ($r.ExitCode -ne 0) { return $null }
    ($r.Output -split "`n")[-1].Trim()
}

function Get-TgDutTime {
    $r = Invoke-TgDut -Command "(Get-Date).ToUniversalTime().ToString('o')" -TimeoutSec 30
    if ($r.ExitCode -ne 0) { return $null }
    ($r.Output -split "`n")[-1].Trim()
}

function Wait-TgDutAlive {
    param([int]$TimeoutSec = 300)
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        if (Test-TgDutAlive) { return $true }
        Start-Sleep -Seconds 5
    }
    $false
}

function Copy-TgFromDut {
    param([Parameter(Mandatory)][string]$RemotePath, [Parameter(Mandatory)][string]$LocalPath)
    $cfg = Get-TgLabConfig
    # Windows' OpenSSH server accepts drive-letter paths with forward slashes: user@host:C:/lab/...
    $remote = '{0}:{1}' -f $cfg.SshTarget, ($RemotePath -replace '\\', '/')
    Invoke-TgProcess -FilePath 'scp' -ArgumentList (@($cfg.SshOptions) + @('-r', $remote, $LocalPath)) -TimeoutSec 1800
}

# =============================================================================================
# Power and "re-flash": the hypervisor's command line plays the lab's remote power hardware
# =============================================================================================
function Invoke-TgVmrun {
    param([Parameter(Mandatory)][string[]]$Arguments, [int]$TimeoutSec = 300)
    $cfg = Get-TgLabConfig
    Invoke-TgProcess -FilePath $cfg.VmrunPath -ArgumentList $Arguments -TimeoutSec $TimeoutSec
}

# libvirt (KVM/QEMU on Linux). Snapshots are libvirt's internal snapshots, taken with the VM shut
# off. Those need BIOS (SeaBIOS) firmware: libvirt refuses internal snapshots of UEFI VMs.
function Invoke-TgVirsh {
    param([Parameter(Mandatory)][string[]]$Arguments, [int]$TimeoutSec = 300)
    $cfg = Get-TgLabConfig
    Invoke-TgProcess -FilePath $cfg.VirshPath -ArgumentList (@('-c', $cfg.LibvirtUri) + $Arguments) -TimeoutSec $TimeoutSec
}

function Restore-TgBaseline {
    param([Parameter(Mandatory)][string]$Snapshot, [int]$BootTimeoutSec = 300)
    $cfg = Get-TgLabConfig
    Write-Host "  revert -> snapshot '$Snapshot'"
    if ($cfg.Hypervisor -eq 'Libvirt') {
        # --force: revert even from a running (possibly crashed or hung) VM. --running: boot it afterwards.
        $r = Invoke-TgVirsh -Arguments @('snapshot-revert', $cfg.VmName, $Snapshot, '--force', '--running')
        if ($r.ExitCode -ne 0) { throw "virsh snapshot-revert failed: $($r.Output)" }
    } else {
        $r = Invoke-TgVmrun -Arguments @('-T', 'fusion', 'revertToSnapshot', $cfg.VmxPath, $Snapshot)
        if ($r.ExitCode -ne 0) { throw "vmrun revertToSnapshot failed: $($r.Output)" }
        # A revert leaves the VM suspended (or powered off, if the snapshot was taken powered off).
        $r = Invoke-TgVmrun -Arguments @('-T', 'fusion', 'start', $cfg.VmxPath, 'nogui')
        if ($r.ExitCode -ne 0) { throw "vmrun start failed: $($r.Output)" }
    }
    if (-not (Wait-TgDutAlive -TimeoutSec $BootTimeoutSec)) { throw 'DUT did not answer after the revert' }
}

function Reset-TgDut {
    $cfg = Get-TgLabConfig
    if ($cfg.Hypervisor -eq 'Libvirt') { Invoke-TgVirsh -Arguments @('reset', $cfg.VmName) | Out-Null }
    else { Invoke-TgVmrun -Arguments @('-T', 'fusion', 'reset', $cfg.VmxPath, 'hard') | Out-Null }
}

# =============================================================================================
# Pure logic: parse, classify, report (tested offline)
# =============================================================================================

# Pulls the fields that matter out of "!analyze -v" text.
function ConvertFrom-TgAnalyze {
    param([AllowEmptyString()][string]$Text)
    $fields = [ordered]@{}
    $wanted = 'BUGCHECK_CODE|BUGCHECK_P1|BUGCHECK_P2|BUGCHECK_P3|BUGCHECK_P4|PROCESS_NAME|SYMBOL_NAME|MODULE_NAME|IMAGE_NAME|FAILURE_BUCKET_ID'
    foreach ($line in ($Text -split "`r?`n")) {
        if ($line -match "^($wanted):\s+(\S.*?)\s*$" -and -not $fields.Contains($Matches[1])) {
            $fields[$Matches[1]] = $Matches[2]
        }
    }
    # The first line of the bug check banner names it, e.g. "DPC_WATCHDOG_VIOLATION (133)".
    if ($Text -match '(?m)^([A-Z0-9_]+) \(([0-9a-fA-F]+)\)\s*$') { $fields['BUGCHECK_NAME'] = $Matches[1] }
    [pscustomobject]$fields
}

<#
Classifies ONE run from what the controller observed. Shapes:
  INFRA        the lab couldn't run the test (DUT unreachable before, or never came back)
  CRASH        the DUT rebooted during the test (boot time changed): a bug check
  HANG         the test didn't finish in time while the DUT stayed up
  NOT_WORKING  the test failed and the device has a PnP problem code
  FAIL         the test failed, device has no problem code (wrong value, error from the driver)
  PASS         everything as expected
The order of the checks matters: each one rules out the ones below it.
#>
function Get-TgOutcome {
    param([Parameter(Mandatory)][hashtable]$Observation)
    $o = $Observation
    if (-not $o.ReachableBefore)            { return [pscustomobject]@{ Shape = 'INFRA'; Reason = 'DUT unreachable before the test started' } }
    if ($o.BootChanged)                     { return [pscustomobject]@{ Shape = 'CRASH'; Reason = 'DUT rebooted during the test' } }
    if (-not $o.CameBack)                   { return [pscustomobject]@{ Shape = 'INFRA'; Reason = 'DUT stopped answering and did not come back (could also be a hard hang or a boot loop: check the console)' } }
    if ($o.TestTimedOut)                    { return [pscustomobject]@{ Shape = 'HANG';  Reason = "test did not finish within $($o.TimeoutSec) s; DUT still up" } }
    if ($o.ConnectionLost)                  { return [pscustomobject]@{ Shape = 'INFRA'; Reason = 'ssh connection dropped mid-test, same boot' } }
    if ($o.ProblemCode -and $o.ProblemCode -ne 0) { return [pscustomobject]@{ Shape = 'NOT_WORKING'; Reason = "device has problem code $($o.ProblemCode)" } }
    if ($o.ExitCode -ne 0)                  { return [pscustomobject]@{ Shape = 'FAIL';  Reason = "test command exited $($o.ExitCode)" } }
    if (-not $o.ValuesInRange)              { return [pscustomobject]@{ Shape = 'FAIL';  Reason = 'a reading was outside the expected range' } }
    [pscustomobject]@{ Shape = 'PASS'; Reason = 'all checks passed' }
}

# Several runs of the same scenario: identical shapes = that shape; different shapes = FLAKY.
function Get-TgRepeatVerdict {
    param([Parameter(Mandatory)][string[]]$Shapes)
    $distinct = @($Shapes | Select-Object -Unique)
    if ($distinct.Count -eq 1) { return $distinct[0] }
    $failures = @($Shapes | Where-Object { $_ -ne 'PASS' }).Count
    "FLAKY ($failures of $($Shapes.Count) runs failed: $($distinct -join ', '))"
}

# Checks "read N: serial S 22.10 C" lines against an allowed range.
function Test-TgReadings {
    param([AllowEmptyString()][string]$Output, [double]$MinC = 0, [double]$MaxC = 60)
    $values = [regex]::Matches($Output, 'read \d+: serial \d+ (-?\d+\.\d+) C') | ForEach-Object { [double]$_.Groups[1].Value }
    if (-not $values) { return $true }                  # nothing to check (e.g. a list command)
    -not ($values | Where-Object { $_ -lt $MinC -or $_ -gt $MaxC })
}

function ConvertTo-TgJUnitXml {
    param([Parameter(Mandatory)][object[]]$Results, [string]$SuiteName = 'tglab')
    $esc = { param($s) [System.Security.SecurityElement]::Escape([string]$s) }
    $failed = @($Results | Where-Object { $_.Verdict -ne 'PASS' }).Count
    $sb = [System.Text.StringBuilder]::new()
    [void]$sb.AppendLine('<?xml version="1.0" encoding="utf-8"?>')
    [void]$sb.AppendLine(('<testsuite name="{0}" tests="{1}" failures="{2}">' -f (& $esc $SuiteName), $Results.Count, $failed))
    foreach ($r in $Results) {
        [void]$sb.AppendLine(('  <testcase classname="{0}" name="{1}" time="{2}">' -f (& $esc $r.Label), (& $esc $r.Test), $r.Seconds))
        if ($r.Verdict -ne 'PASS') {
            [void]$sb.AppendLine(('    <failure message="{0}">{1}</failure>' -f (& $esc $r.Verdict), (& $esc $r.Detail)))
        }
        [void]$sb.AppendLine('  </testcase>')
    }
    [void]$sb.AppendLine('</testsuite>')
    $sb.ToString()
}

function ConvertTo-TgSummaryMarkdown {
    param([Parameter(Mandatory)][object[]]$Results, [switch]$HideAnswers)
    $lines = @('| Run | Test | Verdict | Stop code | Bucket | Evidence |', '|---|---|---|---|---|---|')
    foreach ($r in $Results) {
        $lines += '| {0} | {1} | {2} | {3} | {4} | {5} |' -f $r.Label, $r.Test, $r.Verdict, $r.BugCheck, $r.Bucket, $r.EvidenceDir
    }
    if (-not $HideAnswers) {
        $lines += ''
        $lines += '| Run | Fault armed | Expected shape | Observed | Match |'
        $lines += '|---|---|---|---|---|'
        foreach ($r in $Results) {
            $match = if ($r.ExpectedShape -like '(*') { '-' }
                     elseif ($r.Verdict -like "$($r.ExpectedShape)*") { 'yes' }
                     else { 'NO: look closer' }
            $lines += '| {0} | {1} | {2} | {3} | {4} |' -f $r.Label, $r.Fault, $r.ExpectedShape, $r.Verdict, $match
        }
    }
    $lines -join "`n"
}

# =============================================================================================
# One scenario, end to end
# =============================================================================================
# Paths ON THE DUT are Windows paths. Join-Path can't build them on a Mac/Linux controller (it
# looks for a local drive called C:), so they're joined as plain strings.
function Join-TgDutPath {
    param([Parameter(Mandatory)][string]$Base, [Parameter(Mandatory)][string]$Child)
    $Base.TrimEnd('\') + '\' + $Child.TrimStart('\')
}

function Expand-TgCommand {
    param([string]$Template, [int]$Serial, [string]$Tools)
    ($Template -replace '\{serial\}', $Serial) -replace '\{tools\}', $Tools
}

function Invoke-TgScenario {
    param(
        [Parameter(Mandatory)][hashtable]$Scenario,
        [Parameter(Mandatory)][hashtable]$Tests,
        [Parameter(Mandatory)][string]$PassDir,
        [string]$Label = $Scenario.Id,
        [switch]$NoRevert
    )
    $cfg     = Get-TgLabConfig
    $serial  = $cfg.SensorSerial
    $tools   = Join-TgDutPath $cfg.DutLabRoot 'tools'
    $test    = $Tests[$Scenario.Test]
    if (-not $test) { throw "scenario $($Scenario.Id) names unknown test '$($Scenario.Test)'" }
    $started = Get-Date
    $bootTimeout = if ($Scenario.ContainsKey('BootTimeoutSec')) { $Scenario.BootTimeoutSec } else { $cfg.BootTimeoutSec }
    Write-Host "[$Label] test '$($Scenario.Test)'"

    # 1. Known state. In a device lab this is the re-flash; here it's a snapshot revert.
    if (-not $NoRevert) {
        $snapshot = $cfg.Snapshots[$Scenario.Snapshot]
        if (-not $snapshot) { throw "config has no snapshot named for '$($Scenario.Snapshot)'" }
        Restore-TgBaseline -Snapshot $snapshot -BootTimeoutSec $bootTimeout
    }

    # 2. Reachable at all? If not, nothing below means anything about the product.
    $obs = @{ ReachableBefore = (Test-TgDutAlive); TimeoutSec = $test.TimeoutSec; CameBack = $true
              BootChanged = $false; TestTimedOut = $false; ConnectionLost = $false; ExitCode = $null
              ProblemCode = 0; ValuesInRange = $true }
    $bootBefore = $null; $dutStart = $null; $testRun = $null
    if ($obs.ReachableBefore) {
        $bootBefore = Get-TgDutBootTime
        $dutStart   = Get-TgDutTime

        # 3. Set up (plug in the sensor under test) and arm the fault. Lines run in order.
        foreach ($step in @($Scenario.Setup)) {
            if (-not $step) { continue }
            $cmd = Expand-TgCommand -Template $step -Serial $serial -Tools $tools
            Write-Host "  setup: $cmd"
            $r = Invoke-TgDut -Command "Set-Location '$tools'; $cmd" -TimeoutSec 60
            if ($r.ConnectionLost -or $r.TimedOut) { break }   # some faults fire right here
        }

        # 4. The test workload.
        $cmd = Expand-TgCommand -Template $test.Command -Serial $serial -Tools $tools
        Write-Host "  test:  $cmd"
        $testRun = Invoke-TgDut -Command "Set-Location '$tools'; $cmd; exit `$LASTEXITCODE" -TimeoutSec $test.TimeoutSec
        $obs.TestTimedOut   = $testRun.TimedOut
        $obs.ConnectionLost = $testRun.ConnectionLost
        $obs.ExitCode       = $testRun.ExitCode
        $min = if ($test.ContainsKey('MinC')) { $test.MinC } else { 0 }
        $max = if ($test.ContainsKey('MaxC')) { $test.MaxC } else { 60 }
        $obs.ValuesInRange  = Test-TgReadings -Output $testRun.Output -MinC $min -MaxC $max

        # 5. Observe: still up? same boot? problem code?
        Start-Sleep -Seconds 5
        if (-not (Test-TgDutAlive)) {
            Write-Host '  DUT not answering; waiting for it to come back...'
            $obs.CameBack = Wait-TgDutAlive -TimeoutSec $bootTimeout
        }
        if ($obs.CameBack) {
            $bootAfter = Get-TgDutBootTime
            $obs.BootChanged = ($bootBefore -and $bootAfter -and $bootAfter -ne $bootBefore)
            if (-not $obs.BootChanged) {
                $pattern = 'TGBUS\*{0:X8}' -f $serial
                $q = Invoke-TgDut -Command "`$d = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object InstanceId -like '$pattern' | Select-Object -First 1; if (`$d) { [int]`$d.ConfigManagerErrorCode } else { 0 }" -TimeoutSec 30
                $code = 0; [void][int]::TryParse((($q.Output -split "`n")[-1]).Trim(), [ref]$code)
                $obs.ProblemCode = $code
            }
        }
    }

    $outcome = Get-TgOutcome -Observation $obs
    Write-Host "  -> $($outcome.Shape): $($outcome.Reason)"

    # 6. Evidence, BEFORE anything resets the DUT. A hang gets a live dump taken now.
    $evidenceDir = $null; $analysis = $null
    if ($outcome.Shape -in 'CRASH', 'HANG', 'NOT_WORKING', 'FAIL' -and $obs.CameBack -and $obs.ReachableBefore) {
        $runId = '{0}-{1:yyyyMMdd-HHmmss}' -f $Label, $started
        $remoteDir = Join-TgDutPath $cfg.DutLabRoot "evidence\$runId"
        $liveDump = if ($outcome.Shape -eq 'HANG') { '-LiveDump' } else { '' }
        $keep = if ($cfg.KeepFullDumps) { '-KeepFullDump' } else { '' }
        Write-Host "  collecting evidence -> $remoteDir"
        $collect = "& '$(Join-TgDutPath $cfg.DutLabRoot 'harness\dut\Collect-Evidence.ps1')' -Since '$dutStart' -OutDir '$remoteDir' -Serial $serial $liveDump $keep"
        $c = Invoke-TgDut -Command $collect -TimeoutSec 1800
        if ($c.ExitCode -eq 0) {
            $localDir = Join-Path $PassDir $runId
            Copy-TgFromDut -RemotePath $remoteDir -LocalPath $localDir | Out-Null
            $evidenceDir = $localDir
            $triageFile = Join-Path $localDir 'triage.txt'
            if (Test-Path $triageFile) { $analysis = ConvertFrom-TgAnalyze -Text (Get-Content -Raw $triageFile) }
        } else {
            Write-Warning "evidence collection failed: $($c.Output)"
        }
    }

    $hasProp = { param($obj, $name) $obj -and ($obj.PSObject.Properties.Name -contains $name) }
    [pscustomobject]@{
        Label         = $Label
        Scenario      = $Scenario.Id
        Fault         = $Scenario.Fault
        ExpectedShape = $Scenario.ExpectedShape
        Test          = $Scenario.Test
        Verdict       = $outcome.Shape
        Detail        = $outcome.Reason + $(if ($testRun) { "`n--- test output ---`n" + $testRun.Output } else { '' })
        BugCheck      = if (& $hasProp $analysis 'BUGCHECK_CODE') { '0x' + $analysis.BUGCHECK_CODE + $(if (& $hasProp $analysis 'BUGCHECK_NAME') { ' ' + $analysis.BUGCHECK_NAME } else { '' }) } else { '' }
        Bucket        = if (& $hasProp $analysis 'FAILURE_BUCKET_ID') { $analysis.FAILURE_BUCKET_ID } else { '' }
        EvidenceDir   = $evidenceDir
        Seconds       = [int]((Get-Date) - $started).TotalSeconds
    }
}

Export-ModuleMember -Function Import-TgLabConfig, Get-TgLabConfig, Invoke-TgProcess, Invoke-TgDut, Test-TgDutAlive,
    Get-TgDutBootTime, Get-TgDutTime, Wait-TgDutAlive, Copy-TgFromDut, Invoke-TgVmrun, Invoke-TgVirsh, Restore-TgBaseline, Reset-TgDut,
    ConvertFrom-TgAnalyze, Get-TgOutcome, Get-TgRepeatVerdict, Test-TgReadings, ConvertTo-TgJUnitXml,
    ConvertTo-TgSummaryMarkdown, Join-TgDutPath, Expand-TgCommand, Invoke-TgScenario
