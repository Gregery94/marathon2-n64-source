@echo off
rem Fly around any Marathon map in the web browser and take pictures of it.
rem Pictures for the Versus menu go to n64-port\src\images, copies to map-screenshots.
setlocal
where wsl >nul 2>&1
if errorlevel 1 (
  echo WSL is not installed: see build.bat.
  pause
  exit /b 1
)
rem (127.0.0.1: Windows takes 2 seconds over localhost, longer than each try waits)
start "" /min powershell -NoProfile -Command "for ($i = 0; $i -lt 60; $i++) { try { $null = Invoke-WebRequest -UseBasicParsing http://127.0.0.1:8664/ -TimeoutSec 1; Start-Process http://localhost:8664/; break } catch { Start-Sleep -Milliseconds 500 } }"
wsl --cd "%~dp0." python3 -B ./n64-port/tools/map_pictures/viewer.py
if errorlevel 1 pause
