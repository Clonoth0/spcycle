@echo off
setlocal
cd /d "%~dp0"
python -B replay.py --open %*
if errorlevel 1 (
  echo Live run failed. Press any key to open the last verified offline replay.
  pause >nul
  start "" "%~dp0index.html"
  exit /b 1
)
