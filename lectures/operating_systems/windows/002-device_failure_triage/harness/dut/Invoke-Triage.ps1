<#
Invoke-Triage.ps1 - RUNS ON THE DEVICE UNDER TEST. Automated first look at a dump.

Opens a dump in kd (the console version of WinDbg), runs !analyze -v plus the KMDF in-flight
recorder for tgsensor, and writes everything to a text file. The controller then pulls the
key fields (stop code, module, failure bucket) out of that text.

This is the "first guess" step done by a machine. A person still reads the dump: !analyze can
blame the victim (see F11), and it knows nothing about what the test was doing.

  .\Invoke-Triage.ps1 -DumpPath C:\Windows\MEMORY.DMP -OutFile C:\lab\002\evidence\x\triage.txt
#>
param(
    [Parameter(Mandatory)][string]$DumpPath,
    [Parameter(Mandatory)][string]$OutFile,
    [string]$ExtraCommands = ''          # e.g. '!process 0 17 tgfault.exe;' for hangs
)
$ErrorActionPreference = 'Stop'

# kd.exe ships with "Debugging Tools for Windows" (Windows SDK / WDK installers).
$kd = @(
    "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\arm64\kd.exe",
    "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\kd.exe",
    "${env:ProgramFiles}\Windows Kits\10\Debuggers\arm64\kd.exe",
    "${env:ProgramFiles}\Windows Kits\10\Debuggers\x64\kd.exe"
) | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $kd) {
    'kd.exe not found. Install "Debugging Tools for Windows" (Windows SDK installer, optional feature).' | Set-Content $OutFile
    exit 1
}

$labRoot = Split-Path (Split-Path $PSScriptRoot)          # ...\harness\dut -> lab root
# Microsoft's public symbols (cached in C:\symbols) + this lab's own driver PDBs.
$symbols = "srv*C:\symbols*https://msdl.microsoft.com/download/symbols;$(Join-Path $labRoot 'symbols')"
$commands = "!analyze -v; .echo ==== KMDF in-flight recorder: tgsensor ====; !wdfkd.wdflogdump tgsensor; $ExtraCommands q"

& $kd -z $DumpPath -y $symbols -c $commands *> $OutFile
exit 0
