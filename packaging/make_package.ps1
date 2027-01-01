# Assembles the shareable kit: dist\DW3XL-Recomp-Kit\ and dist\DW3XL-Recomp-Kit.zip.
#
#   powershell -ExecutionPolicy Bypass -File packaging\make_package.ps1
#
# The kit holds the engine's source, the patch scripts, a trimmed clang, SDL2, wgpu-native and an
# installer that builds the game on the other person's PC from their own disc image. Nothing taken
# from or made from the disc goes in: no executable, overlays, generated C++, ps2run.exe, recorded
# vector-unit programs, saves, states or logs. The recorded VU programs travel as recipes (offsets
# into the disc's files, see make_vu_recipes.py). check_clean.py scans the result.
#
# Run it again after changing the engine, or the patch scripts, or after playing has
# recorded new vector-unit programs (games\dw3xl\vu1): the kit is rebuilt from the current files.
param(
    [string]$Out = '',
    [string]$Python = 'python',
    [switch]$NoZip
)

$ErrorActionPreference = 'Stop'
$Pack = $PSScriptRoot
$Proj = Split-Path -Parent $Pack
if (-not $Out) { $Out = Join-Path $Proj 'dist' }
$Name = 'DW3XL-Recomp-Kit'
$Stage = Join-Path $Out $Name
$Zip = Join-Path $Out "$Name.zip"
$Engine = Join-Path $Proj 'ps2-web-recomp'
$Game = Join-Path $Engine 'games\dw3xl'

function Copy-Tree([string]$from, [string]$to, [string[]]$extra) {
    $arguments = @($from, $to, '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP', '/R:1', '/W:1') + $extra
    & robocopy.exe @arguments | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE): $from -> $to" }
}
function Copy-File([string]$from, [string]$to) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
    Copy-Item -LiteralPath $from -Destination $to -Force
}
function Run-Python([string[]]$arguments) {
    & $Python -I @arguments
    if ($LASTEXITCODE -ne 0) { throw "python failed: $($arguments -join ' ')" }
}

Write-Host "Staging $Stage"
if (Test-Path -LiteralPath $Stage) { Remove-Item -LiteralPath $Stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Stage | Out-Null

# 1. The kit's own files: Install.cmd, Play.cmd, Rebuild.cmd, README.txt, kit\.
Copy-Tree (Join-Path $Pack 'kit') $Stage @()

# 2. Engine source, without the per-game folders, build output and the upstream demo media.
Copy-Tree $Engine (Join-Path $Stage 'ps2-web-recomp') @('/XD', (Join-Path $Engine '.git'), (Join-Path $Engine 'games'), (Join-Path $Engine 'generated'),
    (Join-Path $Engine 'third_party'), (Join-Path $Engine 'tools'), (Join-Path $Engine 'build'), (Join-Path $Engine 'docs\media'), '__pycache__', '/XF', '*.pyc')
# The kit ships wgpu-native's DLL and import library only; the upstream check wants the 55 MB
# static library to be present even when it links the DLL.
$cmake = Join-Path $Stage 'ps2-web-recomp\CMakeLists.txt'
$text = [IO.File]::ReadAllText($cmake)
$old = '(WIN32 AND EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.lib")'
$new = '(WIN32 AND (EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.lib" OR EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.dll.lib"))'
if (-not $text.Contains($old)) { throw 'CMakeLists.txt: the wgpu-native check has changed; update make_package.ps1' }
[IO.File]::WriteAllText($cmake, $text.Replace($old, $new))

# 3. The patch scripts and the patch file.
foreach ($file in 'make_patched.py', 'patch_elf.py', 'make_onscreen.py', 'make_overlays.py', 'note_hot_code.py', 'sections.txt', 'user_SLUS-20617_C22D5152.pnach') {
    Copy-File (Join-Path $Proj "dw3xl\$file") (Join-Path $Stage "dw3xl\$file")
}

# 3a. Which code runs hot, for the compiler (dw3xl\note_hot_code.py): names of routines and counts.
foreach ($file in 'hot.profdata', 'hot-gnu.profdata') { Copy-File (Join-Path $Proj "notes\$file") (Join-Path $Stage "notes\$file") }

# 3b. The setup window of the ready-to-play package, and the scripts that make the packages.
Copy-Tree (Join-Path $Proj 'launcher') (Join-Path $Stage 'launcher') @('/XD', '__pycache__')
Copy-Tree $Pack (Join-Path $Stage 'packaging') @('/XD', '__pycache__', (Join-Path $Pack 'kit'), (Join-Path $Pack 'licenses'))
Copy-File (Join-Path $Pack 'kit\kit\settings.default.ini') (Join-Path $Stage 'packaging\kit\kit\settings.default.ini')
Copy-File (Join-Path $Proj 'recomplauncher.json') (Join-Path $Stage 'recomplauncher.json')
Copy-Tree (Join-Path $Proj 'dlss') (Join-Path $Stage 'dlss') @()

# 4. Per-game files that are ours: the translation-only edits, the entry list, settings.
Copy-File (Join-Path $Game 'overlays\edits.txt') (Join-Path $Stage 'ps2-web-recomp\games\dw3xl\overlays\edits.txt')
# entries.txt: only addresses and comments (nothing of the game's own) may go along.
foreach ($line in [IO.File]::ReadAllLines((Join-Path $Game 'entries.txt'))) { if ($line -notmatch '^\s*(#.*|(\w+:)?[0-9A-Fa-f]{6,8})?\s*$') { throw "games\dw3xl\entries.txt holds more than addresses: $line" } }
Copy-File (Join-Path $Game 'entries.txt') (Join-Path $Stage 'ps2-web-recomp\games\dw3xl\entries.txt')
Copy-File (Join-Path $Game 'settings.ini') (Join-Path $Stage 'kit\settings.high-end.ini')

# 5. Recipes for the recorded vector-unit programs, and the checksums the installer checks a disc against.
Run-Python @((Join-Path $Pack 'make_vu_recipes.py'), $Game, (Join-Path $Stage 'kit\vu_recipes.json'))
$expected = [ordered]@{
    disc  = 'Dynasty Warriors 3: Xtreme Legends (USA), SLUS-20617 v1.01, merged with Dynasty Warriors 3'
    files = @(foreach ($file in 'SLUS_206.17', 'LINKOVL.BNS') {
            [ordered]@{ name = $file; sha256 = (Get-FileHash -LiteralPath (Join-Path $Game "disc\$file") -Algorithm SHA256).Hash }
        })
}
[IO.File]::WriteAllText((Join-Path $Stage 'kit\expected.json'), ($expected | ConvertTo-Json -Depth 4))

# 6. Tools: a trimmed clang (the installer links clang++ and llvm-ranlib to their twins), SDL2, wgpu-native.
$llvm = Join-Path $Proj 'tools\llvm'
foreach ($exe in 'clang.exe', 'lld-link.exe', 'llvm-ar.exe') { Copy-File (Join-Path $llvm "bin\$exe") (Join-Path $Stage "tools\llvm\bin\$exe") }
$clangLib = Get-ChildItem -LiteralPath (Join-Path $llvm 'lib\clang') -Directory | Select-Object -First 1
Copy-Tree (Join-Path $clangLib.FullName 'include') (Join-Path $Stage "tools\llvm\lib\clang\$($clangLib.Name)\include") @()
Copy-File (Join-Path $clangLib.FullName 'lib\windows\clang_rt.builtins-x86_64.lib') (Join-Path $Stage "tools\llvm\lib\clang\$($clangLib.Name)\lib\windows\clang_rt.builtins-x86_64.lib")
$sdl = Join-Path $Proj 'tools\SDL2-2.32.10'
Copy-Tree (Join-Path $sdl 'cmake') (Join-Path $Stage 'tools\SDL2-2.32.10\cmake') @()
Copy-Tree (Join-Path $sdl 'include') (Join-Path $Stage 'tools\SDL2-2.32.10\include') @()
foreach ($file in 'lib\x64\SDL2.dll', 'lib\x64\SDL2.lib', 'lib\x64\SDL2main.lib', 'LICENSE.txt', 'README-SDL.txt') { Copy-File (Join-Path $sdl $file) (Join-Path $Stage "tools\SDL2-2.32.10\$file") }
$wgpu = Join-Path $Proj 'tools\wgpu'
Copy-Tree (Join-Path $wgpu 'include') (Join-Path $Stage 'tools\wgpu\include') @()
Copy-Tree (Join-Path $wgpu 'wgpu-native-meta') (Join-Path $Stage 'tools\wgpu\wgpu-native-meta') @()
foreach ($file in 'lib\libunwind.dll', 'lib\wgpu_native.dll.lib') { Copy-File (Join-Path $wgpu $file) (Join-Path $Stage "tools\wgpu\$file") }
Copy-File (Join-Path $Proj 'wgpu\wgpu_native.dll') (Join-Path $Stage 'tools\wgpu\lib\wgpu_native.dll')   # (with small memory blocks: dlss\memory-blocks.patch)

# 7. Licences.
Copy-Tree (Join-Path $Pack 'licenses') (Join-Path $Stage 'LICENSES') @()
Copy-File (Join-Path $Engine 'LICENSE') (Join-Path $Stage 'LICENSES\ps2-web-recomp-LICENSE.txt')
Copy-File (Join-Path $Engine 'runtime\src\ipu\NOTICE') (Join-Path $Stage 'LICENSES\Play-NOTICE.txt')
Copy-File (Join-Path $sdl 'LICENSE.txt') (Join-Path $Stage 'LICENSES\SDL2-LICENSE.txt')

# 8. What this kit was made from.
$commit = (& git.exe -C $Engine rev-parse --short HEAD 2>$null)
$stamp = @("DW3XL recomp kit, packaged $(Get-Date -Format 'yyyy-MM-dd')", "ps2-web-recomp base commit $commit plus local changes", "clang $($clangLib.Name), SDL2 2.32.10, wgpu-native $((Get-Content -LiteralPath (Join-Path $wgpu 'wgpu-native-meta\wgpu-native-git-tag') -TotalCount 1).Trim())")
[IO.File]::WriteAllLines((Join-Path $Stage 'kit\VERSION.txt'), $stamp)

# 9. Nothing of the game may be in it.
Run-Python @((Join-Path $Pack 'check_clean.py'), $Stage, $Game, (Join-Path $Proj 'build'))

$files = Get-ChildItem -LiteralPath $Stage -Recurse -File
Write-Host ("Staged {0} files, {1:N1} MB" -f $files.Count, (($files | Measure-Object Length -Sum).Sum / 1MB))

if (-not $NoZip) {
    if (Test-Path -LiteralPath $Zip) { Remove-Item -LiteralPath $Zip -Force }
    Run-Python @((Join-Path $Pack 'make_zip.py'), $Stage, $Zip, '--folder')
}
