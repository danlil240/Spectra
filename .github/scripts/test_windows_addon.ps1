# Installs Spectra and the PX4 add-on, each into its own folder as users do, and
# checks that they work together: Spectra has no PX4 until it is switched on,
# spectra-px4 starts Spectra with it, and uninstalling the add-on takes it away.
# Needs a Vulkan driver.
#   usage: test_windows_addon.ps1 -Spectra <setup.exe> -Px4 <setup.exe>
param(
    [Parameter(Mandatory = $true)][string]$Spectra,
    [Parameter(Mandatory = $true)][string]$Px4
)
$ErrorActionPreference = "Stop"

$work = Join-Path $env:RUNNER_TEMP "addon-test"
$app = Join-Path $work "Spectra"
$addon = Join-Path $work "Spectra PX4"
$log = (Resolve-Path "$PSScriptRoot\..\..\tests\data\ulog\px4_fixture.ulg").Path
$env:SPECTRA_CONFIG_DIR = Join-Path $work "config"
$env:SPECTRA_NO_NATIVE_DIALOGS = "1"
$env:SPECTRA_NO_DAEMON_DISCOVERY = "1"
New-Item -ItemType Directory -Force $env:SPECTRA_CONFIG_DIR | Out-Null
$loaded = "Native plugin 'PX4' loaded"

function Install($setup, $dir) {
    # NSIS takes everything after /D=, spaces included, without quotes.
    $p = Start-Process -FilePath $setup -ArgumentList "/S /D=$dir" -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw "$setup exited with $($p.ExitCode)" }
}

# Runs a program until its log has $text, or for $seconds; returns the log.
function Run($exe, $text, $seconds) {
    $err = Join-Path $work "log.txt"
    $p = Start-Process -FilePath $exe -ArgumentList "`"$log`"" -PassThru `
        -RedirectStandardError $err -RedirectStandardOutput (Join-Path $work "out.txt")
    $said = ""
    for ($i = 0; $i -lt $seconds * 5 -and -not $p.HasExited -and -not $said.Contains($text); $i++) {
        Start-Sleep -Milliseconds 200
        $said = [string](Get-Content $err -Raw -ErrorAction SilentlyContinue)
    }
    $ended = $p.HasExited
    # spectra-px4 waits for the spectra it started.
    & taskkill /F /T /PID $p.Id 2>&1 | Out-Null
    $p.WaitForExit()
    Start-Sleep -Seconds 1
    $said = [string](Get-Content $err -Raw)
    Write-Host "--- $exe`n$said"
    if ($ended) { throw "$exe ended early (exit $($p.ExitCode))" }
    return $said
}

Install $Px4 $addon
$p = Start-Process -FilePath "$addon\bin\spectra-px4.exe" -ArgumentList "`"$log`"" -Wait -PassThru `
    -RedirectStandardError (Join-Path $work "alone.txt")
if ($p.ExitCode -ne 1 -or -not (Select-String -Quiet "Spectra is not installed" (Join-Path $work "alone.txt"))) {
    throw "spectra-px4 without Spectra: exit $($p.ExitCode), $(Get-Content (Join-Path $work 'alone.txt') -Raw)"
}
Install $Spectra $app

$opened = "Opened px4_fixture.ulg (ULog"
$said = Run "$app\bin\spectra.exe" $opened 60
if ($said.Contains($loaded)) { throw "spectra loaded the PX4 plugin unasked" }
if (-not $said.Contains("Native plugin 'PX4' not loaded: off")) { throw "spectra did not find the PX4 plugin" }
if (-not $said.Contains($opened)) { throw "spectra did not open the log" }

$said = Run "$addon\bin\spectra-px4.exe" $opened 60
if (-not $said.Contains($loaded)) { throw "spectra-px4 did not start Spectra with the PX4 plugin" }
if (-not $said.Contains($opened)) { throw "spectra-px4 did not open the log" }

# Switched on in the Plugins panel.
'{"enabled_native_plugins": ["PX4"]}' | Set-Content "$env:SPECTRA_CONFIG_DIR\settings.json"
$said = Run "$app\bin\spectra.exe" $opened 60
if (-not $said.Contains($loaded)) { throw "spectra did not load the PX4 plugin that is switched on" }

function Uninstall($dir) {
    Start-Process -FilePath "$dir\Uninstall.exe" -ArgumentList "/S" -Wait
    Start-Sleep -Seconds 5   # the NSIS uninstaller copies itself and returns early
    if (Test-Path "$dir\lib\spectra\plugins") { throw "the PX4 plugin is left after uninstall" }
}
function RegisteredFolder {
    $key = Get-ItemProperty "HKLM:\SOFTWARE\WOW6432Node\spectra-plot\Plugins" -ErrorAction SilentlyContinue
    if ($key) { return $key.PX4 }
}
# A newer version in another folder stays known when the old one goes.
Install $Px4 "$addon new"
Uninstall $addon
if ((RegisteredFolder) -ne "$addon new\lib\spectra\plugins") { throw "registered PX4 folder: '$(RegisteredFolder)'" }
Uninstall "$addon new"
if (RegisteredFolder) { throw "the PX4 plugin is left in the registry after uninstall" }
$said = Run "$app\bin\spectra.exe" $opened 60
if ($said.Contains("'PX4'")) { throw "spectra still knows the PX4 plugin after uninstall" }
Start-Process -FilePath "$app\Uninstall.exe" -ArgumentList "/S" -Wait
Write-Host "Spectra and the PX4 add-on together OK"
exit 0   # not what taskkill returned
