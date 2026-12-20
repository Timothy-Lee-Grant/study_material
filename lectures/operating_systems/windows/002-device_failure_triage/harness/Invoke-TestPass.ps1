<#
Invoke-TestPass.ps1 - run a test pass from the controller (the host), against the VM.

  ./Invoke-TestPass.ps1 -Set Smoke                  # BASE, F02, F04, F09: one of each common shape
  ./Invoke-TestPass.ps1 -Set Core                   # the whole catalog
  ./Invoke-TestPass.ps1 -Scenario F08, F11          # just these
  ./Invoke-TestPass.ps1 -Blind -Count 3             # random faults; answers hidden until you've triaged

Each pass writes results/pass-<time>/ with:
  results.xml   JUnit format (what a CI system's "publish test results" step reads)
  summary.md    verdicts, stop codes, failure buckets, evidence folders (+ answer key unless -Blind)
  results.json  everything, for scripts
  answers.md    blind mode only: which fault each B-number was. Open it AFTER writing your notes.
  <run>/        the evidence collected for each failing run
#>
param(
    [string]$ConfigPath = (Join-Path $PSScriptRoot 'config.psd1'),
    [string[]]$Scenario,
    [ValidateSet('Smoke', 'Core', 'Blind')][string]$Set = 'Smoke',
    [switch]$Blind,
    [int]$Count = 3,
    [switch]$NoRevert
)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'TgLab.psm1') -Force

$cfg     = Import-TgLabConfig -Path $ConfigPath
$catalog = Import-PowerShellDataFile (Join-Path $PSScriptRoot 'scenarios.psd1')
$byId    = @{}; foreach ($s in $catalog.Scenarios) { $byId[$s.Id] = $s }

# ---- Which scenarios, under which labels ------------------------------------------------------
if ($Blind) {
    $ids    = @($catalog.Sets.Blind | Get-Random -Count $Count)
    $labels = 1..$ids.Count | ForEach-Object { "B$_" }
} else {
    $ids    = if ($Scenario) { $Scenario } else { $catalog.Sets[$Set] }
    $labels = $ids
}
foreach ($id in $ids) { if (-not $byId.ContainsKey($id)) { throw "unknown scenario '$id'" } }

$root    = if ([IO.Path]::IsPathRooted($cfg.ResultsRoot)) { $cfg.ResultsRoot } else { Join-Path $PSScriptRoot $cfg.ResultsRoot }
$passDir = Join-Path $root ('pass-{0:yyyyMMdd-HHmmss}' -f (Get-Date))
New-Item -ItemType Directory -Force -Path $passDir | Out-Null
Write-Host "Test pass -> $passDir"

# ---- Run ----------------------------------------------------------------------------------------
$results = @()
for ($i = 0; $i -lt $ids.Count; $i++) {
    $sc     = $byId[$ids[$i]]
    $repeat = if ($sc.ContainsKey('Repeat')) { $sc.Repeat } else { 1 }
    $runs   = @()
    for ($n = 1; $n -le $repeat; $n++) {
        $label = if ($repeat -gt 1) { '{0}.{1}' -f $labels[$i], $n } else { $labels[$i] }
        $runs += Invoke-TgScenario -Scenario $sc -Tests $catalog.Tests -PassDir $passDir -Label $label -NoRevert:$NoRevert
    }
    if ($repeat -gt 1) {
        # One line for the scenario as a whole: same shape every time, or FLAKY.
        $verdict = Get-TgRepeatVerdict -Shapes @($runs.Verdict)
        foreach ($r in $runs) { $r.ExpectedShape = "(one run of $($labels[$i]))" }
        $results += $runs
        $results += [pscustomobject]@{
            Label = $labels[$i]; Scenario = $sc.Id; Fault = $sc.Fault; ExpectedShape = $sc.ExpectedShape
            Test = $sc.Test; Verdict = $verdict; Detail = "runs: $($runs.Verdict -join ', ')"
            BugCheck = (@($runs.BugCheck | Where-Object { $_ }) | Select-Object -Unique) -join ' / '
            Bucket = (@($runs.Bucket | Where-Object { $_ }) | Select-Object -Unique) -join ' / '
            EvidenceDir = ''; Seconds = ($runs | Measure-Object Seconds -Sum).Sum
        }
    } else {
        $results += $runs
    }
}

# ---- Report -------------------------------------------------------------------------------------
ConvertTo-TgJUnitXml -Results $results | Set-Content (Join-Path $passDir 'results.xml')
ConvertTo-TgSummaryMarkdown -Results $results -HideAnswers:$Blind | Set-Content (Join-Path $passDir 'summary.md')
$results | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $passDir 'results.json')
if ($Blind) {
    $answers = for ($i = 0; $i -lt $ids.Count; $i++) { "| $($labels[$i]) | $($ids[$i]) | $($byId[$ids[$i]].Fault) |" }
    (@('| Run | Scenario | Fault |', '|---|---|---|') + $answers) -join "`n" | Set-Content (Join-Path $passDir 'answers.md')
}

# Crashes grouped by failure bucket: many runs, few distinct bugs.
$buckets = $results | Where-Object Bucket | Group-Object Bucket
if ($buckets) {
    Write-Host "`nFailure buckets:"
    $buckets | ForEach-Object { Write-Host ('  {0,3}x  {1}' -f $_.Count, $_.Name) }
}
Write-Host "`nVerdicts:"
$results | Format-Table Label, Test, Verdict, BugCheck -AutoSize | Out-String | Write-Host
Write-Host "Summary: $(Join-Path $passDir 'summary.md')"
