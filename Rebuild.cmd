@echo off
rem Rebuilds the game from the files Install.cmd already took off your disc.
rem When to use it: the game saves vector-unit programs it meets for the first time while you play
rem (ps2-web-recomp\games\dw3xl\vu1). Until they are compiled they run slower; a rebuild compiles them.
rem Also after changing dw3xl\sections.txt or the engine's source.
setlocal
call "%~dp0kit\build.cmd"
set "RC=%ERRORLEVEL%"
echo.
if "%RC%"=="0" (echo Rebuild finished.) else (echo Rebuild failed.)
pause
exit /b %RC%
