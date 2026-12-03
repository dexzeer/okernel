@echo off
setlocal
cd /d "%~dp0"
title okernel TAP (L2) vpn-off probe

echo ================================================================
echo   okernel TAP / L2 censorship probe
echo ================================================================
echo.
echo   Slirp reassembles TCP and erases desync. This run bridges the
echo   Wi-Fi NIC to the TAP adapter so the guest's real frames reach
echo   TSPU. It will ask for administrator permission, and ALWAYS
echo   removes the bridge when it finishes.
echo.
echo   RECOMMENDED: plug in the Ethernet cable, then run
echo     probe_tap.bat -WifiName Ethernet
echo   Wi-Fi bridging drops the AP association on this NIC, so it is
echo   blocked by default. Override with -AllowWifi if you really want it.
echo.
echo   IMPORTANT: turn the VPN OFF before continuing. The script waits
echo   for the censored state by itself - just flip the VPN off.
echo.
pause

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tests\headless\probe_tap.ps1" %*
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
