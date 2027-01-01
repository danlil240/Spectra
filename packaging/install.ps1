# Installs or updates the Spectra app on Windows:
#
#   irm https://danlil240.github.io/Spectra/install.ps1 | iex
#
# The files of the release's .zip go into %LOCALAPPDATA%\Programs\Spectra, for this
# user only and without administrator rights. They are checked against the SHA256SUMS
# of the release. See $usage for the options.
#
# The website serves this file (.github/workflows/deploy-pages.yml). It runs inside
# the user's own PowerShell, so it never calls exit, and all of it is in one block:
# half a download does nothing, and no variable stays behind. It must work in Windows
# PowerShell 5.1, and be plain ASCII, which 5.1 reads the same from a pipe and a file.

& {
    param([string]$InstallDir, [string]$Version, [switch]$Uninstall, [switch]$Help)

    Set-StrictMode -Version 2
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'   # In 5.1 the progress bar makes downloads very slow.

    $usage = @'
Installs or updates the Spectra app.

  irm https://danlil240.github.io/Spectra/install.ps1 | iex
  & ([scriptblock]::Create((irm https://danlil240.github.io/Spectra/install.ps1))) [options]

  -InstallDir DIR   install into DIR instead of %LOCALAPPDATA%\Programs\Spectra
  -Version X        install version X (0.9.1 or newer)
  -Uninstall        remove what this script installed; your settings stay
  -Help             show this text
'@

    $releases = 'https://github.com/danlil240/Spectra/releases'
    $marker = '.installed-by-install-ps1'
    $workMarker = '.spectra-install'
    $programs = 'spectra', 'spectra-backend', 'spectra-window'
    $thisScript = $MyInvocation.MyCommand.ScriptBlock.ToString()

    # Other places are for the tests.
    $registry = if ($env:SPECTRA_INSTALL_REGISTRY) { $env:SPECTRA_INSTALL_REGISTRY } else { 'HKCU:' }
    $menu = if ($env:SPECTRA_INSTALL_MENU) { $env:SPECTRA_INSTALL_MENU } else { [Environment]::GetFolderPath('Programs') }
    $system = if ($env:SPECTRA_INSTALL_SYSTEM) { $env:SPECTRA_INSTALL_SYSTEM }
    # A 32-bit PowerShell sees other files under System32.
    elseif ([Environment]::Is64BitProcess) { "$env:windir\System32" } else { "$env:windir\Sysnative" }

    # In the list of installed apps. Not the key of the .exe installer, which would
    # take ours for an older version of its own.
    $entry = "$registry\Software\Microsoft\Windows\CurrentVersion\Uninstall\SpectraInstallScript"
    # Here the .exe installer writes its folder, and the PX4 add-on looks for Spectra.
    $appKey = "$registry\Software\spectra-plot\Spectra"

    # The value NAME of a registry key as it is stored, or nothing. '' is the default value.
    function Get-Value([string]$Key, [string]$Name) {
        if (Test-Path -LiteralPath $Key) {
            (Get-Item -LiteralPath $Key).GetValue($Name, $null, 'DoNotExpandEnvironmentNames')
        }
    }

    function Test-SamePath($A, $B) {
        "$A".TrimEnd('\') -ieq "$B".TrimEnd('\')
    }

    function Get-File([string]$Url, [string]$File) {
        for ($try = 1; ; $try++) {
            try {
                Invoke-WebRequest -Uri $Url -OutFile $File -UseBasicParsing
                return
            } catch {
                if ($try -ge 3) { throw "Cannot download $Url. Is there such a version, and a connection? ($($_.Exception.Message))" }
                Start-Sleep -Seconds 1
            }
        }
    }

    # A virus scanner may still hold files that are new.
    function Move-Folder([string]$From, [string]$To) {
        for ($try = 1; ; $try++) {
            try {
                [IO.Directory]::Move($From, $To)
                return
            } catch {
                if ($try -ge 10) { throw "Cannot move $From. Does a program or a terminal use it? ($($_.Exception.Message))" }
                Start-Sleep -Milliseconds 300
            }
        }
    }

    # Windows would let us move the folder of a running program, but not delete it.
    function Assert-NotRunning {
        # Path is read once: after that the program may end, and has none any more.
        $running = @(Get-Process -Name $programs -ErrorAction Ignore | Where-Object {
                $path = "$($_.Path)"
                $path.StartsWith("$app\", 'OrdinalIgnoreCase') -or $path.StartsWith("$work\", 'OrdinalIgnoreCase')
            } | ForEach-Object { $_.ProcessName } | Sort-Object -Unique)
        if (-not $running) { return }
        $message = "Spectra is running ($($running -join ', ')). Close it, then run this again. Nothing was changed."
        if ($running -contains 'spectra-backend') {
            $message += ' spectra-backend has no window; this ends it: Stop-Process -Name spectra-backend'
        }
        throw $message
    }

    # The folder for the download, next to the app, so that moving it there is one rename.
    function New-WorkFolder {
        New-Item -ItemType Directory -Force -Path $work | Out-Null
        [IO.File]::WriteAllText("$work\$workMarker", '')
    }

    # Puts right what an interrupted run left, also one that was killed. Leaves a folder
    # alone that is not ours.
    function Repair-Folders {
        if (-not (Test-Path -LiteralPath "$work\$workMarker")) { return }
        if (Test-Path -LiteralPath "$work\old") {
            if (-not (Test-Path -LiteralPath $app)) {
                Move-Folder "$work\old" $app
            } elseif (-not (Test-Path -LiteralPath "$app\$marker")) {
                Write-Warning "Another program made $app. The Spectra that was there is now in $work\old; move $app away and run this again."
                return
            }
        }
        try {
            # The marker last: if something cannot be deleted, the next run knows the folder.
            foreach ($item in @(Get-ChildItem -LiteralPath $work -Force | Where-Object { $_.Name -ne $workMarker })) {
                if ($item -is [IO.DirectoryInfo]) { [IO.Directory]::Delete($item.FullName, $true) } else { [IO.File]::Delete($item.FullName) }
            }
            [IO.Directory]::Delete($work, $true)
        } catch {
            Write-Warning "Cannot delete all of $work. The next run of this script tries again."
        }
    }

    # --- What makes Windows know the app ---------------------------------------------

    # The path that a shortcut starts, or ''.
    function Get-ShortcutTarget([string]$Link) {
        try {
            (New-Object -ComObject Shell.Application).NameSpace((Split-Path $Link)).ParseName((Split-Path $Link -Leaf)).GetLink.Path
        } catch { '' }
    }

    function Add-Shortcut {
        $link = "$menu\Spectra.lnk"
        if ((Test-Path -LiteralPath $link) -and -not (Test-SamePath (Get-ShortcutTarget $link) "$app\bin\spectra.exe")) {
            Write-Warning "$link is not from this script, so it stays as it is."
            return
        }
        # An empty shortcut (its header), which Shell.Application then fills in. The
        # usual WScript.Shell fails for a path that the system's code page does not
        # have, such as a user name in another script.
        $header = New-Object byte[] 76
        $header[0] = 76
        ([Guid]'00021401-0000-0000-C000-000000000046').ToByteArray().CopyTo($header, 4)
        [IO.File]::WriteAllBytes("$work\Spectra.lnk", $header)
        $shortcut = (New-Object -ComObject Shell.Application).NameSpace($work).ParseName('Spectra.lnk').GetLink
        $shortcut.Path = "$app\bin\spectra.exe"
        # Not the folder of the app: an update would delete what the user saves there.
        $shortcut.WorkingDirectory = '%USERPROFILE%'
        $shortcut.Save()
        New-Item -ItemType Directory -Force -Path $menu | Out-Null
        Copy-Item -LiteralPath "$work\Spectra.lnk" -Destination $link -Force
    }

    # Changes the user's PATH in the registry, where entries such as %USERPROFILE%\bin
    # must stay as they are, and in this PowerShell. PathAdded in the list of installed
    # apps says that the entry is ours, and not one that the user had before.
    function Set-UserPath([string]$Dir, [bool]$Wanted) {
        $key = "$registry\Environment"
        $stored = Get-Value $key 'Path'
        $old = "$stored"
        $others = @($old.Split(';') | Where-Object { -not (Test-SamePath $_ $Dir) }) -join ';'
        $new = $old
        if (-not $Wanted) {
            if (-not (Get-Value $entry 'PathAdded')) { return }
            $new = $others
        } elseif ($others -eq $old) {
            New-ItemProperty -LiteralPath $entry -Name PathAdded -Value 1 -PropertyType DWord -Force | Out-Null
            $new = if ($old -match ';$') { "$old$Dir;" } elseif ($old) { "$old;$Dir" } else { $Dir }
        }
        if ($new -cne $old) {
            $kind = if ($null -ne $stored) { (Get-Item -LiteralPath $key).GetValueKind('Path') } else { 'ExpandString' }
            if (-not (Test-Path -LiteralPath $key)) { New-Item -Path $key -Force | Out-Null }
            New-ItemProperty -LiteralPath $key -Name Path -Value $new -PropertyType $kind -Force | Out-Null
            # .NET tells the other programs, here about a variable that does not exist.
            if ($registry -eq 'HKCU:') { [Environment]::SetEnvironmentVariable('SPECTRA_INSTALL_NOTIFY', $null, 'User') }
        }
        $session = @($env:Path.Split(';') | Where-Object { -not (Test-SamePath $_ $Dir) }) -join ';'
        if (-not $Wanted) { $env:Path = $session }
        elseif ($session -eq $env:Path) { $env:Path = "$session;$Dir" }
    }

    function Add-AppEntry([string]$NewVersion) {
        if (-not (Test-Path -LiteralPath $entry)) { New-Item -Path $entry -Force | Out-Null }
        $file = "$app\uninstall.ps1"
        $powershell = "`"$env:windir\System32\WindowsPowerShell\v1.0\powershell.exe`" -NoProfile -ExecutionPolicy Bypass"
        # Its window closes at the end, so an error waits for the user.
        $command = "try { & '$($file.Replace("'", "''"))' -Uninstall } catch { Write-Host `$_ -ForegroundColor Red; Read-Host 'Press Enter to close' }"
        $size = (Get-ChildItem -LiteralPath $app -Recurse -File | Measure-Object -Property Length -Sum).Sum
        # The folder first: with it a run that is killed here can be finished.
        $values = [ordered]@{
            InstallLocation      = $app
            DisplayName          = 'Spectra'
            DisplayVersion       = $NewVersion
            Publisher            = 'spectra-plot'
            DisplayIcon          = "$app\bin\spectra.exe"
            URLInfoAbout         = 'https://github.com/danlil240/Spectra'
            UninstallString      = "$powershell -Command `"$command`""
            QuietUninstallString = "$powershell -File `"$file`" -Uninstall"
        }
        foreach ($name in $values.Keys) {
            New-ItemProperty -LiteralPath $entry -Name $name -Value $values[$name] -PropertyType String -Force | Out-Null
        }
        $numbers = @{ NoModify = 1; NoRepair = 1; EstimatedSize = [int]($size / 1KB) }
        foreach ($name in $numbers.Keys) {
            New-ItemProperty -LiteralPath $entry -Name $name -Value $numbers[$name] -PropertyType DWord -Force | Out-Null
        }
    }

    # For the PX4 add-on, unless Spectra's own installer wrote it.
    function Add-AppKey {
        $other = Get-Value $appKey ''
        if ($other -and -not (Test-SamePath $other $app) -and (Test-Path -LiteralPath "$other\bin\spectra.exe")) { return }
        if (-not (Test-Path -LiteralPath $appKey)) { New-Item -Path $appKey -Force | Out-Null }
        Set-Item -LiteralPath $appKey -Value $app
    }

    # Spectra works without each of these, so a problem with one is only a warning.
    function Invoke-Steps($Steps) {
        foreach ($step in $Steps.Keys) {
            try { & $Steps[$step] } catch { Write-Warning "Cannot $step. ($($_.Exception.Message))" }
        }
    }

    function Register-App([string]$NewVersion) {
        Invoke-Steps ([ordered]@{
                'add Spectra to the installed apps' = { Add-AppEntry $NewVersion }
                'add Spectra to the Start menu'     = { Add-Shortcut }
                'add Spectra to PATH'               = { Set-UserPath "$app\bin" $true }
                'tell the PX4 add-on about Spectra' = { Add-AppKey }
            })
    }

    # Removes what points to the app in DIR, and nothing else.
    function Unregister-App([string]$Dir) {
        Invoke-Steps ([ordered]@{
                'remove Spectra from the Start menu'     = {
                    $link = "$menu\Spectra.lnk"
                    if ((Test-Path -LiteralPath $link) -and (Test-SamePath (Get-ShortcutTarget $link) "$Dir\bin\spectra.exe")) {
                        Remove-Item -LiteralPath $link -Force
                    }
                }
                'remove Spectra from PATH'               = { Set-UserPath "$Dir\bin" $false }
                'remove the note for the PX4 add-on'     = {
                    if ((Get-Value $appKey '') -and (Test-SamePath (Get-Value $appKey '') $Dir)) {
                        $parentKey = Split-Path $appKey
                        $item = (Get-Item -LiteralPath $parentKey).OpenSubKey('Spectra', $true)
                        $item.DeleteValue('', $false)
                        $item.Dispose()
                        foreach ($key in $appKey, $parentKey) {
                            $item = Get-Item -LiteralPath $key
                            if ($item.ValueCount + $item.SubKeyCount -eq 0) { Remove-Item -LiteralPath $key }
                        }
                    }
                }
                # The last one: with it a run that was killed can be finished.
                'remove Spectra from the installed apps' = {
                    if (Test-SamePath (Get-Value $entry 'InstallLocation') $Dir) { Remove-Item -LiteralPath $entry -Recurse }
                }
            })
    }

    # --- Install ---------------------------------------------------------------------

    # Stops when spectra.exe needs a library that this PC does not have. Windows would
    # only show a message box with the name of the file.
    function Assert-Libraries([string]$Bin) {
        $text = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes("$Bin\spectra.exe"))
        $missing = @([regex]::Matches($text, '(?i)\b(vulkan-1|msvcp140\w*|vcruntime140\w*)\.dll') |
                ForEach-Object { $_.Value.ToLowerInvariant() } | Sort-Object -Unique |
                Where-Object { -not (Test-Path -LiteralPath "$Bin\$_") -and -not (Test-Path -LiteralPath "$system\$_") })
        if ($missing -contains 'vulkan-1.dll') {
            throw 'Spectra needs a graphics driver with Vulkan, and this PC has none. Install the newest driver for your graphics card (NVIDIA, AMD or Intel), then run this again. Nothing was changed.'
        }
        if ($missing) {
            throw "Spectra needs Microsoft's Visual C++ runtime ($($missing -join ', ')). Install it, then run this again: winget install -e --id Microsoft.VCRedist.2015+.x64 (or https://aka.ms/vs/17/release/vc_redist.x64.exe). Nothing was changed."
        }
    }

    function Install-App {
        New-WorkFolder
        $url = if ($Version) { "$releases/download/v$Version" } else { "$releases/latest/download" }
        Get-File "$url/SHA256SUMS" "$work\SHA256SUMS"
        # "<sha256>  <file>", and the file's name has the version.
        $line = @(Get-Content -LiteralPath "$work\SHA256SUMS" |
                Where-Object { $_ -match '^[0-9a-f]{64} [ *]spectra-[0-9][0-9A-Za-z.]*-win64\.zip$' })
        if ($line.Count -ne 1) { throw "This release of Spectra has no .zip for Windows. See $releases" }
        $want, $asset = $line[0] -split ' [ *]'
        $newVersion = $asset -replace '^spectra-' -replace '-win64\.zip$'

        Write-Host "Installing Spectra $newVersion in $app."
        # Not from latest/: a release may appear between the two downloads.
        Get-File "$releases/download/v$newVersion/$asset" "$work\$asset"
        $stream = [IO.File]::OpenRead("$work\$asset")
        try {
            $got = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($stream)).Replace('-', '').ToLowerInvariant()
        } finally { $stream.Dispose() }
        if ($got -ne $want) { throw "$asset is damaged: its SHA-256 is $got, not $want. Nothing was changed." }

        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory("$work\$asset", "$work\unpacked")
        $new = "$work\unpacked\$($asset -replace '\.zip$')"
        Assert-Libraries "$new\bin"
        $shown = ''
        try { $shown = "$(& "$new\bin\spectra.exe" --version)" } catch { Write-Warning $_.Exception.Message }
        if (-not $shown -or $LASTEXITCODE -ne 0) { throw "Spectra $newVersion does not start on this PC. Nothing was changed." }
        [IO.File]::WriteAllText("$new\$marker", $newVersion)
        [IO.File]::WriteAllText("$new\uninstall.ps1", $thisScript)

        # It may have been started during the download.
        Assert-NotRunning
        if (Test-Path -LiteralPath $app) {
            if (Test-Path -LiteralPath "$app\$marker") {
                # Repair-Folders moves it back when the next step does not happen.
                Move-Folder $app "$work\old"
            } else {
                [IO.Directory]::Delete($app)
            }
        }
        $state.Undo = -not (Test-Path -LiteralPath "$work\old")
        Move-Folder $new $app
        # Of an installation whose folder is gone.
        if ($moves) { Unregister-App $recorded }
        Register-App $newVersion
        $state.Undo = $false

        Write-Host "Installed $shown. To update it, run this again."
        $found = @(Get-Command spectra -CommandType Application -ErrorAction Ignore)
        if ($found -and (Test-SamePath $found[0].Source "$app\bin\spectra.exe")) {
            Write-Host 'Start it from the Start menu, or with: spectra'
        } else {
            Write-Host "Start it from the Start menu, or with: $app\bin\spectra.exe"
            if ($found) { Write-Warning "The command spectra starts another copy, $($found[0].Source)" }
        }
        foreach ($key in 'HKLM:\Software\WOW6432Node\spectra-plot\Spectra', $appKey) {
            $other = Get-Value $key ''
            if ($other -and -not (Test-SamePath $other $app) -and (Test-Path -LiteralPath "$other\bin\spectra.exe")) {
                Write-Warning "There is another Spectra, from its .exe installer, in $other. You can remove it in Settings > Apps."
            }
        }
    }

    # ---------------------------------------------------------------------------------

    if ($Help) {
        Write-Host $usage
        return
    }
    if ($ExecutionContext.SessionState.LanguageMode -ne 'FullLanguage') {
        throw "This PC restricts PowerShell scripts. Use the .exe installer instead: $releases"
    }
    if (-not [Environment]::Is64BitOperatingSystem -or [Environment]::OSVersion.Version.Build -lt 17134) {
        throw 'Spectra needs 64-bit Windows 10, version 1803 or newer.'
    }
    $Version = $Version -replace '^v'
    if ($Version -notmatch '^[0-9A-Za-z.]*$') { throw "$Version is not a version." }

    # One run at a time for each user, whatever the folder: PATH, the Start menu and the
    # installed apps are the same. Windows ends the lock also when this PowerShell is
    # killed.
    $first = $false
    try {
        $user = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
        $lock = [Threading.Mutex]::new($false, "Global\spectra-install-$user-$($registry -replace '\W')", [ref]$first)
    } catch [UnauthorizedAccessException] {
        $lock = $null   # Of a run as administrator.
    }
    if (-not $first) {
        if ($lock) { $lock.Dispose() }
        throw 'Another installation is running. Wait for its end, then run this again.'
    }
    # Undo: when this ends early, the app must go. In a table, which functions can change.
    $state = @{ Undo = $false; Started = $false }
    try {
        # There is one installation for each user, and it stays where it is.
        $recorded = Get-Value $entry 'InstallLocation'
        $app = if ($InstallDir) { $InstallDir } elseif ($recorded) { $recorded } else { "$([Environment]::GetFolderPath('LocalApplicationData'))\Programs\Spectra" }
        $app = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($app)).TrimEnd('\')
        $parent = Split-Path $app
        if (-not $parent -or $app -match '[;%]') { throw "Spectra cannot be installed into $app." }
        $work = "$parent\.spectra-install-$(Split-Path $app -Leaf)"
        $moves = $recorded -and -not (Test-SamePath $recorded $app)

        $nothing = 'Found no Spectra that this script installed.'
        if ($Uninstall -and -not (@($app, $work, $entry) | Where-Object { Test-Path -LiteralPath $_ })) { throw $nothing }
        if ($moves -and $Uninstall) {
            throw "Spectra is installed in $recorded, not in $app. To remove it, leave out -InstallDir."
        }
        if ($moves -and (Test-Path -LiteralPath "$recorded\$marker")) {
            throw "Spectra is installed in $recorded. To update it there, leave out -InstallDir; to move it, first remove it with -Uninstall."
        }

        if ((Test-Path -LiteralPath $work) -and -not (Test-Path -LiteralPath "$work\$workMarker") -and (Get-ChildItem -LiteralPath $work -Force | Select-Object -First 1)) {
            throw "$work is there already, and not from this script. Move it away, or choose another folder with -InstallDir."
        }
        $state.Started = $true
        Assert-NotRunning
        Repair-Folders
        if (-not (Test-Path -LiteralPath "$app\$marker") -and (Test-Path -LiteralPath $app)) {
            if ($Uninstall) { throw $nothing }
            if (-not (Test-Path -LiteralPath $app -PathType Container) -or (Get-ChildItem -LiteralPath $app -Force | Select-Object -First 1)) {
                throw "$app is there already, and not from this script. Choose another folder with -InstallDir."
            }
        }
        if ($Uninstall) {
            Write-Host "Removing Spectra from $app."
            New-WorkFolder
            # One rename, so that half a folder never stays. The rest is done below.
            if (Test-Path -LiteralPath $app) { Move-Folder $app "$work\removed" }
            $state.Undo = $true
        } else {
            Install-App
        }
    } finally {
        try {
            if ($state.Undo) {
                # Without our marker it is from another program, made in the meantime.
                if (Test-Path -LiteralPath "$app\$marker") { Move-Folder $app "$work\failed" }
                Unregister-App $app
            }
            if ($state.Started) { Repair-Folders }
        } finally {
            $lock.Dispose()
        }
    }
    if ($Uninstall) { Write-Host 'Spectra is removed. Your settings stay.' }
} @args
