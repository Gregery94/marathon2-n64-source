@echo off
rem Change Survival's waves in Marathon 2 and Infinity, in the web browser.
rem The changes are in the next build (n64-port\src\survival_waves_m2.h and survival_waves_inf.h).
setlocal
where wsl >nul 2>&1
if errorlevel 1 (
  echo WSL is not installed: see build.bat.
  pause
  exit /b 1
)
rem (127.0.0.1: Windows takes 2 seconds over localhost, longer than each try waits)
start "" /min powershell -NoProfile -Command "for ($i = 0; $i -lt 60; $i++) { try { $null = Invoke-WebRequest -UseBasicParsing http://127.0.0.1:8666/ -TimeoutSec 1; Start-Process http://localhost:8666/; break } catch { Start-Sleep -Milliseconds 500 } }"
wsl --cd "%~dp0." python3 -B ./n64-port/tools/map_pictures/wave_editor.py
if errorlevel 1 pause
