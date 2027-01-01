# Installs one NSIS installer silently into a temp folder, checks what it
# should and should not contain, then uninstalls it.
#   Spectra:      its programs and Start menu entry, no PX4 add-on and no C++
#                 library, which is in spectra-dev-<ver>-win64.zip.
#   Spectra PX4:  spectra-px4.exe, the plugin, its Start menu entry and the
#                 .ulg association, which uninstalling removes again.
#   usage: test_windows_installer.ps1 -Installer <path\to\setup.exe> -Flavor spectra|px4
param(
    [Parameter(Mandatory = $true)][string]$Installer,
    [Parameter(Mandatory = $true)][ValidateSet("spectra", "px4")][string]$Flavor
)
$ErrorActionPreference = "Stop"

$dir = Join-Path $env:RUNNER_TEMP "installed-$Flavor"
$p = Start-Process -FilePath $Installer -ArgumentList "/S", "/D=$dir" -Wait -PassThru
if ($p.ExitCode -ne 0) { throw "installer exited with $($p.ExitCode)" }

if ($Flavor -eq "spectra") {
    $want = @("spectra.exe", "spectra-backend.exe", "spectra-window.exe"); $unwanted = @("spectra-px4.exe", "spectra-ros.exe"); $link = "Spectra.lnk"
} else {
    $want = @("spectra-px4.exe"); $unwanted = @("spectra.exe"); $link = "Spectra PX4.lnk"
}

$errors = @()
foreach ($exe in $want) {
    if (-not (Test-Path (Join-Path $dir "bin\$exe"))) { $errors += "missing bin\$exe" }
}
$plugin = Join-Path $dir "lib\spectra\plugins\libspectra_px4.dll"
if ((Test-Path $plugin) -ne ($Flavor -eq "px4")) { $errors += "the PX4 plugin belongs in the px4 installer only" }
foreach ($exe in $unwanted) {
    if (Test-Path (Join-Path $dir "bin\$exe")) { $errors += "bin\$exe should not be in the $Flavor installer" }
}

& "$PSScriptRoot\check_vc_runtime.ps1" -Folder $dir
if ($LASTEXITCODE -ne 0) { $errors += "the installer lacks DLLs of the Visual C++ runtime" }

$library = Get-ChildItem -Path $dir -Recurse -File | Where-Object { $_.Extension -in ".lib", ".hpp" }
if ($library) { $errors += "these belong into spectra-dev: $(($library | Select-Object -First 5).Name -join ', ')" }
$bytes = (Get-ChildItem -Path $dir -Recurse -File | Measure-Object -Property Length -Sum).Sum
Write-Host ("{0}: {1:N1} MB, installed {2:N1} MB" -f (Split-Path -Leaf $Installer), ((Get-Item $Installer).Length / 1e6), ($bytes / 1e6))

# All-users or per-user Start menu, depending on how the installer ran.
$menus = @(
    (Join-Path $env:ProgramData "Microsoft\Windows\Start Menu\Programs"),
    (Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs")
)
$found = Get-ChildItem -Path $menus -Recurse -Filter $link -ErrorAction SilentlyContinue
if (-not $found) { $errors += "no Start menu entry $link" } else { Write-Host "found $($found[0].FullName)" }

$ext = (Get-ItemProperty -Path "Registry::HKEY_CLASSES_ROOT\.ulg" -ErrorAction SilentlyContinue).'(default)'
if ($Flavor -eq "px4") {
    if ($ext -ne "Spectra.ULog") { $errors += ".ulg is associated with '$ext', expected Spectra.ULog" }
    $cmd = (Get-ItemProperty -Path "Registry::HKEY_CLASSES_ROOT\Spectra.ULog\shell\open\command" -ErrorAction SilentlyContinue).'(default)'
    $wantCmd = "`"$dir\bin\spectra-px4.exe`" `"%1`""
    if ($cmd -ne $wantCmd) { $errors += "open command is '$cmd', expected '$wantCmd'" } else { Write-Host "open command: $cmd" }
} elseif ($ext -eq "Spectra.ULog") {
    $errors += "the Spectra installer should not claim .ulg files"
}

$uninstaller = Join-Path $dir "Uninstall.exe"
if (Test-Path $uninstaller) {
    $u = Start-Process -FilePath $uninstaller -ArgumentList "/S" -Wait -PassThru
    if ($u.ExitCode -ne 0) { $errors += "uninstaller exited with $($u.ExitCode)" }
    Start-Sleep -Seconds 5   # the NSIS uninstaller copies itself and returns early
    if ($Flavor -eq "px4" -and (Test-Path "Registry::HKEY_CLASSES_ROOT\Spectra.ULog")) {
        $errors += "Spectra.ULog left in the registry after uninstall"
    }
} else {
    $errors += "missing Uninstall.exe"
}

foreach ($e in $errors) { Write-Host "::error::$e" }
if ($errors.Count -gt 0) { exit 1 }
Write-Host "$Flavor installer OK"
