@echo off
rem Sends the latest build from test-roms to the EverDrive X7 over USB, and starts it.
rem The N64 has to be on, at the EverDrive's menu or in a game built since 2026-12-24
rem (it's asked to go back to the menu: what isn't saved in it is lost).
rem   send.bat             Marathon 2, with the memory the console has
rem   send.bat 8           the same (the Expansion Pak has to be in)
rem   send.bat 4           runs as without the Expansion Pak, though it's in
rem   send.bat inf         Marathon Infinity (m1: Marathon 1; plus: Marathon 2 with New Game+; release: the one to give out)
rem   send.bat log         stays open and keeps what the game writes in test-roms\usb-log.txt; goes with the others
rem   send.bat back        the same without a window, in the background (Claude's /send)
setlocal
set "ROM=marathon2.z64"
set "LOG="
set "BACK="
set "AS4="
for %%a in (%*) do (
  if /i "%%~a"=="m2" set "ROM=marathon2.z64"
  if /i "%%~a"=="plus" set "ROM=marathon2-newgameplus.z64"
  if /i "%%~a"=="release" set "ROM=marathon2-release.z64"
  if /i "%%~a"=="inf" set "ROM=marathon-infinity.z64"
  if /i "%%~a"=="m1" set "ROM=marathon.z64"
  if /i "%%~a"=="log" set "LOG=1"
  if /i "%%~a"=="back" set "BACK=1"
  if /i "%%~a"=="4" set "AS4=1"
  if /i "%%~a"=="8" set "AS4="
)
set "LOADER=%~dp0unfloader-v2.2\UNFLoader.exe"
set "ROMPATH=%~dp0test-roms\%ROM%"
set "LOGPATH=%~dp0test-roms\usb-log.txt"
set "PIDPATH=%~dp0test-roms\usb-send.pid"
if not exist "%LOADER%" (
  echo UNFLoader isn't in unfloader-v2.2: get UNFLoader-Windows-x86.zip, v2.2, from github.com/buu342/N64-UNFLoader/releases
  exit /b 1
)
if not exist "%ROMPATH%" (
  echo No %ROM% in test-roms: build it first with build.bat.
  exit /b 1
)
rem The loader is a 32-bit program: it needs the 32-bit copy of the USB chip's library.
set "DLL="
if exist "%SystemRoot%\SysWOW64\ftd2xx.dll" set "DLL=1"
if exist "%~dp0unfloader-v2.2\ftd2xx.dll" set "DLL=1"
if not defined DLL (
  echo The EverDrive's USB driver isn't installed yet.
  echo Plug the cable in with the N64 on, and give Windows a few minutes online to install it.
  echo If this message stays, get the driver by hand: ftdichip.com, Drivers, D2XX.
  exit /b 1
)
for %%f in ("%ROMPATH%") do echo Sending %ROM%, built %%~tf
if defined AS4 (
  echo It will run in the 4 MB mode.
  powershell -NoProfile -Command "$b=[IO.File]::ReadAllBytes($env:ROMPATH); $b[0x38]=0x34; [IO.File]::WriteAllBytes((Join-Path $env:TEMP 'marathon-send-4mb.z64'),$b)" || exit /b 1
  set "ROMPATH=%TEMP%\marathon-send-4mb.z64"
)
rem A sender left open from last time (send.bat back) holds the USB port: stop that one, no other.
powershell -NoProfile -Command "if (Test-Path -LiteralPath $env:PIDPATH) { $p = Get-Process -Id ([int](Get-Content -LiteralPath $env:PIDPATH)) -ErrorAction SilentlyContinue; if ($p -and $p.ProcessName -eq 'UNFLoader') { Stop-Process -Id $p.Id; Start-Sleep 1 }; Remove-Item -LiteralPath $env:PIDPATH }; exit 0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0n64-port\tools\everdrive_menu.ps1" || exit /b 1
rem (High priority: with the PC busy at 100% the loader hardly got to run, and the ROM didn't arrive.)
if defined BACK (
  powershell -NoProfile -Command "$q=[char]34; $p = Start-Process -FilePath $env:LOADER -ArgumentList ('-b -r '+$q+$env:ROMPATH+$q+' -d '+$q+$env:LOGPATH+$q) -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $env:TEMP 'usb-send.out') -RedirectStandardError (Join-Path $env:TEMP 'usb-send.err'); $p.Id | Set-Content -LiteralPath $env:PIDPATH; try { $p.PriorityClass='High' } catch {}; $want=(Get-Item -LiteralPath $env:ROMPATH).Length; $t=Get-Date; while (((Get-Date)-$t).TotalSeconds -lt 150) { Start-Sleep 1; if ($p.HasExited) { Write-Host 'The sender stopped: is the N64 on at the EverDrive menu, with the cable in?'; Get-Content (Join-Path $env:TEMP 'usb-send.out'); exit 1 }; if ((Get-CimInstance Win32_Process -Filter ('ProcessId='+$p.Id)).WriteTransferCount -ge $want) { Write-Host ('Sent in '+[int]((Get-Date)-$t).TotalSeconds+' s. Listening: test-roms\usb-log.txt'); exit 0 } }; Write-Host 'Not sent after 150 s.'; exit 1" || exit /b 1
  exit /b 0
)
if defined LOG (
  "%LOADER%" -r "%ROMPATH%" -d "%LOGPATH%"
) else (
  "%LOADER%" -r "%ROMPATH%"
)
