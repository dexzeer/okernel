@echo off
rem Boot KAnarchy OS (desktop ISO) in Windows QEMU.
rem
rem Uses the Windows Hypervisor Platform (WHPX) for near-native CPU speed:
rem the kernel is x86-64 (qemu-system-x86_64). If WHPX is unavailable, QEMU falls
rem back to software emulation (TCG) automatically. To enable WHPX: Windows
rem Features -> "Windows Hypervisor Platform", then reboot.
rem
rem Sound: an AC'97 card wired to the Windows sound output through SDL (the DirectSound backend refuses to start without a microphone, and SDL
rem does the same for AC'97 unless in.voices=0 says there is no input; QEMU then prints a few "Could not create a backend for voice" lines: harmless).
rem Why AC'97 and not Intel HD Audio: QEMU's HD Audio model feeds the card from a timer and re-syncs to the backend in 1-4 ms steps; on a Windows
rem host its position ran 1.0-1.24x too fast (varying from run to run) and whole 42 ms buffers were thrown away: the sound skipped, pitch/speed
rem were off and the video could not keep up with the clock. The AC'97 model only takes what the backend plays: 0.999x and no skips.
rem The kernel has drivers for both (HD Audio on real PCs).
rem CPUs: 4 (-smp 4): the kernel runs video decoding on a second CPU, which is what keeps 720p60 smooth; one CPU still works.
rem Sound buffer: 40 ms (out.buffer-length): QEMU's default is tiny, and any stall of its main loop then shows up as dropouts. It is not larger
rem than needed: QEMU's audio core queues several backend buffers ahead of the AC97 position, so with 120 ms the sound lagged by over half a
rem second; 40 ms keeps the lag around 100-200 ms while still covering main-loop stalls.
rem Memory: 8120 MB, because browsing real sites (YouTube) needs it; lower it with -m on the command line if you must.
rem
rem Networking: by default this uses QEMU's user network (slirp), no admin
rem rights needed. Pass -Ics as the FIRST argument for the TAP + Windows ICS
rem setup (used when testing the TCP desync engine: it needs real segments,
rem a UAC prompt and types dhcp into the guest).
rem
rem Extra arguments are passed to QEMU (e.g. -serial stdio for the log).

setlocal
set "QEMU=C:\Program Files\qemu\qemu-system-x86_64.exe"
if not exist "%QEMU%" (
    echo qemu-system-x86_64.exe not found at "%QEMU%"
    echo Install QEMU ^(choco install qemu^) or edit QEMU= in this file.
    exit /b 1
)
rem Display: virtio-gpu (the kernel drives the GPU itself: zero-copy scanout from
rem the backbuffer, hardware cursor). -vga std would fall back to the GRUB framebuffer.
rem Pointer: an absolute USB tablet, not the relative PS/2 mouse. With a relative
rem pointer QEMU grabs the mouse on the first click, blanks the hardware cursor
rem (it expects the guest to draw one) and warps the host pointer to the guest
rem cursor's unscaled coordinates; with the tablet there is no grab: the host
rem pointer stays free and the virtio-gpu hardware cursor stays visible.
rem Display: a maximized window, not full-screen. QEMU's GTK backend always
rem creates a small default window and has no startup-size option, so a helper
rem maximizes it as soon as it appears. The kernel then asks virtio-gpu for the
rem window's drawing-area height and makes that the desktop size, so the guest
rem renders 1:1: no stretch, no fit and no black side bars. zoom-to-fit must
rem stay on: it is what lets the GTK window be resized/maximized at all (with
rem it off QEMU locks the window to the guest size). Once the guest matches the
rem window, QEMU's scale is exactly 1.0. keep-aspect-ratio stays on so a
rem transient mismatch letterboxes instead of stretching.
rem Ctrl+Alt+G is no longer needed for the pointer.
set "MODE=slirp"
if /I "%~1"=="-Slirp" shift
if /I "%~1"=="-Ics" (
    set "MODE=ics"
    shift
)
set "QARGS="
:collect
if "%~1"=="" goto collected
set "QARGS=%QARGS% %1"
shift
goto collect
:collected

if /I "%MODE%"=="ics" goto useics

start "" /b powershell -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "%~dp0tools\maximize-qemu.ps1"
"%QEMU%" -accel whpx -accel tcg -smp 4 -m 8120 -cdrom "%~dp0kanarchy-desktop.iso" -boot d -vga virtio -display gtk,zoom-to-fit=on,keep-aspect-ratio=on ^
    -device qemu-xhci -device usb-tablet ^
    -device e1000,netdev=net0 -netdev user,id=net0 ^
    -audiodev sdl,id=snd0,out.buffer-length=40000,in.voices=0,out.frequency=48000 -device AC97,audiodev=snd0 %QARGS%
exit /b %ERRORLEVEL%

:useics
set "OKVM_QEMU_EXTRA=%QARGS%"
rem Hidden helper: it sets up ICS, boots QEMU, restores ICS on exit.
rem The batch window closes here so only the QEMU window (and UAC) is visible.
start "" powershell -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "%~dp0tests\headless\gui_ics.ps1"
exit /b 0
