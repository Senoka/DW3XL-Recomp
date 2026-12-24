@echo off
rem Prints what the build environment resolves to, for Install.cmd to check before a long build.
call "%~dp0env.cmd"
if errorlevel 1 exit /b 1
echo SDKDIR=%WindowsSdkDir%
echo SDKVER=%WindowsSDKVersion%
echo VCTOOLS=%VCToolsInstallDir%
for %%t in (clang++.exe lld-link.exe llvm-ar.exe cmake.exe ninja.exe rc.exe) do call :tool %%t
exit /b 0

:tool
set "FOUND="
for /f "delims=" %%p in ('where %1 2^>nul') do if not defined FOUND set "FOUND=%%p"
if defined FOUND echo TOOL=%1=%FOUND%
if not defined FOUND echo MISSING=%1
exit /b 0
