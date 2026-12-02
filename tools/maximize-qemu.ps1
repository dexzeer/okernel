# Maximize the QEMU GTK window once it appears.
# QEMU's GTK backend always creates a small default window, and it has no startup-size
# option, so run-windows.bat starts this helper just before QEMU and lets it
# enlarge the window to the desktop's work area. Windowed, not full-screen.
# The guest then matches this drawing area exactly (no scaling).
$ErrorActionPreference = 'SilentlyContinue'
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Win32Maximize {
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
}
'@
$started = Get-Date
$deadline = $started.AddSeconds(30)
while ((Get-Date) -lt $deadline) {
    $p = Get-Process qemu-system-x86_64 |
         Where-Object { $_.MainWindowHandle -ne 0 -and $_.MainWindowTitle -like 'QEMU*' -and $_.StartTime -ge $started.AddSeconds(-2) } |
         Sort-Object StartTime -Descending | Select-Object -First 1
    if ($p) {
        [Win32Maximize]::ShowWindow($p.MainWindowHandle, 3) | Out-Null  # SW_MAXIMIZE
        # QEMU may resize itself back when the guest switches to 1920x1080;
        # maximize once more after the boot-time mode set has settled.
        Start-Sleep -Seconds 6
        $p.Refresh()
        if ($p.MainWindowHandle -ne 0) {
            [Win32Maximize]::ShowWindow($p.MainWindowHandle, 3) | Out-Null
        }
        break
    }
    Start-Sleep -Milliseconds 200
}