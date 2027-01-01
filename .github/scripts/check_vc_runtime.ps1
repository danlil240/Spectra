# Fails when a program or library in a Spectra package needs a DLL of Microsoft's
# Visual C++ runtime that the package does not have beside its programs. A PC may
# not have that runtime, and Windows then shows only a message box with the name
# of the DLL. The PC that runs this has it, so starting the programs proves nothing.
#   usage: check_vc_runtime.ps1 -Folder <unpacked or installed package>
param([Parameter(Mandatory = $true)][string]$Folder)
$ErrorActionPreference = "Stop"

$names = '(?i)(?:msvcp|vcruntime|concrt|vccorlib|vcomp)\d+\w*\.dll'
$bin = Join-Path $Folder "bin"
if (-not (Get-ChildItem -Path $bin -Filter "*.exe" -ErrorAction SilentlyContinue)) { throw "no programs in $bin" }

$missing = 0
# The DLLs of the runtime need each other, so they are looked at too.
foreach ($file in Get-ChildItem -Path $Folder -Recurse -File | Where-Object { $_.Extension -in ".exe", ".dll" }) {
    $text = [Text.Encoding]::Latin1.GetString([IO.File]::ReadAllBytes($file.FullName))
    $needs = @([regex]::Matches($text, $names).Value | ForEach-Object { $_.ToLowerInvariant() } | Sort-Object -Unique)
    $absent = @($needs | Where-Object { -not (Test-Path (Join-Path $bin $_)) })
    if ($absent) {
        Write-Host "::error::$($file.Name) needs $($absent -join ', '), which the package does not have and a PC may not have"
        $missing++
    }
}
if ($missing) { exit 1 }
Write-Host "the Visual C++ runtime is complete in $Folder"
exit 0
