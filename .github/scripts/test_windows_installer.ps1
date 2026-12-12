# Installs the NSIS installer silently into a temp folder and checks what a
# PX4 user relies on: both programs, their Start menu entries and the .ulg
# association. Then uninstalls and checks the association is gone.
#   usage: test_windows_installer.ps1 <path\to\spectra-X.Y.Z-win64.exe>
param([Parameter(Mandatory = $true)][string]$Installer)
$ErrorActionPreference = "Stop"

$dir = Join-Path $env:RUNNER_TEMP "spectra-installed"
$p = Start-Process -FilePath $Installer -ArgumentList "/S", "/D=$dir" -Wait -PassThru
if ($p.ExitCode -ne 0) { throw "installer exited with $($p.ExitCode)" }

$errors = @()
foreach ($exe in "spectra.exe", "spectra-px4.exe") {
    if (-not (Test-Path (Join-Path $dir "bin\$exe"))) { $errors += "missing bin\$exe" }
}

# All-users or per-user Start menu, depending on how the installer ran.
$menus = @(
    (Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs"),
    (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs")
)
foreach ($name in "Spectra.lnk", "Spectra PX4.lnk") {
    $found = Get-ChildItem -Path $menus -Recurse -Filter $name -ErrorAction SilentlyContinue
    if (-not $found) { $errors += "no Start menu entry $name" } else { Write-Host "found $($found[0].FullName)" }
}

$ext = (Get-ItemProperty -Path "Registry::HKEY_CLASSES_ROOT\.ulg" -ErrorAction SilentlyContinue).'(default)'
if ($ext -ne "Spectra.ULog") { $errors += ".ulg is associated with '$ext', expected Spectra.ULog" }
$cmd = (Get-ItemProperty -Path "Registry::HKEY_CLASSES_ROOT\Spectra.ULog\shell\open\command" -ErrorAction SilentlyContinue).'(default)'
$want = "`"$dir\bin\spectra-px4.exe`" `"%1`""
if ($cmd -ne $want) { $errors += "open command is '$cmd', expected '$want'" } else { Write-Host "open command: $cmd" }

$uninstaller = Join-Path $dir "Uninstall.exe"
if (Test-Path $uninstaller) {
    $u = Start-Process -FilePath $uninstaller -ArgumentList "/S" -Wait -PassThru
    if ($u.ExitCode -ne 0) { $errors += "uninstaller exited with $($u.ExitCode)" }
    Start-Sleep -Seconds 5   # the NSIS uninstaller copies itself and returns early
    if (Test-Path "Registry::HKEY_CLASSES_ROOT\Spectra.ULog") { $errors += "Spectra.ULog left in the registry after uninstall" }
} else {
    $errors += "missing Uninstall.exe"
}

foreach ($e in $errors) { Write-Host "::error::$e" }
if ($errors.Count -gt 0) { exit 1 }
Write-Host "installer OK"
