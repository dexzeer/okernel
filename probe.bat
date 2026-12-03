@echo off
setlocal
cd /d "%~dp0"
title okernel vpn-off probe

echo ================================================================
echo   okernel VPN-off network probe
echo ================================================================
echo.
echo   Boots okernel in QEMU and fetches example.com and youtube.com
echo   over real TLS, recording every stage to one log: DNS, TCP SYN,
echo   connect, retransmits, bytes, parse, or the exact line where it
echo   died. A packet capture per run is saved too.
echo.
echo   It then sweeps four ALT11 desync variants against youtube in one
echo   VPN-off session, so one run tells us which one, if any, works.
echo.
echo   IMPORTANT: turn your VPN OFF. The script watches for the censored
echo   state itself and starts as soon as host TLS to youtube stops
echo   completing - so just flip the VPN off and wait. With the VPN on
echo   the traffic never sees TSPU and the result proves nothing.
echo.
echo   The QEMU window stays hidden. This window shows progress.
echo.
pause

set "PROFILES=tspu|tspu ttl=5|tspu fooling=badseq|tspu repeats=2"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tests\headless\probe_win.ps1" -Profiles "%PROFILES%" %*
set RC=%ERRORLEVEL%

echo.
echo ================================================================
echo   finished (exit %RC%)
echo ================================================================
echo.
echo   logs in %~dp0logs :
dir /b /o-d "%~dp0logs\probe_*" 2>nul
echo.
echo   Send back the newest logs\probe_*.log (plus the .pcap if it exists).
echo   If QEMU refused to start, run:  probe.bat -Accel tcg
echo.
pause
