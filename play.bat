@echo off
rem Starts the latest build from test-roms in Ares.
rem   play.bat             Marathon 2, with the Expansion Pak setting Ares already has
rem   play.bat 4           without the Expansion Pak (4 MB)
rem   play.bat 8           with it (8 MB)
rem   play.bat inf         Marathon Infinity (m1: Marathon 1); can go with 4 or 8
rem   play.bat plus        Marathon 2 with New Game+; also with 4 or 8
rem Ares is looked for next to this folder, then inside it; set ARES to use another one.
setlocal
set "ROM=marathon2.z64"
set "PAK="
for %%a in (%*) do (
  if /i "%%~a"=="4" set "PAK=false"
  if /i "%%~a"=="8" set "PAK=true"
  if /i "%%~a"=="m2" set "ROM=marathon2.z64"
  if /i "%%~a"=="plus" set "ROM=marathon2-newgameplus.z64"
  if /i "%%~a"=="inf" set "ROM=marathon-infinity.z64"
  if /i "%%~a"=="m1" set "ROM=marathon.z64"
)
set "ROMPATH=%~dp0test-roms\%ROM%"
if not exist "%ROMPATH%" (
  echo No %ROM% in test-roms: build it first with build.bat.
  exit /b 1
)
if not defined ARES if exist "%~dp0..\ares-v148\ares.exe" set "ARES=%~dp0..\ares-v148\ares.exe"
if not defined ARES if exist "%~dp0ares-v148\ares.exe" set "ARES=%~dp0ares-v148\ares.exe"
if not defined ARES (
  echo Ares not found: set ARES to the full path of ares.exe.
  exit /b 1
)
if not exist "%ARES%" (
  echo Ares not found: %ARES%
  exit /b 1
)
rem Two copies would write the same save file and settings, so only one at a time.
powershell -NoProfile -Command "$p = (Resolve-Path -LiteralPath $env:ARES).ProviderPath; if (Get-Process ares -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $p }) { exit 1 }"
if errorlevel 1 (
  echo Ares is already open: close it, then run this again.
  exit /b 1
)
for %%f in ("%ROMPATH%") do echo Starting %ROM%, built %%~tf
if defined PAK (
  start "" "%ARES%" --system "Nintendo 64" --setting Nintendo64/ExpansionPak=%PAK% "%ROMPATH%"
) else (
  start "" "%ARES%" --system "Nintendo 64" "%ROMPATH%"
)
