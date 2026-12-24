@echo off
rem Rebuilds the game from the files Install.cmd already took off your disc.
rem   Rebuild.cmd          every version that is installed
rem   Rebuild.cmd 2x       one version: default, 2x, max, 4x or 100 (also builds one that is not installed yet)
rem When to use it: the game saves vector-unit programs it meets for the first time while you play
rem (ps2-web-recomp\games\dw3xl\vu1). Until they are compiled they run slower; a rebuild compiles them.
rem Also after changing dw3xl\sections.txt, the profiles or the engine's source.
setlocal
if not "%~1"=="" (
    call "%~dp0kit\build.cmd" %~1
    goto :done
)
call "%~dp0kit\build.cmd" default
if errorlevel 1 goto :done
for %%p in (2x max 4x 100) do if exist "%~dp0build\native-dw3xl-%%p\build.ninja" (
    call "%~dp0kit\build.cmd" %%p
    if errorlevel 1 goto :done
)
:done
set "RC=%ERRORLEVEL%"
echo.
if "%RC%"=="0" (echo Rebuild finished.) else (echo Rebuild failed.)
pause
exit /b %RC%
