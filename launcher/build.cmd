@echo off
rem Builds "Dynasty Warriors 3 Xtreme Legends.exe": the setup window, the setup step for launchers and Play in one
rem program (launcher\src). build.cmd [output folder], default build\launcher.
setlocal
set "ENV=%~dp0..\env.cmd"
if not exist "%ENV%" set "ENV=%~dp0..\kit\env.cmd"
call "%ENV%" || exit /b 1
set "ROOT=%~dp0.."
set "OUT=%~1"
if "%OUT%"=="" set "OUT=%ROOT%\build\launcher"
if not exist "%OUT%" mkdir "%OUT%"
set "E=%ROOT%\ps2-web-recomp\runtime"
pushd "%~dp0src"
rc /nologo /fo "%OUT%\launcher.res" launcher.rc || (popd & exit /b 1)
rem -ffile-prefix-map: no folder names of this PC in the program.
clang++ -std=c++20 -O2 -fms-runtime-lib=static -DUNICODE -D_UNICODE -D_CRT_SECURE_NO_WARNINGS -DNOMINMAX -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0A00 ^
  "-ffile-prefix-map=%ROOT%=." -I"%E%\include" -I"%E%\src" main.cpp setup.cpp discs.cpp art.cpp window.cpp install.cpp maker.cpp "%E%\src\image.cpp" "%E%\src\chd\codecs.cpp" "%E%\src\chd\flac.cpp" "%E%\src\chd\inflate.cpp" "%E%\src\chd\zstd.cpp" "%OUT%\launcher.res" ^
  -o "%OUT%\Dynasty Warriors 3 Xtreme Legends.exe" -fuse-ld=lld -Xlinker /SUBSYSTEM:WINDOWS -Xlinker /ENTRY:wWinMainCRTStartup -Xlinker /MANIFEST:EMBED -Xlinker /MANIFESTINPUT:launcher.manifest -Xlinker /MANIFESTUAC:NO ^
  -ld2d1 -ldwrite -lwindowscodecs -lole32 -lshell32 -luser32 -lgdi32 -ldwmapi -lbcrypt -ladvapi32 -luuid
set "CODE=%ERRORLEVEL%"
popd
exit /b %CODE%
