# Assembles the ready-to-play package: dist\DW3XL-Recomp-Windows-x64\ and its .zip. The name says the
# system: that is how RecompLauncher finds the file for a player's PC.
#
#   powershell -ExecutionPolicy Bypass -File packaging\make_play_package.ps1 -Llvm <llvm-mingw folder>
#
# It holds no code and no data of the game. "Dynasty Warriors 3 Xtreme Legends.exe" (launcher\src)
# makes the game on the player's PC, from their own disc image, with what is in game\make
# (make_engine.py): one program per squad size, from the game's own program with our patches (the
# deltas of make_elf_delta.py). check_play.py scans the result for game data and for private strings:
# your user name, PC name, profile folder, git identity and whatever -Private adds.
param(
    [Parameter(Mandatory = $true)][string]$Llvm,
    [string]$Out = '',
    [string]$Python = 'python',
    [string[]]$Private = @(),
    [switch]$NoZip
)

$ErrorActionPreference = 'Stop'
$Pack = $PSScriptRoot
$Proj = Split-Path -Parent $Pack
if (-not $Out) { $Out = Join-Path $Proj 'dist' }
$Name = 'DW3XL-Recomp-Windows-x64'
$Stage = Join-Path $Out $Name
$Zip = Join-Path $Out "$Name.zip"
$BuiltGame = Join-Path $Proj 'ps2-web-recomp\games\dw3xl'

function Copy-Tree([string]$from, [string]$to) {
    & robocopy.exe $from $to /E /NFL /NDL /NJH /NJS /NP /R:1 /W:1 | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE): $from -> $to" }
}
function Copy-File([string]$from, [string]$to) {
    if (-not (Test-Path -LiteralPath $from)) { throw "missing: $from" }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
    Copy-Item -LiteralPath $from -Destination $to -Force
}
function Run-Python([string[]]$arguments) {
    & $Python -I @arguments
    if ($LASTEXITCODE -ne 0) { throw "python failed: $($arguments[0])" }
}

Write-Host "Staging $Stage"
if (Test-Path -LiteralPath $Stage) { Remove-Item -LiteralPath $Stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Stage | Out-Null

# 1. The program players start, what tells RecompLauncher about it, Play.cmd and README.txt.
Copy-Tree (Join-Path $Pack 'play') $Stage
& $env:ComSpec /d /c "`"$Proj\launcher\build.cmd`"" | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'launcher\build.cmd failed' }
Copy-File (Join-Path $Proj 'build\launcher\Dynasty Warriors 3 Xtreme Legends.exe') (Join-Path $Stage 'Dynasty Warriors 3 Xtreme Legends.exe')
Run-Python @((Join-Path $Pack 'make_recomplauncher.py'), (Join-Path $Proj 'recomplauncher.json'), '--check')
Copy-File (Join-Path $Proj 'recomplauncher.json') (Join-Path $Stage 'recomplauncher.json')

# 2. What makes the game on the player's PC, and the libraries it loads.
$Squads = @(@('', ''), @('2x', '-2x'), @('max', '-max'), @('4x', '-4x'), @('100', '-100'))   # profile, program suffix
Run-Python @((Join-Path $Pack 'make_engine.py'), (Join-Path $Stage 'game\make'), '--llvm', $Llvm)
Copy-File (Join-Path $Proj 'tools\SDL2-2.32.10\lib\x64\SDL2.dll') (Join-Path $Stage 'game\SDL2.dll')
Copy-File (Join-Path $Proj 'tools\wgpu\lib\wgpu_native.dll') (Join-Path $Stage 'game\wgpu_native.dll')
foreach ($file in 'dw3_dlss.dll', 'nvngx_dlss.dll', 'dxcompiler.dll', 'dxil.dll') { Copy-File (Join-Path $Proj "tools\upscaler\$file") (Join-Path $Stage "game\$file") }   # DLSS (dlss\README.md)

# 3. For each squad size: the patch list its program applies while it runs, and the delta that
#    rebuilds its patched executable from the one on the player's disc. program_id.txt names the
#    five results (their SHA-256): the program copies it to ready.txt once they are made, and makes
#    them again when the two differ (a newer package unzipped over an older one).
$ids = @()
foreach ($s in $Squads) {
    $p = if ($s[0]) { '_' + $s[0] } else { '' }
    Copy-File (Join-Path $BuiltGame "patches$p.txt") (Join-Path $Stage "game\patches$p.txt")
    Run-Python @((Join-Path $Pack 'make_elf_delta.py'), (Join-Path $BuiltGame 'disc\SLUS_206.17'), (Join-Path $BuiltGame "patched$p\SLUS_206.17"), (Join-Path $Stage "game\program$p.delta"))
    $ids += (Get-FileHash -LiteralPath (Join-Path $BuiltGame "patched$p\SLUS_206.17") -Algorithm SHA256).Hash
}
# (and what they are compiled with: a new engine makes the game again)
$ids += (Get-ChildItem -LiteralPath (Join-Path $Stage 'game\make') -Recurse -File | Where-Object { $_.FullName -notmatch '\\llvm\\' } | Sort-Object FullName | ForEach-Object { (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.Substring(0, 8) }) -join ''
[IO.File]::WriteAllText((Join-Path $Stage 'game\program_id.txt'), ($ids -join ',') + "`r`n", [Text.Encoding]::ASCII)

# 4. Settings: the moderate defaults (original squads).
Copy-File (Join-Path $Pack 'kit\kit\settings.default.ini') (Join-Path $Stage 'game\settings.default.ini')

# 5. Licences.
$licences = Join-Path $Stage 'LICENSES'
Copy-File (Join-Path $Proj 'ps2-web-recomp\LICENSE') (Join-Path $licences 'ps2-web-recomp-LICENSE.txt')
Copy-File (Join-Path $Proj 'ps2-web-recomp\runtime\src\ipu\NOTICE') (Join-Path $licences 'Play-NOTICE.txt')
Copy-File (Join-Path $Proj 'ps2-web-recomp\runtime\src\gs\gpu\FSR2-NOTICE') (Join-Path $licences 'FSR2-NOTICE.txt')
Copy-File (Join-Path $Proj 'ps2-web-recomp\runtime\src\chd\NOTICE') (Join-Path $licences 'ps2-native-recomp-NOTICE.txt')
Copy-File (Join-Path $Proj 'tools\SDL2-2.32.10\LICENSE.txt') (Join-Path $licences 'SDL2-LICENSE.txt')
Copy-File (Join-Path $Pack 'licenses\Apache-2.0.txt') (Join-Path $licences 'Apache-2.0.txt')
Copy-File (Join-Path $Pack 'licenses\nvidia-dlss.txt') (Join-Path $licences 'nvidia-dlss.txt')
Copy-File (Join-Path $Pack 'licenses\directx-shader-compiler.txt') (Join-Path $licences 'directx-shader-compiler.txt')
Copy-File (Join-Path $Pack 'licenses\LLVM-LICENSE.txt') (Join-Path $licences 'LLVM-LICENSE.txt')

# 6. What this package was made from.
$commit = (& git.exe -C (Join-Path $Proj 'ps2-web-recomp') rev-parse --short HEAD 2>$null)
$stamp = @("DW3XL recomp, ready to play (all five squad sizes), packaged $(Get-Date -Format 'yyyy-MM-dd')", "ps2-web-recomp base commit $commit plus local changes",
    "SDL2 2.32.10, wgpu-native $((Get-Content -LiteralPath (Join-Path $Proj 'tools\wgpu\wgpu-native-meta\wgpu-native-git-tag') -TotalCount 1).Trim())")
[IO.File]::WriteAllLines((Join-Path $Stage 'game\VERSION.txt'), $stamp)

# 7. No game data outside the compiled program, and nothing that names you.
$strings = @($env:USERNAME, $env:COMPUTERNAME, $env:USERPROFILE, $env:USERDOMAIN) + $Private
foreach ($key in 'user.name', 'user.email') {
    $value = (& git.exe config --global $key 2>$null)
    if ($value) { $strings += $value; if ($value -match '^([^@]+)@') { $strings += $Matches[1] } }
}
$list = Join-Path ([IO.Path]::GetTempPath()) ("dw3-private-" + [Guid]::NewGuid().ToString('N') + '.txt')
[IO.File]::WriteAllLines($list, @($strings | Where-Object { $_ } | Sort-Object -Unique))
try { Run-Python @((Join-Path $Pack 'check_play.py'), $Stage, '--game', $BuiltGame, '--private-file', $list) }
finally { Remove-Item -LiteralPath $list -Force }

$files = Get-ChildItem -LiteralPath $Stage -Recurse -File
Write-Host ("Staged {0} files, {1:N1} MB" -f $files.Count, (($files | Measure-Object Length -Sum).Sum / 1MB))

if (-not $NoZip) {
    if (Test-Path -LiteralPath $Zip) { Remove-Item -LiteralPath $Zip -Force }
    Run-Python @((Join-Path $Pack 'make_zip.py'), $Stage, $Zip)
    Run-Python @((Join-Path $Pack 'make_single.py'), (Join-Path $Stage 'Dynasty Warriors 3 Xtreme Legends.exe'), $Zip, (Join-Path $Out "$Name-setup.exe"))
}
