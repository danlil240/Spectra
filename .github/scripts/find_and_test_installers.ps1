# Run from the CPack build folder after building both NSIS installers, their
# archives and that of the C++ library: finds spectra-<ver>-win64.exe and .zip,
# spectra-px4-<ver>-win64.exe and .zip and spectra-dev-<ver>-win64.zip, checks
# each, and then Spectra with its add-on (needs a Vulkan driver).
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$main = Get-ChildItem -Filter "spectra-*-win64.exe" | Where-Object { $_.Name -match '^spectra-\d' } | Select-Object -First 1
$px4 = Get-ChildItem -Filter "spectra-px4-*-win64.exe" | Select-Object -First 1
if (-not $main) { throw "cpack produced no Spectra installer" }
$dev = Get-ChildItem -Filter "spectra-dev-*-win64.zip" | Select-Object -First 1
if (-not $px4) { throw "cpack produced no Spectra PX4 installer" }
if (-not $dev) { throw "cpack produced no archive of the C++ library" }
& "$here\test_windows_installer.ps1" -Installer $main.FullName -Flavor spectra
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$here\test_windows_installer.ps1" -Installer $px4.FullName -Flavor px4
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
# The programs are also in archives.
foreach ($installer in $main, $px4) {
    $zip = [IO.Path]::ChangeExtension($installer.FullName, ".zip")
    $dir = Join-Path $env:RUNNER_TEMP "unpacked"
    Expand-Archive -Path $zip -DestinationPath $dir
    & "$here\check_vc_runtime.ps1" -Folder (Join-Path $dir $installer.BaseName)
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
& "$here\test_windows_dev_package.ps1" -Archive $dev.FullName
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$here\test_windows_addon.ps1" -Spectra $main.FullName -Px4 $px4.FullName
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
