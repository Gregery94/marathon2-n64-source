@echo off
rem Builds the Marathon N64 ROM with WSL and puts it in test-roms.
rem   build.bat            Marathon 2
rem   build.bat inf        Marathon Infinity
rem   build.bat m1         Marathon 1
rem   build.bat plus       Marathon 2 with New Game+ (marathon2-newgameplus.z64)
rem   build.bat m2 clean   rebuild everything
setlocal
where wsl >nul 2>&1
if errorlevel 1 (
  echo WSL is not installed. Open PowerShell as administrator, run:
  echo     wsl --install -d Ubuntu
  echo then restart the PC and run build.bat again.
  pause
  exit /b 1
)
wsl --cd "%~dp0." bash ./n64-port/tools/build_wsl.sh %*
if errorlevel 1 (
  echo.
  echo BUILD FAILED - see the messages above.
  pause
  exit /b 1
)
echo.
echo Build finished.
pause
