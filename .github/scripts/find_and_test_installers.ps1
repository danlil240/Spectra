# Run from the CPack build folder after building both NSIS installers:
# finds spectra-<ver>-win64.exe and spectra-px4-<ver>-win64.exe, checks each and
# then both together (needs a Vulkan driver).
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$main = Get-ChildItem -Filter "spectra-*-win64.exe" | Where-Object { $_.Name -match '^spectra-\d' } | Select-Object -First 1
$px4 = Get-ChildItem -Filter "spectra-px4-*-win64.exe" | Select-Object -First 1
if (-not $main) { throw "cpack produced no Spectra installer" }
if (-not $px4) { throw "cpack produced no Spectra PX4 installer" }
& "$here\test_windows_installer.ps1" -Installer $main.FullName -Flavor spectra
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$here\test_windows_installer.ps1" -Installer $px4.FullName -Flavor px4
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$here\test_windows_addon.ps1" -Spectra $main.FullName -Px4 $px4.FullName
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
