@echo off
setlocal
cd /d "%~dp0"
title okernel ICS (IP NAT) vpn-off probe

echo ================================================================
echo   okernel ICS / NAT censorship probe
echo ================================================================
echo.
echo   Slirp reassembles TCP and erases desync. This run shares the
echo   Wi-Fi connection to the TAP adapter with Windows ICS - an IP
echo   NAT that forwards the guest's real TCP segments unchanged.
echo   It does NOT bridge Wi-Fi, so your wireless stays connected.
echo.
echo   IMPORTANT: turn the VPN OFF before continuing. The script waits
echo   for the censored state by itself - just flip the VPN off.
echo.
echo   This runs -Confirm: 3x ttl=5 interleaved with 3x ttl=64 controls,
echo   no early stop. About six guest boots. Pass -Quick for a single sweep.
echo.
pause

set "ARGS="
if "%~1"=="" set "ARGS=-Confirm"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tests\headless\probe_tap.ps1" -UseIcs %ARGS% %*
set RC=%ERRORLEVEL%

echo.
echo ================================================================
echo   finished (exit %RC%)
echo ================================================================
echo.
echo   Send back the newest logs\probe_tap_*.log AND logs\probe_*.log
echo   plus the _s*.pcap files.
echo.
pause
