@echo off
rem Plays DW3 Xtreme Legends in a window. Keys: Enter=Start, Backspace=Select, Z=Cross, X=Circle, A=Square, S=Triangle,
rem Q/W=L1/R1, 1/2=L2/R2, arrows=D-pad and left stick, I/J/K/L=left stick, F11=fullscreen. Any SDL gamepad works too.
rem The ORIGINAL (Dynasty Warriors 3) content loads by itself at start-up when the DW3 disc image is
rem known (Install.cmd asks for it) or the image is a merged one. F9 = open/close the disc tray, for
rem when the game asks for it (the main menu's ORIGINAL item: press F9 at each of its two tray prompts).
rem F10 = settings page (resolution, units on screen, view/soldier distance, squad size); saved to settings.ini.
rem squad_size in settings.ini picks the build: 1 = original squads, 2 = up to 20 per squad, 3 = the largest battles
rem (20 per squad and twice as many squads), 4 = up to 40 per squad. Install.cmd builds all four.
rem Extra arguments go to ps2run (e.g. --frames 3000 to quit after 3000 frames, --fullscreen, --widescreen).
setlocal
set "G=%~dp0ps2-web-recomp\games\dw3xl"
if not exist "%~dp0build\native-dw3xl\ps2run.exe" goto :not_installed
if not exist "%~dp0kit\disc_path.txt" goto :not_installed
set /p ISO=<"%~dp0kit\disc_path.txt"
if not exist "%ISO%" goto :no_disc
rem The Dynasty Warriors 3 disc image, for ORIGINAL (none: a merged image, or not given).
set "ISO2="
if exist "%~dp0kit\original_disc_path.txt" set /p ISO2=<"%~dp0kit\original_disc_path.txt"
rem (no brackets around the echo: an image's name often has some, as in "(USA)")
if not defined ISO2 goto :discs_known
if exist "%ISO2%" goto :discs_known
echo The Dynasty Warriors 3 disc image is no longer where it was:
echo   %ISO2%
echo The game starts without the ORIGINAL content. Run Install.cmd again to choose it.
set "ISO2="
:discs_known
set "PATH=%~dp0tools\SDL2-2.32.10\lib\x64;%PATH%"
rem New vector-unit programs met in play are saved here; Rebuild.cmd compiles them so they stop running interpreted.
set "PS2_VU_RECORD=%G%\vu1"
set "SQ=1"
if exist "%G%\settings.ini" for /f "tokens=2 delims== " %%a in ('findstr /b /c:"squad_size=" "%G%\settings.ini"') do set "SQ=%%a"
set "EXE=%~dp0build\native-dw3xl\ps2run.exe"
set "ELF=%G%\patched\SLUS_206.17"
set "LIST=%G%\patches.txt"
set "PS2_SQUAD_BUILD=1"
if "%SQ%"=="2" if exist "%~dp0build\native-dw3xl-2x\ps2run.exe" (
    set "EXE=%~dp0build\native-dw3xl-2x\ps2run.exe"
    set "ELF=%G%\patched_2x\SLUS_206.17"
    set "LIST=%G%\patches_2x.txt"
    set "PS2_SQUAD_BUILD=2"
)
if "%SQ%"=="3" if exist "%~dp0build\native-dw3xl-max\ps2run.exe" (
    set "EXE=%~dp0build\native-dw3xl-max\ps2run.exe"
    set "ELF=%G%\patched_max\SLUS_206.17"
    set "LIST=%G%\patches_max.txt"
    set "PS2_SQUAD_BUILD=3"
)
if "%SQ%"=="4" if exist "%~dp0build\native-dw3xl-4x\ps2run.exe" (
    set "EXE=%~dp0build\native-dw3xl-4x\ps2run.exe"
    set "ELF=%G%\patched_4x\SLUS_206.17"
    set "LIST=%G%\patches_4x.txt"
    set "PS2_SQUAD_BUILD=4"
)
rem 5 = 50 per squad. 6-10, from older settings, count as 5.
set "BIG="
for %%n in (5 6 7 8 9 10) do if "%SQ%"=="%%n" set "BIG=1"
if defined BIG if exist "%~dp0build\native-dw3xl-100\ps2run.exe" (
    set "EXE=%~dp0build\native-dw3xl-100\ps2run.exe"
    set "ELF=%G%\patched_100\SLUS_206.17"
    set "LIST=%G%\patches_100.txt"
    set "PS2_SQUAD_BUILD=%SQ%"
)
if not exist "%G%\logs" mkdir "%G%\logs"
"%EXE%" "%ELF%" --patches "%LIST%" --settings "%G%\settings.ini" --log-dir "%G%\logs" --disc "%ISO%" --original-disc "%ISO2%" --window --memcard "%G%\dw3xl.ps2" %* 2> "%G%\play.err"
exit /b %ERRORLEVEL%

:not_installed
echo The game has not been built on this PC yet. Run Install.cmd first.
pause
exit /b 1

:no_disc
echo The disc image is no longer where it was when the game was installed:
echo   %ISO%
echo Put it back, or run Install.cmd again and choose it.
pause
exit /b 1
