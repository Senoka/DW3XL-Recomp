@echo off
rem Builds the game on this PC from your own disc image. Double-click it, or drag your .iso onto it.
rem See README.txt. Options are listed at the top of kit\install.ps1.
setlocal
title Dynasty Warriors 3 XL Recomp - install
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0kit\install.ps1" %*
set "RC=%ERRORLEVEL%"
echo.
if not "%RC%"=="0" echo Install did not finish. What happened is in install.log in this folder.
pause
exit /b %RC%
