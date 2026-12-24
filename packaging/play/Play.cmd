@echo off
rem Starts the game straight away. (The program itself is "Dynasty Warriors 3 Xtreme Legends.exe"; this file is here
rem for shortcuts made with older versions, and for a disc image dropped on it.)
if not exist "%~dp0Dynasty Warriors 3 Xtreme Legends.exe" (
    echo This folder is not complete. Unpack the whole download first, then start the game from the unpacked folder.
    pause
    exit /b 1
)
start "" "%~dp0Dynasty Warriors 3 Xtreme Legends.exe" --play %*
