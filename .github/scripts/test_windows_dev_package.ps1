# Unpacks the archive of the C++ library, builds a C++ project that finds it with
# find_package() and runs the program.
#   usage: test_windows_dev_package.ps1 -Archive <path\to\spectra-dev-VERSION-win64.zip>
param([Parameter(Mandatory = $true)][string]$Archive)
$ErrorActionPreference = "Stop"

$work = Join-Path $env:RUNNER_TEMP "spectra-dev-test"
Expand-Archive -Path $Archive -DestinationPath $work
$package = Join-Path $work ([IO.Path]::GetFileNameWithoutExtension($Archive))
if (Get-ChildItem -Path $package -Recurse -Filter "*.exe") { throw "the programs do not belong into spectra-dev" }

$source = Join-Path $PSScriptRoot "..\..\tests\consumer"
$build = Join-Path $work "build"
cmake -S $source -B $build "-DCMAKE_BUILD_TYPE=Release" "-DCMAKE_PREFIX_PATH=$package" `
    "-DSPECTRA_CONSUMER_INSTALLED_PACKAGE=ON"
if ($LASTEXITCODE -ne 0) { throw "find_package(spectra) does not work with the archive" }
cmake --build $build --config Release
if ($LASTEXITCODE -ne 0) { throw "a program does not build against the archive" }

# Visual Studio puts the program into a folder per configuration.
$program = Get-ChildItem -Path $build -Recurse -Filter "consumer.exe" | Select-Object -First 1
& $program.FullName
if ($LASTEXITCODE -ne 0) { throw "the program exited with $LASTEXITCODE" }
Write-Host ("spectra-dev OK: {0:N1} MB" -f ((Get-Item $Archive).Length / 1e6))
