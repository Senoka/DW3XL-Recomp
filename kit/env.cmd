@echo off
rem Build environment: Microsoft's C++ headers and libraries (Visual Studio Build Tools), then the
rem clang that comes with this folder, CMake and Ninja. Install.cmd writes local_env.cmd with what
rem it found (VSROOT, DW3_PY); without it this looks them up itself.
for %%i in ("%~dp0..") do set "WS=%%~fi\"
if exist "%~dp0local_env.cmd" call "%~dp0local_env.cmd"
if not defined VSROOT goto :find_vs
if exist "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" goto :have_vs
set "VSROOT="
:find_vs
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :no_vs
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT goto :no_vs
:have_vs
rem vcvars64 calls vswhere by name.
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "PATH=%WS%tools\llvm\bin;%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%WS%tools\SDL2-2.32.10\lib\x64;%WS%tools\wgpu\lib;%PATH%"
if not defined DW3_PY set "DW3_PY=python"
set CC=clang
set CXX=clang++
where cmake >nul 2>nul
if errorlevel 1 goto :no_cmake
where ninja >nul 2>nul
if errorlevel 1 goto :no_cmake
exit /b 0

:no_vs
echo Visual Studio Build Tools with the C++ tools were not found. Run Install.cmd.
exit /b 1

:no_cmake
echo CMake or Ninja was not found. In the Visual Studio Installer, add "C++ CMake tools for Windows".
exit /b 1
