<#
TgLab.Tests.ps1 - offline tests for the harness's decision logic. No VM, no ssh: runs anywhere
PowerShell 7 runs (pwsh ./tests/TgLab.Tests.ps1). Exit code = number of failed checks.

The !analyze text below is a hand-made fixture in the shape kd prints (field names and layout
match real output); its values are illustrative.
#>
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $PSCommandPath
Import-Module (Join-Path $here '..' 'TgLab.psm1') -Force

$script:failed = 0
function Check([string]$Name, [scriptblock]$Condition) {
    $ok = $false
    try { $ok = [bool](& $Condition) } catch { $ok = $false; $Name += " (threw: $($_.Exception.Message))" }
    if ($ok) { Write-Host "  ok    $Name" } else { Write-Host "  FAIL  $Name" -ForegroundColor Red; $script:failed++ }
}

# ---- ConvertFrom-TgAnalyze ---------------------------------------------------------------------
$fixture = @'
*******************************************************************************
*                                                                             *
*                        Bugcheck Analysis                                    *
*                                                                             *
*******************************************************************************

DPC_WATCHDOG_VIOLATION (133)
The DPC watchdog detected a prolonged run time at an IRQL of DISPATCH_LEVEL
or above.
Arguments:
Arg1: 0000000000000000, A single DPC or ISR exceeded its time allotment.
Arg2: 0000000000000501, The DPC time count (in ticks).
Arg3: 0000000000000500, The DPC time allotment (in ticks).

BUGCHECK_CODE:  133

BUGCHECK_P1: 0

BUGCHECK_P2: 501

BUGCHECK_P3: 500

PROCESS_NAME:  System

SYMBOL_NAME:  tgsensor!TgSampleDpc+a4

MODULE_NAME: tgsensor

IMAGE_NAME:  tgsensor.sys

FAILURE_BUCKET_ID:  0x133_DPC_tgsensor!TgSampleDpc
'@
Write-Host 'ConvertFrom-TgAnalyze'
$a = ConvertFrom-TgAnalyze -Text $fixture
Check 'stop code'        { $a.BUGCHECK_CODE -eq '133' }
Check 'stop code name'   { $a.BUGCHECK_NAME -eq 'DPC_WATCHDOG_VIOLATION' }
Check 'parameter 1'      { $a.BUGCHECK_P1 -eq '0' }
Check 'module'           { $a.MODULE_NAME -eq 'tgsensor' }
Check 'symbol'           { $a.SYMBOL_NAME -eq 'tgsensor!TgSampleDpc+a4' }
Check 'bucket'           { $a.FAILURE_BUCKET_ID -eq '0x133_DPC_tgsensor!TgSampleDpc' }
Check 'empty text'       { @((ConvertFrom-TgAnalyze -Text '').PSObject.Properties).Count -eq 0 }

# ---- Get-TgOutcome: one case per rule, plus the ordering between rules -------------------------
Write-Host 'Get-TgOutcome'
$healthy = @{ ReachableBefore = $true; BootChanged = $false; CameBack = $true; TestTimedOut = $false
              ConnectionLost = $false; ProblemCode = 0; ExitCode = 0; ValuesInRange = $true; TimeoutSec = 30 }
function With([hashtable]$Changes) { $h = $healthy.Clone(); foreach ($k in $Changes.Keys) { $h[$k] = $Changes[$k] }; $h }

Check 'healthy -> PASS'                 { (Get-TgOutcome (With @{})).Shape -eq 'PASS' }
Check 'unreachable -> INFRA'            { (Get-TgOutcome (With @{ ReachableBefore = $false })).Shape -eq 'INFRA' }
Check 'rebooted -> CRASH'               { (Get-TgOutcome (With @{ BootChanged = $true; ConnectionLost = $true; ExitCode = 255 })).Shape -eq 'CRASH' }
Check 'never came back -> INFRA'        { (Get-TgOutcome (With @{ CameBack = $false; ConnectionLost = $true })).Shape -eq 'INFRA' }
Check 'timed out, still up -> HANG'     { (Get-TgOutcome (With @{ TestTimedOut = $true; ExitCode = $null })).Shape -eq 'HANG' }
Check 'dropped, same boot -> INFRA'     { (Get-TgOutcome (With @{ ConnectionLost = $true; ExitCode = 255 })).Shape -eq 'INFRA' }
Check 'problem code -> NOT_WORKING'     { (Get-TgOutcome (With @{ ProblemCode = 43; ExitCode = 1 })).Shape -eq 'NOT_WORKING' }
Check 'exit code -> FAIL'               { (Get-TgOutcome (With @{ ExitCode = 1 })).Shape -eq 'FAIL' }
Check 'bad value -> FAIL'               { (Get-TgOutcome (With @{ ValuesInRange = $false })).Shape -eq 'FAIL' }
Check 'crash outranks the timeout'      { (Get-TgOutcome (With @{ BootChanged = $true; TestTimedOut = $true })).Shape -eq 'CRASH' }
Check 'hang outranks problem code'      { (Get-TgOutcome (With @{ TestTimedOut = $true; ProblemCode = 10 })).Shape -eq 'HANG' }

# ---- Get-TgRepeatVerdict -----------------------------------------------------------------------
Write-Host 'Get-TgRepeatVerdict'
Check 'all the same'                    { (Get-TgRepeatVerdict @('CRASH', 'CRASH')) -eq 'CRASH' }
Check 'mixed -> FLAKY with the count'   { (Get-TgRepeatVerdict @('PASS', 'CRASH', 'PASS', 'CRASH', 'PASS')) -like 'FLAKY (2 of 5*' }

# ---- Test-TgReadings ---------------------------------------------------------------------------
Write-Host 'Test-TgReadings'
$out = "read 1: serial 2 22.00 C`nread 2: serial 2 22.10 C"
Check 'in range'                        { Test-TgReadings -Output $out -MinC 0 -MaxC 60 }
Check 'H2: strict limit fails'          { -not (Test-TgReadings -Output $out -MinC 0 -MaxC 21.0) }
Check 'no readings -> nothing to check' { Test-TgReadings -Output 'serial model state' }

# ---- Reports -----------------------------------------------------------------------------------
Write-Host 'Reports'
$results = @(
    [pscustomobject]@{ Label = 'BASE'; Scenario = 'BASE'; Fault = 'none'; ExpectedShape = 'PASS'; Test = 'soak'; Verdict = 'PASS'; Detail = ''; BugCheck = ''; Bucket = ''; EvidenceDir = ''; Seconds = 50 }
    [pscustomobject]@{ Label = 'F08'; Scenario = 'F08'; Fault = '30-second DPC & <friends>'; ExpectedShape = 'CRASH'; Test = 'soak'; Verdict = 'CRASH'; Detail = 'rebooted'; BugCheck = '0x133'; Bucket = '0x133_DPC_tgsensor!TgSampleDpc'; EvidenceDir = 'x'; Seconds = 200 }
)
$xml = ConvertTo-TgJUnitXml -Results $results
Check 'JUnit XML parses'                { [xml]$xml -is [xml] }
Check 'JUnit counts the failure'        { ([xml]$xml).testsuite.failures -eq '1' }
$md = ConvertTo-TgSummaryMarkdown -Results $results
Check 'summary has the answer key'      { $md -match 'Expected shape' }
Check 'blind summary hides it'          { (ConvertTo-TgSummaryMarkdown -Results $results -HideAnswers) -notmatch 'Expected shape' }

# ---- The catalog itself ------------------------------------------------------------------------
Write-Host 'scenarios.psd1'
$catalog = Import-PowerShellDataFile (Join-Path $here '..' 'scenarios.psd1')
$ids = @($catalog.Scenarios | ForEach-Object Id)
Check 'scenario IDs are unique'         { $ids.Count -eq @($ids | Select-Object -Unique).Count }
Check 'every scenario names a test'     { -not ($catalog.Scenarios | Where-Object { -not $catalog.Tests.ContainsKey($_.Test) }) }
Check 'every snapshot is known'         { -not ($catalog.Scenarios | Where-Object { $_.Snapshot -notin 'Baseline', 'Verifier' }) }
Check 'every set member exists'         { -not ($catalog.Sets.Values | ForEach-Object { $_ } | Where-Object { $_ -notin $ids }) }
Check 'expected shapes are valid'       { -not ($catalog.Scenarios | Where-Object { $_.ExpectedShape -notin 'PASS', 'FAIL', 'NOT_WORKING', 'CRASH', 'HANG', 'INFRA', 'FLAKY' }) }
Check '{serial} expands'                { (Expand-TgCommand -Template '.\tgfault.exe read {serial} 5' -Serial 2 -Tools 'C:\x') -eq '.\tgfault.exe read 2 5' }


# ---- Config: required keys depend on the hypervisor --------------------------------------------
Write-Host 'Import-TgLabConfig'
$tmp = Join-Path ([IO.Path]::GetTempPath()) ("tgcfg-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $tmp | Out-Null
$common = "SshTarget='u@h'; DutLabRoot='C:\lab\002'; Snapshots=@{Baseline='b';Verifier='v'}; SensorSerial=2"
Set-Content (Join-Path $tmp 'vmware.psd1')  "@{ VmxPath='/x.vmx'; VmrunPath='/vmrun'; $common }"
Set-Content (Join-Path $tmp 'libvirt.psd1') "@{ Hypervisor='Libvirt'; VmName='lab002-win'; $common }"
Set-Content (Join-Path $tmp 'broken.psd1')  "@{ Hypervisor='Libvirt'; $common }"
Check 'VMware is the default'           { (Import-TgLabConfig -Path (Join-Path $tmp 'vmware.psd1')).Hypervisor -eq 'VMware' }
Check 'Libvirt needs only VmName'       { (Import-TgLabConfig -Path (Join-Path $tmp 'libvirt.psd1')).LibvirtUri -eq 'qemu:///system' }
Check 'Libvirt without VmName refused'  { try { Import-TgLabConfig -Path (Join-Path $tmp 'broken.psd1') | Out-Null; $false } catch { $_.Exception.Message -match 'VmName' } }
Remove-Item -Recurse -Force $tmp

Write-Host ''
if ($script:failed) { Write-Host "$script:failed check(s) failed" -ForegroundColor Red } else { Write-Host 'all checks passed' }
exit $script:failed
