@echo off
rem Builds one version of the game from the files Install.cmd took off your disc.
rem   build.cmd            standard squads        -> build\native-dw3xl
rem   build.cmd 2x         up to 20 per squad     -> build\native-dw3xl-2x
rem   build.cmd max        2x and twice the squads -> build\native-dw3xl-max
rem   build.cmd 4x         up to 40 per squad     -> build\native-dw3xl-4x
rem   build.cmd 100        50 per squad           -> build\native-dw3xl-100
rem Steps: build the recompiler, apply the patch sections to SLUS_206.17, translate it (with the
rem overlays and the vector-unit programs) to C++, compile ps2run.exe.
setlocal
call "%~dp0env.cmd" || exit /b 1
set "G=%WS%ps2-web-recomp\games\dw3xl"
set "P=%~1"
if /i "%P%"=="default" set "P="
set "SUF="
set "BUILD=%WS%build\native-dw3xl"
if not "%P%"=="" set "SUF=_%P%"
if not "%P%"=="" set "BUILD=%WS%build\native-dw3xl-%P%"
set "GEN=%WS%ps2-web-recomp\generated\dw3xl%SUF%"
if not exist "%G%\disc\SLUS_206.17" (
    echo The game's files have not been taken off your disc yet. Run Install.cmd.
    exit /b 1
)

if not exist "%WS%build\tools\build.ninja" cmake -S "%WS%ps2-web-recomp" -B "%WS%build\tools" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_CXX_FLAGS=-D_CRT_SECURE_NO_WARNINGS || exit /b 1
ninja -C "%WS%build\tools" eerecomp vurecomp || exit /b 1

"%DW3_PY%" -I "%WS%dw3xl\make_patched.py" %P% || exit /b 1
if not exist "%G%\entries.txt" type nul > "%G%\entries.txt"
rem Nothing in this game reads the vector unit's status and MAC flags without setting them first (both
rem translators check that): the code goes without them.
set "PS2_VU0_FLAGS_UNREAD=1"
"%WS%build\tools\eerecomp.exe" "%G%\patched%SUF%\SLUS_206.17" --entries "%G%\entries.txt" --overlays "%G%\overlays" --out "%GEN%" || exit /b 1
if exist "%G%\vu1\*.bin" "%WS%build\tools\vurecomp.exe" "%G%\vu1" "%GEN%" "%G%\vu0" || exit /b 1

if not exist "%BUILD%\build.ninja" cmake -S "%WS%ps2-web-recomp" -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_FLAGS=-D_CRT_SECURE_NO_WARNINGS -DPS2_GENERATED="%GEN%" -DPS2_WGPU_DIR="%WS%tools\wgpu" -DPS2_WGPU_SHARED=ON -DSDL2_DIR="%WS%tools\SDL2-2.32.10\cmake" -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld || exit /b 1
ninja -C "%BUILD%" ps2run || exit /b 1
exit /b 0
