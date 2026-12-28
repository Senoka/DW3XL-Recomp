# Dynasty Warriors 3: Xtreme Legends recomp - installer.
#
# Builds the game on this PC from YOUR disc image. Nothing of the game comes with this folder:
# the installer reads the program off your disc image, translates it to C++ and compiles it.
#
#   Install.cmd                         asks for the disc image
#   Install.cmd "D:\path\image.iso"     uses that one (or drag the .iso onto Install.cmd)
#
# Options (after the image path): -Yes                  answers yes to the simple questions
#                                 -InstallTools         installs missing build tools without asking
#                                 -NoShortcut           no desktop shortcut
#                                 -Clean                throws away earlier build results first
#                                 -NoTest               skips the short start-up test at the end
param(
    [Parameter(Position = 0)][string]$Iso = '',
    [switch]$Yes,
    [switch]$InstallTools,
    [switch]$NoShortcut,
    [switch]$Clean,
    [switch]$NoTest
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Kit = $PSScriptRoot
$Game = Join-Path $Root 'ps2-web-recomp\games\dw3xl'
$LogDir = Join-Path $Root 'build\logs'
$script:Step = 0

function Say([string]$text, [string]$color = 'Gray') { Write-Host $text -ForegroundColor $color }
function Step([string]$text) {
    $script:Step++
    Write-Host ''
    Write-Host ("[{0}] {1}" -f $script:Step, $text) -ForegroundColor Cyan
}
function Fail([string]$text) {
    Write-Host ''
    Write-Host $text -ForegroundColor Red
    throw 'install stopped'
}
$script:Interactive = $true
try { $script:Interactive = [Environment]::UserInteractive -and -not [Console]::IsInputRedirected } catch {}
function Ask([string]$question, [bool]$default = $true) {
    if ($Yes) { return $true }
    if (-not $script:Interactive) { return $default }
    $hint = '[Y/n]'
    if (-not $default) { $hint = '[y/N]' }
    $answer = Read-Host "$question $hint"
    if ($answer -eq '') { return $default }
    return $answer -match '^[Yy]'
}
# Installing programs is never assumed: it takes -InstallTools or a typed yes.
function Ask-Install([string]$question) {
    if ($InstallTools) { return $true }
    if ($Yes -or -not $script:Interactive) { return $false }
    $answer = Read-Host "$question [Y/n]"
    return ($answer -eq '' -or $answer -match '^[Yy]')
}

# Quotes one argument the way the Microsoft C runtime reads a command line.
function Quote-Arg([string]$a) {
    if ($a -ne '' -and $a -notmatch '[\s"]') { return $a }
    $s = $a -replace '(\\*)"', '$1$1\"'
    $s = $s -replace '(\\+)$', '$1$1'
    return '"' + $s + '"'
}

# Runs a program and returns its exit code and everything it printed.
function Run-Tool([string]$file, [string[]]$arguments, [int]$timeoutSeconds = 0) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $file
    $psi.Arguments = (($arguments | ForEach-Object { Quote-Arg $_ }) -join ' ')
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.WorkingDirectory = $Root
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    try { [void]$p.Start() } catch { return [pscustomobject]@{ Code = -1; Out = ''; Err = $_.Exception.Message; TimedOut = $false } }
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $timedOut = $false
    if ($timeoutSeconds -gt 0) {
        if (-not $p.WaitForExit($timeoutSeconds * 1000)) {
            $timedOut = $true
            try { $p.Kill() } catch {}
        }
    }
    $p.WaitForExit()
    return [pscustomobject]@{ Code = $p.ExitCode; Out = $outTask.Result; Err = $errTask.Result; TimedOut = $timedOut }
}

function Refresh-Path {
    $machine = [Environment]::GetEnvironmentVariable('Path', 'Machine')
    $user = [Environment]::GetEnvironmentVariable('Path', 'User')
    $env:Path = ($machine, $user, $env:Path | Where-Object { $_ }) -join ';'
}

function Find-VS {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { return $null }
    $r = Run-Tool $vswhere @('-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath')
    $path = ($r.Out -split "`r?`n" | Where-Object { $_.Trim() } | Select-Object -First 1)
    if ($path -and (Test-Path -LiteralPath (Join-Path $path.Trim() 'VC\Auxiliary\Build\vcvars64.bat'))) { return $path.Trim() }
    return $null
}

# Returns the full path of a Python 3.8+ interpreter, or $null.
function Find-Python {
    $candidates = @()
    foreach ($name in 'py.exe', 'python.exe', 'python3.exe') {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cmd) { $candidates += , @($cmd.Source, $name) }
    }
    $folders = @("$env:LOCALAPPDATA\Programs\Python", $env:ProgramFiles, "$env:SystemDrive\")
    foreach ($folder in $folders) {
        if (-not (Test-Path -LiteralPath $folder)) { continue }
        Get-ChildItem -LiteralPath $folder -Directory -Filter 'Python3*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending | ForEach-Object {
            $exe = Join-Path $_.FullName 'python.exe'
            if (Test-Path -LiteralPath $exe) { $candidates += , @($exe, 'python.exe') }
        }
    }
    foreach ($c in $candidates) {
        $pre = @()
        if ($c[1] -eq 'py.exe') { $pre = @('-3') }
        $r = Run-Tool $c[0] ($pre + @('-c', 'import sys; print(sys.executable); print(sys.version_info[0] * 100 + sys.version_info[1])')) 30
        if ($r.Code -ne 0) { continue }
        $lines = @($r.Out -split "`r?`n" | Where-Object { $_.Trim() })
        if ($lines.Count -ge 2 -and [int]$lines[1] -ge 308 -and (Test-Path -LiteralPath $lines[0].Trim())) { return $lines[0].Trim() }
    }
    return $null
}

function Have-Winget { return [bool](Get-Command winget.exe -ErrorAction SilentlyContinue) }

function Pick-Disc([string]$title = 'Choose your Dynasty Warriors 3: Xtreme Legends disc image') {
    try {
        Add-Type -AssemblyName System.Windows.Forms
        $dialog = New-Object System.Windows.Forms.OpenFileDialog
        $dialog.Title = $title
        $dialog.Filter = 'PS2 disc image (*.iso)|*.iso|All files (*.*)|*.*'
        Say '    A file window has opened (it may be behind this one).'
        if ($dialog.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) { return $dialog.FileName }
        return ''
    } catch {
        return (Read-Host '    Type or paste the full path of the disc image (.iso)').Trim().Trim('"')
    }
}

# The files on a disc image: name -> size in bytes (disc.py list).
function Disc-Files([string]$python, [string]$discPy, [string]$image) {
    $listing = Run-Tool $python @('-I', $discPy, 'list', $image)
    if ($listing.Code -ne 0) { Fail ("This file could not be read as a PS2 disc image (it must be an .iso):`n    $image`n    " + ($listing.Err + $listing.Out).Trim()) }
    $names = @{}
    foreach ($line in ($listing.Out -split "`r?`n")) {
        $parts = $line.Trim() -split '\s+', 4
        if ($parts.Count -eq 4) { $names[$parts[3].ToUpperInvariant()] = [int64]$parts[2] }
    }
    return $names
}

# A disc image's path, checked: it must exist, and the launcher's batch file must be able to pass it on.
function Plain-Image([string]$image) {
    $image = $image.Trim().Trim('"')
    if (-not (Test-Path -LiteralPath $image -PathType Leaf)) { Fail "The disc image was not found:`n    $image" }
    $image = (Resolve-Path -LiteralPath $image).ProviderPath
    if ($image -match '[^\x20-\x7E]' -or $image -match '[%^!]') {
        Fail "The disc image's path has characters the launcher cannot handle (accented or non-English letters, or % ^ !):`n    $image`nRename or move the image so its path uses plain letters, then run Install.cmd again."
    }
    return $image
}

# Runs kit\build.cmd with its output in a log, showing how far the compiler is.
function Build-Game {
    $log = Join-Path $LogDir 'build.log'
    $build = Join-Path $Kit 'build.cmd'
    $arguments = '/d /s /c ""' + $build + '" 2>&1"'
    $started = Get-Date
    $p = Start-Process -FilePath $env:ComSpec -ArgumentList $arguments -WorkingDirectory $Root -RedirectStandardOutput $log -NoNewWindow -PassThru
    $null = $p.Handle
    $activity = 'Building the game'
    while (-not $p.HasExited) {
        Start-Sleep -Milliseconds 700
        $status = 'working'
        try {
            $tail = Get-Content -LiteralPath $log -Tail 3 -ErrorAction SilentlyContinue
            $last = $tail | Where-Object { $_ -match '^\[(\d+)/(\d+)\]' } | Select-Object -Last 1
            if ($last -and $last -match '^\[(\d+)/(\d+)\]') {
                $done = [int]$Matches[1]; $all = [int]$Matches[2]
                $status = "compiling $done of $all files"
                Write-Progress -Activity $activity -Status $status -PercentComplete ([Math]::Min(100, [int](100 * $done / [Math]::Max(1, $all))))
                continue
            }
        } catch {}
        Write-Progress -Activity $activity -Status $status
    }
    $p.WaitForExit()
    Write-Progress -Activity $activity -Completed
    $minutes = ((Get-Date) - $started).TotalMinutes
    if ($p.ExitCode -ne 0) {
        Say ''
        Get-Content -LiteralPath $log -Tail 30 | ForEach-Object { Say "    $_" 'DarkGray' }
        Fail "Building the game failed. The full output is in $log"
    }
    Say ("    Done in {0:N1} minutes" -f $minutes) 'Green'
}

function Main {
    Say ''
    Say 'Dynasty Warriors 3: Xtreme Legends recomp - install' 'White'
    Say '----------------------------------------------------'
    Say 'This builds the game on your PC from your own disc image. No game files come with'
    Say 'this folder. It needs about 2 GB of free space here and takes 5 to 30 minutes.'

    # --- the folder itself --------------------------------------------------------------
    Step 'Checking this folder'
    if (-not [Environment]::Is64BitOperatingSystem) { Fail 'A 64-bit version of Windows is needed.' }
    foreach ($needed in 'tools\llvm\bin\clang.exe', 'tools\llvm\bin\lld-link.exe', 'tools\llvm\bin\llvm-ar.exe', 'tools\wgpu\lib\wgpu_native.dll', 'tools\wgpu\lib\libunwind.dll', 'tools\SDL2-2.32.10\lib\x64\SDL2.dll',
        'ps2-web-recomp\CMakeLists.txt', 'dw3xl\make_patched.py', 'kit\vu_recipes.json', 'kit\expected.json') {
        if (-not (Test-Path -LiteralPath (Join-Path $Root $needed))) { Fail "This folder is incomplete: $needed is missing. Unzip the whole package again." }
    }
    if ($Root -match '[^\x20-\x7E]') { Fail "This folder's path has characters the build tools cannot handle:`n    $Root`nMove the folder to a plain path such as C:\Games\DW3XL-Recomp and run Install.cmd again." }
    if ($Root -match '[%&^!]') { Fail "This folder's path has a character (% & ^ !) that the build scripts cannot handle:`n    $Root`nMove the folder to a plain path such as C:\Games\DW3XL-Recomp and run Install.cmd again." }
    if ($Root.Length -gt 110) { Say "    Note: this folder's path is long ($($Root.Length) characters). If the build fails, move it closer to the drive's root." 'Yellow' }
    $drive = Get-PSDrive -Name $Root.Substring(0, 1) -ErrorAction SilentlyContinue
    if ($drive -and $drive.Free -lt 2GB) { Say ("    Note: only {0:N1} GB free on drive {1}: the build needs about 2 GB." -f ($drive.Free / 1GB), $drive.Name) 'Yellow' }
    New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
    # clang++ and llvm-ranlib are the same programs as clang and llvm-ar under another name.
    foreach ($pair in @(@('clang.exe', 'clang++.exe'), @('llvm-ar.exe', 'llvm-ranlib.exe'))) {
        $from = Join-Path $Root "tools\llvm\bin\$($pair[0])"
        $to = Join-Path $Root "tools\llvm\bin\$($pair[1])"
        if (-not (Test-Path -LiteralPath $to)) {
            try { New-Item -ItemType HardLink -Path $to -Target $from -ErrorAction Stop | Out-Null } catch { Copy-Item -LiteralPath $from -Destination $to }
        }
    }
    Say '    ok'

    # --- the disc image -----------------------------------------------------------------
    Step 'Your disc image'
    $discFile = Join-Path $Kit 'disc_path.txt'
    if (-not $Iso -and (Test-Path -LiteralPath $discFile)) {
        $earlier = (Get-Content -LiteralPath $discFile -TotalCount 1).Trim()
        if ($earlier -and (Test-Path -LiteralPath $earlier) -and (Ask "    Use the image chosen last time?`n    $earlier`n   ")) { $Iso = $earlier }
    }
    if (-not $Iso) {
        Say '    The game is built from your Dynasty Warriors 3: Xtreme Legends disc image (USA).'
        Say '    If you choose your Dynasty Warriors 3 image first, it asks for Xtreme Legends next;'
        Say '    one merged image of both discs works too.'
        if (-not $script:Interactive) { Fail 'Give the disc image''s path: Install.cmd "D:\path\image.iso"' }
        $Iso = Pick-Disc
    }
    if (-not $Iso.Trim()) { Fail 'No disc image was chosen.' }
    $Iso = Plain-Image $Iso
    Say "    $Iso"

    # --- what the build needs on this PC ---------------------------------------------------
    Step 'Checking the build tools on this PC'
    $python = Find-Python
    if (-not $python) {
        Say '    Python 3 was not found. The install scripts are written in it.' 'Yellow'
        if (-not (Have-Winget)) { Fail "Install Python 3 from https://www.python.org/downloads/ (tick 'Add python.exe to PATH'), then run Install.cmd again." }
        if (-not (Ask-Install '    Install Python 3.13 now with winget (Windows'' package manager)? About 30 MB.')) { Fail 'Python 3 is needed. Install it from https://www.python.org/downloads/ and run Install.cmd again.' }
        & winget.exe install --id Python.Python.3.13 -e --accept-source-agreements --accept-package-agreements
        Refresh-Path
        $python = Find-Python
        if (-not $python) { Fail 'Python was installed but could not be found. Close this window, open a new one and run Install.cmd again.' }
    }
    Say "    Python: $python"

    $vs = Find-VS
    if (-not $vs) {
        Say '    Microsoft''s C++ build tools (Visual Studio Build Tools) were not found.' 'Yellow'
        Say '    They are free and hold the Windows headers and libraries the compiler needs.'
        Say '    The download is about 2 GB and takes 6 to 8 GB on disk. Windows will ask for'
        Say '    administrator rights, and installing them means accepting Microsoft''s licence'
        Say '    terms: https://visualstudio.microsoft.com/license-terms/'
        $manual = "Install 'Build Tools for Visual Studio' from https://visualstudio.microsoft.com/visual-cpp-build-tools/ and tick 'Desktop development with C++'. Then run Install.cmd again."
        if (-not (Have-Winget)) { Fail $manual }
        if (-not (Ask-Install '    Download and install them now with winget?')) { Fail $manual }
        & winget.exe install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-source-agreements --accept-package-agreements --override '--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
        $vs = Find-VS
        if (-not $vs) { Fail "The build tools did not install completely. $manual" }
    }
    Say "    Visual Studio C++ tools: $vs"

    $local = @('@echo off', 'rem Written by Install.cmd: what it found on this PC.', "set `"VSROOT=$vs`"", "set `"DW3_PY=$python`"")
    [IO.File]::WriteAllLines((Join-Path $Kit 'local_env.cmd'), $local, [Text.Encoding]::ASCII)

    $check = Run-Tool $env:ComSpec @('/d', '/c', (Join-Path $Kit 'envcheck.cmd'))
    $lines = $check.Out -split "`r?`n"
    $missing = @($lines | Where-Object { $_ -like 'MISSING=*' } | ForEach-Object { $_.Substring(8) })
    if ($check.Code -ne 0) { Fail ("The build environment could not be set up:`n" + $check.Out + $check.Err) }
    $sdkDir = ($lines | Where-Object { $_ -like 'SDKDIR=*' } | Select-Object -First 1)
    if (-not $sdkDir -or $sdkDir.Length -le 7) {
        Fail "The Windows SDK is missing from the Visual Studio install. Open 'Visual Studio Installer', choose Modify on the Build Tools, tick 'Desktop development with C++' (it includes the Windows SDK), then run Install.cmd again."
    }
    $cmakeMissing = @($missing | Where-Object { $_ -in 'cmake.exe', 'ninja.exe' })
    if ($cmakeMissing.Count -gt 0) {
        Say '    CMake or Ninja (the programs that drive the compiler) were not found.' 'Yellow'
        $manual = "Open 'Visual Studio Installer', choose Modify on the Build Tools and tick 'C++ CMake tools for Windows'. Then run Install.cmd again."
        if (-not (Have-Winget)) { Fail $manual }
        if (-not (Ask-Install '    Install them now with winget? About 50 MB.')) { Fail $manual }
        & winget.exe install --id Kitware.CMake -e --accept-source-agreements --accept-package-agreements
        & winget.exe install --id Ninja-build.Ninja -e --accept-source-agreements --accept-package-agreements
        Refresh-Path
        $check = Run-Tool $env:ComSpec @('/d', '/c', (Join-Path $Kit 'envcheck.cmd'))
        $missing = @(($check.Out -split "`r?`n") | Where-Object { $_ -like 'MISSING=*' } | ForEach-Object { $_.Substring(8) })
    }
    if ($missing.Count -gt 0) { Fail ("These build programs were not found: " + ($missing -join ', ') + ". Open 'Visual Studio Installer', choose Modify on the Build Tools and tick 'Desktop development with C++'. Then run Install.cmd again.") }
    Say '    Compiler, linker, CMake, Ninja and the Windows SDK: ok'

    # --- read the game's program off the disc image ------------------------------------------
    Step 'Reading the game''s program from your disc image'
    $discPy = Join-Path $Root 'ps2-web-recomp\scripts\disc.py'
    # ORIGINAL (Xtreme Legends' Dynasty Warriors 3 content) reads LINKDATA.BNS from the Dynasty
    # Warriors 3 disc (SLUS-20277, USA). The game loads it by itself at start-up when it can find
    # it: on a merged image, or on a second image passed with --original-disc (kit\original_disc_path.txt).
    $dw3LinkSize = 293441536
    $isDw3 = { param($files) (-not $files.ContainsKey('SLUS_206.17')) -and $files.ContainsKey('SLUS_202.77') -and $files.ContainsKey('LINKDATA.BNS') }
    $originalFile = Join-Path $Kit 'original_disc_path.txt'
    $original = $null
    $names = Disc-Files $python $discPy $Iso
    if (& $isDw3 $names) {
        if ($names['LINKDATA.BNS'] -ne $dw3LinkSize) { Fail 'This Dynasty Warriors 3 disc image is not the USA release (SLUS-20277) that Xtreme Legends reads.' }
        Say '    This is the Dynasty Warriors 3 disc: it is kept for the ORIGINAL content.'
        $original = $Iso
        if (-not $script:Interactive) { Fail 'The build needs the Xtreme Legends disc image: Install.cmd "D:\path\xtreme.iso"' }
        Say '    Now choose your Dynasty Warriors 3: Xtreme Legends disc image.'
        $Iso = Pick-Disc
        if (-not $Iso.Trim()) { Fail 'No Xtreme Legends disc image was chosen: it is the one the game is built from.' }
        $Iso = Plain-Image $Iso
        Say "    $Iso"
        $names = Disc-Files $python $discPy $Iso
    }
    if (-not $names.ContainsKey('SLUS_206.17')) { Fail 'This is not a Dynasty Warriors 3: Xtreme Legends (USA, SLUS-20617) disc image.' }
    if ($names.ContainsKey('SLUS_202.77') -and $names.ContainsKey('LINKDATA.BNS')) {
        Say '    A merged image: the ORIGINAL content is on it.'
        $original = ''
    } elseif ($null -eq $original) {
        # Xtreme Legends on its own: the Dynasty Warriors 3 image as well, asked once (an empty line
        # in original_disc_path.txt: declined).
        $earlier = if (Test-Path -LiteralPath $originalFile) { [string](Get-Content -LiteralPath $originalFile -TotalCount 1) } else { $null }
        if ($earlier -and (Test-Path -LiteralPath $earlier)) {
            $original = $earlier
        } elseif ($null -ne $earlier -and $earlier -eq '') {
            $original = ''
        } elseif ($script:Interactive) {
            Say '    For the ORIGINAL content (the Dynasty Warriors 3 stages and officers), choose your'
            Say '    Dynasty Warriors 3 disc image (USA) too. Cancel to build without it; you can add it'
            Say '    later by running Install.cmd again.'
            $original = Pick-Disc 'Choose your Dynasty Warriors 3 disc image (for ORIGINAL), or cancel'
        } else {
            $original = ''
        }
        if ($original) {
            $original = Plain-Image $original
            $dw3 = Disc-Files $python $discPy $original
            if (-not (& $isDw3 $dw3)) { Fail "This is not the Dynasty Warriors 3 disc image (SLUS-20277):`n    $original" }
            if ($dw3['LINKDATA.BNS'] -ne $dw3LinkSize) { Fail 'This Dynasty Warriors 3 disc image is not the USA release (SLUS-20277) that Xtreme Legends reads.' }
        }
    }
    if ($original) { Say "    Dynasty Warriors 3 (ORIGINAL): $original" }
    elseif (-not ($names.ContainsKey('SLUS_202.77'))) { Say '    No Dynasty Warriors 3 image: everything but the ORIGINAL content works.' 'Yellow' }
    [IO.File]::WriteAllLines($originalFile, @([string]$original), [Text.Encoding]::ASCII)
    $discDir = Join-Path $Game 'disc'
    New-Item -ItemType Directory -Force -Path $discDir | Out-Null
    $extract = Run-Tool $python @('-I', $discPy, 'extract', $Iso, $discDir, 'SYSTEM.CNF', 'SLUS_206.17', 'LINKOVL.BNS')
    if ($extract.Code -ne 0) { Fail ("Reading the disc image failed:`n    " + ($extract.Err + $extract.Out).Trim()) }
    $expected = Get-Content -LiteralPath (Join-Path $Kit 'expected.json') -Raw | ConvertFrom-Json
    foreach ($file in $expected.files) {
        $path = Join-Path $discDir $file.name
        if (-not (Test-Path -LiteralPath $path)) { Fail "$($file.name) is not on this disc image." }
        $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
        if ($hash -ne $file.sha256) {
            Fail ("$($file.name) on this disc image is not the version this build was made for.`n" +
                "    expected: $($expected.disc)`n    SHA-256 wanted $($file.sha256)`n    SHA-256 found  $hash`n" +
                'Other regions and revisions of the game cannot be used.')
        }
    }
    Say "    $($expected.disc): ok"
    # The I/O processor's modules (sound, controllers, memory card), all in one folder.
    $modules = Join-Path $discDir 'modules'
    $extract = Run-Tool $python @('-I', $discPy, 'extract', $Iso, $modules, 'MODULES/*.IRX')
    if ($extract.Code -ne 0) { Fail ("Reading the disc image failed:`n    " + ($extract.Err + $extract.Out).Trim()) }
    $irx = Join-Path $Game 'irx'
    New-Item -ItemType Directory -Force -Path $irx | Out-Null
    foreach ($file in Get-ChildItem -LiteralPath $modules -Recurse -File | Sort-Object { $_.FullName.Length }) {
        $name = $file.BaseName
        for ($n = 2; (Test-Path -LiteralPath (Join-Path $irx "$name.IRX")) -and (Get-FileHash -LiteralPath (Join-Path $irx "$name.IRX")).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash; $n++) { $name = "$($file.BaseName)_$n" }
        Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $irx "$name.IRX") -Force
    }

    if ($Clean) {
        Say '    Removing earlier build results (-Clean)'
        foreach ($old in (Join-Path $Root 'ps2-web-recomp\generated'), (Join-Path $Root 'build\tools')) {
            if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old -Recurse -Force }
        }
        Get-ChildItem -LiteralPath (Join-Path $Root 'build') -Directory -Filter 'native-dw3xl*' -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force }
        Get-ChildItem -LiteralPath $Game -Directory -Filter 'patched*' -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force }
    }

    $overlays = Run-Tool $python @('-I', (Join-Path $Root 'dw3xl\make_overlays.py'), (Join-Path $discDir 'LINKOVL.BNS'), (Join-Path $Game 'overlays'))
    if ($overlays.Code -ne 0) { Fail ("Unpacking the game's overlays failed:`n" + $overlays.Err + $overlays.Out) }
    $vu = Run-Tool $python @('-I', (Join-Path $Kit 'vu_rebuild.py'), (Join-Path $Kit 'vu_recipes.json'), $Game)
    if ($vu.Code -ne 0) { Fail ("Rebuilding the vector-unit programs failed:`n" + $vu.Err + $vu.Out) }
    Say ('    ' + $vu.Out.Trim())
    [IO.File]::WriteAllText($discFile, $Iso + "`r`n", [Text.Encoding]::ASCII)

    # --- translate and compile ------------------------------------------------------------
    Step 'Translating and compiling the game'
    Say '    This is the long part. The PC will be busy; it is safe to leave it running.'
    Build-Game

    # --- settings, test, shortcut ---------------------------------------------------------
    Step 'Finishing'
    $settings = Join-Path $Game 'settings.ini'
    if (-not (Test-Path -LiteralPath $settings)) { Copy-Item -LiteralPath (Join-Path $Kit 'settings.default.ini') -Destination $settings }
    New-Item -ItemType Directory -Force -Path (Join-Path $Game 'logs') | Out-Null
    $exe = Join-Path $Root 'build\native-dw3xl\ps2run.exe'
    if (-not (Test-Path -LiteralPath $exe)) { Fail "The build finished but $exe is missing. See the logs in $LogDir" }
    if (-not $NoTest) {
        Say '    Starting the game without a window for a few seconds to check it boots...'
        $test = Run-Tool $exe @((Join-Path $Game 'patched\SLUS_206.17'), '--patches', (Join-Path $Game 'patches.txt'), '--disc', $Iso, '--frames', '240') 180
        [IO.File]::WriteAllText((Join-Path $LogDir 'boot-test.log'), $test.Err + $test.Out)
        $all = $test.Err + $test.Out
        # A good run reads the disc and ends with "[ee] halted: frame limit reached".
        if ($test.TimedOut -or $test.Code -ne 0 -or $all -notmatch '\[disc\]' -or $all -notmatch 'frame limit reached' -or $all -match 'missing code|\[ee\] halted: (?!frame limit reached)') {
            Say "    The start-up test did not look right (see $LogDir\boot-test.log)." 'Yellow'
            Say '    Try Play.cmd anyway; if the game does not start, send that log to whoever gave you this.' 'Yellow'
        } else {
            Say '    Start-up test: ok' 'Green'
        }
    }
    if (-not $NoShortcut) {
        if (Ask '    Put a shortcut to the game on the desktop?') {
            try {
                $shell = New-Object -ComObject WScript.Shell
                $link = $shell.CreateShortcut((Join-Path ([Environment]::GetFolderPath('Desktop')) 'Dynasty Warriors 3 XL Recomp.lnk'))
                $link.TargetPath = Join-Path $Root 'Play.cmd'
                $link.WorkingDirectory = $Root
                $link.WindowStyle = 7
                $link.Description = 'Dynasty Warriors 3: Xtreme Legends recomp'
                $link.Save()
                Say '    Shortcut created.'
            } catch { Say "    The shortcut could not be created: $($_.Exception.Message)" 'Yellow' }
        }
    }

    Say ''
    Say 'Installed. Start the game with Play.cmd in this folder.' 'Green'
    Say 'Keys: Enter = Start, Z = Cross, X = Circle, A = Square, S = Triangle, arrows = move,'
    Say '      Q = L1, W = R1, 1 = L2, 2 = R2, Backspace = Select,'
    Say '      F10 = settings, F11 = fullscreen, F9 = disc tray. A gamepad works too.'
    Say 'README.txt has the rest. Keep this folder where it is: the build is tied to this path.'
}

$transcript = $false
try {
    try { Start-Transcript -Path (Join-Path $Root 'install.log') -Force | Out-Null; $transcript = $true } catch {}
    Main
    $code = 0
} catch {
    if ($_.Exception.Message -ne 'install stopped') {
        Write-Host ''
        Write-Host ("Something went wrong: " + $_.Exception.Message) -ForegroundColor Red
        Write-Host $_.ScriptStackTrace -ForegroundColor DarkGray
    }
    $code = 1
} finally {
    if ($transcript) { try { Stop-Transcript | Out-Null } catch {} }
}
exit $code
