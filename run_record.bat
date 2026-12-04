@echo off
REM Run the game with per-frame recording. Everything you do is logged to fps.csv.
cd /d "%~dp0"
simplegl.exe --record fps.csv %*
echo.
echo === Done. Data is in: %~dp0fps.csv ===
