# packaging/install.ps1 without a network: Invoke-WebRequest is a stub that serves
# releases made here, and the registry keys, the Start menu and the folder of the
# system's libraries are temporary ones. The real thing runs in
# .github/workflows/install-script.yml.
#   usage: install_script_test.ps1 <path\to\install.ps1>
param([Parameter(Mandatory = $true)][string]$Script)
$ErrorActionPreference = 'Stop'
$Script = (Resolve-Path $Script).Path
$text = [IO.File]::ReadAllText($Script)

# The name has Hebrew and Chinese letters: no code page has both.
$root = Join-Path ([IO.Path]::GetTempPath()) ("spectra install's " + [char]0x5D3 + [char]0x4E2D + " $PID")
$key = "HKCU:\Software\SpectraInstallTest$PID"
$server = "$root\server"; $menu = "$root\menu"; $app = "$root\apps\Spectra"; $work = "$root\apps\.spectra-install-Spectra"
$entry = "$key\Software\Microsoft\Windows\CurrentVersion\Uninstall\SpectraInstallScript"
$appKey = "$key\Software\spectra-plot\Spectra"
$here = "-InstallDir '$($app.Replace("'", "''"))'"
$oldPath = $env:Path
$releases = 'https://github.com/danlil240/Spectra/releases'
$failures = 0

function Check([bool]$Ok, [string]$What) {
    if (-not $Ok) {
        $script:failures++
        Write-Host "FAIL [$case]: $What" -ForegroundColor Red
    }
}
function Get-Stored([string]$Key, [string]$Name) {
    if (Test-Path -LiteralPath $Key) { (Get-Item -LiteralPath $Key).GetValue($Name, $null, 'DoNotExpandEnvironmentNames') }
}

# The website of the releases. $hook runs before each download.
function global:Invoke-WebRequest {
    param($Uri, $OutFile, [switch]$UseBasicParsing)
    if ($global:SpectraTestHook) { & $global:SpectraTestHook $Uri }
    if (-not $Uri.StartsWith("$releases/")) { throw "unexpected address $Uri" }
    $file = "$server\" + $Uri.Substring($releases.Length + 1).Replace('/', '\')
    if (-not (Test-Path -LiteralPath $file)) { throw '404' }
    Copy-Item -LiteralPath $file -Destination $OutFile
}

# A program that shows its version, runs on (wait), or does not start (broken), and
# has the names of the libraries in it.
function New-Program([string]$Version, [string]$File) {
    $source = "$root\program.cs"
    [IO.File]::WriteAllText($source, @"
class P {
    static int Main(string[] a) {
        if ("$Version" == "6.6.6") return 3;
        if (a.Length > 0 && a[0] == "--version") System.Console.WriteLine("spectra $Version");
        else if (a.Length > 0) System.Threading.Thread.Sleep(60000);
        else System.IO.File.WriteAllText(System.Environment.GetEnvironmentVariable("SPECTRA_TEST_STARTED"), System.Environment.CurrentDirectory);
        return 0;
    }
}
"@)
    & "$env:windir\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /nowarn:162 "/out:$root\program.exe" $source
    if ($LASTEXITCODE) { throw 'csc failed' }
    $bytes = [IO.File]::ReadAllBytes("$root\program.exe") + [Text.Encoding]::ASCII.GetBytes("`0VCRUNTIME140_1.dll`0MSVCP140.dll`0vulkan-1.dll`0")
    [IO.File]::WriteAllBytes($File, $bytes)
}

# A release on the server; the newest one is the last that was made.
function New-Release([string]$Version) {
    $name = "spectra-$Version-win64"
    $bin = "$root\make-$Version\$name\bin"
    $dir = "$server\download\v$Version"
    New-Item -ItemType Directory -Force $bin, $dir, "$server\latest\download" | Out-Null
    New-Program $Version "$bin\spectra.exe"
    Copy-Item "$bin\spectra.exe" "$bin\spectra-backend.exe"
    Copy-Item "$bin\spectra.exe" "$bin\spectra-window.exe"
    [IO.File]::WriteAllText("$root\make-$Version\$name\only-in-$Version", '')
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory("$root\make-$Version", "$dir\$name.zip")
    # Not Get-FileHash: 5.1 does not find it when PowerShell 7 started it, as in CI.
    $sha = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes("$dir\$name.zip"))).Replace('-', '').ToLowerInvariant()
    $no = '0' * 64
    Set-Content -LiteralPath "$dir\SHA256SUMS" -Encoding ASCII "$no  spectra-$Version-win64.exe", "$no  spectra-dev-$Version-win64.zip",
    "$no  spectra-px4-$Version-win64.zip", "$sha  $name.zip", "$no  spectra-$Version-win64.zip.asc"
    Copy-Item -LiteralPath "$dir\SHA256SUMS" "$server\latest\download\SHA256SUMS" -Force
}

# Runs the script as the README says, with the options as they are typed. Returns its
# error, or ''. Its output is in $out.
function Invoke-Script([string]$Options) {
    try {
        $script:out = & ([scriptblock]::Create("& ([scriptblock]::Create(`$text)) $Options 3>&1 6>&1")) | Out-String
        ''
    } catch {
        $script:out = ''
        "$_"
    }
}
function Check-Works([string]$Options, [string]$What) {
    $problem = Invoke-Script $Options
    Check ($problem -eq '') "$What $problem"
}
# The program works, and everything that points to it is there.
function Check-Installed([string]$Version) {
    $exe = "$app\bin\spectra.exe"
    Check ((Test-Path -LiteralPath $exe) -and (& $exe --version) -eq "spectra $Version") "spectra $Version is installed"
    Check (Test-Path -LiteralPath "$app\only-in-$Version") 'its files are those of the version'
    Check (@(Get-ChildItem -LiteralPath $app -Filter 'only-in-*').Count -eq 1) 'no files of another version'
    Check ((Get-Stored $entry 'DisplayVersion') -eq $Version) 'the version in the installed apps'
    Check ((Get-Stored $entry 'InstallLocation') -eq $app) 'the folder in the installed apps'
    Check ((Get-Stored $appKey '') -eq $app) 'the folder for the PX4 add-on'
    Check (Test-Path -LiteralPath "$menu\Spectra.lnk") 'the Start menu entry'
    Check (@((Get-Stored "$key\Environment" 'Path').Split(';') -eq "$app\bin").Count -eq 1) 'one entry in the stored PATH'
    Check (@($env:Path.Split(';') -eq "$app\bin").Count -eq 1) 'one entry in the PATH of this PowerShell'
    Check-NoLeftovers
}
function Check-NoLeftovers {
    $left = @(Get-ChildItem -LiteralPath "$root\apps" -Force -ErrorAction Ignore | Where-Object { $_.FullName -ne $app })
    Check (-not $left) "nothing left beside the app: $left"
}
function Check-Gone {
    Check (-not (Test-Path -LiteralPath $app)) 'the app is gone'
    Check (-not (Test-Path -LiteralPath $entry)) 'the entry in the installed apps is gone'
    Check (-not (Test-Path -LiteralPath "$key\Software\spectra-plot")) 'the key for the PX4 add-on is gone'
    Check (-not (Test-Path -LiteralPath "$menu\Spectra.lnk")) 'the Start menu entry is gone'
    Check ((Get-Stored "$key\Environment" 'Path') -ceq $userPath) "the stored PATH is as before: $(Get-Stored "$key\Environment" 'Path')"
    Check ($env:Path -ceq $startPath) 'the PATH of this PowerShell is as before'
    Check-NoLeftovers
}
# A clean user.
function Reset([string]$Name) {
    $script:case = $Name
    $global:SpectraTestHook = $null
    if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse }
    foreach ($dir in "$root\apps", $menu) { if (Test-Path -LiteralPath $dir) { [IO.Directory]::Delete($dir, $true) } }
    New-Item -Path "$key\Environment" -Force | Out-Null
    New-ItemProperty -LiteralPath "$key\Environment" -Name Path -Value $userPath -PropertyType ExpandString | Out-Null
    $env:Path = $startPath
}

$userPath = '%USERPROFILE%\bin;C:\Some Tool;;C:\Last;'
$startPath = "$env:windir\System32;$env:windir"
$env:SPECTRA_INSTALL_REGISTRY = $key
$env:SPECTRA_INSTALL_MENU = $menu
$env:SPECTRA_INSTALL_SYSTEM = "$root\system"
$env:SPECTRA_TEST_STARTED = "$root\started"
try {
    New-Item -ItemType Directory $root, "$root\system", $server | Out-Null
    foreach ($dll in 'vcruntime140_1.dll', 'msvcp140.dll', 'vulkan-1.dll') { [IO.File]::WriteAllText("$root\system\$dll", '') }
    New-Release 6.6.6
    New-Release 1.0.0
    New-Release 1.1.0

    $case = 'text of the script'
    Check (-not ($text -cmatch '[^\x00-\x7F]')) 'plain ASCII, without a byte order mark'
    Check (-not ($text -match '(?m)^\s*exit\b')) 'no exit: it would close the PowerShell of the user'
    foreach ($part in 0.3, 0.6, 0.99) {
        $errors = $null
        [void][Management.Automation.Language.Parser]::ParseInput($text.Substring(0, [int]($text.Length * $part)), [ref]$null, [ref]$errors)
        Check ($errors.Count -gt 0) "half a download ($part) does nothing"
    }

    Reset 'install, update, remove'
    Check-Works "$here -Version v1.0.0" 'installs 1.0.0'
    Check-Installed 1.0.0
    Check ($out -match 'with: spectra\s') "says how to start it: $out"
    Check ((Get-Item -LiteralPath "$key\Environment").GetValueKind('Path') -eq 'ExpandString') 'PATH keeps its kind'
    Check ((Get-Stored "$key\Environment" 'Path').StartsWith('%USERPROFILE%\bin;C:\Some Tool;;C:\Last;')) 'PATH keeps its entries'
    Check-Works '' 'updates where it is installed, without -InstallDir'
    Check-Installed 1.1.0
    Check-Works $here.Replace('\apps\Spectra', '\menu\..\apps\Spectra\') 'the same folder under another name'
    Check-Installed 1.1.0
    Start-Process "$menu\Spectra.lnk"
    for ($i = 0; $i -lt 50 -and -not (Test-Path -LiteralPath "$root\started"); $i++) { Start-Sleep -Milliseconds 100 }
    Start-Sleep -Milliseconds 200
    Check ((Test-Path -LiteralPath "$root\started") -and [IO.File]::ReadAllText("$root\started") -eq $env:USERPROFILE) 'the Start menu entry starts it, in the home folder'
    Check ((Invoke-Script $here.Replace('\apps\Spectra', '\apps\Other')) -match 'is installed in') 'not a second copy'
    Check-Installed 1.1.0
    Check-Works '-Uninstall' 'removes it'
    Check-Gone
    Check ((Invoke-Script "$here -Uninstall") -match 'Found no Spectra') 'nothing to remove'

    Reset 'from the pipe, and removed in Settings'
    New-Item -Path $entry -Force | Out-Null
    New-ItemProperty -LiteralPath $entry -Name InstallLocation -Value $app | Out-Null
    $version = 'of the user'
    $text | Invoke-Expression 6>$null
    Check ($version -eq 'of the user' -and -not (Test-Path Variable:\usage) -and -not (Test-Path Function:\Install-App)) 'it leaves nothing in the PowerShell of the user'
    Check-Installed 1.1.0
    # As Windows starts it, in a process of its own.
    foreach ($name in 'QuietUninstallString', 'UninstallString') {
        $command = Get-Stored $entry $name
        $program, $arguments = $command.Substring(1) -split '" ', 2
        $line = New-Object Diagnostics.ProcessStartInfo $program, $arguments
        $line.UseShellExecute = $false
        $line.CreateNoWindow = $true
        $process = [Diagnostics.Process]::Start($line)
        $ended = $process.WaitForExit(30000)
        Check ($ended -and $process.ExitCode -eq 0) "$name ends well"
        if (-not $ended) { $process.Kill() }
        $env:Path = $startPath
        Check-Gone
        Check-Works $here 'installs again'
    }

    Reset 'refused downloads'
    Check ((Invoke-Script "$here -Version 9.9.9") -match 'Cannot download .*v9\.9\.9/SHA256SUMS') 'no such version'
    Check-Gone
    Check ((Invoke-Script "$here -Version ../1") -match 'not a version') 'a bad version'
    Check ((Invoke-Script "$here -Version 6.6.6") -match 'does not start') 'a program that does not start'
    Check-Gone
    Check-Works "$here -Version 1.0.0" 'installs 1.0.0'
    $zip = "$server\download\v1.1.0\spectra-1.1.0-win64.zip"
    $good = [IO.File]::ReadAllBytes($zip)
    [IO.File]::WriteAllBytes($zip, $good + [byte[]](0, 0))
    Check ((Invoke-Script $here) -match 'is damaged') 'a damaged download'
    [IO.File]::WriteAllBytes($zip, $good)
    Check-Installed 1.0.0

    foreach ($dll in @(@('vulkan-1.dll', 'graphics driver'), @('vcruntime140_1.dll', 'winget install .*VCRedist'))) {
        Reset "without $($dll[0])"
        Rename-Item -LiteralPath "$root\system\$($dll[0])" 'away'
        Check ((Invoke-Script $here) -match $dll[1]) 'says what is missing'
        Check-Gone
        Rename-Item -LiteralPath "$root\system\away" $dll[0]
    }

    Reset 'Spectra is running'
    Check-Works "$here -Version 1.0.0" 'installs 1.0.0'
    $process = Start-Process "$app\bin\spectra-backend.exe" wait -PassThru -WindowStyle Hidden
    try {
        Check ((Invoke-Script $here) -match 'is running \(spectra-backend\).*Stop-Process') 'no update'
        Check-Installed 1.0.0
        Check ((Invoke-Script "$here -Uninstall") -match 'is running') 'not removed'
        Check-Installed 1.0.0
    } finally {
        $process.Kill()
        $process.WaitForExit()
    }
    # Started while the new version is downloaded.
    $global:SpectraTestHook = { param($uri) if ($uri -like '*.zip') { $global:SpectraTestProcess = Start-Process "$app\bin\spectra.exe" wait -PassThru -WindowStyle Hidden } }
    Check ((Invoke-Script $here) -match 'is running \(spectra\)') 'no update when it was started meanwhile'
    $global:SpectraTestProcess.Kill()
    $global:SpectraTestProcess.WaitForExit()
    $global:SpectraTestHook = $null
    Check-Works "$here -Version 1.0.0" 'works again'
    Check-Installed 1.0.0

    Reset 'two runs at once'
    Check-Works "$here -Version 1.0.0" 'installs 1.0.0'
    $global:SpectraTestHook = { $global:SpectraTestHook = $null; $global:SpectraTestSecond = Invoke-Script "$here -Uninstall" }
    Check-Works $here 'the first one works'
    Check ($global:SpectraTestSecond -match 'another installation is running') "the second one stops: $global:SpectraTestSecond"
    Check-Installed 1.1.0
    # While the app is moved away, and for another folder: what Windows knows is the same.
    $other = $here.Replace('\apps\Spectra', '\apps\Other')
    $whole = $text
    $text = $text.Replace('        Move-Folder $new $app', '        & $global:SpectraTestHook; Move-Folder $new $app')
    Check ($text -ne $whole) 'the place for it is there'
    $global:SpectraTestHook = { if (-not (Test-Path -LiteralPath $app)) { $global:SpectraTestHook = { }; $global:SpectraTestSecond = Invoke-Script $other } }
    Check-Works $here 'the first one works'
    $text = $whole
    Check ($global:SpectraTestSecond -match 'another installation is running') "the second one stops: $global:SpectraTestSecond"
    Check-Installed 1.1.0

    Reset 'into another folder, when the first one was deleted'
    Check-Works $here 'installs'
    [IO.Directory]::Delete($app, $true)
    $app = "$root\apps\Other"
    Check-Works $other 'installs elsewhere'
    Check-Installed 1.1.0
    Check ((Get-Stored "$key\Environment" 'Path') -notlike '*\apps\Spectra\bin*') 'the old folder is not in PATH any more'
    Check-Works '-Uninstall' 'removes it'
    Check-Gone
    $app = "$root\apps\Spectra"

    Reset 'the Start menu entry is interrupted'
    $text = $text.Replace('        $shortcut.Save()', "        throw 'interrupted'")
    Check ($text -ne $whole) 'the place for it is there'
    Check-Works $here 'installs'
    Check (-not (Test-Path -LiteralPath "$menu\Spectra.lnk")) 'no half entry'
    $text = $whole
    Check-Works $here 'updates'
    Check-Installed 1.1.0

    Reset 'killed between the two renames'
    Check-Works "$here -Version 1.0.0" 'installs 1.0.0'
    New-Item -ItemType Directory $work | Out-Null
    [IO.File]::WriteAllText("$work\.spectra-install", '')
    [IO.Directory]::Move($app, "$work\old")
    Check ((Invoke-Script "$here -Version 9.9.9") -match 'Cannot download') 'the next run fails'
    Check-Installed 1.0.0

    Reset 'killed while it was removed'
    Check-Works $here 'installs'
    New-Item -ItemType Directory $work | Out-Null
    [IO.File]::WriteAllText("$work\.spectra-install", '')
    [IO.Directory]::Move($app, "$work\removed")
    Check-Works '-Uninstall' 'the next run removes the rest'
    Check-Gone

    Reset 'things of the user'
    New-Item -ItemType Directory $app, $menu | Out-Null
    [IO.File]::WriteAllText("$app\mine.txt", 'mine')
    Check ((Invoke-Script $here) -match 'not from this script') 'a folder with files is refused'
    Check ((Invoke-Script "$here -Uninstall") -match 'Found no Spectra') 'and not removed'
    Check ([IO.File]::ReadAllText("$app\mine.txt") -eq 'mine') 'and stays'
    Remove-Item -LiteralPath "$app\mine.txt"
    $shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut("$env:TEMP\spectra-test-$PID.lnk")
    $shortcut.TargetPath = "$env:windir\explorer.exe"
    $shortcut.Save()
    Move-Item "$env:TEMP\spectra-test-$PID.lnk" "$menu\Spectra.lnk"
    $before = [Convert]::ToBase64String([IO.File]::ReadAllBytes("$menu\Spectra.lnk"))
    # Of the .exe installer.
    New-Item -ItemType Directory "$root\nsis\bin" | Out-Null
    [IO.File]::WriteAllText("$root\nsis\bin\spectra.exe", '')
    New-Item -Path $appKey -Force | Out-Null
    Set-Item -LiteralPath $appKey "$root\nsis"
    Check-Works $here 'an empty folder is fine'
    Check ($out -match 'Spectra.lnk is not from this script') 'says that the Start menu entry stays'
    Check ($out -match 'another Spectra, from its .exe installer') 'says that there is another Spectra'
    Check ((Get-Stored $appKey '') -eq "$root\nsis") 'the key of the .exe installer stays'
    Check-Works "$here -Uninstall" 'removes it'
    Check (-not (Test-Path -LiteralPath $app)) 'the app is gone'
    Check ((Get-Stored $appKey '') -eq "$root\nsis") 'the key of the .exe installer stays after that'
    Check ([Convert]::ToBase64String([IO.File]::ReadAllBytes("$menu\Spectra.lnk")) -eq $before) 'the Start menu entry stays'

    Reset 'a folder of the user with the name of our work folder'
    New-Item -ItemType Directory $work | Out-Null
    [IO.File]::WriteAllText("$work\mine.txt", 'mine')
    Check ((Invoke-Script $here) -match 'not from this script') 'refused'
    Check ((Invoke-Script "$here -Uninstall") -match 'Found no Spectra|not from this script') 'nothing to remove'
    Check ((Test-Path -LiteralPath "$work\mine.txt") -and -not (Test-Path -LiteralPath $app)) 'the file stays, and nothing is installed'
    [IO.File]::Delete("$work\mine.txt")
    Check-Works $here 'an empty one is fine'
    Check-Installed 1.1.0

    Reset 'the folder was in PATH before'
    $mine = "C:\First;$app\bin\;C:\Last"
    Set-ItemProperty -LiteralPath "$key\Environment" -Name Path -Value $mine -Type ExpandString
    Check-Works $here 'installs'
    Check ((Get-Stored "$key\Environment" 'Path') -ceq $mine) 'PATH stays as it is'
    Check-Works $here 'updates'
    Check-Works '-Uninstall' 'removes it'
    Check ((Get-Stored "$key\Environment" 'Path') -ceq $mine) 'PATH still has the entry of the user'

    Reset 'removed from another folder than it is in'
    $mine = "C:\First;$root\apps\Other\bin;C:\Last"
    Set-ItemProperty -LiteralPath "$key\Environment" -Name Path -Value $mine -Type ExpandString
    Check-Works $here 'installs'
    Check ((Invoke-Script "$other -Uninstall") -match 'is installed in') 'refused'
    Check-Installed 1.1.0
    Check ((Get-Stored "$key\Environment" 'Path') -ceq "$mine;$app\bin") 'PATH stays as it is'

    Reset 'another program makes the folder meanwhile'
    $whole = $text
    $text = $text.Replace('        Move-Folder $new $app', '        & $global:SpectraTestMove; Move-Folder $new $app')
    Check ($text -ne $whole) 'the place for it is there'
    $meanwhile = { if (-not (Test-Path -LiteralPath $app)) { New-Item -ItemType Directory $app | Out-Null; [IO.File]::WriteAllText("$app\mine.txt", 'mine') } }
    $global:SpectraTestMove = $meanwhile
    Check ((Invoke-Script $here) -match 'Cannot move') 'the first installation fails'
    Check (Test-Path -LiteralPath "$app\mine.txt") 'its file stays'
    Check (-not (Test-Path -LiteralPath $entry)) 'nothing is installed'
    Check-NoLeftovers
    [IO.Directory]::Delete($app, $true)
    $global:SpectraTestMove = $null
    $text = $whole
    Check-Works "$here -Version 1.0.0" 'installs 1.0.0'
    $text = $whole.Replace('        Move-Folder $new $app', '        & $global:SpectraTestMove; Move-Folder $new $app')
    $global:SpectraTestMove = $meanwhile
    Check ((Invoke-Script $here) -match 'Cannot move') 'the update fails'
    $global:SpectraTestMove = $null
    $text = $whole
    Check (Test-Path -LiteralPath "$app\mine.txt") 'its file stays after that too'
    Check (Test-Path -LiteralPath "$work\old\only-in-1.0.0") 'the old version is kept'
    [IO.Directory]::Delete($app, $true)
    Check ((Invoke-Script "$here -Version 9.9.9") -match 'Cannot download') 'the next run fails'
    Check-Installed 1.0.0

    Reset 'no PATH, and a Start menu that cannot be written'
    Remove-Item -LiteralPath "$key\Environment" -Recurse
    [IO.File]::WriteAllText($menu, 'a file')
    Check-Works $here 'installs'
    Check ($out -match 'Cannot add Spectra to the Start menu') 'with a warning'
    Check ((Get-Stored "$key\Environment" 'Path') -eq "$app\bin") 'PATH is only ours'
    Remove-Item -LiteralPath $menu

    Reset 'the first installation is interrupted'
    # A stub for the last step: what Ctrl+C does there.
    $broken = $text.Replace('        $state.Undo = $false', "        throw 'interrupted'")
    Check ($broken -ne $text) 'the place for it is there'
    $whole = $text
    $text = $broken
    Check ((Invoke-Script $here) -match 'interrupted') 'it ends'
    $text = $whole
    Check-Gone
} finally {
    $env:Path = $oldPath
    Remove-Item -LiteralPath Function:\Invoke-WebRequest
    Remove-Item Env:\SPECTRA_INSTALL_REGISTRY, Env:\SPECTRA_INSTALL_MENU, Env:\SPECTRA_INSTALL_SYSTEM, Env:\SPECTRA_TEST_STARTED
    if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse }
    if (Test-Path -LiteralPath $root) { [IO.Directory]::Delete($root, $true) }
}
if ($failures) {
    Write-Host "install.ps1: $failures checks failed"
    exit 1
}
Write-Host "install.ps1: OK (PowerShell $($PSVersionTable.PSVersion))"
