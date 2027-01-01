# Runs install.ps1, from a pipe as users do, against the real release: installs
# Spectra, starts it, updates it and removes it again. For a throw-away system with a
# Vulkan driver, in Windows PowerShell 5.1 or in PowerShell 7: it changes the PATH
# and the Start menu of the user who runs it. The argument is what must happen:
# install, or refuse on a system without Vulkan.
param([Parameter(Mandatory = $true)][ValidateSet('install', 'refuse')][string]$Want)
$ErrorActionPreference = 'Stop'
$script = Get-Content -Raw (Join-Path $PSScriptRoot 'install.ps1')
$app = "$env:LOCALAPPDATA\Programs\Spectra"
$link = "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\Spectra.lnk"
$entry = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\SpectraInstallScript'
$env:SPECTRA_NO_NATIVE_DIALOGS = '1'
$env:SPECTRA_NO_DAEMON_DISCOVERY = '1'
$env:SPECTRA_CONFIG_DIR = Join-Path ([IO.Path]::GetTempPath()) "spectra-smoke-$PID"

function Fail([string]$What) { throw "install.ps1 smoke test: $What" }
function Get-UserPath { (Get-Item 'HKCU:\Environment').GetValue('Path', '', 'DoNotExpandEnvironmentNames') }
function Assert-Works {
    foreach ($program in 'spectra', 'spectra-backend') {
        if ((Get-Command $program).Source -ne "$app\bin\$program.exe") { Fail "$program is another one" }
        & $program --version
        if ($LASTEXITCODE) { Fail "$program does not start" }
    }
    if (@((Get-UserPath).Split(';') -eq "$app\bin").Count -ne 1) { Fail 'PATH' }
    if (-not (Test-Path $link)) { Fail 'the Start menu' }
    if (-not (Test-Path $entry)) { Fail 'the installed apps' }
}

"PowerShell $($PSVersionTable.PSVersion)"
if (Test-Path $app) { Fail "$app is there already" }
$before = Get-UserPath

if ($Want -eq 'refuse') {
    $refused = ''
    try { $script | Invoke-Expression } catch { $refused = "$_" }
    $refused
    if ($refused -notmatch 'graphics driver with Vulkan') { Fail 'it did not refuse this system' }
    if ((Test-Path $app) -or (Test-Path $link) -or (Test-Path $entry) -or (Get-UserPath) -cne $before) { Fail 'it changed something' }
    'install.ps1 smoke test (refuse): OK'
    return
}

$script | Invoke-Expression
Assert-Works

# The app itself, as the Start menu has it. An update has to wait for its end.
Start-Process $link
Start-Sleep -Seconds 10
$running = @(Get-Process spectra -ErrorAction Ignore | Where-Object { $_.Path -eq "$app\bin\spectra.exe" })
if (-not $running) { Fail 'spectra ended early' }
$refused = ''
try { $script | Invoke-Expression } catch { $refused = "$_" }
$refused
if ($refused -notmatch 'is running') { Fail 'an update while Spectra runs' }
Get-Process spectra, spectra-backend, spectra-window -ErrorAction Ignore | Where-Object { $_.Path -like "$app\*" } | Stop-Process -Force
Start-Sleep -Seconds 1

$script | Invoke-Expression
Assert-Works

# As Settings > Apps does.
$program, $arguments = (Get-Item $entry).GetValue('QuietUninstallString').Substring(1) -split '" ', 2
$removal = Start-Process $program $arguments -Wait -PassThru -NoNewWindow
if ($removal.ExitCode) { Fail 'it cannot be removed' }
foreach ($left in $app, $link, $entry, 'HKCU:\Software\spectra-plot\Spectra') {
    if (Test-Path $left) { Fail "$left is still there" }
}
if ((Get-UserPath) -cne $before) { Fail "PATH was '$before' and is '$(Get-UserPath)'" }
'install.ps1 smoke test: OK'
