@echo off
REM Run the game with per-frame recording. Everything you do is logged to a CSV.
REM
REM Usage:
REM   run_record.bat                  -> fps_normal.csv  (GLFW ??????)
REM   run_record.bat --rawmouse       -> fps_raw.csv     (???? WM_INPUT)
REM
REM Every other argument is passed through to the game.
cd /d "%~dp0"

set "OUT=.local\work\fps_normal.csv"
echo %* | find /i "--rawmouse" >nul
if not errorlevel 1 set "OUT=.local\work\fps_raw.csv"

echo === Mode: %OUT% ===
simplegl.exe --record %OUT% %*
echo.
echo === Done. Data is in: %~dp0%OUT% ===
echo.
echo To analyze it, run:
echo   powershell -ExecutionPolicy Bypass -File analyze_record.ps1 -Path %OUT%
echo.
pause
