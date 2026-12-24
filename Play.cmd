@echo off
rem Plays DW3 Xtreme Legends in a window. Keys: Enter=Start, Backspace=Select, Z=Cross, X=Circle, A=Square, S=Triangle,
rem Q/W=L1/R1, 1/2=L2/R2, arrows=D-pad and left stick, I/J/K/L=left stick, F11=fullscreen. Any SDL gamepad works too.
rem The ORIGINAL (Dynasty Warriors 3) content loads by itself at start-up when the DW3 disc image is
rem known (Install.cmd asks for it) or the image is a merged one. F9 = open/close the disc tray, for
rem when the game asks for it (the main menu's ORIGINAL item: press F9 at each of its two tray prompts).
rem F10 = settings page (resolution, units on screen, view/soldier distance, squad size); saved to settings.ini.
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
set "EXE=%~dp0build\native-dw3xl\ps2run.exe"
set "ELF=%G%\patched\SLUS_206.17"
set "LIST=%G%\patches.txt"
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
